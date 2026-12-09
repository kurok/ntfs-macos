/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * One ntfsmacd per machine (T-M7-35, docs/ARCHITECTURE.md section 3.4).
 *
 * Whether another daemon is alive is decided by an flock() lock on a file
 * next to the journal directory, never by a connect() to the control socket:
 * on macOS a full accept queue refuses a connect with ECONNREFUSED, the same
 * answer a socket file left over from a crash gives. main() takes the lock
 * before the journal is opened, so a second daemon stops before it touches
 * the journal, the restart reconciliation, the socket or Disk Arbitration.
 * The lock is not in /var/run: that directory is writable by group daemon.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <unistd.h>

#include "internal.h"

bool ntfsmac_instance_lock_path(const char *journal_dir, char *out, size_t cap)
{
	size_t n;
	int w;

	if (journal_dir == NULL || out == NULL || cap == 0)
		return false;
	n = strlen(journal_dir);
	while (n > 1 && journal_dir[n - 1] == '/')
		n--; /* "/a/journal/" is "/a/journal" */
	while (n > 0 && journal_dir[n - 1] != '/')
		n--; /* the parent: "/a/" */
	while (n > 1 && journal_dir[n - 1] == '/')
		n--;
	if (n == 0)
		return false; /* a relative name: no fixed place for the lock */
	w = snprintf(out, cap, "%.*s%s%s", (int)n, journal_dir, n == 1 ? "" : "/",
		     NTFSMAC_INSTANCE_LOCK_NAME);
	return w > 0 && (size_t)w < cap;
}

ntfsmac_dmn_status ntfsmac_instance_lock(const char *path, int *fd_out)
{
	struct stat st;
	int fd, e;

	if (fd_out != NULL)
		*fd_out = -1;
	if (path == NULL || fd_out == NULL)
		return NTFSMAC_DMN_E_INVAL;
	fd = open(path, O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return NTFSMAC_DMN_E_IO; /* a symbolic link at the path is ELOOP: refused */
	/* Our own plain file with one name; anything else may be someone else's object. */
	if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != geteuid() ||
	    st.st_nlink != 1) {
		close(fd);
		errno = EPERM;
		return NTFSMAC_DMN_E_DENIED;
	}
	while (flock(fd, LOCK_EX | LOCK_NB) != 0) {
		if (errno == EINTR)
			continue;
		e = errno;
		close(fd);
		errno = e;
		return e == EWOULDBLOCK ? NTFSMAC_DMN_E_BUSY : NTFSMAC_DMN_E_IO;
	}
	*fd_out = fd; /* kept open for the life of the holder; the file is never unlinked */
	return NTFSMAC_DMN_OK;
}
