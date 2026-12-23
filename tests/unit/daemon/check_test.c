/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CHK-01 (T-M7-75): test_kill() of check.h sends nothing to a process id of 1 or less, counts a
 * failure with the file and the line of the caller, and passes any other id to kill(). kill() is
 * replaced here, so a defect of the helper cannot send a signal.
 *
 * U-CHK-02 (T-M7-121): after a false CHECK the next line runs and the failure is counted, also from
 * several threads at the same time; a false REQUIRE ends the program with exit code 1.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

static int g_sent;
static pid_t g_sent_pid;
static int g_sent_sig;

static int fake_kill(pid_t p, int sig)
{
	g_sent++;
	g_sent_pid = p;
	g_sent_sig = sig;
	return 0;
}
#define kill(p, sig) fake_kill((p), (sig)) /* kill-ok: the replacement, it sends nothing */

#include "check.h"

/* The two macros, false, with a text after each. In a child: REQUIRE ends it. */
static void test_check_and_require(void)
{
	char text[2048], want[2048];
	int status = 0, line = __LINE__ + 10; /* of the CHECK below */
	FILE *f = tmpfile();
	size_t n;
	pid_t p;

	REQUIRE(f != NULL);
	p = fork();
	if (p == 0) {
		if (dup2(fileno(f), STDERR_FILENO) < 0)
			_exit(2);
		CHECK(1 == 2);
		fprintf(stderr, "after CHECK: %d\n", g_failures);
		REQUIRE(3 == 4);
		fprintf(stderr, "after REQUIRE\n");
		_exit(3);
	}
	REQUIRE(p > 0);
	REQUIRE(waitpid(p, &status, 0) == p);
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1);
	REQUIRE(fseek(f, 0, SEEK_SET) == 0);
	n = fread(text, 1, sizeof text - 1, f);
	text[n] = '\0';
	fclose(f);
	snprintf(want, sizeof want, "FAIL %s:%d: 1 == 2\nafter CHECK: 1\nFAIL %s:%d: 3 == 4\n", __FILE__, line,
		 __FILE__, line + 2);
	if (strcmp(text, want) != 0)
		fprintf(stderr, "the child wrote:\n%swant:\n%s", text, want);
	CHECK(strcmp(text, want) == 0);
}

enum { THREADS = 4, EACH = 500 };

static void *fail_often(void *arg)
{
	int i;

	for (i = 0; i < EACH; i++)
		CHECK(arg != NULL);
	return NULL;
}

/* No failure is lost. */
static void test_threads(void)
{
	pthread_t t[THREADS];
	int saved, null, before = g_failures, started, counted, i;

	null = open("/dev/null", O_WRONLY);
	saved = dup(STDERR_FILENO);
	REQUIRE(null >= 0 && saved >= 0);
	fflush(stderr);
	REQUIRE(dup2(null, STDERR_FILENO) >= 0);
	for (started = 0; started < THREADS; started++)
		if (pthread_create(&t[started], NULL, fail_often, NULL) != 0)
			break;
	for (i = 0; i < started; i++)
		(void)pthread_join(t[i], NULL);
	fflush(stderr);
	(void)dup2(saved, STDERR_FILENO);
	close(saved);
	close(null);
	counted = g_failures - before;
	g_failures = before;
	CHECK_EQ_INT(started, THREADS);
	CHECK_EQ_INT(counted, THREADS * EACH);
}

int main(void)
{
	static const pid_t bad[] = { 0, -1, 1 };
	int rc[3], err[3], counted, line = 0, saved, i, printed = 0;
	char text[1024], want[64], *s;
	size_t n;
	FILE *f = tmpfile();

	if (f == NULL || (saved = dup(STDERR_FILENO)) < 0) {
		perror("tmpfile");
		return 2;
	}
	/* The FAIL lines of the helper go to a file, so that they do not look like failures of this test. */
	fflush(stderr);
	if (dup2(fileno(f), STDERR_FILENO) < 0)
		return 2;
	for (i = 0; i < 3; i++) {
		errno = 0;
		line = __LINE__ + 1;
		rc[i] = test_kill(bad[i], SIGKILL);
		err[i] = errno;
	}
	fflush(stderr);
	(void)dup2(saved, STDERR_FILENO);
	close(saved);
	counted = g_failures;
	g_failures = 0;

	for (i = 0; i < 3; i++) {
		CHECK_EQ_INT(rc[i], -1);
		CHECK_EQ_INT(err[i], EINVAL); /* not ESRCH: "the process is gone" would be wrong */
	}
	CHECK_EQ_INT(counted, 3);
	CHECK_EQ_INT(g_sent, 0);
	REQUIRE(fseek(f, 0, SEEK_SET) == 0);
	n = fread(text, 1, sizeof text - 1, f);
	text[n] = '\0';
	fclose(f);
	/* one FAIL line with the file and line of the call for each of the three ids */
	snprintf(want, sizeof want, "check_test.c:%d: ", line);
	for (s = strtok(text, "\n"); s != NULL; s = strtok(NULL, "\n"))
		if (strncmp(s, "FAIL ", 5) == 0 && strstr(s, want) != NULL)
			printed++;
	CHECK_EQ_INT(printed, 3);

	/* A valid id goes to kill() once, with its signal, and counts nothing. */
	CHECK_EQ_INT(test_kill(2, SIGTERM), 0);
	CHECK_EQ_INT(g_sent, 1);
	CHECK_EQ_INT(g_sent_pid, 2);
	CHECK_EQ_INT(g_sent_sig, SIGTERM);

	test_check_and_require();
	test_threads();

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	printf("check_test: ok\n");
	return 0;
}
