/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_VOLMARK_VDEV_H
#define NTFSMAC_VOLMARK_VDEV_H

/*
 * Device layer of ntfsmac-volmark over the inherited O_RDWR descriptor
 * (docs/ARCHITECTURE.md section 3.6: "never by path"). Like the probe's
 * devio.c, libntfs-3g gets its device through a struct ntfs_device_operations
 * built here, so no path is ever opened and the shared file offset of the
 * descriptor is never moved (seek and read keep their own offset). Unlike the
 * probe's, it can write: pwrite, write and sync are the library's own unix_io
 * functions (ntfs_device_unix_io_ops), called on the same descriptor. That
 * keeps the library's write and device-sync path unchanged (patch 0007's
 * fsync then DKIOCSYNCHRONIZE on macOS) and lets the test-only fault layer of
 * patch 0004 (--enable-faultio) see, count and cut every write volmark makes.
 * The descriptor is never closed here: it belongs to the caller.
 * The device size and the overlay are the probe's own code (src/common/devread.h).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <ntfs-3g/device.h>

#include "../common/devread.h"

typedef struct vdev {
	/*
	 * Must stay the first member: the unix_io functions read the descriptor as
	 * *(int *)dev->d_private (DEV_FD() in unix_io.c).
	 */
	int fd;
	bool is_block; /* S_ISBLK or S_ISCHR */
	uint64_t pos;  /* offset for seek/read/write; the descriptor's own offset is not used */
	/*
	 * Read-only overlay view (rule M6 of section 3.7): a read of [dst, dst + len) returns the
	 * bytes at [src, src + len) of the same descriptor. A vdev with an overlay refuses every
	 * write (EPERM), so a view can never be written through.
	 */
	ntfsmac_overlays overlays;
	/*
	 * Test seam (volmark_test --read-error-at, builds with NTFSMAC_TEST_SEAMS): a read whose range
	 * holds byte read_error_at - 1 fails with EIO; 0 means no such read error.
	 */
	uint64_t read_error_at;
} vdev;

/*
 * Check the descriptor: open O_RDWR (anything else: EBADF), a regular file or
 * a block or character device (else ENODEV). 0 on success, -1 with errno.
 */
int vdev_init(vdev *v, int fd);

/* Add an overlay range (see above); false if the table is full or the range is empty. */
bool vdev_add_overlay(vdev *v, uint64_t dst, uint64_t src, uint32_t len);

/* Bytes behind the descriptor (file size, or the device size by ioctl). 0 on success, -1 with errno. */
int vdev_size(const vdev *v, uint64_t *size);

/*
 * Exact read of the descriptor, without the overlay: for the bytes that volmark reads before the library
 * has the device. 0 on success, -1 with errno.
 */
int vdev_read(const vdev *v, void *buf, size_t len, uint64_t off);

/* The operations table for ntfs_device_alloc(); `v` is the private data. */
extern struct ntfs_device_operations vdev_ops;

#endif /* NTFSMAC_VOLMARK_VDEV_H */
