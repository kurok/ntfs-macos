/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CHK-01 (T-M7-75): test_kill() of check.h sends nothing to a process id of 1 or less, counts a
 * failure with the file and the line of the caller, and passes any other id to kill(). kill() is
 * replaced here, so a defect of the helper cannot send a signal.
 */
#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/types.h>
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
	rewind(f);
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

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	printf("check_test: ok\n");
	return 0;
}
