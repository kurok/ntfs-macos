/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * A child that lives but that its parent cannot wait for, as macOS shows one while a debugger is attached to it
 * (T-M7-96). wait_hook.c defines waitpid() and waitid() in the test program, so the linker gives them to the
 * product code too (as kill_guard.c does for kill()); a real debugger needs rights that a test does not have.
 */
#ifndef NTFSMAC_TEST_SPAWN_WAIT_HOOK_H
#define NTFSMAC_TEST_SPAWN_WAIT_HOOK_H

#include <sys/types.h>

extern pid_t g_wait_away; /* a wait for this pid answers ECHILD; -1: for every pid; 0: none */

#endif /* NTFSMAC_TEST_SPAWN_WAIT_HOOK_H */
