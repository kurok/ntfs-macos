/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_PROBE_DEVIO_H
#define NTFSMAC_PROBE_DEVIO_H

/*
 * Read-only device layer over the inherited descriptor (section 3.1: "Open any
 * path except the inherited fd"). libntfs-3g gets its device through
 * struct ntfs_device_operations built here instead of its own unix_io, so the
 * probe:
 *   - never calls open(2) on a path (the descriptor is only pread()),
 *   - has no write, sync or lseek of the shared descriptor: write and pwrite
 *     fail with EROFS, sync does nothing, the file offset is kept here,
 *   - can serve a few byte ranges from other places on the device (the
 *     read-only overlay view of rule M6, section 3.7). Nothing is written,
 *   - can be shut for a time: the library then gets only what was read before
 *     and is still in memory (devio_shut(), for the name scan).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <ntfs-3g/device.h>

#define DEVIO_MAX_OVERLAYS 4

typedef struct devio_overlay {
	uint64_t dst; /* device offset that reads as ... */
	uint64_t src; /* ... the bytes found here */
	uint32_t len;
} devio_overlay;

/* One read of the library that was noted: where it was, and the caller's buffer that has it. */
typedef struct devio_note {
	uint64_t off;
	size_t len;
	const uint8_t *data;
} devio_note;

typedef struct devio {
	int fd;
	uint64_t size; /* bytes behind the descriptor */
	bool is_block; /* S_ISBLK or S_ISCHR */
	uint64_t pos;  /* virtual file offset for seek/read */
	unsigned noverlays;
	devio_overlay overlay[DEVIO_MAX_OVERLAYS];
	devio_note *notes; /* NULL: reads are not noted */
	size_t nnotes, cap_notes;
	bool shut;
	bool refused; /* a read was refused since the device was shut, or since the owner cleared this */
	/* Test seam (NTFSMAC_TEST_SEAMS builds, probe_test --read-delay-us): microseconds of sleep
	 * before a libntfs-3g read through op_pread() that does not start at next_off, the end of
	 * the previous one. The probe's own reads (devio_pread, devio_pread_some: boot sector,
	 * mirror rule) are not delayed. */
	uint32_t read_delay_us;
	uint64_t next_off;
	/* Test seam (probe_test --read-error-at, T-M7-61): a libntfs-3g read through op_pread() whose
	 * range holds byte read_error_at - 1 fails with EIO; 0 means no such read error. */
	uint64_t read_error_at;
} devio;

/*
 * Check the descriptor (open O_RDONLY, regular file or device) and find its
 * size; a descriptor opened read-write or write-only is refused (EBADF). 0 on success, -1 with errno set.
 */
int devio_init(devio *d, int fd);

/* Add an overlay range; false if the table is full. */
bool devio_add_overlay(devio *d, uint64_t dst, uint64_t src, uint32_t len);

/* Exact read at an offset, overlay applied. 0 on success, -1 on error or EOF. */
int devio_pread(devio *d, void *buf, size_t len, uint64_t off);

/* Read up to len bytes (a short count at end of device), no overlay. */
ssize_t devio_pread_some(const devio *d, void *buf, size_t len, uint64_t off);

/* How many times the library tried to write, sync-write or truncate; each was refused (EROFS). */
unsigned long devio_refused_writes(void);

/*
 * Note where the library's next reads go and which buffer has them, in `notes` (room for `cap`; a read
 * beyond that is not noted). Every call starts an empty list. NULL: stop, and forget the list.
 */
void devio_note_reads(devio *d, devio_note *notes, size_t cap);

/*
 * Shut the device: a read of the library is answered from the noted buffers, byte for byte as the
 * device gave them, so the caller must not have changed them. Any other read fails with EIO and sets
 * `refused`. The descriptor is not touched until devio_unshut().
 */
void devio_shut(devio *d);
void devio_unshut(devio *d);

/* The operations table for ntfs_device_alloc(); `d` is the private data. */
extern struct ntfs_device_operations devio_ops;

#endif /* NTFSMAC_PROBE_DEVIO_H */
