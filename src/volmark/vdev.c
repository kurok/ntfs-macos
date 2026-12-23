/* SPDX-License-Identifier: GPL-2.0-or-later */
/* Read/write device layer of ntfsmac-volmark; see vdev.h. */
#include "../common/posix.h"
#include "vdev.h"

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <ntfs-3g/types.h>

/*
 * libntfs-3g's own unix device operations (unix_io.c). Exported by the static
 * library; declared here because device_io.h needs the library's config.h.
 */
extern struct ntfs_device_operations ntfs_device_unix_io_ops;

/* DEV_FD() of unix_io.c is *(int *)d_private. */
_Static_assert(offsetof(vdev, fd) == 0, "vdev.fd must be the first member");

int vdev_init(vdev *v, int fd)
{
	struct stat st;
	int fl;

	memset(v, 0, sizeof(*v));
	v->fd = fd;
	fl = fcntl(fd, F_GETFL);
	if (fl == -1)
		return -1;
	/* The daemon passes an O_RDWR descriptor (section 3.6); anything else is a caller mistake. */
	if ((fl & O_ACCMODE) != O_RDWR) {
		errno = EBADF;
		return -1;
	}
	if (fstat(fd, &st) != 0)
		return -1;
	if (!S_ISREG(st.st_mode) && !S_ISBLK(st.st_mode) && !S_ISCHR(st.st_mode)) {
		errno = ENODEV;
		return -1;
	}
	v->is_block = !S_ISREG(st.st_mode);
	return 0;
}

int vdev_size(const vdev *v, uint64_t *size)
{
	return ntfsmac_device_size(v->fd, size);
}

bool vdev_add_overlay(vdev *v, uint64_t dst, uint64_t src, uint32_t len)
{
	return ntfsmac_overlays_add(&v->overlays, dst, src, len);
}

/* The bad block of the test seam; never in a build without the seams. */
static bool read_fails(const vdev *v, uint64_t off, uint64_t len)
{
#if defined(NTFSMAC_TEST_SEAMS)
	if (v->read_error_at != 0 && v->read_error_at - 1 >= off && v->read_error_at - 1 - off < len) {
		errno = EIO;
		return true;
	}
#else
	(void)v;
	(void)off;
	(void)len;
#endif
	return false;
}

int vdev_read(const vdev *v, void *buf, size_t len, uint64_t off)
{
	return read_fails(v, off, len) ? -1 : ntfsmac_read_exact(v->fd, buf, len, off);
}

static vdev *priv(struct ntfs_device *dev)
{
	return (vdev *)dev->d_private;
}

static int op_open(struct ntfs_device *dev, int flags)
{
	if (NDevOpen(dev)) {
		errno = EBUSY;
		return -1;
	}
	/*
	 * vdev_init() accepted only an O_RDWR descriptor, so a read/write request
	 * never fails here; in particular never with EROFS, on which
	 * ntfs_device_mount() would silently retry read-only.
	 */
	if (priv(dev)->is_block)
		NDevSetBlock(dev);
	if ((flags & O_ACCMODE) != O_RDWR)
		NDevSetReadOnly(dev);
	else
		NDevClearReadOnly(dev);
	NDevClearDirty(dev);
	priv(dev)->pos = 0;
	NDevSetOpen(dev);
	return 0;
}

static int op_close(struct ntfs_device *dev)
{
	int rc = 0;

	if (!NDevOpen(dev)) {
		errno = EBADF;
		return -1;
	}
	/*
	 * As unix_io's close: a dirty device is synced first, through the library's sync. A
	 * failed sync is reported, but the device is closed anyway (the descriptor belongs to
	 * the caller and stays open), so that ntfs_device_free() can release it.
	 */
	if (NDevDirty(dev) && ntfs_device_unix_io_ops.sync(dev))
		rc = -1;
	NDevClearOpen(dev);
	return rc;
}

static s64 op_seek(struct ntfs_device *dev, s64 offset, int whence)
{
	vdev *v = priv(dev);
	struct stat st;
	s64 base;

	switch (whence) {
	case SEEK_SET:
		base = 0;
		break;
	case SEEK_CUR:
		base = (s64)v->pos;
		break;
	case SEEK_END:
		/* Only regular files: the library sizes devices by reading (no ioctl is served). */
		if (fstat(v->fd, &st) != 0)
			return -1;
		if (!S_ISREG(st.st_mode)) {
			errno = EINVAL;
			return -1;
		}
		base = (s64)st.st_size;
		break;
	default:
		errno = EINVAL;
		return -1;
	}
	if ((offset > 0 && base > INT64_MAX - offset) || base + offset < 0) {
		errno = EINVAL;
		return -1;
	}
	v->pos = (uint64_t)(base + offset);
	return (s64)v->pos;
}

static s64 op_pread(struct ntfs_device *dev, void *buf, s64 count, s64 offset)
{
	s64 r;

	if (count > 0 && offset >= 0 && read_fails(priv(dev), (uint64_t)offset, (uint64_t)count))
		return -1;
	r = ntfs_device_unix_io_ops.pread(dev, buf, count, offset);
	if (r > 0 && ntfsmac_overlays_apply(&priv(dev)->overlays, priv(dev)->fd, buf, (size_t)r, (uint64_t)offset) != 0)
		return -1;
	return r;
}

static s64 op_read(struct ntfs_device *dev, void *buf, s64 count)
{
	vdev *v = priv(dev);
	s64 r = op_pread(dev, buf, count, (s64)v->pos);

	if (r > 0)
		v->pos += (uint64_t)r;
	return r;
}

static s64 op_pwrite(struct ntfs_device *dev, const void *buf, s64 count, s64 offset)
{
	if (priv(dev)->overlays.n != 0) {
		errno = EPERM; /* a view is never written through */
		return -1;
	}
	/* Refuses with EROFS on a read-only open and marks the device dirty. */
	return ntfs_device_unix_io_ops.pwrite(dev, buf, count, offset);
}

static s64 op_write(struct ntfs_device *dev, const void *buf, s64 count)
{
	vdev *v = priv(dev);
	s64 r;

	if (v->overlays.n != 0) {
		errno = EPERM;
		return -1;
	}
	r = ntfs_device_unix_io_ops.pwrite(dev, buf, count, (s64)v->pos);

	if (r > 0)
		v->pos += (uint64_t)r;
	return r;
}

static int op_sync(struct ntfs_device *dev)
{
	return ntfs_device_unix_io_ops.sync(dev);
}

static int op_stat(struct ntfs_device *dev, struct stat *buf)
{
	return fstat(priv(dev)->fd, buf);
}

static int op_ioctl(struct ntfs_device *dev, unsigned long request, void *argp)
{
	/* No size, geometry or block-size queries: the library falls back to its own (as the probe). */
	(void)dev;
	(void)request;
	(void)argp;
	errno = ENOTTY;
	return -1;
}

struct ntfs_device_operations vdev_ops = {
	.open = op_open,
	.close = op_close,
	.seek = op_seek,
	.read = op_read,
	.write = op_write,
	.pread = op_pread,
	.pwrite = op_pwrite,
	.sync = op_sync,
	.stat = op_stat,
	.ioctl = op_ioctl,
};
