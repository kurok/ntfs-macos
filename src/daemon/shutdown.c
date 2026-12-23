/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The order of the stop of one volume at SIGTERM (T-M7-20): a plain unmount, then a forced one with
 * the worker still alive, then a bounded wait for the worker, and a kill only when no unmount
 * succeeded or the worker does not end within the bound. ntfsmac_shutdown_next() decides (pure) and
 * ntfsmac_shutdown_run() is the loop that does it, through the operations of shutdown_vol() in main.c, so the host
 * test covers the order the daemon uses.
 */
#include "internal.h"
#include "ntfsmac/log.h"

ntfsmac_shutdown_step ntfsmac_shutdown_next(ntfsmac_dmn_status plain, bool forced_tried,
					    ntfsmac_dmn_status forced, bool worker_alive,
					    unsigned waited_ms)
{
	bool unmounted;

	if (!worker_alive)
		return NTFSMAC_SD_TEARDOWN;
	unmounted = plain == NTFSMAC_DMN_OK || (forced_tried && forced == NTFSMAC_DMN_OK);
	if (!unmounted && !forced_tried)
		return NTFSMAC_SD_FORCE_UNMOUNT;
	if (!unmounted)
		return NTFSMAC_SD_KILL; /* both unmounts failed: the worker has no reason to end */
	return waited_ms < NTFSMAC_SHUTDOWN_WORKER_WAIT_MS ? NTFSMAC_SD_WAIT_WORKER : NTFSMAC_SD_KILL;
}

/*
 * Every further step comes from ntfsmac_shutdown_next() (T-M7-20, section 4.5 step 1): a refused
 * plain unmount is followed by a forced one with the worker alive, so the worker gets FUSE_DESTROY
 * and closes the volume itself; the worker is killed only when no unmount succeeded or it does
 * not end within NTFSMAC_SHUTDOWN_WORKER_WAIT_MS.
 */
ntfsmac_shutdown_step ntfsmac_shutdown_run(const char *bsd, ntfsmac_dmn_status plain,
					   const ntfsmac_shutdown_ops *ops, int *exit_status)
{
	ntfsmac_dmn_status forced = NTFSMAC_DMN_OK;
	bool forced_tried = false;
	unsigned waited = 0;

	for (;;) {
		int es = -1;
		bool exited = ops->worker_ended(ops->ctx, &es);
		ntfsmac_shutdown_step step = ntfsmac_shutdown_next(plain, forced_tried, forced, !exited, waited);

		if (step == NTFSMAC_SD_TEARDOWN) {
			*exit_status = es;
			/* 128 + n: ended by signal n (I-DMN-32 reads this line) */
			NTFSMAC_LOGI("%s: shutdown: the worker ended (status %d)", bsd, es);
			return step;
		}
		if (step == NTFSMAC_SD_KILL) {
			NTFSMAC_LOGW("%s: shutdown: the worker is still running after %s; it is killed", bsd,
				     waited >= NTFSMAC_SHUTDOWN_WORKER_WAIT_MS ? "the wait" : "a failed forced unmount");
			return step;
		}
		if (step == NTFSMAC_SD_FORCE_UNMOUNT) {
			forced = ops->force_unmount(ops->ctx);
			forced_tried = true;
			continue;
		}
		ops->sleep_ms(ops->ctx, 50);
		waited += 50;
	}
}
