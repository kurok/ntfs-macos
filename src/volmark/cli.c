/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Command line of ntfsmac-volmark (docs/ARCHITECTURE.md section 3.6):
 *
 *   ntfsmac-volmark set|clear|clear-repair|sync-mirror --fd N --expect-serial <16 hex digits>
 *                   --expect-sectors <decimal> [--go-fd M] [--debug]
 *
 * stdout carries only the progress marks `w` (a write is about to start) and
 * `d` (it returned success); diagnostics go to stderr. With --go-fd, volmark
 * reads one byte `g` from descriptor M after `w` and before its first write;
 * the daemon sends it only while it has time left, so a kill at the 20 s limit
 * never cuts a write (M7-F08, ARCHITECTURE.md section 3.6). Exit statuses are in
 * volmark.h. The process opens no path: the device is descriptor N.
 *
 * The test build (volmark_test) also takes --stop-before-write and --no-alarm and, when built with
 * NTFSMAC_TEST_SEAMS (not the preset `product`), --read-error-at N: a read that holds byte N fails with EIO.
 */
#include "../common/posix.h"
#include "volmark.h"

#include <signal.h>
#include <stdio.h>
#include <unistd.h>

#include "ntfsmac/time_limits.h"

/*
 * The daemon allows 20 s until `w` (section 3.6); NTFSMAC_VOLMARK_ALARM_S stops us a little earlier.
 * The alarm is cancelled right before `w`: it can never end a write.
 */
static void on_alarm(int sig)
{
	(void)sig;
	_exit(VOLMARK_EXIT_TOOL);
}

static int usage(void)
{
	fputs("usage: ntfsmac-volmark set|clear|clear-repair|sync-mirror --fd N --expect-serial <16 hex digits> "
	      "--expect-sectors <decimal> [--go-fd M] [--debug]\n",
	      stderr);
	return VOLMARK_EXIT_USAGE;
}

int volmark_main(int argc, char **argv, bool test_opts)
{
	volmark_args a;

	if (volmark_parse_args(argc, argv, test_opts, &a) != VOLMARK_EXIT_OK)
		return usage();
	/* A closed reader of `w` must not kill the process; progress() sees the error instead. */
	signal(SIGPIPE, SIG_IGN);
	if (!a.no_alarm) {
		signal(SIGALRM, on_alarm);
		alarm(NTFSMAC_VOLMARK_ALARM_S);
	}
	return volmark_run(&a);
}
