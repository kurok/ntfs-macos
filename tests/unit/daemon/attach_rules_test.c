/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-ATR-01..04 (T-M7-86, T-M7-162): the decisions of an attach (attach_rules.c), which attach_run() in
 * main.c calls: the one retry of the worker start, the reason word of a read-only mount, and the
 * reason of a failed start.
 */
#include <errno.h>

#include <string.h>

#include "attach_rules.h"
#include "check.h"

#define CHECK_STR(got, want)                                                                    \
	do {                                                                                    \
		const char *g_ = (got), *w_ = (want);                                           \
		if (strcmp(g_, w_) != 0) {                                                      \
			fprintf(stderr, "FAIL %s:%d: %s is \"%s\", not \"%s\"\n", __FILE__,     \
				__LINE__, #got, g_, w_);                                        \
			g_failures++;                                                           \
		}                                                                               \
	} while (0)

/* The ways in which one fact can say "no", in the order of the looks. */
enum {
	NO_EXIT21, NO_STOPPING, NO_CHANNEL, NO_S_RW, NO_S_RO, NO_E, NO_W, NO_U, NO_PROTOCOL, NO_MOUNTED,
	NO_MOUNT_UNKNOWN, NO_DEVICE, NO_TABLE, NO_STRAY, NO_COUNT_
};

/* Every fact as it must be for a retry, but `no` (NO_COUNT_: all good); *look: the look that finds it. */
static ntfsmac_retry_facts facts_but(int no, ntfsmac_retry_look *look)
{
	ntfsmac_retry_facts f;

	memset(&f, 0, sizeof f);
	f.exit_refused = no != NO_EXIT21;
	f.stopping = no == NO_STOPPING;
	f.channel_read = no != NO_CHANNEL;
	f.channel_flags = NTFSMAC_EW_EOF; /* the pipe of a worker that ended */
	f.channel_flags |= no == NO_S_RW	? NTFSMAC_EW_SAW_S_RW
			   : no == NO_S_RO	? NTFSMAC_EW_SAW_S_RO
			   : no == NO_E		? NTFSMAC_EW_SAW_E
			   : no == NO_W		? NTFSMAC_EW_SAW_W
			   : no == NO_U		? NTFSMAC_EW_SAW_U
			   : no == NO_PROTOCOL	? NTFSMAC_EW_PROTOCOL_ERROR
						: 0u;
	f.mount_seen = no == NO_MOUNTED ? 1 : no == NO_MOUNT_UNKNOWN ? -1 : 0;
	f.device_ok = no != NO_DEVICE;
	f.table_judged = no != NO_TABLE;
	f.stray = no == NO_STRAY;
	*look = no == NO_EXIT21		  ? NTFSMAC_RETRY_LOOK_EXIT
		: no == NO_STOPPING	  ? NTFSMAC_RETRY_LOOK_STOP
		: no <= NO_PROTOCOL	  ? NTFSMAC_RETRY_LOOK_CHANNEL
		: no <= NO_MOUNT_UNKNOWN  ? NTFSMAC_RETRY_LOOK_MOUNT
		: no == NO_DEVICE	  ? NTFSMAC_RETRY_LOOK_DEVICE
					  : NTFSMAC_RETRY_LOOK_TABLE;
	return f;
}

/* U-DMN-ATR-01: one case for each fact, all the others good, asked after every look. */
static void test_retry(void)
{
	ntfsmac_retry_facts f;
	ntfsmac_retry_look look;
	int no, l;

	for (no = 0; no < NO_COUNT_; no++) {
		f = facts_but(no, &look);
		for (l = NTFSMAC_RETRY_LOOK_EXIT; l <= NTFSMAC_RETRY_LOOK_TABLE; l++) {
			/* the look that finds it ends the looks, the ones before it do not */
			bool want = l < (int)look;

			if (ntfsmac_attach_retry_ok(&f, (ntfsmac_retry_look)l) != want) {
				fprintf(stderr, "FAIL retry: case %d after look %d: not %s\n", no, l,
					want ? "yes" : "no");
				g_failures++;
			}
		}
	}
	f = facts_but(NO_COUNT_, &look);
	CHECK(ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_TABLE));
	f.channel_flags = 0; /* an open channel without a record is as good as one at its end */
	CHECK(ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_TABLE));
	memset(&f, 0, sizeof f); /* nothing known: "no" at the first look */
	CHECK(!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_EXIT));
}

/* U-DMN-ATR-02: the five sources, each alone and each pair of them. */
enum { SRC_NOTE = 1, SRC_EVIDENCE = 2, SRC_SERIAL = 4, SRC_SESSION = 8, SRC_ENGINE = 16, SRC_ALL = 31 };

static const char *ro_token(unsigned src)
{
	ntfsmac_session_decision d;

	memset(&d, 0, sizeof d);
	if (src & SRC_NOTE)
		d.policy.note = NTFSMAC_POLICY_NOTE_DIRTY_FLAG_JOURNAL; /* one the entry produces: SERIAL needs it */
	d.evidence_removed = (src & SRC_EVIDENCE) != 0;
	d.serial_live = (src & SRC_SERIAL) != 0;
	return ntfsmac_attach_ro_token(&d, src & SRC_SESSION ? NTFSMAC_SREASON_MARKER_FAILED : NTFSMAC_SREASON_NONE,
				       (src & SRC_ENGINE) != 0);
}

static void test_ro_token(void)
{
	static const struct {
		unsigned src;
		const char *want;
	} rows[] = {
		{0, ""},
		{SRC_NOTE, "dirty_flag_journal"},
		{SRC_EVIDENCE, "external_check"},
		{SRC_SESSION, "marker_failed"},
		{SRC_ENGINE, "engine_ro"},
		{SRC_NOTE | SRC_EVIDENCE, "external_check"},
		{SRC_NOTE | SRC_SERIAL, "same_serial"},
		{SRC_NOTE | SRC_SESSION, "marker_failed"},
		{SRC_NOTE | SRC_ENGINE, "engine_ro"},
		{SRC_NOTE | SRC_EVIDENCE | SRC_SERIAL, "same_serial"}, /* SERIAL needs a note of the entry */
		{SRC_EVIDENCE | SRC_SESSION, "marker_failed"},
		{SRC_EVIDENCE | SRC_ENGINE, "engine_ro"},
		{SRC_NOTE | SRC_SERIAL | SRC_SESSION, "marker_failed"},
		{SRC_NOTE | SRC_SERIAL | SRC_ENGINE, "engine_ro"},
		{SRC_SESSION | SRC_ENGINE, "engine_ro"},
		{SRC_ALL, "engine_ro"},
		{SRC_ALL & ~SRC_ENGINE, "marker_failed"},
	};
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		const char *got = ro_token(rows[i].src);

		if (strcmp(got, rows[i].want) != 0) {
			fprintf(stderr, "FAIL ro reason: sources 0x%x give \"%s\", not \"%s\"\n", rows[i].src, got,
				rows[i].want);
			g_failures++;
		}
	}
	/* the words of the other reasons of the session's begin */
	{
		ntfsmac_session_decision d;

		memset(&d, 0, sizeof d);
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_OTHER_DRIVER, false), "other_driver");
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_JOURNAL, false), "journal");
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_BINDING, false), "session_binding");
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_MARKER_INTERRUPTED, false), "marker_interrupted");
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_BINDING_AFTER_MARK, false), "binding_after_mark");
		d.policy.note = NTFSMAC_POLICY_NOTE_MODE_RO_REQUESTED;
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_NONE, false), "ro_requested");
		/* a request for ro is not a note of the entry: the live session of its serial is no reason */
		d.serial_live = true;
		CHECK_STR(ntfsmac_attach_ro_token(&d, NTFSMAC_SREASON_NONE, false), "ro_requested");
	}
}

/* U-DMN-ATR-04 (T-M7-162): only EPERM is the privacy protection of macOS. */
static void test_open_reason(void)
{
	static const int other[] = {0, EIO, EBUSY, EACCES, ENOENT, ENXIO, EINVAL};
	size_t i;

	CHECK_EQ_INT(ntfsmac_attach_open_reason(EPERM), NTFSMAC_VREASON_DISK_ACCESS);
	for (i = 0; i < sizeof other / sizeof other[0]; i++)
		CHECK_EQ_INT(ntfsmac_attach_open_reason(other[i]), NTFSMAC_VREASON_PROBE_FAILED);
}

/* U-DMN-ATR-03: every status, without and with a mount of another worker at the mount point. */
static void test_fail_reason(void)
{
	static const struct {
		ntfsmac_dmn_status st;
		ntfsmac_vol_reason want;
	} rows[] = {
		{NTFSMAC_DMN_E_NOTIMPL, NTFSMAC_VREASON_SPAWN},
		{NTFSMAC_DMN_E_INVAL, NTFSMAC_VREASON_SPAWN},
		{NTFSMAC_DMN_E_STATE, NTFSMAC_VREASON_SPAWN},
		{NTFSMAC_DMN_E_BUSY, NTFSMAC_VREASON_SPAWN},
		{NTFSMAC_DMN_E_IO, NTFSMAC_VREASON_SPAWN},
		{NTFSMAC_DMN_E_TIMEOUT, NTFSMAC_VREASON_MOUNT_TIMEOUT},
		{NTFSMAC_DMN_E_DENIED, NTFSMAC_VREASON_ARGV_REJECTED},
		{NTFSMAC_DMN_E_RANGE, NTFSMAC_VREASON_SPAWN},
	};
	size_t i;

	CHECK_EQ_INT(sizeof rows / sizeof rows[0], NTFSMAC_DMN_E_RANGE); /* every status but OK */
	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		CHECK_EQ_INT(ntfsmac_attach_fail_reason(rows[i].st, false), rows[i].want);
		CHECK_EQ_INT(ntfsmac_attach_fail_reason(rows[i].st, true), NTFSMAC_VREASON_STRAY_MOUNT);
	}
}

int main(void)
{
	test_retry();
	test_ro_token();
	test_fail_reason();
	test_open_reason();
	if (g_failures != 0) {
		fprintf(stderr, "attach_rules_test: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("attach_rules_test: OK\n");
	return 0;
}
