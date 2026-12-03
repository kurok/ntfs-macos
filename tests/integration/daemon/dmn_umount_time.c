/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M7-27 "Not verified" (a), observation for I-DMN-30a (dmn_kill_guest.sh): how long a mount of
 * a killed worker stays in getfsstat(MNT_NOWAIT) after a forced unmount(2) has returned, against
 * the one look of the daemon's teardown 100 ms after its forced unmount.
 *
 *   dmn_umount_time PATH PID
 *
 * Checks that PATH has a row, sends SIGKILL to PID (the worker of the mount; 0: none), calls
 * unmount(PATH, MNT_FORCE) at once, and from the moment the call returns looks at the table every
 * millisecond (for at most 15 s) until no row has PATH. Nothing inside the mount is touched: the
 * path is only compared with f_mntonname and handed to unmount(2). Run as root, in a guest only.
 * One line on stdout:
 *
 *   UMT rc=R errno=E call_ms=C rows_at_return=N gone_ms=G at_100ms=K
 *
 * R the result of unmount(2) (0 or -1, errno E: EINVAL or ENOENT when the daemon's own forced
 * unmount came first), C the time the call took, N the rows with PATH right after it returned,
 * G the milliseconds from the return to the first look without a row (-1: still there after 15 s),
 * K the rows with PATH at the first look at or after 100 ms from the return (what the daemon's one look sees).
 * Exit: 0 measured, 2 usage or no row at PATH at the start.
 */
#define _DARWIN_C_SOURCE 1

#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/param.h>
#include <time.h>
#include <unistd.h>

static double now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1e6;
}

/* Rows of the cached table whose f_mntonname is `path`; -1 if the table cannot be read. */
static int rows_at(const char *path)
{
	static struct statfs *fs;
	static int cap;
	int n = getfsstat(NULL, 0, MNT_NOWAIT), i, k = 0;

	if (n < 0)
		return -1;
	if (n + 16 > cap) {
		free(fs);
		cap = n + 64;
		fs = calloc((size_t)cap, sizeof(*fs));
		if (fs == NULL)
			return -1;
	}
	n = getfsstat(fs, (int)((size_t)cap * sizeof(*fs)), MNT_NOWAIT);
	if (n < 0)
		return -1;
	for (i = 0; i < n; i++)
		if (strcmp(fs[i].f_mntonname, path) == 0)
			k++;
	return k;
}

int main(int argc, char **argv)
{
	const char *path;
	pid_t pid;
	double t0, t1, t, gone = -1.0;
	int rc, err, at_ret, at_100 = -1, n;
	struct timespec step = { 0, 1000000L };

	if (argc != 3 || argv[1][0] != '/') {
		fprintf(stderr, "usage: dmn_umount_time PATH PID\n");
		return 2;
	}
	path = argv[1];
	pid = (pid_t)strtol(argv[2], NULL, 10);
	if (rows_at(path) <= 0) {
		fprintf(stderr, "dmn_umount_time: no row at %s\n", path);
		return 2;
	}
	if (pid > 0)
		(void)kill(pid, SIGKILL);
	t0 = now_ms();
	rc = unmount(path, MNT_FORCE);
	err = rc == 0 ? 0 : errno;
	t1 = now_ms();
	at_ret = rows_at(path);
	n = at_ret;
	if (n == 0)
		gone = 0.0;
	while (gone < 0.0 && now_ms() - t1 < 15000.0) {
		nanosleep(&step, NULL);
		n = rows_at(path);
		t = now_ms() - t1;
		if (at_100 < 0 && t >= 100.0)
			at_100 = n;
		if (n == 0)
			gone = t;
	}
	if (at_100 < 0)
		at_100 = gone >= 0.0 ? 0 : n; /* gone before the first look at or after 100 ms */
	printf("UMT rc=%d errno=%d call_ms=%.1f rows_at_return=%d gone_ms=%.1f at_100ms=%d\n", rc, err, t1 - t0, at_ret,
	       gone, at_100);
	return 0;
}
