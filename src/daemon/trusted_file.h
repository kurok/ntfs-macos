/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Reading a small file that the daemon trusts (T-M7-99): the automount mode (config.c), a sandbox profile
 * (spawn.c), the code requirement of the CLI (ctl_sys.c), the Info.plist of macFUSE (setup_facts.c) and the user map
 * (usermap_file.c). The open flags and the checks are here; what the content may be is the caller's rule.
 *
 * All checks are made on the open descriptor, so the file that was checked is the file that is read.
 */
#ifndef NTFSMAC_DAEMON_TRUSTED_FILE_H
#define NTFSMAC_DAEMON_TRUSTED_FILE_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

typedef enum ntfsmac_trusted {
	NTFSMAC_TRUSTED_OK = 0,
	NTFSMAC_TRUSTED_ABSENT,      /* no such file or directory */
	NTFSMAC_TRUSTED_LINK,        /* a symbolic link: it is not followed */
	NTFSMAC_TRUSTED_UNOPENED,    /* open() failed for another reason */
	NTFSMAC_TRUSTED_NOT_REGULAR, /* a directory, a FIFO, a device */
	NTFSMAC_TRUSTED_NOT_OWNER,
	NTFSMAC_TRUSTED_WRITABLE,    /* by its group or by others */
	NTFSMAC_TRUSTED_TOO_LONG,
	NTFSMAC_TRUSTED_EMPTY,
	NTFSMAC_TRUSTED_UNREADABLE   /* fstat() or read() failed, or the length changed during the read */
} ntfsmac_trusted;

/* `flags` of ntfsmac_trusted_read(): a rule that does not hold for this file. */
#define NTFSMAC_TRUSTED_ANY_OWNER 1u /* `owner` is ignored */
#define NTFSMAC_TRUSTED_ANY_MODE 2u  /* the group and others may have write access */

/*
 * Reads the whole file `path` into `buf`: a regular file, not a link, owned by `owner`, with no write access for the
 * group and others, 1 to `cap` bytes long. No NUL is added. `*len` is the length, 0 unless the result is OK; `buf`
 * is undefined then. Never waits: a FIFO is refused at once.
 */
ntfsmac_trusted ntfsmac_trusted_read(const char *path, uid_t owner, unsigned flags, char *buf, size_t cap,
				     size_t *len);

/*
 * The two halves, for a caller that keeps the descriptor and has checks of its own (usermap_file.c).
 * ntfsmac_trusted_open() returns a descriptor that nothing is known about yet, or -1 with errno.
 * ntfsmac_trusted_read_exact() is true only if the file ends after exactly `size` bytes.
 */
int ntfsmac_trusted_open(const char *path);
bool ntfsmac_trusted_read_exact(int fd, char *buf, size_t size);

#endif /* NTFSMAC_DAEMON_TRUSTED_FILE_H */
