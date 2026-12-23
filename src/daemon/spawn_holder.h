/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The decisions of the device sweep of spawn.c (docs/ARCHITECTURE.md section 4.5): which holder of a
 * device node it may kill, which one it logs, and how long it looks. No system call is made here, so
 * the host tests can drive them with a fake holder list.
 */
#ifndef NTFSMAC_DAEMON_SPAWN_HOLDER_H
#define NTFSMAC_DAEMON_SPAWN_HOLDER_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include "internal.h"

#define NTFSMAC_HOLDER_ANC_MAX 16 /* ancestors that are looked at: parent, grandparent, ... */

/* Identity of an executable file: st_dev and st_ino of stat(path), not its name. */
typedef struct ntfsmac_exe_id {
	dev_t dev;
	ino_t ino;
} ntfsmac_exe_id;

/* One process found holding the device. */
typedef struct ntfsmac_holder {
	pid_t pid;
	pid_t ancestors[NTFSMAC_HOLDER_ANC_MAX]; /* parent first; the chain ends at pid 0 or 1 */
	unsigned nancestors;
	const char *exe; /* executable path, for logs; NULL if it could not be read */
	bool exe_known;  /* `exe_id` is valid (the path was read and its file could be stat'ed) */
	ntfsmac_exe_id exe_id;
} ntfsmac_holder;

/*
 * True only for a leftover of the worker we spawned: a process whose executable file is one of the
 * `nknown` files the worker may run (the worker binary, and the macFUSE helper the sandbox lets it
 * exec), compared by device and inode; or, while the worker is still alive (`worker_pid` > 1, not
 * yet reaped, so its pid cannot have been reused), the worker itself or a process with it in the
 * ancestor chain. After the worker is reaped its descendants are reparented and the pid is
 * unreliable: the caller passes -1 and only the executable decides. A holder whose executable is
 * unknown (unreadable, or replaced or deleted after it started) is never a match: the sweep does
 * not kill it, but it counts as still holding the device.
 */
bool ntfsmac_holder_is_worker_leftover(const ntfsmac_holder *h, pid_t worker_pid,
				       const ntfsmac_exe_id *known, unsigned nknown);

/*
 * Note the holder `h` of the device of `child` as logged, `killed` or left alone. True when it is
 * new for this worker, so the caller logs it (and counts a killed one); false when it was noted
 * before. A process is known by its pid and its executable file, because a pid can be used again
 * before the last check of a worker. A killed process that is seen again while it ends may have no
 * readable executable any more: it is not new. When the list is full, a killed process is always
 * new (it must be counted) and another one never is.
 */
bool ntfsmac_holder_note(ntfsmac_child *child, const ntfsmac_holder *h, bool killed);

#define NTFSMAC_HOLDER_GAP_MS 20u /* between two looks for a holder of the device */

/*
 * The wait of ntfsmac_child_device_check(): look once more, after `looks` looks that each found a
 * holder and `waited_ms` since the first one began? As long as one more look, with its limit, fits into
 * NTFSMAC_DEVICE_CHECK_WAIT_MS, and always after a single look.
 */
bool ntfsmac_holder_look_again(unsigned looks, uint64_t waited_ms);

/*
 * The time limit of the look after `looks` others, `waited_ms` after the first one began (T-M7-149): what is left
 * of NTFSMAC_DEVICE_CHECK_WAIT_MS, less the time for the end of its child and, for the first look, for a second
 * one; at least NTFSMAC_DEVICE_LOOK_MS. Without `wait` there is one look, and it gets NTFSMAC_DEVICE_LOOK_MS.
 */
unsigned ntfsmac_holder_look_ms(bool wait, unsigned looks, uint64_t waited_ms);

#endif /* NTFSMAC_DAEMON_SPAWN_HOLDER_H */
