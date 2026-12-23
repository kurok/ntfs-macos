/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_PROBE_CORE_H
#define NTFSMAC_PROBE_CORE_H

/*
 * ntfsmac-probe engine (docs/ARCHITECTURE.md section 3.1). Reads one device
 * descriptor, never writes to it, and fills a verdict. The command line is in
 * cli.c, the JSON form in json.c.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ntfsmac/probe.h"
#include "ntfsmac/time_limits.h"

/* Exit statuses of the command (section 3.1). */
#define NTFSMAC_PROBE_EXIT_OK 0
#define NTFSMAC_PROBE_EXIT_USAGE 2
#define NTFSMAC_PROBE_EXIT_IO 3
#define NTFSMAC_PROBE_EXIT_INTERNAL 4

/*
 * The daemon kills a probe after 20 s (section 3.1 exit 4). The name scan
 * (checks 5 and 5a) stops at this budget and reports `unknown`, so a slow volume
 * costs the verdict, not the process. The order is: the scan, the alarm of the probe
 * (cli.c), the kill by the daemon; time_limits.h checks the last two.
 */
#define NTFSMAC_PROBE_DEFAULT_SCAN_BUDGET_MS 15000
_Static_assert(NTFSMAC_PROBE_DEFAULT_SCAN_BUDGET_MS < NTFSMAC_PROBE_ALARM_S * 1000u,
	       "the name scan must end before the alarm of the probe");

typedef struct ntfsmac_probe_opts {
	/* Time budget of the name scan in milliseconds; negative: the default.
	 * 0 means "already spent" (test-only: the scan cannot finish). */
	int64_t scan_budget_ms;
	/* Send libntfs-3g's log to stderr (the command's --debug). */
	bool debug;
	/* CLOCK_MONOTONIC milliseconds at the start of main(), or negative if unknown. The default
	 * scan budget is what remains of NTFSMAC_PROBE_DEFAULT_SCAN_BUDGET_MS since then, so the
	 * boot sector, the mount, the mirror rule, the log and the walk share one deadline. */
	int64_t start_ms;
	/* Test build only (probe_test --read-delay-us, T-M7-39): sleep this many microseconds
	 * before each libntfs-3g read (op_pread in devio.c) that does not start where the previous
	 * one ended, as a disk seek would; the probe's own boot-sector and mirror reads are not
	 * delayed. Always 0 in ntfsmac-probe and in a build without NTFSMAC_TEST_SEAMS. */
	uint32_t read_delay_us;
	/* Test build only (probe_test --read-error-at N, T-M7-61): a libntfs-3g read (op_pread) whose
	 * range holds byte N fails with EIO, as a bad sector would. Stored as N + 1; 0 means none,
	 * always in ntfsmac-probe and in a build without NTFSMAC_TEST_SEAMS. */
	uint64_t read_error_at;
} ntfsmac_probe_opts;

/* CLOCK_MONOTONIC in milliseconds (0 if the clock fails). */
int64_t ntfsmac_probe_now_ms(void);

/*
 * Run checks 1 to 6 on descriptor `fd`. Returns NTFSMAC_PROBE_EXIT_OK with *v
 * filled (a valid schema-1 verdict that passes the cross-field rules),
 * NTFSMAC_PROBE_EXIT_IO if the descriptor cannot be used or the boot sector
 * cannot be read, or NTFSMAC_PROBE_EXIT_INTERNAL.
 */
int ntfsmac_probe_run(int fd, const ntfsmac_probe_opts *opts, ntfsmac_probe_verdict *v);

/*
 * One JSON object plus a newline, keys in the order of the example in section
 * 3.1. Returns the length written (without NUL), or 0 if cap is too small.
 */
size_t ntfsmac_probe_json(const ntfsmac_probe_verdict *v, char *buf, size_t cap);

/* Command line (cli.c). `test_opts` enables --scan-budget-ms, --no-alarm and, in a build with
 * NTFSMAC_TEST_SEAMS, --read-delay-us. */
int ntfsmac_probe_cli(int argc, char **argv, bool test_opts);

#endif /* NTFSMAC_PROBE_CORE_H */
