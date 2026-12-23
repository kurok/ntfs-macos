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
 * the stuck children of run_bounded, a volmark (T-M7-30) and a worker (ntfsmac_child_abandon(),
 * T-M7-33). `pid` must be a child of this process that is not reaped yet. True when it was taken;
 * false when the list is full (64 children stuck at once): the pid is then dropped and logged, it
 * stays unreaped, and the daemon goes on.
 */
bool ntfsmac_mw_track_unreaped(pid_t pid);

/*
 * T-M7-92: `fn` is called after each child that joined the list, on the thread that handed it over. The watcher
 * reaps the list on a timer that runs only when it is needed, so it must hear of a new child. The caller of
 * ntfsmac_mw_track_unreaped() can hold a lock: `fn` must not block and must take none. NULL: nobody is told.
 */
void ntfsmac_mw_on_unreaped(void (*fn)(void));

/*
 * T-M7-147: the child that the calling thread handed over last, since it last asked: its pid, 0 when there was
 * none, -1 when the full list did not take it. A bounded run hands its child over on the thread of its caller,
 * so a caller that asks before the run (to forget an older one) and after it knows the child that it left.
 */
pid_t ntfsmac_mw_take_handed_over(void);

/* T-M7-33: is `pid` still in the list of unreaped children (not reaped yet, and not dropped)? */
bool ntfsmac_mw_pending_has(pid_t pid);

/*
 * Reap, without waiting, every child in the list that has ended; a pid that is not our child any
 * more is dropped too. Called by every bounded run and by the mount table check (main.c
 * mw_check(), which then queues the device re-check of T-M7-33). Returns how many are still not
 * reaped.
 */
unsigned ntfsmac_mw_reap_pending(void);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_UNREAPED_H */
