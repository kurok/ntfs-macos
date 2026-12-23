/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DEVREAD-01 (T-M7-109): the read-only device code that the probe and volmark share (devread.h), on
 * a regular file. The overlay is compared with a model for every offset and length of a small file, so
 * a range that is wrong by one byte fails.
 */
#include "../probe/posix.h"

#include "devread.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SIZE 96u

#define CHECK(cond)                                                                      \
	do {                                                                             \
		if (!(cond)) {                                                           \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);  \
			return 1;                                                        \
		}                                                                        \
	} while (0)

static uint8_t disk[SIZE];

/* What a read of the view gives: the ranges are put over the disk in the order of the table. */
static void model(const ntfsmac_overlays *o, uint8_t view[SIZE])
{
	unsigned i;

	memcpy(view, disk, SIZE);
	for (i = 0; i < o->n; i++)
		memcpy(view + o->range[i].dst, disk + o->range[i].src, o->range[i].len);
}

/* Every read inside the file, with a guard byte on each side of the buffer. */
static int check_view(int fd, const ntfsmac_overlays *o)
{
	uint8_t view[SIZE], buf[SIZE + 2];
	size_t off, n;

	model(o, view);
	for (off = 0; off < SIZE; off++) {
		for (n = 1; off + n <= SIZE; n++) {
			memset(buf, 0xEE, sizeof(buf));
			CHECK(ntfsmac_read_exact(fd, buf + 1, n, off) == 0);
			CHECK(ntfsmac_overlays_apply(o, fd, buf + 1, n, off) == 0);
			if (memcmp(buf + 1, view + off, n) != 0 || buf[0] != 0xEE || buf[n + 1] != 0xEE) {
				fprintf(stderr, "FAIL: read of %zu bytes at %zu is not the view\n", n, off);
				return 1;
			}
		}
	}
	return 0;
}

static int check_overlays(int fd)
{
	ntfsmac_overlays o;
	uint8_t buf[SIZE];

	/* No range: the disk itself. */
	memset(&o, 0, sizeof(o));
	CHECK(check_view(fd, &o) == 0);

	/* One range; the reads of check_view() have it at the start, in the middle, at the end and outside. */
	CHECK(ntfsmac_overlays_add(&o, 16, 64, 8));
	CHECK(check_view(fd, &o) == 0);

	/* An empty range is refused and takes no place. */
	CHECK(!ntfsmac_overlays_add(&o, 0, 64, 0));
	CHECK(o.n == 1);

	/* A range right behind the first, one at byte 0, one whose source is itself replaced: the bytes of the disk count. */
	CHECK(ntfsmac_overlays_add(&o, 24, 72, 8));
	CHECK(ntfsmac_overlays_add(&o, 0, 88, 8));
	CHECK(ntfsmac_overlays_add(&o, 40, 16, 1));
	CHECK(check_view(fd, &o) == 0);

	/* The table is full. */
	CHECK(o.n == NTFSMAC_MAX_OVERLAYS);
	CHECK(!ntfsmac_overlays_add(&o, 48, 64, 8));
	CHECK(o.n == NTFSMAC_MAX_OVERLAYS);
	CHECK(check_view(fd, &o) == 0);

	/* A source that ends too early: an error, but only for a read that needs the missing bytes. */
	memset(&o, 0, sizeof(o));
	CHECK(ntfsmac_overlays_add(&o, 16, SIZE - 4, 8));
	CHECK(ntfsmac_read_exact(fd, buf, 32, 0) == 0);
	errno = 0;
	CHECK(ntfsmac_overlays_apply(&o, fd, buf, 32, 0) == -1 && errno == EIO);
	CHECK(ntfsmac_overlays_apply(&o, fd, buf, 20, 0) == 0);
	CHECK(memcmp(buf + 16, disk + SIZE - 4, 4) == 0);
	return 0;
}

static int check_reads(int fd, int wronly)
{
	uint8_t buf[SIZE + 8];
	uint64_t size = 0;
	int err = -1, p[2];

	CHECK(ntfsmac_read_upto(fd, buf, SIZE, 0, &err) == SIZE && err == 0);
	CHECK(memcmp(buf, disk, SIZE) == 0);
	CHECK(ntfsmac_read_exact(fd, buf, 0, SIZE) == 0);

	/* The end of the device: a short count without an error, and EIO for the exact read. */
	CHECK(ntfsmac_read_upto(fd, buf, 8, SIZE - 3, &err) == 3 && err == 0);
	CHECK(ntfsmac_read_upto(fd, buf, 8, SIZE, &err) == 0 && err == 0);
	errno = 0;
	CHECK(ntfsmac_read_exact(fd, buf, 8, SIZE - 3) == -1 && errno == EIO);

	/* A failed read: its own error. */
	CHECK(ntfsmac_read_upto(wronly, buf, 8, 0, &err) == 0 && err == EBADF);
	errno = 0;
	CHECK(ntfsmac_read_exact(wronly, buf, 8, 0) == -1 && errno == EBADF);

	CHECK(ntfsmac_device_size(fd, &size) == 0 && size == SIZE);
	CHECK(pipe(p) == 0);
	CHECK(ntfsmac_device_size(p[0], &size) == -1 && errno == ENOTSUP);
	close(p[0]);
	close(p[1]);
	return 0;
}

int main(void)
{
	char path[] = "/tmp/ntfsmac-devread.XXXXXX";
	uint8_t after[SIZE];
	int fd, wronly, rc;
	unsigned i;

	for (i = 0; i < SIZE; i++)
		disk[i] = (uint8_t)(i + 1);
	fd = mkstemp(path);
	CHECK(fd >= 0);
	wronly = open(path, O_WRONLY);
	unlink(path);
	CHECK(wronly >= 0);
	CHECK(write(fd, disk, SIZE) == (ssize_t)SIZE);
	CHECK(lseek(fd, 5, SEEK_SET) == 5);

	rc = check_reads(fd, wronly) || check_overlays(fd);

	/* Nothing moved the offset of the descriptor or changed the file. */
	CHECK(lseek(fd, 0, SEEK_CUR) == 5);
	CHECK(pread(fd, after, SIZE, 0) == (ssize_t)SIZE && memcmp(after, disk, SIZE) == 0);
	close(wronly);
	close(fd);
	if (rc == 0)
		puts("devread: ok");
	return rc;
}
