/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-REC-01..02 (T-M7-16): the part of a volume record that describes one disk (volrec.c).
 * Disk A is probed and goes; disk B appears under the same BSD name and its attach stops before
 * the probe. `status` for the name must show nothing of A, a record without a verdict is never
 * reported clean, and B is a candidate that accepts a mount whatever A was.
 * U-DMN-REC-03 (T-M7-27): what the record keeps of its mount point after a teardown.
 * U-DMN-REC-04 (T-M7-81): the reason codes known of the attached disk.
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

	return ntfsmac_report_status(&rv, ntfsmac_volrec_verdict(r), NULL, buf, cap);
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

	/* A goes; disk B appears under the same name (main.c vol_reset_for_appearance) */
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

int main(void)
{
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
