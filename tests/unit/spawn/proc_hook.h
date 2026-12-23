/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The questions that the device sweep of src/daemon/spawn.c asks the system about processes, seen
 * and answered by a test (T-M7-79). proc_hook.c defines the system's own functions (libproc on
 * macOS, opendir() on Linux) in the test program, so the linker gives the sweep these and the
 * product code has no seam for it. Without a hook each one is the system's.
 */
#ifndef NTFSMAC_TEST_SPAWN_PROC_HOOK_H
#define NTFSMAC_TEST_SPAWN_PROC_HOOK_H

#include <stdbool.h>
#include <sys/types.h>

/* Linux has PIDS_SIZE (the list of all processes) and FDS_SIZE (one process), one call each. */
typedef enum proc_ask {
	PROC_ASK_PIDS_SIZE, /* how long is the list of the user's processes */
	PROC_ASK_PIDS,      /* that list */
	PROC_ASK_KIDS,      /* the children of `pid` */
	PROC_ASK_FDS_SIZE,  /* how long is the list of the descriptors of `pid`: the first question about it */
	PROC_ASK_FDS,       /* that list */
	PROC_ASK_FD,        /* one descriptor of `pid` */
	PROC_ASK_EXE        /* the executable path of `pid` */
} proc_ask;

/*
 * Called before the system is asked, on the thread that asks. 0: ask it. Else an errno: it is not
 * asked, and the caller gets what a failed call gives (libproc: 0, not -1, with errno set).
 */
typedef int (*proc_hook_fn)(proc_ask what, pid_t pid);
extern proc_hook_fn g_proc_hook; /* NULL: none */

/*
 * Not NULL: every process for which it says no has just ended, for the first question about its descriptors. A
 * process of somebody else that cannot be asked at the moment (a set-uid program that has just started) makes a look
 * at the device a failed one, so a test that wants another answer must not depend on such processes.
 */
extern bool (*g_proc_mine)(pid_t pid);

#endif /* NTFSMAC_TEST_SPAWN_PROC_HOOK_H */
