/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_TEST_CHECK_H
#define NTFSMAC_TEST_CHECK_H

/*
 * The checks of the unit tests (T-M7-121). The name says if the next line still runs:
 *   CHECK, CHECK_EQ_INT  report and count a failure, and go on; main() returns 1 at the end when
 *                        g_failures is not 0;
 *   REQUIRE              reports a failure and ends the program with exit code 1: for a value that
 *                        the next lines need, for example a pointer or a descriptor.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/types.h>

/* Atomic, so a check that fails in one thread is not itself a race with a check in another. */
static _Atomic int g_failures;

#define CHECK(cond)                                                          \
	do {                                                                 \
		if (!(cond)) {                                               \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, \
				#cond);                                      \
			g_failures++;                                        \
		}                                                            \
	} while (0)

#define CHECK_EQ_INT(a, b)                                                   \
	do {                                                                 \
		long long a_ = (long long)(a), b_ = (long long)(b);          \
		if (a_ != b_) {                                              \
			fprintf(stderr, "FAIL %s:%d: %s == %s (%lld vs %lld)\n", \
				__FILE__, __LINE__, #a, #b, a_, b_);         \
			g_failures++;                                        \
		}                                                            \
	} while (0)

#define REQUIRE(cond)                                                        \
	do {                                                                 \
		if (!(cond)) {                                               \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, \
				#cond);                                      \
			exit(1);                                             \
		}                                                            \
	} while (0)

/*
 * test_kill(pid, sig): kill() for tests, also for signal 0. A CHECK that fails does not end its
 * case, so a process id can still be 0 (never read) or -1 (fork() failed) here, and kill() would
 * then send to the whole process group (ctest and all that it runs) or to every process of the
 * user. An id of 1 or less counts as a failure, and nothing is sent.
 * tests/unit/ci/check_test_kill.py reports a direct kill() in the C files of the unit tests.
 */
static inline int test_kill_at(pid_t p, int sig, const char *file, int line)
{
	if (p <= 1) {
		fprintf(stderr, "FAIL %s:%d: signal %d to process id %ld is not sent\n", file, line, sig,
			(long)p);
		g_failures++;
		errno = EINVAL;
		return -1;
	}
	return kill(p, sig); /* kill-ok: the helper itself, the id is above 1 */
}
#define test_kill(p, sig) test_kill_at((p), (sig), __FILE__, __LINE__)

#endif
