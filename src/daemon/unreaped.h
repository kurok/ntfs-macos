/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_UNREAPED_H
#define NTFSMAC_DAEMON_UNREAPED_H

/*
 * How the daemon reaps a child, and its list of children that got SIGKILL and were not reaped in time
 * (unreaped.c). The names of the list keep the prefix of the mount-table watcher, which had it first.
 */

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * What a wait for a child of the daemon says (T-M7-96).
 *
 * ECHILD is not an end: macOS answers it for a child that lives, for as long as a debugger is attached to it.
 * Such a child counts as RUNNING, so that a worker that still has data to write is not taken for one that has
 * ended. It is the other way round for a signal: a pid that the wait calls do not know can belong to a stranger,
 * so RUNNING alone is no reason to send one. ntfsmac_reap_ours() is asked before each kill.
 */
typedef enum ntfsmac_reap {
	/* still there: it runs, is stopped, a debugger has it, or its SIGKILL waits in the kernel */
	NTFSMAC_REAP_RUNNING = 0,
	NTFSMAC_REAP_DONE, /* it has ended and is reaped: `*status` is its wait status */
	/*
	 * It is gone, no process has its pid, and it was not reaped here: how it ended is not known, so it never
	 * counts as a success. Its pid can be given to another process: no signal, and not on the list.
	 */
	NTFSMAC_REAP_LOST
} ntfsmac_reap;

/*
 * When the process started, as a number that only that process has together with its pid, also after an exec; 0:
 * not known. To be asked right after the fork.
 */
uint64_t ntfsmac_proc_born(pid_t pid);

/*
 * May `pid` get a signal: is it certainly the child that was started at `born` (0: not known)? Yes for a child
 * that is not reaped, also a zombie: nobody else can have its pid or its group id. For one that a debugger has:
 * only when the process with this pid started at `born`.
 */
bool ntfsmac_reap_ours(pid_t pid, uint64_t born);

/*
 * Wait at most `ms` for `pid` to end by itself; 0 is one look. When it has ended, its process group gets SIGKILL
 * while the leader is still a zombie, then the leader is reaped. The rule (T-M7-19): no kill(-pid, ...) may
 * follow the reap, because that frees the pid and the group id, and another process could take them. `step` (NULL:
 * none) is told each step in its order: 'p' the end was seen, 'k' the group got the signal, 'r' reaped.
 */
typedef void (*ntfsmac_reap_step_fn)(pid_t pid, char step);
ntfsmac_reap ntfsmac_reap_exited(pid_t pid, unsigned ms, int *status, ntfsmac_reap_step_fn step);

/*
 * Reap `pid` within `ms`, or until `stop` (NULL: none) says true. For a child that got SIGKILL, or that has no
 * other process in its group: nothing is signalled here. Only RUNNING may go on the list below.
 */
ntfsmac_reap ntfsmac_reap_within(pid_t pid, unsigned ms, int *status, bool (*stop)(void));

#if defined(NTFSMAC_TEST_SEAMS)
/*
 * Test seam (T-M7-33): takes the place of ntfsmac_reap_within(). A test answers RUNNING, and reaps nothing, to
 * make a child that is stuck after SIGKILL. NULL: the real function.
 */
typedef ntfsmac_reap (*ntfsmac_reap_fn)(pid_t pid, unsigned ms, int *status);
void ntfsmac_test_reap_set(ntfsmac_reap_fn fn);
#endif

/*
 * Hand a child that was killed and not yet reaped to the list that ntfsmac_mw_reap_pending() reaps:
 * the stuck children of a bounded run, a volmark (T-M7-30), a worker (ntfsmac_child_abandon(),
 * T-M7-33) and a helper of the console user (T-M7-96). `pid` must be a child of this process that is not reaped yet. True when it was taken;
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
 * Reap, without waiting, every child in the list that has ended; a pid that no process has any more
 * is dropped too. Called by every bounded run and by the mount table check (main.c
 * mw_check(), which then queues the device re-check of T-M7-33). Returns how many are still not
 * reaped.
 */
unsigned ntfsmac_mw_reap_pending(void);

/*
 * Run `fn(arg)` in a child, for a call that the kernel can hold for longer than the daemon may wait, and wait at
 * most `timeout_ms`, or until `stop` (NULL: none) says true. The child has only the descriptors 0 to 2. The daemon
 * has threads, so `fn` may use only what is safe after a fork: no malloc(), no log. It answers with its exit code
 * (0..255, `*code`), or in memory that both have (mmap() with MAP_SHARED), which the parent may read only after OK.
 * OK: the child ended by itself. E_TIMEOUT: no answer in time; the child got SIGKILL, and one that has not ended
 * `end_ms` later is on the list of unreaped children (ntfsmac_mw_take_handed_over()). E_IO: no child, or it crashed, or
 * nobody knows how it ended.
 */
ntfsmac_dmn_status ntfsmac_mw_run_child(int (*fn)(void *), void *arg, unsigned timeout_ms, unsigned end_ms,
					bool (*stop)(void), int *code);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_UNREAPED_H */
