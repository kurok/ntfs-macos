/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M7-80, for I-DMN-37 and I-DMN-38 (dmn_unmount_guest.sh): a process that holds a volume in one
 * way, and the daemon's own search for the holders (ntfsmac_unmount_holders(), compiled in from
 * src/daemon/unmount.c) with a time limit, to see whether it can block while the worker is stopped.
 *
 *   dmn_holders hold cwd|open|map PATH
 *       Takes PATH as its working directory, or opens it, or maps its first page and closes the
 *       descriptor. Prints "ready PID" and waits (at most 15 minutes) until it is killed.
 *   dmn_holders search PATH SECONDS
 *       "SEARCH n=N ms=M pids=P P ..." or "SEARCH blocked after SECONDS s". Run it as root, like the daemon.
 *   dmn_holders stat PATH SECONDS
 *       lstat(PATH), to compare: "STAT rc=R errno=E ms=M" or "STAT blocked after SECONDS s".
 *
 * The search and the lstat run in a child. A child that does not answer in time gets SIGKILL and is
 * left alone, because a call that waits in the kernel ends only when the file system answers.
 * Exit: 0 answered (or killed as a holder), 1 blocked, 2 usage or setup error.
 */
#define _DARWIN_C_SOURCE 1

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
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

static int hold(const char *how, const char *path)
{
	if (strcmp(how, "cwd") == 0) {
		if (chdir(path) != 0) {
			perror(path);
			return 2;
		}
	} else {
		int fd = open(path, O_RDONLY);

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
		} else if (strcmp(how, "open") != 0) {
			return 2;
		}
	}
	printf("ready %d\n", (int)getpid());
	fflush(stdout);
	sleep(900);
	return 0;
}

static void do_search(const char *path, char *out, size_t cap)
{
	pid_t pids[64];
	long t0 = now_ms();
	size_t n = ntfsmac_unmount_holders(path, pids, sizeof pids / sizeof pids[0]);
	size_t i, len;

	len = (size_t)snprintf(out, cap, "SEARCH n=%zu ms=%ld pids=", n, now_ms() - t0);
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

static int limited(const char *what, const char *path, int seconds)
{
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
		close(p[0]);
		if (strcmp(what, "search") == 0)
			do_search(path, out, sizeof out);
		else
			do_stat(path, out, sizeof out);
		_exit(write(p[1], out, strlen(out)) > 0 ? 0 : 2);
	}
	close(p[1]);
	pf.fd = p[0];
	pf.events = POLLIN;
	if (poll(&pf, 1, seconds * 1000) == 1)
		n = read(p[0], out, sizeof out - 1);
	if (n > 0) {
		out[n] = '\0';
		puts(out);
		(void)waitpid(pid, NULL, 0);
		return 0;
	}
	(void)kill(pid, SIGKILL);
	printf("%s blocked after %d s\n", strcmp(what, "search") == 0 ? "SEARCH" : "STAT", seconds);
	return 1;
}

int main(int argc, char **argv)
{
	if (argc == 4 && strcmp(argv[1], "hold") == 0)
		return hold(argv[2], argv[3]);
	if (argc == 4 && (strcmp(argv[1], "search") == 0 || strcmp(argv[1], "stat") == 0) && atoi(argv[3]) > 0)
		return limited(argv[1], argv[2], atoi(argv[3]));
	fprintf(stderr, "usage: dmn_holders hold cwd|open|map PATH | search PATH SECONDS | stat PATH SECONDS\n");
	return 2;
}
