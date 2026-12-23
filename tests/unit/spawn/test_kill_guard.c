/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-SPN-59 (T-M7-96): the guard that the tests of the child code put in the place of kill() and killpg()
 * (kill_guard.c). What must be refused is asked with signal 0 or SIGCONT, which hurt nobody when the guard
 * fails.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "kill_guard.h"

#define CHECK_REFUSED(call)                                          \
	do {                                                         \
		unsigned before_ = g_kill_refused, sent_ = g_kill_sent; \
		errno = 0;                                           \
		CHECK((call) == -1 && errno == EPERM);               \
		CHECK_EQ_INT(g_kill_refused, before_ + 1u);          \
		CHECK_EQ_INT(g_kill_sent, sent_);                    \
	} while (0)

/* kill_guard_mine() answers the same in the test and in a child that it has forked. */
static bool mine(pid_t pid)
{
	const bool here = kill_guard_mine(pid);
	int st = 0;
	pid_t c = fork();

	if (c == 0)
		_exit(kill_guard_mine(pid) ? 1 : 0);
	CHECK(c > 1 && waitpid(c, &st, 0) == c && WIFEXITED(st) && WEXITSTATUS(st) == (here ? 1 : 0));
	return here;
}

/*
 * A descendant whose parent has ended and that runs another program: only the file of the test that it holds
 * open tells whose it is.
 */
static void test_orphan(void)
{
	char file[] = "/tmp/kill-guard-XXXXXX";
	pid_t c, orphan = 0;
	int p[2], fd = mkstemp(file), i;

	REQUIRE(fd >= 0 && pipe(p) == 0);
	(void)fcntl(p[1], F_SETFD, FD_CLOEXEC); /* the end of the pipe tells that the orphan runs sleep */
	c = fork();
	if (c == 0) {
		orphan = fork();
		if (orphan == 0) {
			execl("/bin/sleep", "sleep", "60", (char *)NULL);
			_exit(127);
		}
		_exit(orphan > 1 && write(p[1], &orphan, sizeof orphan) == (ssize_t)sizeof orphan ? 0 : 1);
	}
	close(p[1]);
	CHECK(read(p[0], &orphan, sizeof orphan) == (ssize_t)sizeof orphan);
	CHECK_EQ_INT(read(p[0], &i, 1), 0);
	close(p[0]);
	CHECK(waitpid(c, NULL, 0) == c);
	REQUIRE(orphan > 1);
	CHECK_REFUSED(test_kill(orphan, SIGCONT)); /* nothing is known of it */
	CHECK(!mine(orphan));
	g_kill_guard_file = file;
	CHECK(mine(orphan));
	CHECK_EQ_INT(test_kill(orphan, SIGKILL), 0);
	for (i = 0; i < 500 && test_kill(orphan, 0) == 0; i++)
		usleep(10000);
	CHECK(test_kill(orphan, 0) == -1 && errno == ESRCH);
	g_kill_guard_file = NULL;
	close(fd);
	(void)unlink(file);
}

int main(void)
{
	pid_t c, parent = getppid(), grandchild = 0;
	int p[2], st = 0;

	fprintf(stderr, "the lines \"FAIL kill_guard\" that follow are part of the test\n");
	/* every process of the user, the group with ctest in it, and a process that is not ours */
	CHECK_REFUSED(kill(-1, 0)); /* kill-ok: signal 0 */
	CHECK_REFUSED(kill(0, 0)); /* kill-ok: signal 0 */
	CHECK_REFUSED(killpg(0, 0)); /* kill-ok: signal 0 */
	CHECK_REFUSED(killpg(1, 0)); /* kill-ok: signal 0 */
	CHECK_REFUSED(kill(1, 0)); /* kill-ok: signal 0 */
	if (parent > 1) {
		CHECK_REFUSED(kill(parent, SIGCONT)); /* kill-ok: the parent runs, SIGCONT changes nothing */
		CHECK_REFUSED(kill(-parent, 0)); /* kill-ok: signal 0 */
	}

	/* a child in its own group, with a child of its own: both can be signalled, the group too */
	REQUIRE(pipe(p) == 0);
	c = fork();
	if (c == 0) {
		pid_t g;

		(void)setpgid(0, 0);
		g = fork();
		if (g > 0 && write(p[1], &g, sizeof g) != (ssize_t)sizeof g)
			_exit(1);
		for (;;)
			pause();
	}
	REQUIRE(c > 1);
	CHECK(read(p[0], &grandchild, sizeof grandchild) == (ssize_t)sizeof grandchild);
	CHECK(mine(c) && mine(grandchild));
	CHECK(!mine(1) && !mine(parent));
	CHECK_EQ_INT(test_kill(grandchild, SIGSTOP), 0);
	CHECK_EQ_INT(test_kill(c, SIGKILL), 0);
	/* its parent has ended, but it was seen as ours */
	CHECK_EQ_INT(test_kill(grandchild, SIGCONT), 0);
	CHECK_EQ_INT(killpg(c, SIGKILL), 0); /* kill-ok: the group of our child, which is not reaped */
	CHECK(waitpid(c, &st, 0) == c && WIFSIGNALED(st));
	/* reaped: the number can belong to anyone now */
	CHECK_REFUSED(killpg(c, 0)); /* kill-ok: signal 0 */
	CHECK(!mine(c));
	CHECK_EQ_INT(g_kill_sent, 4);
	test_orphan();
	CHECK_EQ_INT(g_kill_sent, 5);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	printf("test_kill_guard: ok\n");
	return 0;
}
