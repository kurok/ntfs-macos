/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_JOURNAL_INTERNAL_H
#define NTFSMAC_JOURNAL_INTERNAL_H

/*
 * Private to src/journal/. Kill points for the crash tests (U-JRN-*, criterion
 * 3.12) and failing syncs for the error tests (U-JRN-ERR-*): they exist only
 * when the file is compiled with NTFSMAC_JOURNAL_TESTHOOKS, which only the
 * ntfsmac_journal_testhooks library target (linked by tests alone) defines. The
 * production library has no hook, no global and no branch.
 *
 * JRN_SYNC(fd, point) is full_fsync(fd). `point` is the kill point that is
 * reached when it worked; a test names it to make this sync fail: the hook
 * returns 0, or the errno of the failure, and then nothing is synced.
 */

#if defined(NTFSMAC_JOURNAL_TESTHOOKS)
extern void (*ntfsmac_journal_testhook)(const char *point);
#define JRN_POINT(name)                                                   \
	do {                                                              \
		if (ntfsmac_journal_testhook)                             \
			ntfsmac_journal_testhook(name);                   \
	} while (0)
extern int (*ntfsmac_journal_synchook)(const char *point);
#define JRN_SYNC(fd, point)                                               \
	(ntfsmac_journal_synchook != NULL &&                              \
	 (errno = ntfsmac_journal_synchook(point)) != 0 ? -1 : full_fsync(fd))
#else
#define JRN_POINT(name) ((void)0)
#define JRN_SYNC(fd, point) full_fsync(fd)
#endif

#endif /* NTFSMAC_JOURNAL_INTERNAL_H */
