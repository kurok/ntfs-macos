/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_UNMOUNT_IMPL_H
#define NTFSMAC_DAEMON_UNMOUNT_IMPL_H

/*
 * Private to src/daemon/unmount.c and its tests. The public entry point is
 * ntfsmac_unmount_path() in internal.h. The hooks let a test drive the retry
 * logic without a mount and without waiting.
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

ntfsmac_dmn_status ntfsmac_unmount_run(const char *mount_point, const ntfsmac_unmount_opts *opts,
				       pid_t *busy_pid, const ntfsmac_unmount_hooks *hooks);

/* A search for the holders of a volume that takes longer than this is logged with its time. */
#define NTFSMAC_UNMOUNT_SEARCH_LOG_MS 1000u

#if defined(NTFSMAC_TEST_SEAMS)
/*
 * Test seam (mountwatch.c): the hooks whose `unmount` the bounded child of ntfsmac_mw_unmount_bounded_ex()
 * calls, and whose `find_busy` the daemon's side calls after E_BUSY. NULL: the system's again.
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
