/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-HOLD-01: the search for the processes that hold a volume (ntfsmac_unmount_holders() in
 * src/daemon/unmount.c) with real processes. A temporary directory stands for the volume: the
 * search only compares paths, so no mount and no root are needed. Each case starts a child that
 * holds the directory in one way only, and the child's pid must be in the result, or must not be.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "internal.h"

static char g_dir[PATH_MAX];  /* the "volume" */
static char g_near[PATH_MAX]; /* a directory beside it whose name starts with the same letters */

#if defined(__APPLE__)

#define FILE_BYTES 16384

/* A child that made its hold and now waits. It ends when it is killed, or when this test ends. */
typedef struct kid {
	pid_t pid;
	int hold; /* the write end of the pipe the child waits on */
} kid;

/* Start a child that runs `hold(dir)` and then waits. False: it could not make its hold. */
static bool kid_start(kid *k, int (*hold)(const char *dir), const char *dir)
{
	int ready[2], stay[2];
	char c = 'n';
	ssize_t r;

	if (pipe(ready) != 0)
		return false;
	if (pipe(stay) != 0) {
		close(ready[0]);
		close(ready[1]);
		return false;
	}
	k->pid = fork();
	if (k->pid == 0) {
		close(ready[0]);
		close(stay[1]);
		c = hold(dir) == 0 ? 'y' : 'n';
		if (write(ready[1], &c, 1) != 1)
			_exit(1);
		do {
			r = read(stay[0], &c, 1);
		} while (r < 0 && errno == EINTR);
		_exit(0);
	}
	close(ready[1]);
	close(stay[0]);
	k->hold = stay[1];
	do {
		r = k->pid > 0 ? read(ready[0], &c, 1) : 0;
	} while (r < 0 && errno == EINTR);
	close(ready[0]);
	return r == 1 && c == 'y';
}

static void kid_stop(kid *k)
{
	if (k->pid > 0) {
		(void)kill(k->pid, SIGKILL);
		while (waitpid(k->pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	close(k->hold);
}

static int open_data(const char *dir)
{
	char p[PATH_MAX];

	if (snprintf(p, sizeof p, "%s/data", dir) >= (int)sizeof p)
		return -1;
	return open(p, O_RDONLY | O_CLOEXEC);
}

static int hold_nothing(const char *dir)
{
	(void)dir;
	return 0;
}

static int hold_cwd(const char *dir)
{
	return chdir(dir);
}

static int hold_open(const char *dir)
{
	return open_data(dir) >= 0 ? 0 : -1; /* stays open until the child ends */
}

/* Only the mapping stays: the descriptor is closed. */
static int hold_map(const char *dir)
{
	int fd = open_data(dir);
	void *m;

	if (fd < 0)
		return -1;
	m = mmap(NULL, FILE_BYTES, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	return m != MAP_FAILED ? 0 : -1;
}

static int hold_all(const char *dir)
{
	return hold_cwd(dir) == 0 && hold_open(dir) == 0 && hold_map(dir) == 0 ? 0 : -1;
}

/* Is `pid` in the result of a search for `path`? */
static bool found(const char *path, pid_t pid)
{
	pid_t pids[64];
	size_t n = ntfsmac_unmount_holders(path, pids, sizeof pids / sizeof pids[0]);
	size_t i;

	for (i = 0; i < n; i++) {
		if (pids[i] == pid)
			return true;
	}
	return false;
}

static void test_holders(void)
{
	static const struct {
		const char *what;
		int (*hold)(const char *dir);
		bool near; /* the hold is in the directory beside the "volume" */
		bool want;
	} t[] = {
		{ "working directory", hold_cwd, false, true },
		{ "open file", hold_open, false, true },
		{ "mapped file, descriptor closed", hold_map, false, true },
		{ "all three beside it, same first letters", hold_all, true, false },
		{ "nothing", hold_nothing, false, false },
	};
	size_t i;

	kid k;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		bool ok = kid_start(&k, t[i].hold, t[i].near ? g_near : g_dir);

		if (!ok || found(g_dir, k.pid) != t[i].want) {
			fprintf(stderr, "FAIL U-DMN-HOLD-01: %s: %s\n", t[i].what,
				!ok ? "the child could not start" : t[i].want ? "not found" : "found");
			g_failures++;
		}
		kid_stop(&k);
	}
}

/* A slash at the end of the path changes nothing; `cap` is kept; the hold ends with the process. */
static void test_path_and_cap(void)
{
	char slash[PATH_MAX + 1];
	pid_t one[2] = { 0, 0 };
	kid k;

	CHECK(kid_start(&k, hold_cwd, g_dir));
	snprintf(slash, sizeof slash, "%s/", g_dir);
	CHECK(found(slash, k.pid));
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, one, 1), 1);
	CHECK(one[0] > 0 && one[1] == 0);
	kid_stop(&k);
	CHECK(!found(g_dir, k.pid));
}

#endif

static bool make_file(const char *dir, bool make)
{
	char p[PATH_MAX];
	int fd;
	bool ok;

	if (snprintf(p, sizeof p, "%s/data", dir) >= (int)sizeof p)
		return false;
	if (!make)
		return unlink(p) == 0;
	fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	ok = ftruncate(fd, 16384) == 0;
	close(fd);
	return ok;
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	char templ[PATH_MAX], none[PATH_MAX + 8];
	pid_t pids[4];

	if (tmp == NULL || tmp[0] != '/')
		tmp = "/tmp";
	if (snprintf(templ, sizeof templ, "%s/ntfsmac-holders.XXXXXX", tmp) >= (int)sizeof templ ||
	    mkdtemp(templ) == NULL || realpath(templ, g_dir) == NULL) { /* the kernel gives real paths */
		perror("mkdtemp");
		return 1;
	}
	if (snprintf(g_near, sizeof g_near, "%s2", g_dir) >= (int)sizeof g_near || mkdir(g_near, 0700) != 0 ||
	    !make_file(g_dir, true) || !make_file(g_near, true)) {
		perror("setup");
		return 1;
	}

#if defined(__APPLE__)
	test_holders();
	test_path_and_cap();
#endif
	/* a path that does not exist has no holder; off macOS no holder is ever known */
	snprintf(none, sizeof none, "%s/none", g_dir);
	CHECK_EQ_INT(ntfsmac_unmount_holders(none, pids, 4), 0);
#if !defined(__APPLE__)
	CHECK_EQ_INT(ntfsmac_unmount_holders("/", pids, 4), 0);
#endif

	(void)make_file(g_dir, false);
	(void)make_file(g_near, false);
	CHECK_EQ_INT(rmdir(g_near), 0);
	CHECK_EQ_INT(rmdir(g_dir), 0);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
