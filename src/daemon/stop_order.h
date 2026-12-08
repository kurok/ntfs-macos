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

/*
 * The rule of step 5 (T-M7-28 review): the journal is closed only when every volume was settled
 * and the jobs still queued then ran dry (`drain`, bounded, true when they did); otherwise it is
 * left open, since a session may still end on it, and the process exits next. `drain` is not
 * called when the volumes were not settled.
 */
typedef enum ntfsmac_stop_journal_end {
	NTFSMAC_STOP_JOURNAL_CLOSED = 0,
	NTFSMAC_STOP_JOURNAL_KEPT_UNSETTLED, /* a volume was not settled */
	NTFSMAC_STOP_JOURNAL_KEPT_DRAIN      /* a queued job did not end within the drain's bound */
} ntfsmac_stop_journal_end;

typedef struct ntfsmac_stop_journal_ops {
	void *ctx;
	bool (*drain)(void *ctx);
	void (*close)(void *ctx);
} ntfsmac_stop_journal_ops;

ntfsmac_stop_journal_end ntfsmac_stop_journal(bool settled, const ntfsmac_stop_journal_ops *ops);

#ifdef __cplusplus
}
#endif

#endif
