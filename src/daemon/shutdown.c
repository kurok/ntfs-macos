/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The order of the stop of one volume at SIGTERM (T-M7-20): a plain unmount, then a forced one with
 * the worker still alive, then a bounded wait for the worker, and a kill only when no unmount
 * succeeded or the worker does not end within the bound. Pure; shutdown_vol() in main.c takes
 * every decision from ntfsmac_shutdown_next(), so the host test covers the order the daemon uses.
 */
#include "internal.h"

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
