/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M7-80, for I-DMN-37 to I-DMN-39 (dmn_unmount_guest.sh): a process that holds a volume in one
 * way, and the daemon's own search for the holders (ntfsmac_unmount_holders(), compiled in from
 * src/daemon/unmount.c) with a time limit, to see whether it can block while the worker is stopped.
 * T-M7-149, for I-DMN-38 h: the same for the daemon's look at one open file.
 *
 *   dmn_holders hold cwd|open|map|dirty PATH
 *       Takes PATH as its working directory, or opens it, or maps its first page and closes the
 *       descriptor. Prints "ready PID", with " fd=N" for `open`, and waits (at most 15 minutes) until it is
 *       killed. `dirty` opens PATH too, and keeps writing to a mapping of it until the volume is taken away, so
 *       that there is data that is not on the volume yet (T-M7-179).
 *   dmn_holders remap PATH GO
 *       Maps PATH, closes the descriptor, prints "ready PID" and waits for the file GO. Then maps PATH
 *       again, at a higher address, and prints "mapped" and what the kernel says about the first mapping.
 *       With a forced unmount and a new mount before GO, the first mapping has a file that is dead.
 *   dmn_holders search PATH SECONDS
 *       "SEARCH n=N ms=M unknown=U pids=P P ..." or "SEARCH blocked after SECONDS s". U: the processes that could
 *       not be looked at. Run it as root, like the daemon.
 *   dmn_holders stat PATH SECONDS
 *       lstat(PATH), to compare: "STAT rc=R errno=E ms=M" or "STAT blocked after SECONDS s".
 *   dmn_holders fdinfo PID FD SECONDS
 *       What the daemon asks about each open file when it looks who has a device (proc_holds_device(),
 *       src/daemon/spawn.c): proc_pidfdinfo(PROC_PIDFDVNODEINFO) for the descriptor FD of the process PID.
 *       "FDINFO rc=R errno=E ms=M dev=D ino=I" or "FDINFO blocked after SECONDS s". rc=0 is a failed look, but
 *       an answer. Run it as root, like the daemon.
 *
 * The search, the lstat and the look run in a child. A child that does not answer in time gets SIGKILL and
 * is left alone, because a call that waits in the kernel ends only when the file system answers. It has no
 * copy of this program's output, else a script that reads the output would wait for that child.
 * Exit: 0 answered (or killed as a holder), 1 blocked, 2 usage or setup error.
 */
#define _DARWIN_C_SOURCE 1

#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/proc_info.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "internal.h"

static long now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
}

/* The volume is gone, and so is the mapping: the descriptor stays open. */
static void hold_on(int sig)
{
	(void)sig;
	alarm(900); /* ends this process */
	for (;;)
		pause();
}

static int hold_dirty(const char *path)
{
	size_t page = (size_t)getpagesize();
	int fd = open(path, O_RDWR);
	volatile char *m;
	int i;

	if (fd < 0 || ftruncate(fd, (off_t)page) != 0) {
		perror(path);
		return 2;
	}
	m = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (m == MAP_FAILED) {
		perror("mmap");
		return 2;
	}
	signal(SIGBUS, hold_on);
	signal(SIGSEGV, hold_on);
	m[0]++;
	printf("ready %d fd=%d\n", (int)getpid(), fd);
	fflush(stdout);
	for (i = 0; i < 9000; i++) { /* 15 minutes */
		m[0]++;
		usleep(100000);
	}
	return 0;
}

static int hold(const char *how, const char *path)
{
	int fd = -1;

	if (strcmp(how, "dirty") == 0)
		return hold_dirty(path);
	if (strcmp(how, "cwd") == 0) {
		if (chdir(path) != 0) {
			perror(path);
			return 2;
		}
	} else {
		fd = open(path, O_RDONLY);
		if (fd < 0) {
			perror(path);
			return 2;
		}
		if (strcmp(how, "map") == 0) {
			volatile const char *m = mmap(NULL, 1, PROT_READ, MAP_SHARED, fd, 0);

			if (m == MAP_FAILED) {
				perror("mmap");
				return 2;
			}
			(void)m[0]; /* the page is really there */
			close(fd);
			fd = -1;
		} else if (strcmp(how, "open") != 0) {
			return 2;
		}
	}
	printf("ready %d", (int)getpid());
	if (fd >= 0)
		printf(" fd=%d", fd);
	printf("\n");
	fflush(stdout);
	sleep(900);
	return 0;
}

/* The first page of PATH at the address `at`; the descriptor is closed. */
static bool map_at(const char *path, char *at)
{
	int fd = open(path, O_RDONLY);
	volatile const char *m;

	if (fd < 0) {
		perror(path);
		return false;
	}
	m = mmap(at, 1, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
	close(fd);
	if (m == MAP_FAILED) {
		perror("mmap");
		return false;
	}
	(void)m[0]; /* the page is really there */
	return true;
}

/* What proc_pidinfo() with `value` says about the first region at or after `at` of this process. */
static void show_region(const char *name, int value, char *at)
{
	struct proc_regionwithpathinfo r;
	int n;

	memset(&r, 0, sizeof r);
	errno = 0;
	n = proc_pidinfo(getpid(), value, (uint64_t)(uintptr_t)at, &r, sizeof r);
	printf("region %s value=%d rc=%d errno=%d same=%d path=%s\n", name, value, n, errno,
	       n > 0 && r.prp_prinfo.pri_address == (uint64_t)(uintptr_t)at, r.prp_vip.vip_path);
}

static int remap(const char *path, const char *go)
{
	size_t page = (size_t)getpagesize();
	char *area = mmap(NULL, 16 * page, PROT_NONE, MAP_ANON | MAP_PRIVATE, -1, 0);
	int i;

	if (area == MAP_FAILED || !map_at(path, area + page))
		return 2;
	printf("ready %d\n", (int)getpid());
	fflush(stdout);
	for (i = 0; access(go, F_OK) != 0; i++) {
		if (i >= 3000) /* 5 minutes */
			return 2;
		usleep(100000);
	}
	/* the first mapping is not touched again: with its file dead, that would be a SIGBUS */
	if (!map_at(path, area + 8 * page))
		return 2;
	show_region("first", 22, area + page); /* 22: only regions with a file (src/daemon/unmount.c) */
	show_region("first", PROC_PIDREGIONPATHINFO, area + page);
	show_region("second", 22, area + 8 * page);
	printf("mapped\n");
	fflush(stdout);
	sleep(900);
	return 0;
}

static void do_search(const char *path, char *out, size_t cap)
{
	pid_t pids[64];
	long t0 = now_ms();
	size_t unknown = 0;
	size_t n = ntfsmac_unmount_holders(path, pids, sizeof pids / sizeof pids[0], &unknown);
	size_t i, len;

	len = (size_t)snprintf(out, cap, "SEARCH n=%zu ms=%ld unknown=%zu pids=", n, now_ms() - t0, unknown);
	for (i = 0; i < n && len < cap; i++)
		len += (size_t)snprintf(out + len, cap - len, "%s%d", i > 0 ? " " : "", (int)pids[i]);
}

static void do_stat(const char *path, char *out, size_t cap)
{
	struct stat st;
	long t0 = now_ms();
	int rc = lstat(path, &st);
	int e = rc != 0 ? errno : 0;

	snprintf(out, cap, "STAT rc=%d errno=%d ms=%ld", rc, e, now_ms() - t0);
}

static void do_fdinfo(int pid, int fd, char *out, size_t cap)
{
	struct vnode_fdinfo vi;
	long t0 = now_ms();
	int n, e;

	memset(&vi, 0, sizeof vi);
	errno = 0;
	n = proc_pidfdinfo(pid, fd, PROC_PIDFDVNODEINFO, &vi, (int)sizeof vi);
	e = errno;
	snprintf(out, cap, "FDINFO rc=%d errno=%d ms=%ld dev=%d ino=%llu", n, e, now_ms() - t0,
		 (int)vi.pvi.vi_stat.vst_dev, (unsigned long long)vi.pvi.vi_stat.vst_ino);
}

/* The mode `what` with its arguments, in a child with a limit. */
static int limited(const char *what, char **arg, int seconds)
{
	const char *name = strcmp(what, "search") == 0 ? "SEARCH" : strcmp(what, "stat") == 0 ? "STAT" : "FDINFO";
	char out[1024];
	struct pollfd pf;
	int p[2];
	pid_t pid;
	ssize_t n = 0;

	if (pipe(p) != 0 || (pid = fork()) < 0) {
		perror("start");
		return 2;
	}
	if (pid == 0) {
		int null = open("/dev/null", O_RDWR);

		close(p[0]);
		if (null < 0 || dup2(null, 1) < 0 || dup2(null, 2) < 0)
			_exit(2);
		if (strcmp(what, "search") == 0)
			do_search(arg[0], out, sizeof out);
		else if (strcmp(what, "stat") == 0)
			do_stat(arg[0], out, sizeof out);
		else
			do_fdinfo(atoi(arg[0]), atoi(arg[1]), out, sizeof out);
		_exit(write(p[1], out, strlen(out)) > 0 ? 0 : 2);
	}
	close(p[1]);
	pf.fd = p[0];
	pf.events = POLLIN;
	if (poll(&pf, 1, seconds * 1000) == 1) {
		n = read(p[0], out, sizeof out - 1);
		(void)waitpid(pid, NULL, 0);
		if (n <= 0) { /* the child ended: that is not a call that blocks */
			printf("%s failed: no answer from the child\n", name);
			return 2;
		}
		out[n] = '\0';
		puts(out);
		return 0;
	}
	(void)kill(pid, SIGKILL);
	printf("%s blocked after %d s\n", name, seconds);
	return 1;
}

int main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "hold") == 0)
		return hold(argv[2], argv[3]);
	if (argc == 4 && strcmp(argv[1], "remap") == 0)
		return remap(argv[2], argv[3]);
	if (argc == 4 && (strcmp(argv[1], "search") == 0 || strcmp(argv[1], "stat") == 0) && atoi(argv[3]) > 0)
		return limited(argv[1], argv + 2, atoi(argv[3]));
	if (argc == 5 && strcmp(argv[1], "fdinfo") == 0 && atoi(argv[2]) > 1 && atoi(argv[4]) > 0)
		return limited(argv[1], argv + 2, atoi(argv[4]));
	fprintf(stderr, "usage: dmn_holders hold cwd|open|map|dirty PATH | remap PATH GO | search PATH SECONDS | stat PATH SECONDS"
			" | fdinfo PID FD SECONDS\n");
	return 2;
}
