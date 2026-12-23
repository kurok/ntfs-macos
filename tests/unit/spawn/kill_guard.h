/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * kill() and killpg() of a test program that links the daemon's code for child processes. kill_guard.c
 * defines them in the test program, so the linker gives them to the product code too (as proc_hook.c does
 * for the process lists). They send a signal only to a process that the test started: a fault in the code
 * under test, or in a mutation of it, then cannot reach another process of the user, or all of them with
 * kill(-1, SIGKILL). test_kill() of check.h does the same for the signals of the test itself.
 */
#ifndef NTFSMAC_TEST_SPAWN_KILL_GUARD_H
#define NTFSMAC_TEST_SPAWN_KILL_GUARD_H

#include <stdbool.h>
#include <sys/types.h>

extern unsigned g_kill_sent;    /* signals that were sent: not 0 shows that the product code comes here */
extern unsigned g_kill_refused; /* signals that were not sent: a test ends with 0 of them */

/*
 * A descendant whose parents have ended belongs to init or launchd. One of these tells that the test started
 * it, when it is also younger than the test: it runs the program of the test's stand-ins, or it holds a file
 * open that only this test has (in its private folder). NULL: not asked.
 */
extern const char *g_kill_guard_exe;
extern const char *g_kill_guard_file;

/*
 * Did this test start `pid`, itself or through a child? Decided by the same facts, and also right in a child that
 * the code under test has forked. False for a process that is gone. For g_proc_mine of proc_hook.h.
 */
bool kill_guard_mine(pid_t pid);

#endif /* NTFSMAC_TEST_SPAWN_KILL_GUARD_H */
