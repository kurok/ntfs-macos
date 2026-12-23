/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Reading a small file that the daemon trusts: see trusted_file.h. Plain POSIX. */
#include "trusted_file.h"

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <sys/stat.h>
#include <unistd.h>

int ntfsmac_trusted_open(const char *path)
{
	/* O_NONBLOCK: the type is known only after the open, and the open of a FIFO would wait for a writer */
	return open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
}

bool ntfsmac_trusted_read_exact(int fd, char *buf, size_t size)
{
	size_t got = 0;
	char extra;

	while (got < size) {
		ssize_t r = read(fd, buf + got, size - got);

		if (r < 0 && errno == EINTR)
			continue;
		if (r <= 0)
			return false;
		got += (size_t)r;
	}
	for (;;) {
		ssize_t r = read(fd, &extra, 1);

		if (r < 0 && errno == EINTR)
			continue;
		return r == 0;
	}
}

static ntfsmac_trusted check(const struct stat *st, uid_t owner, unsigned flags, size_t cap)
{
	if (!S_ISREG(st->st_mode))
		return NTFSMAC_TRUSTED_NOT_REGULAR;
	if ((flags & NTFSMAC_TRUSTED_ANY_OWNER) == 0 && st->st_uid != owner)
		return NTFSMAC_TRUSTED_NOT_OWNER;
	if ((flags & NTFSMAC_TRUSTED_ANY_MODE) == 0 && (st->st_mode & (S_IWGRP | S_IWOTH)) != 0)
		return NTFSMAC_TRUSTED_WRITABLE;
	if (st->st_size <= 0)
		return NTFSMAC_TRUSTED_EMPTY;
	return (uintmax_t)st->st_size > cap ? NTFSMAC_TRUSTED_TOO_LONG : NTFSMAC_TRUSTED_OK;
}

ntfsmac_trusted ntfsmac_trusted_read(const char *path, uid_t owner, unsigned flags, char *buf, size_t cap,
				     size_t *len)
{
	ntfsmac_trusted r;
	struct stat st;
	int fd;

	*len = 0;
	fd = ntfsmac_trusted_open(path);
	if (fd < 0)
		return errno == ENOENT ? NTFSMAC_TRUSTED_ABSENT
		       : errno == ELOOP ? NTFSMAC_TRUSTED_LINK
					: NTFSMAC_TRUSTED_UNOPENED;
	r = fstat(fd, &st) == 0 ? check(&st, owner, flags, cap) : NTFSMAC_TRUSTED_UNREADABLE;
	if (r == NTFSMAC_TRUSTED_OK && !ntfsmac_trusted_read_exact(fd, buf, (size_t)st.st_size))
		r = NTFSMAC_TRUSTED_UNREADABLE;
	(void)close(fd);
	if (r == NTFSMAC_TRUSTED_OK)
		*len = (size_t)st.st_size;
	return r;
}
