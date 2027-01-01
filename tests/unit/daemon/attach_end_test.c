/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-ATE-01, 02 (T-M7-87): what follows from each end of an attach without a mount
 * (ntfsmac_attach_end_of(), which attach_refuse() and attach_fail() in main.c call): the notice, and
 * whether the claim of the disk may end. One row for each end, in the order of attach_run().
 */
#include "attach_rules.h"
#include "check.h"
#include "report.h"
#include "reason_text.h"

#define NO NTFSMAC_ATTACH_NOTICE_NONE
#define REASON NTFSMAC_ATTACH_NOTICE_REASON
#define STATE NTFSMAC_ATTACH_NOTICE_STATE
#define STRAY NTFSMAC_ATTACH_NOTICE_STRAY

static const struct end_row {
	const char *end;
	ntfsmac_vol_reason why;
	bool held, stray;
	ntfsmac_attach_notice notice;
	bool device_free;
} rows[] = {
	/* before the session: attach_refuse() */
	{"the daemon stops: at the start, while the disk is described, in the wait for the name, before the session, "
	 "or on the journal queue", NTFSMAC_VREASON_STOPPING, false, false, NO, true},
	{"the mount of the last session is still there", NTFSMAC_VREASON_UNMOUNT, true, false, NO, false},
	{"the same, and the daemon stops", NTFSMAC_VREASON_STOPPING, true, false, NO, false},
	{"a volmark that could not be reaped: at the start, or on the journal queue", NTFSMAC_VREASON_SPAWN, true, false,
	 REASON, false},
	{"no memory, another driver's mount, the device cannot be opened, read or described",
	 NTFSMAC_VREASON_PROBE_FAILED, false, false, NO, true},
	{"macOS refused the daemon the disk", NTFSMAC_VREASON_DISK_ACCESS, false, false, REASON, true},
	{"nobody at the console, or somebody else than at the start", NTFSMAC_VREASON_NO_CONSOLE_USER, false, false, NO,
	 true},
	{"not NTFS, by the kind or by the probe", NTFSMAC_VREASON_NOT_NTFS, false, false, NO, true},
	{"the policy refused, or could not decide", NTFSMAC_VREASON_POLICY_REFUSED, false, false, STATE, true},
	{"no mount point: the name is busy, or it cannot be made", NTFSMAC_VREASON_MOUNT_POINT, false, false, REASON, true},
	{"the pre-flight: macFUSE", NTFSMAC_VREASON_MACFUSE, false, false, REASON, true},
	{"the pre-flight: libfuse; no baseline of the mounts; no session channel", NTFSMAC_VREASON_SPAWN, false, false,
	 REASON, true},
	{"the worker vector is refused", NTFSMAC_VREASON_ARGV_REJECTED, false, false, REASON, true},
	{"the session is refused: the disk changed", NTFSMAC_VREASON_BINDING, false, false, REASON, true},
	{"the session is refused, and its volmark could not be reaped", NTFSMAC_VREASON_SPAWN, true, false, REASON, false},
	/* after the session began: attach_fail(); `held` is what its clean-up found */
	{"the daemon stops before the worker's start", NTFSMAC_VREASON_STOPPING, false, false, NO, true},
	{"the daemon stops before the second start, and a stray mount was found", NTFSMAC_VREASON_STOPPING, false, true,
	 STRAY, true},
	{"a mount is at the mount point", NTFSMAC_VREASON_MOUNT_POINT, false, false, REASON, true},
	{"the worker did not start, or ended before the mount, or its mount went", NTFSMAC_VREASON_SPAWN, false, false,
	 REASON, true},
	{"the same, and the device is still held", NTFSMAC_VREASON_SPAWN, true, false, REASON, false},
	{"the same, and a stray mount was found", NTFSMAC_VREASON_SPAWN, false, true, STRAY, true},
	{"the mount did not appear in time", NTFSMAC_VREASON_MOUNT_TIMEOUT, false, false, REASON, true},
	{"the mount point has the mount of another volume's worker", NTFSMAC_VREASON_STRAY_MOUNT, false, false, REASON, true},
	{"a second mount is at the mount point", NTFSMAC_VREASON_STRAY_MOUNT, false, true, STRAY, true},
	{"a read-only decision gave a writable mount", NTFSMAC_VREASON_MODE_MISMATCH, false, false, REASON, true},
};

/* U-DMN-ATE-01 */
static void test_rows(void)
{
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		ntfsmac_attach_end e = ntfsmac_attach_end_of(rows[i].why, rows[i].held, rows[i].stray);

		if (e.notice != rows[i].notice || e.device_free != rows[i].device_free) {
			fprintf(stderr, "FAIL end \"%s\": notice %d (want %d), device free %d (want %d)\n", rows[i].end,
				(int)e.notice, (int)rows[i].notice, e.device_free, rows[i].device_free);
			g_failures++;
		}
	}
}

/* U-DMN-ATE-02: a reason that is told has a text, and a new reason is not silent by accident. */
static void test_told(void)
{
	int r;

	for (r = NTFSMAC_VREASON_NONE + 1; r < NTFSMAC_VREASON_COUNT_; r++) {
		ntfsmac_vol_reason why = (ntfsmac_vol_reason)r;
		const char *text = ntfsmac_report_reason_text(ntfsmac_report_vreason_token(why));
		bool silent = why == NTFSMAC_VREASON_STOPPING || why == NTFSMAC_VREASON_UNMOUNT ||
			      why == NTFSMAC_VREASON_PROBE_FAILED || why == NTFSMAC_VREASON_NOT_NTFS ||
			      why == NTFSMAC_VREASON_NO_CONSOLE_USER;

		CHECK_EQ_INT(ntfsmac_attach_end_of(why, false, false).notice == NO, silent);
		CHECK(text[0] != '\0');
	}
}

int main(void)
{
	test_rows();
	test_told();
	if (g_failures != 0) {
		fprintf(stderr, "attach_end_test: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("attach_end_test: OK\n");
	return 0;
}
