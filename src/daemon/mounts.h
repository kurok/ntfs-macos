/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_MOUNTS_H
#define NTFSMAC_DAEMON_MOUNTS_H

/*
 * The one reader of the mount table, and the names of the macFUSE file system types (mounts.c). The
 * names keep the prefix of the mount-table watcher, which had both first. Used by the watcher
 * (mountwatch.c), the restart reconciliation (reconcile.c) and the mount wait of the worker's start
 * (spawn.c).
 */

#include <stdbool.h>

#include "internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/* True if a file system type name is one of macFUSE's. The only list of these names. */
bool ntfsmac_mw_fstype_is_fuse(const char *fstypename);

/*
 * The largest mount table that is read (rows of getfsstat()). A larger table is not a read
 * failure: it cannot be judged, and that fails closed at once (NTFSMAC_MW_READ_TOO_BIG).
 */
#define NTFSMAC_MW_LIST_ROWS_MAX 65536u
#define NTFSMAC_MW_LIST_TRIES 4u

/*
 * The one reader of the mount table (T-M7-43): getfsstat(MNT_NOWAIT), the kernel's cached table with
 * no call into a file system, giving the raw rows in a new array that the caller frees with free();
 * `*n` may be 0 (then `*out` is NULL or an empty array, to be freed all the same). The buffer is
 * sized from a first call that counts the mounts; a full buffer is read again with a larger one, so
 * no row is lost when the table grows between the count and the read. A failed call is tried again,
 * at most NTFSMAC_MW_LIST_TRIES times in all. OK, E_IO (no read worked), E_RANGE at once for more
 * than NTFSMAC_MW_LIST_ROWS_MAX rows, counted or read, and E_NOTIMPL off macOS.
 */
struct statfs;
ntfsmac_dmn_status ntfsmac_mounts_read(struct statfs **out, int *n);

/* The getfsstat() that ntfsmac_mounts_read() calls (same arguments and result). */
typedef int (*ntfsmac_getfsstat_fn)(struct statfs *buf, int bufsize, int flags);
#if defined(NTFSMAC_TEST_SEAMS)
/* Test seam: replace getfsstat() for ntfsmac_mounts_read(); NULL is the system's again. No-op off macOS. */
void ntfsmac_mounts_set_getfsstat(ntfsmac_getfsstat_fn fn);
#endif

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_MOUNTS_H */
