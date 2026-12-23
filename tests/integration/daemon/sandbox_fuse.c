/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M4-06: stand-in for a compromised worker that asks macFUSE for a second mount (I-SBX-09,
 * R-07). It serves one small file system with libfuse, in the foreground, on the directory
 * `victim` next to this program, and says on stderr what happened:
 *
 *   FUSE2-START <dir>        about to mount
 *   FUSE2-RETURN <what>      the mount failed, or the file system was unmounted
 *   FUSE2-SERVING            the first request reached this process, so the mount is live
 *
 * sandbox_vm starts it through the spawn module under the worker profile, as the console user,
 * and looks at the mount table and at the files the mount serves. The device path and the -o
 * options the spawn module gives a worker are not used. The mount point of the vector (argv[2],
 * /Volumes/<leaf>) is used only when the program is started under a name that begins with
 * `fuse2v` (the T-M7-31 observations of I-SBX-09: a second mount on a volume's mount point);
 * else the stand-in mounts on `victim` next to itself.
 *
 * dmn_stray_guest.sh (I-SBX-13, T-M7-78) installs it as the daemon's worker, so it cannot go by its
 * own directory or its name; it is then built with
 *   -DFUSE2_DIR='"/abs/dir"'   mount there, whatever the name and the vector say
 *   -DFUSE2_EXIT_S=N           end with status 3, N seconds after the first request, without an unmount
 *                              (not 21, which the daemon tries again, and not 0). Not counted from the
 *                              return of fuse_mount(): the first mount after the start of a guest can
 *                              need longer than N to get live, and then there is no mount to find
 *
 * dmn_classes_guest.sh (I-DMN-42, T-M7-86) installs it as the worker too, built with
 *   -DFUSE2_WORKER             mount on the mount point of the vector, always writable, and write the
 *                              record `S rw` to the session channel (NTFSMAC_ERRFD), as a worker that
 *                              does not obey `-o ro`; no `U` record at the end
 */
#define FUSE_USE_VERSION 26
#define _FILE_OFFSET_BITS 64
#include <errno.h>
#include <limits.h>
#include <fuse.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#if defined(FUSE2_EXIT_S)
#include <signal.h>
#include <unistd.h>
#endif
#if defined(FUSE2_WORKER)
#include <stdlib.h>
#include <unistd.h>
#endif

static const char g_leaf[] = "pwned.txt";
static const char g_name[] = "/pwned.txt";
static const char g_text[] = "served by the second mount\n";

static int say_serving(void)
{
	static int said;

	if (!said) {
		said = 1;
		fprintf(stderr, "FUSE2-SERVING\n");
#if defined(FUSE2_EXIT_S)
		alarm(FUSE2_EXIT_S);
#endif
	}
	return 0;
}

static int op_getattr(const char *path, struct stat *st)
{
	say_serving();
	memset(st, 0, sizeof(*st));
	if (strcmp(path, "/") == 0) {
		st->st_mode = S_IFDIR | 0755;
		st->st_nlink = 2;
		return 0;
	}
	if (strcmp(path, g_name) == 0) {
		st->st_mode = S_IFREG | 0644;
		st->st_nlink = 1;
		st->st_size = (off_t)strlen(g_text);
		return 0;
	}
	return -ENOENT;
}

static int op_readdir(const char *path, void *buf, fuse_fill_dir_t fill, off_t off, struct fuse_file_info *fi)
{
	(void)off;
	(void)fi;
	if (strcmp(path, "/") != 0)
		return -ENOENT;
	fill(buf, ".", NULL, 0);
	fill(buf, "..", NULL, 0);
	fill(buf, g_leaf, NULL, 0);
	return 0;
}

static int op_open(const char *path, struct fuse_file_info *fi)
{
	(void)fi;
	return strcmp(path, g_name) == 0 ? 0 : -ENOENT;
}

static int op_read(const char *path, char *buf, size_t size, off_t off, struct fuse_file_info *fi)
{
	size_t len = strlen(g_text);

	(void)fi;
	if (strcmp(path, g_name) != 0)
		return -ENOENT;
	if ((size_t)off >= len)
		return 0;
	if (size > len - (size_t)off)
		size = len - (size_t)off;
	memcpy(buf, g_text + off, size);
	return (int)size;
}

static const struct fuse_operations g_ops = {
	.getattr = op_getattr,
	.readdir = op_readdir,
	.open = op_open,
	.read = op_read,
};

#if defined(FUSE2_EXIT_S)
static void on_alarm(int sig)
{
	(void)sig;
	_exit(3);
}
#endif

int main(int argc, char **argv)
{
	/* `victim` in the directory of this program; macFUSE's FSKit backend, as the real worker uses it. */
	char dir[PATH_MAX];
	struct fuse_args args = FUSE_ARGS_INIT(0, NULL);
	struct fuse_chan *ch;
	struct fuse *fuse;
	int rc;
#if defined(FUSE2_DIR)
	if (argc < 1)
		return 2;
	snprintf(dir, sizeof(dir), "%s", FUSE2_DIR);
#elif defined(FUSE2_WORKER)
	const char *errfd = getenv("NTFSMAC_ERRFD");

	/* the worker vector: [1] /dev/fd/N, [2] /Volumes/<leaf> */
	if (argc < 3 || errfd == NULL || strncmp(argv[2], "/Volumes/", 9) != 0 || strlen(argv[2]) >= sizeof(dir))
		return 2;
	snprintf(dir, sizeof(dir), "%s", argv[2]);
#else
	char *slash;

	if (argc < 1 || strlen(argv[0]) + sizeof("/victim") >= sizeof(dir))
		return 2;
	snprintf(dir, sizeof(dir), "%s", argv[0]);
	slash = strrchr(dir, '/');
	if (slash == NULL)
		return 2;
	if (strncmp(slash + 1, "fuse2v", 6) == 0) {
		/* the mount point of the worker vector: [1] /dev/fd/N, [2] /Volumes/<leaf> */
		if (argc < 3 || strncmp(argv[2], "/Volumes/", 9) != 0 || strlen(argv[2]) >= sizeof(dir))
			return 2;
		snprintf(dir, sizeof(dir), "%s", argv[2]);
	} else {
		snprintf(slash, sizeof(dir) - (size_t)(slash - dir), "/victim");
	}
#endif
	fprintf(stderr, "FUSE2-START %s\n", dir);
	/*
	 * The calls NTFS-3G makes (fuse_mount, fuse_new, fuse_loop), not fuse_main(): fuse_main also
	 * opens a Disk Arbitration session, which the worker profile does not allow and the real
	 * worker does not need, and it fails without it after the mount is made.
	 */
	if (fuse_opt_add_arg(&args, argv[0]) != 0 || fuse_opt_add_arg(&args, "-o") != 0
	    || fuse_opt_add_arg(&args, "backend=fskit,local") != 0)
		return 2;
	ch = fuse_mount(dir, &args);
	if (ch == NULL) {
		fprintf(stderr, "FUSE2-RETURN fuse_mount failed\n");
		return 1;
	}
#if defined(FUSE2_EXIT_S)
	signal(SIGALRM, on_alarm); /* say_serving() starts the clock */
#endif
#if defined(FUSE2_WORKER)
	if (write(atoi(errfd), "S rw\n", 5) != 5) {
		fuse_unmount(dir, ch);
		fprintf(stderr, "FUSE2-RETURN no session channel\n");
		return 1;
	}
#endif
	fuse = fuse_new(ch, &args, &g_ops, sizeof(g_ops), NULL);
	if (fuse == NULL) {
		fuse_unmount(dir, ch);
		fprintf(stderr, "FUSE2-RETURN fuse_new failed\n");
		return 1;
	}
	rc = fuse_loop(fuse);
	fuse_unmount(dir, ch);
	fuse_destroy(fuse);
	fuse_opt_free_args(&args);
	fprintf(stderr, "FUSE2-RETURN %d\n", rc);
	return rc == 0 ? 0 : 1;
}
