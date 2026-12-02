/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Where the automount mode comes from (T-M7-22; docs/ARCHITECTURE.md section 3.6, owner decision
 * 2026-12-02). The launchd plist is a payload file that every package upgrade replaces, so the
 * setting lives in the root-only file NTFSMAC_CFG_AUTOMOUNT_FILE, which no upgrade touches. A
 * `--automount-mode=` argument still wins (dev-install.sh --job-arg, HARDWARE_TEST_PROTOCOL.md
 * 3.1). A file that cannot be trusted or read gives `ro`: the mode that writes less.
 *
 * Plain POSIX: no Disk Arbitration, no CoreFoundation.
 */
#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

ntfsmac_cfg_status ntfsmac_cfg_automount_read(const char *path, uid_t owner, bool *ro,
					      const char **why)
{
	char buf[NTFSMAC_CFG_AUTOMOUNT_MAX];
	const char *w = NULL;
	struct stat st;
	size_t n = 0;
	int fd;

	if (why != NULL)
		*why = NULL;
	if (path == NULL || ro == NULL) {
		if (why != NULL)
			*why = "no path";
		return NTFSMAC_CFG_INVALID;
	}
	/* O_NONBLOCK: a FIFO in its place must not stop the daemon at the open */
	fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK);
	if (fd < 0) {
		if (errno == ENOENT)
			return NTFSMAC_CFG_ABSENT;
		if (why != NULL)
			*why = errno == ELOOP ? "it is a symbolic link" : "it cannot be opened";
		return NTFSMAC_CFG_INVALID;
	}
	if (fstat(fd, &st) != 0)
		w = "it cannot be read";
	else if (!S_ISREG(st.st_mode))
		w = "it is not a regular file";
	else if (st.st_uid != owner)
		w = "it is not owned by root";
	else if ((st.st_mode & (S_IWGRP | S_IWOTH)) != 0)
		w = "it is writable by group or others";
	else if (st.st_size > (off_t)sizeof buf)
		w = "it is too long";
	while (w == NULL && n < sizeof buf) {
		ssize_t r = read(fd, buf + n, sizeof buf - n);

		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0) {
			w = "it cannot be read";
			break;
		}
		if (r == 0)
			break;
		n += (size_t)r;
	}
	(void)close(fd);
	if (w == NULL) {
		/* exactly `ro` or `auto`, with an optional final newline; nothing else */
		if ((n == 2 || (n == 3 && buf[2] == '\n')) && memcmp(buf, "ro", 2) == 0) {
			*ro = true;
			return NTFSMAC_CFG_OK;
		}
		if ((n == 4 || (n == 5 && buf[4] == '\n')) && memcmp(buf, "auto", 4) == 0) {
			*ro = false;
			return NTFSMAC_CFG_OK;
		}
		w = "its content is not ro or auto";
	}
	if (why != NULL)
		*why = w;
	return NTFSMAC_CFG_INVALID;
}

bool ntfsmac_cfg_automount_pick(bool arg_given, bool arg_ro, ntfsmac_cfg_status st, bool file_ro,
				ntfsmac_cfg_source *src)
{
	ntfsmac_cfg_source s;
	bool ro;

	if (arg_given) {
		s = NTFSMAC_CFG_FROM_ARGUMENT;
		ro = arg_ro;
	} else if (st == NTFSMAC_CFG_OK) {
		s = NTFSMAC_CFG_FROM_FILE;
		ro = file_ro;
	} else if (st == NTFSMAC_CFG_ABSENT) {
		s = NTFSMAC_CFG_FROM_DEFAULT;
		ro = false;
	} else {
		s = NTFSMAC_CFG_FROM_INVALID_FILE; /* fail closed: the mode that writes less */
		ro = true;
	}
	if (src != NULL)
		*src = s;
	return ro;
}

const char *ntfsmac_cfg_source_name(ntfsmac_cfg_source s)
{
	switch (s) {
	case NTFSMAC_CFG_FROM_ARGUMENT: return "argument";
	case NTFSMAC_CFG_FROM_FILE: return "file";
	case NTFSMAC_CFG_FROM_DEFAULT: return "default";
	case NTFSMAC_CFG_FROM_INVALID_FILE: return "invalid_file";
	default: return "unknown";
	}
}
