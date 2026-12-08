/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_DA_GUARD_H
#define NTFSMAC_DAEMON_DA_GUARD_H

/*
 * The lifetime of the daemon's Disk Arbitration object (da_guard.c, T-M7-28). Every call into the
 * object holds it: a hold is counted, and the stop closes the guard for new holds, waits a bounded
 * time for the holds in flight and then frees the object, or only quiesces it (no callback any
 * more, nothing freed) when a hold is still in flight or the volumes were not settled. After the
 * close a hold gets NULL. The object is opaque here: freeing and quiescing go through `ops`, so
 * the host test (U-TSAN-05, tests/unit/tsan/tsan_session.c) drives the same code with a stub.
 */

#include <pthread.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ntfsmac_da_guard {
	pthread_mutex_t mu;
	pthread_cond_t cv;
	void *obj;      /* set once (ntfsmac_da_guard_set), never changed */
	unsigned users; /* holds in flight */
	bool closed;
} ntfsmac_da_guard;

#define NTFSMAC_DA_GUARD_INIT { PTHREAD_MUTEX_INITIALIZER, PTHREAD_COND_INITIALIZER, NULL, 0u, false }

typedef struct ntfsmac_da_guard_ops {
	void *ctx;
	void (*free_obj)(void *ctx, void *obj);    /* the object goes; no hold is in flight */
	void (*quiesce_obj)(void *ctx, void *obj); /* no callback any more; the object stays valid */
} ntfsmac_da_guard_ops;

typedef enum ntfsmac_da_guard_end {
	NTFSMAC_DAG_NO_OBJECT = 0,   /* nothing was set: nothing to do */
	NTFSMAC_DAG_FREED,           /* settled and no hold left within the wait */
	NTFSMAC_DAG_KEPT_UNSETTLED,  /* quiesced only: a volume was not settled */
	NTFSMAC_DAG_KEPT_BUSY        /* quiesced only: a hold was still in flight after the wait */
} ntfsmac_da_guard_end;

/* Set the object, once, before any hold. */
void ntfsmac_da_guard_set(ntfsmac_da_guard *g, void *obj);
/* The object, counted, or NULL when none is set or the guard is closed. */
void *ntfsmac_da_guard_hold(ntfsmac_da_guard *g);
/* End a hold; `obj` is what ntfsmac_da_guard_hold() returned (NULL: nothing). */
void ntfsmac_da_guard_drop(ntfsmac_da_guard *g, void *obj);
/*
 * Close the guard: no hold succeeds from here on. Wait up to `wait_ms` for the holds in flight,
 * then free the object if `settled` and none is left, else quiesce it. Called once.
 */
ntfsmac_da_guard_end ntfsmac_da_guard_close(ntfsmac_da_guard *g, bool settled, unsigned wait_ms,
					    const ntfsmac_da_guard_ops *ops);

#ifdef __cplusplus
}
#endif

#endif
