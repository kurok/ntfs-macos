/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_UNREAPED_H
#define NTFSMAC_DAEMON_UNREAPED_H

/*
 * The daemon's list of children that got SIGKILL and were not reaped in time (unreaped.c). The
 * names keep the prefix of the mount-table watcher, which had the list first.
 */

#include <stdbool.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Hand a child that was killed and not yet reaped to the list that ntfsmac_mw_reap_pending() reaps:
 * the stuck children of run_bounded and a volmark (T-M7-30). `pid` must be a child of this
 * process that is not reaped yet. A full list drops it.
 */
void ntfsmac_mw_track_unreaped(pid_t pid);

/*
 * Reap, without waiting, every child in the list that has ended; a pid that is not our child any
 * more is dropped too. Called by every bounded run and by the mount table check (main.c
 * mw_check()). Returns how many are still not reaped.
 */
unsigned ntfsmac_mw_reap_pending(void);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_UNREAPED_H */
