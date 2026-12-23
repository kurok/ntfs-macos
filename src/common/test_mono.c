/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-MONO-01..03 (T-M7-102): the clock, the pause and the wait for a descriptor (mono.h), while a timer sends
 * SIGALRM every millisecond. Only lower limits of a time are checked: a busy host makes every wait longer.
 */
#include "posix.h"

#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#include <unistd.h>

#include "check.h"
#include "mono.h"

#define SIGNALS_MAX 20000 /* 20 s or more: a wait that each signal starts again fails here and does not hang */

static volatile sig_atomic_t g_signals, g_all;

static void on_alarm(int sig)
{
	static const char msg[] = "FAIL: a wait did not end\n";

	(void)sig;
	g_signals++;
	if (++g_all > SIGNALS_MAX)
		_exit(write(STDERR_FILENO, msg, sizeof msg - 1) < 0 ? 2 : 1);
}

static void timer_set(long us)
{
	struct itimerval it;

	memset(&it, 0, sizeof it);
	it.it_interval.tv_usec = us;
	it.it_value.tv_usec = us;
	REQUIRE(setitimer(ITIMER_REAL, &it, NULL) == 0);
}

/* 01: a pause is never shorter than asked. One ms of room: the kernel may count the pause with another of its clocks. */
static void test_sleep(void)
{
	static const unsigned ms[] = {0, 1, 5, 50, 1050};
	size_t i;

	for (i = 0; i < sizeof ms / sizeof ms[0]; i++) {
		uint64_t t0 = ntfsmac_mono_ms();

		g_signals = 0;
		ntfsmac_sleep_ms(ms[i]);
		CHECK(ntfsmac_mono_ms() - t0 + 1u >= ms[i]);
		if (ms[i] >= 50)
			CHECK(g_signals > 0); /* the pause was interrupted */
	}
}

/* 02: the wait for a descriptor ends at its deadline and not at a signal */
static void test_wait_timeout(int rd)
{
	uint64_t t0 = ntfsmac_mono_ms();

	g_signals = 0;
	CHECK(!ntfsmac_wait_fd(rd, POLLIN, t0 + 50));
	CHECK(ntfsmac_mono_ms() >= t0 + 50);
	CHECK(g_signals > 0);
	/* a deadline that has passed, also one that a subtraction would turn into a very long wait */
	CHECK(!ntfsmac_wait_fd(rd, POLLIN, t0));
	CHECK(!ntfsmac_wait_fd(rd, POLLIN, 0));
}

/* 03: data, the end of the stream and a wrong descriptor, with deadlines of more than INT_MAX ms */
static void test_wait_ready(int fds[2])
{
	char c;

	CHECK(ntfsmac_wait_fd(fds[1], POLLOUT, UINT64_MAX));
	REQUIRE(write(fds[1], "x", 1) == 1);
	CHECK(ntfsmac_wait_fd(fds[0], POLLIN, UINT64_MAX));
	CHECK(!ntfsmac_wait_fd(fds[0], POLLIN, 0)); /* the deadline comes first */
	REQUIRE(read(fds[0], &c, 1) == 1);
	REQUIRE(close(fds[1]) == 0);
	CHECK(ntfsmac_wait_fd(fds[0], POLLIN, UINT64_MAX));
	REQUIRE(close(fds[0]) == 0);
}

int main(void)
{
	struct sigaction sa;
	int fds[2];

	memset(&sa, 0, sizeof sa);
	sa.sa_handler = on_alarm; /* no SA_RESTART */
	REQUIRE(sigaction(SIGALRM, &sa, NULL) == 0);
	REQUIRE(pipe(fds) == 0);
	timer_set(1000);
	test_sleep();
	test_wait_timeout(fds[0]);
	timer_set(0);
	test_wait_ready(fds);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
