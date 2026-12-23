/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_COMMON_DEVREAD_H
#define NTFSMAC_COMMON_DEVREAD_H

/*
 * The read-only half of the two device layers (src/probe/devio.c and src/volmark/vdev.c): the exact
 * read, the size of the device, and the overlay table of the view of rule M6 (docs/ARCHITECTURE.md
 * section 3.7). The probe and `sync-mirror` must judge that view in the same way, so there is one
 * implementation. Nothing here writes, moves the offset of the descriptor or opens a path. Open, close,
 * seek, ioctl, write and the test seams differ for good reasons and stay in the two files.
 *
 * Static inline functions in a header: the scripts that compile the probe and volmark by hand have
 * their own source lists, and a new .c file would have to be in all of them.
 *
 * Include it after the component's posix.h (pread() and off_t with -std=c17).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/disk.h>
#elif defined(__linux__)
#include <linux/fs.h>
#endif

/* The rule lets records 0 to 3 differ, one range each. */
#define NTFSMAC_MAX_OVERLAYS 4u

typedef struct ntfsmac_overlay {
	uint64_t dst; /* device offset that reads as ... */
	uint64_t src; /* ... the bytes found here */
	uint32_t len;
} ntfsmac_overlay;

typedef struct ntfsmac_overlays {
	unsigned n;
	ntfsmac_overlay range[NTFSMAC_MAX_OVERLAYS];
} ntfsmac_overlays;

/*
 * pread() until `len` bytes, the end of the device or an error. Returns the bytes read; when they are
 * fewer than `len`, *err is the errno of the failed read, or 0 at the end of the device.
 */
static inline size_t ntfsmac_read_upto(int fd, void *buf, size_t len, uint64_t off, int *err)
{
	size_t done = 0;

	*err = 0;
	while (done < len) {
		ssize_t r = pread(fd, (uint8_t *)buf + done, len - done, (off_t)(off + done));

		if (r < 0 && errno == EINTR)
			continue;
		if (r < 0)
			*err = errno;
		if (r <= 0)
			break;
		done += (size_t)r;
	}
	return done;
}

/* Exact read. 0, or -1 with the errno of the failed read (EIO at the end of the device). */
static inline int ntfsmac_read_exact(int fd, void *buf, size_t len, uint64_t off)
{
	int err;

	if (ntfsmac_read_upto(fd, buf, len, off, &err) == len)
		return 0;
	errno = err ? err : EIO;
	return -1;
}

/* Bytes behind the descriptor: the file size, or the device size by ioctl. 0, or -1 with errno. */
static inline int ntfsmac_device_size(int fd, uint64_t *size)
{
	struct stat st;

	if (fstat(fd, &st) != 0)
		return -1;
	if (S_ISREG(st.st_mode)) {
		if (st.st_size < 0) {
			errno = EINVAL;
			return -1;
		}
		*size = (uint64_t)st.st_size;
		return 0;
	}
#if defined(__APPLE__)
	{
		uint64_t blocks = 0;
		uint32_t bsize = 0;

		if (ioctl(fd, DKIOCGETBLOCKCOUNT, &blocks) == 0 && ioctl(fd, DKIOCGETBLOCKSIZE, &bsize) == 0 &&
		    bsize != 0 && blocks <= UINT64_MAX / bsize) {
			*size = blocks * bsize;
			return 0;
		}
	}
#elif defined(__linux__)
	{
		uint64_t bytes = 0;

		if (ioctl(fd, BLKGETSIZE64, &bytes) == 0) {
			*size = bytes;
			return 0;
		}
	}
#endif
	errno = ENOTSUP;
	return -1;
}

/* Add a range: [dst, dst + len) then reads as [src, src + len). False if it is empty or the table is full. */
static inline bool ntfsmac_overlays_add(ntfsmac_overlays *o, uint64_t dst, uint64_t src, uint32_t len)
{
	if (len == 0 || o->n == NTFSMAC_MAX_OVERLAYS)
		return false;
	o->range[o->n++] = (ntfsmac_overlay){ dst, src, len };
	return true;
}

/*
 * Put the overlay bytes over buf[0..n), which was read at device offset `off`. The source bytes are read
 * from the descriptor itself, never through another overlay. 0, or -1 with errno.
 */
static inline int ntfsmac_overlays_apply(const ntfsmac_overlays *o, int fd, void *buf, size_t n, uint64_t off)
{
	unsigned i;

	for (i = 0; i < o->n; i++) {
		const ntfsmac_overlay *r = &o->range[i];
		uint64_t from = off > r->dst ? off : r->dst;
		uint64_t to = off + n < r->dst + r->len ? off + n : r->dst + r->len;

		if (from >= to)
			continue;
		if (ntfsmac_read_exact(fd, (uint8_t *)buf + (from - off), (size_t)(to - from),
				       r->src + (from - r->dst)) != 0)
			return -1;
	}
	return 0;
}

#endif /* NTFSMAC_COMMON_DEVREAD_H */
