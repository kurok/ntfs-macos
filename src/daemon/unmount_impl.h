/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_UNMOUNT_IMPL_H
#define NTFSMAC_DAEMON_UNMOUNT_IMPL_H

/*
 * Private to src/daemon/unmount.c, its caller mountwatch.c (the calls of the
 * daemon, in a child with a time bound) and the tests. The hooks let a test
 * drive the retry logic without a mount and without waiting.
 */

#include "internal.h"

/* Wait between two plain unmount attempts after EBUSY (T-M2-04 saw transient EBUSY). */
#define NTFSMAC_UNMOUNT_RETRY_DELAY_MS 300u
/* Upper bound for `retries`, so a bad value cannot stall a volume's queue for long. */
#define NTFSMAC_UNMOUNT_RETRIES_MAX 20u

typedef struct ntfsmac_unmount_hooks {
	/* unmount(2) of `path`; `force` adds MNT_FORCE. Returns 0 or -1 with errno. */
	int (*unmount)(void *ctx, const char *path, bool force);
	/* A process that holds the volume (cwd, open file or mapping), or 0. */
	pid_t (*find_busy)(void *ctx, const char *path);
	void (*sleep_ms)(void *ctx, unsigned ms);
	void *ctx;
} ntfsmac_unmount_hooks;

/* The real system calls. */
extern const ntfsmac_unmount_hooks ntfsmac_unmount_system_hooks;

/*
 * unmount(2) of `mount_point`, again after EINTR, and after EBUSY with a pause, at most `opts->retries` times. OK,
 * E_STATE (not a mount point), E_DENIED, E_BUSY (`*busy_pid` is a process that holds the volume, 0 if unknown),
 * E_IO, each with the errno of the last call kept; E_INVAL without a call. No allocation. With `busy_pid` NULL or
 * no `find_busy` there is no search either, and then it is safe in a child after a fork.
 */
ntfsmac_dmn_status ntfsmac_unmount_run(const char *mount_point, const ntfsmac_unmount_opts *opts,
				       pid_t *busy_pid, const ntfsmac_unmount_hooks *hooks);

/* A search for the holders of a volume that takes longer than this is logged with its time. */
#define NTFSMAC_UNMOUNT_SEARCH_LOG_MS 1000u
/* The time limit of a search, which runs in a child (T-M7-149), and of the wait for the end of a child without an
 * answer, which then goes to the list of unreaped children. */
#define NTFSMAC_UNMOUNT_SEARCH_MS 3000u
#define NTFSMAC_UNMOUNT_SEARCH_END_MS 100u

#if defined(NTFSMAC_TEST_SEAMS)
/*
 * Test seam (mountwatch.c): the hooks that the bounded child of ntfsmac_mw_unmount_bounded_ex() gives to
 * ntfsmac_unmount_run(), without `find_busy`, which the daemon's side calls after E_BUSY. NULL: the system's again.
 */
void ntfsmac_mw_set_unmount_hooks(const ntfsmac_unmount_hooks *hooks);
#endif

#if defined(__APPLE__)
/* The proc_pidinfo() of the search for holders (same arguments and result). */
typedef int (*ntfsmac_pidinfo_fn)(int pid, int flavor, uint64_t arg, void *buffer, int buffersize);
#if defined(NTFSMAC_TEST_SEAMS)
/*
 * Test seam: replace proc_pidinfo() for ntfsmac_unmount_holders() (NULL: the system's again) and forget
 * which value for mapped files the kernel supports.
 */
void ntfsmac_unmount_set_pidinfo(ntfsmac_pidinfo_fn fn);
#endif
#endif

#endif
