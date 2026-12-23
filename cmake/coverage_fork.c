/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * coverage_fork.c - counters of its own for each child of fork() (option NTFSMAC_COVERAGE, T-M7-120).
 *
 * In the continuous mode of the clang counters (%c in LLVM_PROFILE_FILE) the counters are a shared mapping of the
 * counter file, so nothing is lost when a process is killed. But after fork() the parent and the child count into the
 * same file, and most lines have no counter: their count is a difference of two others. In
 *
 *	pid = fork();		counter A: 1
 *	if (pid == 0) {
 *		...		counter B: 1, from the child
 *		_exit(0);
 *	}
 *	next();			A - B: 0, but the parent did run it
 *
 * the result is wrong, and it can be less than zero. Here the child gets a copy of the file as it was at the fork, and
 * counts there. The sum over all files is then right: A is 2, B is 1, the rest is 1. (What ran before the fork counts
 * once for each process: the sum says whether a line ran, not how often.)
 *
 * Linked into every program of a coverage build, never into another one, and not itself counted. macOS only.
 */
#include <copyfile.h>
#include <fcntl.h>
#include <libproc.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

/* of the profile runtime (compiler-rt) */
extern int __llvm_profile_is_continuous_mode_enabled(void);
extern char *__llvm_profile_begin_counters(void);
extern char *__llvm_profile_end_counters(void);

static struct proc_regionwithpathinfo region; /* the counter file and the place of the counters in it */
static char *copy;                            /* the counters at the fork; NULL: nothing to do */
static size_t size;

/* A wrong measurement must not look like a good one: the test fails, and coverage.py says so. */
static void die(const char *what)
{
	perror(what);
	abort();
}

static void before_fork(void)
{
	char *counters = __llvm_profile_begin_counters();
	int tries = 0;

	size = (size_t)(__llvm_profile_end_counters() - counters);
	if (!__llvm_profile_is_continuous_mode_enabled() || size == 0)
		return;
	if (proc_pidinfo(getpid(), PROC_PIDREGIONPATHINFO, (uint64_t)(uintptr_t)counters, &region, sizeof region) <= 0)
		die("coverage_fork: proc_pidinfo");
	if (copy == NULL)
		copy = malloc(size);
	if (copy == NULL)
		die("coverage_fork: malloc");
	/* other threads count while this one copies: two equal looks are one moment */
	do
		memcpy(copy, counters, size);
	while (memcmp(copy, counters, size) != 0 && ++tries < 1000);
}

static void in_child(void)
{
	char *counters = __llvm_profile_begin_counters();
	const char *from = region.prp_vip.vip_path;
	off_t at = (off_t)(region.prp_prinfo.pri_offset + ((uint64_t)(uintptr_t)counters - region.prp_prinfo.pri_address));
	char to[MAXPATHLEN + 32];
	int fd;

	if (copy == NULL)
		return;
	/* PARENT.profraw -> PARENT.PID.profraw; a program that this process executes writes to a third name */
	(void)snprintf(to, sizeof to, "%.*s.%ld.profraw", (int)(strlen(from) - strlen(".profraw")), from, (long)getpid());
	if (copyfile(from, to, NULL, COPYFILE_CLONE) != 0)
		die("coverage_fork: copyfile");
	fd = open(to, O_RDWR | O_CLOEXEC);
	if (fd < 0 || pwrite(fd, copy, size, at) != (ssize_t)size)
		die("coverage_fork: the copy");
	if (mmap(counters, size, PROT_READ | PROT_WRITE, MAP_FIXED | MAP_SHARED, fd, at) == MAP_FAILED)
		die("coverage_fork: mmap");
	(void)close(fd);
}

__attribute__((constructor)) static void coverage_fork_init(void)
{
	if (pthread_atfork(before_fork, NULL, in_child) != 0)
		die("coverage_fork: pthread_atfork");
}
