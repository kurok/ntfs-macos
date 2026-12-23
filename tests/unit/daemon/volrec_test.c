/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-REC-01..02 (T-M7-16): the part of a volume record that describes one disk (volrec.c).
 * Disk A is probed and goes; disk B appears under the same BSD name and its attach stops before
 * the probe. `status` for the name must show nothing of A, a record without a verdict is never
 * reported clean, and B is a candidate that accepts a mount whatever A was.
 * U-DMN-REC-03 (T-M7-27): what the record keeps of its mount point after a teardown.
 * U-DMN-REC-04 (T-M7-81): the reason codes known of the attached disk.
 * U-DMN-REC-05, 06 (T-M7-88, T-M7-89): the notice and the last event of a teardown.
 */
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "internal.h"
#include "ntfsmac/ctl_proto.h"
#include "report.h"

#define SERIAL_A 0x1122334455667788ull

static void verdict_of_a(ntfsmac_probe_verdict *pv)
{
	memset(pv, 0, sizeof *pv);
	ntfsmac_probe_verdict_unknown(pv);
	pv->is_ntfs = true;
	pv->serial = SERIAL_A;
	pv->total_sectors = 131071;
	pv->state = NTFSMAC_PROBE_STATE_NAMES_NOT_NFC;
	pv->reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_NOT_NFC);
	pv->volume_flags = NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_DIRTY);
	pv->nonnfc_count = 1;
	pv->nonnfc_path_count = 1;
	snprintf(pv->nonnfc_paths[0], sizeof pv->nonnfc_paths[0], "/secret-of-disk-a");
}

/* The status reply the daemon builds from a record (main.c op_status): the verdict or none. */
static size_t status_of(const ntfsmac_volume *sm, const ntfsmac_volrec *r, char *buf, size_t cap)
{
	ntfsmac_report_vol rv = {"disk4s1", "", ntfsmac_vol_state_name(sm->state), "none", "", ""};

	return ntfsmac_report_status_ex(&rv, ntfsmac_volrec_verdict(r), NULL, false, 0, false, buf, cap);
}

/* U-DMN-REC-01: A probed and gone, B under the same name before its probe: nothing of A. */
static void test_name_reuse(void)
{
	static char buf[NTFSMAC_CTL_REPLY_MAX];
	static ntfsmac_probe_verdict pv;
	ntfsmac_volume sm;
	ntfsmac_volrec r;
	ntfsmac_vol_event_arg arg;

	memset(&r, 0, sizeof r);
	CHECK(ntfsmac_volrec_verdict(&r) == NULL);
	ntfsmac_volume_init(&sm);

	/* disk A: probed, refused, the verdict kept */
	verdict_of_a(&pv);
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_START, NULL), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_PROBE_DONE, NULL), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	memset(&arg, 0, sizeof arg);
	arg.reason = NTFSMAC_VREASON_POLICY_REFUSED;
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_REFUSED, &arg), NTFSMAC_VRES_OK);
	CHECK(status_of(&sm, &r, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "0x1122334455667788") != NULL);
	CHECK(strstr(buf, "secret-of-disk-a") != NULL);
	/* the stored copy is a copy: changing the caller's verdict does not change it */
	pv.serial = 1;
	CHECK(ntfsmac_volrec_verdict(&r) != NULL && ntfsmac_volrec_verdict(&r)->serial == SERIAL_A);

	/* A goes; disk B appears under the same name (registry.c vol_reset_for_appearance) */
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_DISK_GONE, NULL), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(sm.state, NTFSMAC_VOL_GONE);
	ntfsmac_volrec_reset(&r);
	ntfsmac_volume_init(&sm);
	/* B's attach stops before the probe (no console user, the open fails, an unmount fails) */
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_START, NULL), NTFSMAC_VRES_OK);
	memset(&arg, 0, sizeof arg);
	arg.reason = NTFSMAC_VREASON_PROBE_FAILED;
	CHECK_EQ_INT(ntfsmac_volume_apply(&sm, NTFSMAC_VEV_PROBE_FAILED, &arg), NTFSMAC_VRES_OK);

	CHECK(ntfsmac_volrec_verdict(&r) == NULL);
	CHECK(status_of(&sm, &r, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "\"probe\"") == NULL);       /* no verdict member at all */
	CHECK(strstr(buf, "1122334455667788") == NULL); /* not A's serial */
	CHECK(strstr(buf, "secret-of-disk-a") == NULL); /* not A's paths */
	CHECK(strstr(buf, "DIRTY") == NULL);            /* not A's flags */
	CHECK(strstr(buf, "clean") == NULL);            /* never reported clean */
	CHECK(strstr(buf, "\"journal\"") == NULL);
	/* B is a candidate that a `mount` request may retry */
	CHECK(ntfsmac_volume_accepts_mount(&sm));
}

/* U-DMN-REC-02: the helpers refuse NULL and keep working after a reset. */
static void test_helpers(void)
{
	static ntfsmac_probe_verdict pv;
	ntfsmac_volrec r;

	memset(&r, 0, sizeof r);
	verdict_of_a(&pv);
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(NULL, &pv), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, NULL), NTFSMAC_DMN_E_INVAL);
	CHECK(ntfsmac_volrec_verdict(NULL) == NULL);
	ntfsmac_volrec_reset(NULL);
	ntfsmac_volrec_reset(&r); /* nothing stored: fine */
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK); /* replaces, no leak */
	ntfsmac_volrec_reset(&r);
	CHECK(ntfsmac_volrec_verdict(&r) == NULL);
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	ntfsmac_volrec_reset(&r);
}

/*
 * U-DMN-REC-03 (T-M7-27): the record keeps its mount point (and the mount's identity) while the
 * mount is still present after the teardown or a failed start, and forgets it once it is gone.
 */
static void test_keep_mount(void)
{
	CHECK(ntfsmac_volrec_keep_mount(true));
	CHECK(!ntfsmac_volrec_keep_mount(false));
}

/*
 * U-DMN-KEEP-02 (T-M7-67): a look at a mount table that could not be read (-1) is no proof that
 * the mount is gone. The record keeps its mount point after such a look, and after a forced unmount
 * whose last look could not read the table either; only a look that read the table and did not find
 * the mount lets the record forget it. Before T-M7-67 -1 counted as "gone" (mount_present()).
 */
static void test_keep_after_look(void)
{
	CHECK(ntfsmac_volrec_may_be_mounted(1));
	CHECK(ntfsmac_volrec_may_be_mounted(-1));
	CHECK(!ntfsmac_volrec_may_be_mounted(0));
	/* the look said "gone": nothing to keep, whatever `after` holds (no forced unmount was made) */
	CHECK(!ntfsmac_volrec_keep_after_look(0, 0));
	CHECK(!ntfsmac_volrec_keep_after_look(0, 1));
	CHECK(!ntfsmac_volrec_keep_after_look(0, -1));
	/* listed: kept unless the forced unmount's last look read the table without it */
	CHECK(ntfsmac_volrec_keep_after_look(1, 1));
	CHECK(ntfsmac_volrec_keep_after_look(1, -1));
	CHECK(!ntfsmac_volrec_keep_after_look(1, 0));
	/* unreadable table: kept (the finding), unless a later look read the table without the mount */
	CHECK(ntfsmac_volrec_keep_after_look(-1, -1));
	CHECK(ntfsmac_volrec_keep_after_look(-1, 1));
	CHECK(!ntfsmac_volrec_keep_after_look(-1, 0));
	/* and the kept record goes through the T-M7-27 rule as a mount still there */
	CHECK(ntfsmac_volrec_keep_mount(ntfsmac_volrec_keep_after_look(-1, -1)));
}

/* T-M7-138: which mount at a kept mount point is the volume's own, before and after its mount left the table. */
static void test_own_mount(void)
{
	/* it never left: the path decides, also without an identity */
	CHECK(ntfsmac_volrec_own_mount(false, true, 7, 7, false));
	CHECK(ntfsmac_volrec_own_mount(false, true, 7, 8, true));
	CHECK(ntfsmac_volrec_own_mount(false, false, 0, 8, true));
	/* it left and is listed again: the same mount */
	CHECK(ntfsmac_volrec_own_mount(true, true, 7, 7, false));
	CHECK(ntfsmac_volrec_own_mount(true, false, 0, 7, false));
	/* another mount at the path: never taken, and so never unmounted */
	CHECK(!ntfsmac_volrec_own_mount(true, true, 7, 8, false));
	CHECK(!ntfsmac_volrec_own_mount(true, true, 7, 8, true));
	CHECK(!ntfsmac_volrec_own_mount(true, true, 7, 7, true)); /* the f_fsid is used again */
	CHECK(!ntfsmac_volrec_own_mount(true, false, 0, 8, true));
}

/*
 * U-DMN-REC-04 (T-M7-81): the codes that are known of an attached disk. A walk that ran out of time
 * takes nothing back; every other verdict stands alone; the next disk starts without any.
 */
static void test_known_codes(void)
{
	const uint32_t late = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	const uint32_t dirty = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_FLAG_DIRTY);
	const uint32_t failed = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_CHECK_FAILED);
	static ntfsmac_probe_verdict pv;
	ntfsmac_volrec r;

	memset(&r, 0, sizeof r);
	verdict_of_a(&pv);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(NULL, dirty), 0);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), 0);
	pv.reason_codes = dirty | failed;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), dirty | failed);
	/* `ntfsmac mount` probes again, slower: the stored verdict is the new one, the codes stay */
	pv.reason_codes = dirty | late;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_volrec_verdict(&r)->reason_codes, dirty | late);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), dirty | late | failed);
	/* a complete probe: only what it found */
	pv.reason_codes = dirty;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, &pv), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), dirty);
	/* the probe of a repair adds, and does not become the stored verdict */
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, dirty | failed), dirty | failed);
	CHECK_EQ_INT(ntfsmac_volrec_verdict(&r)->reason_codes, dirty);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, late), dirty | failed | late);
	/* the disk goes; a refused argument changes nothing */
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r, NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), dirty | failed | late);
	ntfsmac_volrec_reset(&r);
	CHECK_EQ_INT(ntfsmac_volrec_add_codes(&r, 0), 0);
}

#define CUT                                                                                                     \
	"The dirty marker could not be cleared. If the volume does not mount, run ntfsmac repair --sync-mirror " \
	"or Windows chkdsk."
#define HELD "A program still had the drive open; see the log."
#define NOT_CLEARED "The dirty marker could not be cleared."

/*
 * U-DMN-REC-05: what the user is told at the end of a session: each input alone, then the order between
 * two of them. The texts are the ones the user has always got.
 */
static void test_teardown_notice(void)
{
	enum { STRAY = 1, UNSETTLED = 2, CUT_CLEAR = 4, DEV_HELD = 8, ERR_TOLD = 16, UNCHECKED = 32, GONE = 64 };
	static const struct {
		unsigned set;
		ntfsmac_session_report report;
		bool post;
		ntfsmac_notify_kind kind;
		const char *reason;
	} rows[] = {
		/* the report alone */
		{0, NTFSMAC_SREPORT_RO_CLOSED, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{0, NTFSMAC_SREPORT_CLEAN, true, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, NULL},
		{0, NTFSMAC_SREPORT_CLEAN_NO_FLUSH, true, NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM, NULL},
		{0, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{0, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NOT_CLEARED},
		/* one input with it */
		{STRAY, NTFSMAC_SREPORT_RO_CLOSED, true, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL},
		{STRAY, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL},
		{UNCHECKED, NTFSMAC_SREPORT_RO_CLOSED, true, NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, NULL},
		{UNCHECKED, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, NULL},
		{UNSETTLED, NTFSMAC_SREPORT_RO_CLOSED, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{UNSETTLED, NTFSMAC_SREPORT_UNCLEAN, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{CUT_CLEAR, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, CUT},
		{DEV_HELD, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, HELD},
		{DEV_HELD, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, HELD},
		{DEV_HELD, NTFSMAC_SREPORT_RO_CLOSED, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{ERR_TOLD, NTFSMAC_SREPORT_UNCLEAN, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{ERR_TOLD, NTFSMAC_SREPORT_CLEAR_FAILED, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{ERR_TOLD, NTFSMAC_SREPORT_CLEAN, true, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, NULL},
		/* T-M7-151: the entry is gone although its removal failed: not "will be read-only next time" */
		{GONE, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_END_NOT_SAVED, NULL},
		{GONE | DEV_HELD, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, HELD},
		/* the order: stray, not checked, not settled, the cut clean-up, the holder, the write error */
		{STRAY | UNCHECKED, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL},
		{UNCHECKED | UNSETTLED, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, NULL},
		{UNCHECKED | CUT_CLEAR, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, NULL},
		{UNCHECKED | DEV_HELD, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, NULL},
		{STRAY | UNSETTLED, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL},
		{STRAY | CUT_CLEAR, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL},
		{UNSETTLED | CUT_CLEAR, NTFSMAC_SREPORT_CLEAR_FAILED, false, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL},
		{CUT_CLEAR | DEV_HELD, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, CUT},
		{CUT_CLEAR | ERR_TOLD, NTFSMAC_SREPORT_CLEAR_FAILED, true, NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, CUT},
		{CUT_CLEAR, NTFSMAC_SREPORT_RO_CLOSED, true, NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, CUT},
		{DEV_HELD | ERR_TOLD, NTFSMAC_SREPORT_UNCLEAN, true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, HELD},
	};
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		ntfsmac_teardown_facts f;
		ntfsmac_teardown_note n;

		f.stray = (rows[i].set & STRAY) != 0;
		f.unchecked = (rows[i].set & UNCHECKED) != 0;
		f.settled = (rows[i].set & UNSETTLED) == 0;
		f.clear_interrupted = (rows[i].set & CUT_CLEAR) != 0;
		f.device_held = (rows[i].set & DEV_HELD) != 0;
		f.write_error_told = (rows[i].set & ERR_TOLD) != 0;
		f.entry_gone = (rows[i].set & GONE) != 0;
		f.report = rows[i].report;
		n = ntfsmac_teardown_notice(&f);
		if (n.post != rows[i].post ||
		    (n.post && (n.kind != rows[i].kind || (n.reason == NULL) != (rows[i].reason == NULL) ||
				(n.reason != NULL && strcmp(n.reason, rows[i].reason) != 0)))) {
			fprintf(stderr, "FAIL notice row %zu: post %d, kind %d, \"%s\"\n", i, n.post, (int)n.kind,
				n.reason != NULL ? n.reason : "");
			g_failures++;
		}
	}
}

/* U-DMN-EJ-06 (T-M7-98): the end of a session after which its disk may be ejected: each condition alone. */
static void test_teardown_eject_clean(void)
{
	static const struct {
		const char *what;
		ntfsmac_teardown_facts f; /* stray, unchecked, settled, clear cut, device held, write error, entry gone, report */
		bool by_force, killed;
		int exit_status;
		bool clean;
	} rows[] = {
		{"clean", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_CLEAN}, 0, 0, 0, true},
		{"no flush", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_CLEAN_NO_FLUSH}, 0, 0, 0, true},
		{"read-only", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, true},
		{"unclean", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_UNCLEAN}, 0, 0, 0, false},
		{"marker left", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_CLEAR_FAILED}, 0, 0, 0, false},
		/* read-only from here: its report never says no */
		{"stray", {1, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"unchecked", {0, 1, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"not settled", {0, 0, 0, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"clear cut", {0, 0, 1, 1, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"device held", {0, 0, 1, 0, 1, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"write error", {0, 0, 1, 0, 0, 1, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 0, false},
		{"by force", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 1, 0, 0, false},
		{"killed", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 1, 0, false},
		{"exit 1", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, 1, false},
		{"no exit", {0, 0, 1, 0, 0, 0, 0, NTFSMAC_SREPORT_RO_CLOSED}, 0, 0, -1, false},
	};
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		bool clean = ntfsmac_teardown_eject_clean(&rows[i].f, rows[i].by_force, rows[i].killed,
							  rows[i].exit_status);

		CHECK_EQ_INT(clean, rows[i].clean);
		if (clean != rows[i].clean)
			fprintf(stderr, "  in row \"%s\"\n", rows[i].what);
	}
}

/*
 * U-DMN-REC-06: the last event: a stray mount, mounts that could not be checked, a mount that is still there,
 * then "unmounted".
 */
static void test_teardown_event(void)
{
	int i;

	for (i = 0; i < 8; i++) {
		bool stray = (i & 1) != 0, unchecked = (i & 2) != 0, mounted = (i & 4) != 0;
		ntfsmac_teardown_end e = ntfsmac_teardown_event(stray, unchecked, mounted);

		CHECK_EQ_INT(e.ev, i == 0 ? NTFSMAC_VEV_UNMOUNTED : NTFSMAC_VEV_UNMOUNT_FAILED);
		CHECK_EQ_INT(e.reason, stray ? NTFSMAC_VREASON_STRAY_MOUNT
				       : unchecked ? NTFSMAC_VREASON_MOUNTS_UNCHECKED
				       : mounted ? NTFSMAC_VREASON_UNMOUNT
						 : NTFSMAC_VREASON_NONE);
	}
}

int main(void)
{
	test_teardown_notice();
	test_teardown_event();
	test_teardown_eject_clean();
	test_known_codes();
	test_name_reuse();
	test_helpers();
	test_keep_mount();
	test_keep_after_look();
	test_own_mount();
	if (g_failures != 0) {
		fprintf(stderr, "volrec_test: %d failure(s)\n", g_failures);
		return 1;
	}
	printf("volrec_test: OK\n");
	return 0;
}
