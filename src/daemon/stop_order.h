/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_STOP_ORDER_H
#define NTFSMAC_DAEMON_STOP_ORDER_H

/*
 * The order of the daemon's stop at SIGTERM (stop_order.c, T-M7-28; docs/ARCHITECTURE.md
 * section 6). main.c's on_term() calls ntfsmac_daemon_stop_order() and then exit(0), nothing
 * else, so that the host test U-TSAN-04 (tests/unit/tsan/tsan_session.c) checks the order the
 * daemon really uses.
 */

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct ntfsmac_stop_ops {
	void *ctx;
	/* 1. No new work from here on: appearances, `mount` requests and queued attaches refuse. */
	void (*set_stopping)(void *ctx);
	/* 2. The control socket and the XPC listener: no request is taken any more. */
	void (*stop_listeners)(void *ctx);
	/* 3. Settle every volume, bounded; true when all were settled within the bound. */
	bool (*settle_volumes)(void *ctx);
	/*
	 * 4. Disk Arbitration, only now that no volume uses it. `settled` is the answer of step 3:
	 * when false a volume may still run and hold the object, so it must not be freed.
	 */
	void (*stop_da)(void *ctx, bool settled);
	/*
	 * 5. The journal. `settled` is the answer of step 3: when false a volume may still end its
	 * session later, so the journal must not be closed.
	 */
	void (*close_journal)(void *ctx, bool settled);
} ntfsmac_stop_ops;

/* Run the five steps in the order above. Every pointer must be set. */
void ntfsmac_daemon_stop_order(const ntfsmac_stop_ops *ops);

#ifdef __cplusplus
}
#endif

#endif
