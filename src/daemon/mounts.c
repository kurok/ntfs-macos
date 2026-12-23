/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The reader of the mount table (mounts.h). Kept apart from mountwatch.c so that the spawn module
 * needs nothing else of the watcher.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "mounts.h"

#include <stdlib.h>
#include <string.h>

#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif

bool ntfsmac_mw_fstype_is_fuse(const char *fstypename)
{
	/* The FSKit backend reports "macfuse" (mount(8): "macfuse, local, ... fskit"); the older
	 * kernel backends name themselves osxfuse or fusefs. */
	static const char *const prefixes[] = {"macfuse", "osxfuse", "fusefs"};
	size_t i;

	if (fstypename == NULL)
		return false;
	for (i = 0; i < sizeof prefixes / sizeof prefixes[0]; i++)
		if (strncmp(fstypename, prefixes[i], strlen(prefixes[i])) == 0)
			return true;
	return false;
}

/*
 * The getfsstat() that ntfsmac_mounts_read() calls. Tests replace it (ntfsmac_mounts_set_getfsstat,
 * NTFSMAC_TEST_SEAMS builds only); every other build calls the system.
 */
#if defined(__APPLE__)
static int real_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	return getfsstat(buf, bufsize, flags);
}
static ntfsmac_getfsstat_fn g_getfsstat = real_getfsstat;
#endif

#if defined(NTFSMAC_TEST_SEAMS)
void ntfsmac_mounts_set_getfsstat(ntfsmac_getfsstat_fn fn)
{
#if defined(__APPLE__)
	g_getfsstat = fn != NULL ? fn : real_getfsstat;
#else
	(void)fn; /* there is no table to read off macOS */
#endif
}
#endif

#if defined(__APPLE__)

ntfsmac_dmn_status ntfsmac_mounts_read(struct statfs **out, int *n)
{
	struct statfs *fs = NULL;
	int count = 0, got = -1;
	unsigned tries;

	if (out == NULL || n == NULL)
		return NTFSMAC_DMN_E_INVAL;
	*out = NULL;
	*n = 0;
	for (tries = 0; tries < NTFSMAC_MW_LIST_TRIES; tries++) {
		int need = g_getfsstat(NULL, 0, MNT_NOWAIT);

		if (need < 0)
			continue;
		if ((size_t)need > NTFSMAC_MW_LIST_ROWS_MAX)
			return NTFSMAC_DMN_E_RANGE; /* not a read failure: the caller fails closed */
		/* The table can grow between the two calls: room for more, and a full buffer is read
		 * again with a larger one, since it cannot tell whether rows were left out. */
		count = need + need / 8 + 16;
		fs = calloc((size_t)count, sizeof *fs);
		if (fs == NULL)
			return NTFSMAC_DMN_E_IO;
		got = g_getfsstat(fs, (int)((size_t)count * sizeof *fs), MNT_NOWAIT);
		if (got >= 0 && got < count)
			break;
		free(fs);
		fs = NULL;
		got = -1;
	}
	if (fs == NULL)
		return NTFSMAC_DMN_E_IO;
	if ((size_t)got > NTFSMAC_MW_LIST_ROWS_MAX) {
		/* the headroom of the buffer let the table grow past the bound between the two calls */
		free(fs);
		return NTFSMAC_DMN_E_RANGE;
	}
	*out = fs;
	*n = got;
	return NTFSMAC_DMN_OK;
}

#else /* !__APPLE__ */

ntfsmac_dmn_status ntfsmac_mounts_read(struct statfs **out, int *n)
{
	if (out != NULL)
		*out = NULL;
	if (n != NULL)
		*n = 0;
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif
