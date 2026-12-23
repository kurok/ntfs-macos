/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-PRV-01..11: the privileged operations behind the five checks (src/daemon/ctl_journal.c;
 * ARCHITECTURE.md sections 3.2, 3.4, 3.5, ADR-017). Host test: the fresh probe, the volume
 * registry and the marker write are fakes; the journal is the real library on a temporary
 * directory. Checks 1 to 4 are tested with the dispatcher (tests/unit/ctl).
 *
 *   01 journal_clear refusals, each leaves the entry     05 label and serial confirmation
 *   02 journal_clear accepted, warnings, corrupt entry   06 gate names and reply shape
 *   03 live session on another disk (a clone)            07 repair sync_mirror (T-M4-16)
 *   04 repair --clear-dirty                              08 arguments
 *   09 both repairs after a name walk that ran out of time (T-M7-81)
 *   10 the same, after an earlier probe that found damage
 *   11 both repairs while an attach is probing the disk (T-M7-81)
 *   U-CTL-PRIV-BEGUN (M7-D03): a begun session refuses them whatever the volume's state;
 *   U-CTL-PRIV-HELD-1/2 (M7-F06): a device that may still be held refuses both repair actions;
 *   a repair volmark killed and not reaped is reported to the registry
 *   U-DMN-VMK-01 (T-M7-76): the result table of volmark_table.h for both repair actions, with the
 *   text that the CLI shows for the reply
 *   U-CTL-WIRE-02 (T-M7-105): the replies byte for byte
 */
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "cli.h"
#include "internal.h"
#include "ntfsmac/ctl_proto.h"
#include "volmark_table.h"

#define SERIAL UINT64_C(0x1122334455667788)
#define NOW0 INT64_C(1700000000)

#define CHECK_STR(got, want)                                                                      \
	do {                                                                                      \
		if (strcmp((got), (want)) != 0) {                                                 \
			fprintf(stderr, "FAIL %s:%d: got  %s\n  want %s\n", __FILE__, __LINE__, (got), \
				(want));                                                          \
			g_failures++;                                                             \
		}                                                                                 \
	} while (0)

typedef struct fake {
	bool known;
	ntfsmac_priv_volume vol;
	bool probe_fails;
	ntfsmac_probe_verdict verdict;
	uint64_t live_id;
	ntfsmac_dmn_status clear_status;
	int clear_exit;
	int probes, clears;
	bool swap_on_live, swap_in_clear, swapped;
	ntfsmac_journal *swap_j;
	char clear_bsd[32];
	uint64_t clear_serial;
	/* sync_mirror (T-M4-16) */
	ntfsmac_dmn_status sync_status;
	int sync_exit;
	int syncs;
	bool after_set;               /* the probe after the write returns after_verdict */
	bool after_probe_fails;
	ntfsmac_probe_verdict after_verdict;
	char sync_bsd[32];
	uint64_t sync_serial;
	int64_t later; /* seconds added to the clock */
	/* M7-F06: volmark_held calls */
	int held_calls;
	char held_bsd[32];
	/* T-M7-81: the registry's record of the disk (the real one) and the calls for its codes */
	ntfsmac_volrec rec;
	int known_calls;
	char known_bsd[32];
	bool attach_probes; /* an attach began to probe after the request was accepted, and still does */
} fake;

static bool f_known(void *ctx, const char *bsd, uint32_t fresh, uint32_t *known)
{
	fake *f = ctx;

	f->known_calls++;
	snprintf(f->known_bsd, sizeof f->known_bsd, "%s", bsd);
	*known = ntfsmac_volrec_add_codes(&f->rec, fresh);
	return !f->attach_probes;
}

static void f_held(void *ctx, const char *bsd)
{
	fake *f = ctx;

	f->held_calls++;
	snprintf(f->held_bsd, sizeof f->held_bsd, "%s", bsd);
}

static bool f_volume(void *ctx, const char *bsd, ntfsmac_priv_volume *out)
{
	fake *f = ctx;

	(void)bsd;
	*out = f->vol;
	return f->known;
}

static ntfsmac_dmn_status f_probe(void *ctx, const char *bsd, ntfsmac_probe_verdict *out,
				  ntfsmac_priv_bind *bind)
{
	fake *f = ctx;

	(void)bsd;
	bind->fd = -1;
	f->probes++;
	if (f->syncs > 0 && f->after_probe_fails)
		return NTFSMAC_DMN_E_IO;
	if (f->probe_fails)
		return NTFSMAC_DMN_E_IO;
	*out = f->syncs > 0 && f->after_set ? f->after_verdict : f->verdict;
	return NTFSMAC_DMN_OK;
}

static void swap_entry(fake *f);

static bool f_live(void *ctx, uint64_t id)
{
	fake *f = ctx;

	if (f->swap_on_live)
		swap_entry(f);
	return f->live_id != 0 && f->live_id == id;
}

static void swap_entry(fake *f);

static ntfsmac_dmn_status f_clear(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
				  ntfsmac_priv_bind *bind, int *exit_code)
{
	fake *f = ctx;

	(void)bind;
	if (f->swap_in_clear)
		swap_entry(f);
	f->clears++;
	snprintf(f->clear_bsd, sizeof f->clear_bsd, "%s", bsd);
	f->clear_serial = v->serial;
	*exit_code = f->clear_exit;
	return f->clear_status;
}

static ntfsmac_dmn_status f_sync(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
				 ntfsmac_priv_bind *bind, int *exit_code)
{
	fake *f = ctx;

	(void)bind;
	f->syncs++;
	snprintf(f->sync_bsd, sizeof f->sync_bsd, "%s", bsd);
	f->sync_serial = v->serial;
	*exit_code = f->sync_exit;
	return f->sync_status;
}

/* A new session of the same serial starts: the entry is replaced by one of session 99. */
static void swap_entry(fake *f)
{
	ntfsmac_journal_entry e;

	if (f->swapped)
		return;
	f->swapped = true;
	CHECK_EQ_INT(ntfsmac_journal_remove(f->swap_j, SERIAL, 131072, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR, NOW0 - 500),
		     NTFSMAC_JOURNAL_OK);
	memset(&e, 0, sizeof e);
	e.serial = SERIAL;
	snprintf(e.label, sizeof e.label, "My Disk");
	e.total_sectors = 131072;
	e.session_id = 99;
	e.created = e.updated = NOW0 - 1;
	e.logfile_lsn_at_start = 0x1234;
	e.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	CHECK_EQ_INT(ntfsmac_journal_create(f->swap_j, &e), NTFSMAC_JOURNAL_OK);
}

static int64_t f_now(void *ctx)
{
	return NOW0 + ((fake *)ctx)->later;
}

static char g_dir[160];
static unsigned g_case;

static void rm_tree(const char *dir)
{
	char cmd[400];

	snprintf(cmd, sizeof cmd, "rm -rf '%s'", dir); /* our own temporary directory */
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup of %s failed\n", dir);
}

typedef struct rig {
	fake f;
	ntfsmac_priv_sys sys;
	ntfsmac_priv priv;
	ntfsmac_journal *j;
	char jdir[220];
	char reply[NTFSMAC_CTL_REPLY_MIN * 2];
} rig;

static ntfsmac_probe_verdict clean_verdict(void)
{
	ntfsmac_probe_verdict v;

	memset(&v, 0, sizeof v);
	v.is_ntfs = true;
	v.has_ntfs_version = true;
	v.ntfs_version_major = 3;
	v.ntfs_version_minor = 1;
	v.serial = SERIAL;
	v.total_sectors = 131072;
	v.cluster_size = 4096;
	v.sector_size = 512;
	v.logfile = NTFSMAC_PROBE_LOGFILE_CLEAN;
	v.has_logfile_lsn = true;
	v.logfile_lsn = 0x1234;
	v.hiberfile = NTFSMAC_PROBE_HIBERFILE_ABSENT;
	v.state = NTFSMAC_PROBE_STATE_CLEAN;
	snprintf(v.label, sizeof v.label, "My Disk");
	v.label_len = 7;
	return v;
}

static ntfsmac_probe_verdict dirty_verdict(void)
{
	ntfsmac_probe_verdict v = clean_verdict();

	v.state = NTFSMAC_PROBE_STATE_DIRTY_FLAG;
	v.volume_flags = NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_DIRTY);
	v.reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_FLAG_DIRTY);
	return v;
}

static void rig_init(rig *r)
{
	memset(r, 0, sizeof *r);
	snprintf(r->jdir, sizeof r->jdir, "%s/j%u", g_dir, ++g_case);
	CHECK_EQ_INT(ntfsmac_journal_open(r->jdir, &r->j), NTFSMAC_JOURNAL_OK);
	r->f.known = true;
	r->f.swap_j = r->j;
	r->f.verdict = clean_verdict();
	r->sys.ctx = &r->f;
	r->sys.volume = f_volume;
	r->sys.probe_fresh = f_probe;
	r->sys.session_live = f_live;
	r->sys.clear_dirty = f_clear;
	r->sys.sync_mirror = f_sync;
	r->sys.now = f_now;
	r->sys.volmark_held = f_held;
	r->sys.known_codes = f_known;
	r->priv.sys = &r->sys;
	r->priv.journal = r->j;
}

static void rig_done(rig *r)
{
	ntfsmac_volrec_reset(&r->f.rec);
	ntfsmac_journal_close(r->j);
}

static void make_entry(rig *r, ntfsmac_journal_marker marker, ntfsmac_journal_state state,
		       uint64_t lsn, uint64_t session_id)
{
	ntfsmac_journal_entry e;

	memset(&e, 0, sizeof e);
	e.serial = SERIAL;
	snprintf(e.label, sizeof e.label, "My Disk");
	e.total_sectors = 131072;
	e.session_id = session_id;
	e.created = e.updated = NOW0 - 1000;
	e.logfile_lsn_at_start = lsn;
	e.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	CHECK_EQ_INT(ntfsmac_journal_create(r->j, &e), NTFSMAC_JOURNAL_OK);
	if (marker != NTFSMAC_JOURNAL_MARKER_PENDING || state != NTFSMAC_JOURNAL_STATE_OPEN) {
		e.marker = marker;
		e.state = state;
		CHECK_EQ_INT(ntfsmac_journal_update(r->j, &e), NTFSMAC_JOURNAL_OK);
	}
}

static bool entry_exists(rig *r)
{
	ntfsmac_journal_entry e;

	return ntfsmac_journal_get(r->j, SERIAL, 131072, &e) == NTFSMAC_JOURNAL_OK;
}

static bool has(const rig *r, const char *s)
{
	return strstr(r->reply, s) != NULL;
}

static ntfsmac_ctl_peer peer(void)
{
	ntfsmac_ctl_peer p;

	memset(&p, 0, sizeof p);
	p.uid = 501;
	p.pid = 1234;
	p.admin = true;
	p.console_user = true;
	return p;
}

static ntfsmac_dmn_status jc(rig *r, const char *label, const char *serial)
{
	ntfsmac_ctl_peer p = peer();

	memset(r->reply, 'Z', sizeof r->reply);
	return ntfsmac_priv_journal_clear(&r->priv, &p, "disk4s1", label, serial, r->reply,
					  sizeof r->reply);
}

static ntfsmac_dmn_status rp(rig *r, ntfsmac_ctl_repair_action action, const char *label, const char *serial)
{
	ntfsmac_ctl_peer p = peer();

	memset(r->reply, 'Z', sizeof r->reply);
	return ntfsmac_priv_repair(&r->priv, &p, "disk4s1", action, label, serial, r->reply,
				   sizeof r->reply);
}

#define CLEAR_DIRTY NTFSMAC_CTL_REPAIR_CLEAR_DIRTY
#define SYNC_MIRROR NTFSMAC_CTL_REPAIR_SYNC_MIRROR
#define GOOD_LABEL "My Disk"
#define GOOD_SERIAL "55667788"

static int count_tomb_cb(uint64_t s, int64_t t, void *ctx)
{
	(void)s;
	(void)t;
	(*(unsigned *)ctx)++;
	return 0;
}

static unsigned tombstones(rig *r)
{
	unsigned n = 0;

	CHECK_EQ_INT(ntfsmac_journal_list_tombstones(r->j, count_tomb_cb, &n), NTFSMAC_JOURNAL_OK);
	return n;
}

/* ---------------- 01 ---------------- */

static void refused(rig *r, ntfsmac_dmn_status st, const char *reason)
{
	char want[96];

	snprintf(want, sizeof want, "\"reason\":\"%s\"", reason);
	if (st != NTFSMAC_DMN_E_DENIED || !has(r, want))
		fprintf(stderr, "expected refusal %s, got status %d reply %s\n", reason, (int)st, r->reply);
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_DENIED);
	CHECK(has(r, want));
	CHECK(has(r, "\"ok\":false"));
	CHECK(strchr(r->reply, '\n') == NULL);
}

static void test_clear_refusals(void)
{
	rig r;

	/* no such volume */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1234, 9);
	r.f.known = false;
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "no_volume");
	CHECK_EQ_INT(r.f.probes, 0);
	CHECK(entry_exists(&r));
	r.f.known = true;

	/* the fresh probe failed */
	r.f.probe_fails = true;
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "probe_failed");
	CHECK(entry_exists(&r));
	r.f.probe_fails = false;

	/* the probe says dirty_flag, hibernated, unclean_log, corrupt: not exactly clean */
	{
		static const ntfsmac_probe_state states[] = {
			NTFSMAC_PROBE_STATE_DIRTY_FLAG, NTFSMAC_PROBE_STATE_UNCLEAN_LOG,
			NTFSMAC_PROBE_STATE_HIBERNATED, NTFSMAC_PROBE_STATE_CORRUPT,
			NTFSMAC_PROBE_STATE_UNKNOWN,    NTFSMAC_PROBE_STATE_MIRROR_SPLIT};
		size_t i;

		for (i = 0; i < sizeof states / sizeof states[0]; i++) {
			r.f.verdict.state = states[i];
			refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "probe_not_clean");
			CHECK(entry_exists(&r));
		}
		r.f.verdict = clean_verdict();
	}

	/* mounted read/write */
	r.f.vol.mounted = true;
	r.f.vol.mounted_rw = true;
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "mounted_rw");
	CHECK(entry_exists(&r));
	r.f.vol.mounted = r.f.vol.mounted_rw = false;

	/* wrong label, wrong serial, label of another case, empty */
	refused(&r, jc(&r, "My disk", GOOD_SERIAL), "confirmation");
	refused(&r, jc(&r, GOOD_LABEL, "55667789"), "confirmation");
	refused(&r, jc(&r, GOOD_LABEL, "00000000"), "confirmation");
	refused(&r, jc(&r, GOOD_LABEL, "5566778"), "confirmation");
	refused(&r, jc(&r, GOOD_LABEL, "55667788 "), "confirmation");
	refused(&r, jc(&r, "", GOOD_SERIAL), "confirmation");
	refused(&r, jc(&r, GOOD_LABEL, "aabbccdd"), "confirmation");
	CHECK(entry_exists(&r));
	CHECK_EQ_INT(tombstones(&r), 0);
	/* the serial must be the upper-case digits that `list` shows */
	refused(&r, jc(&r, GOOD_LABEL, "55667788\n"), "confirmation");
	rig_done(&r);

	/* no entry for this volume */
	rig_init(&r);
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "no_entry");
	rig_done(&r);
}

/* ---------------- 02 ---------------- */

static void test_clear_accept(void)
{
	rig r;

	/* clean, entry: cleared; the entry is in the tombstones; no warning */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"ok\":true") && has(&r, "\"result\":\"cleared\"") && has(&r, "\"warning\":\"none\""));
	CHECK(!entry_exists(&r));
	CHECK_EQ_INT(tombstones(&r), 1);
	CHECK_EQ_INT(r.f.clears, 0); /* journal-clear never writes the volume */
	rig_done(&r);

	/* mounted read-only is fine (the mount stays as it is) */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.vol.mounted = true;
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);

	/* chkdsk-flag (state clean: informational flag only, N-04) with an entry: accepted */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_FAILED, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.verdict.volume_flags = NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_MODIFIED_BY_CHKDSK);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);

	/* the stronger words of section 3.5 path 3 */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_WRITE_ERROR, 0x1000, 9);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"warning\":\"write_error\""));
	rig_done(&r);
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1234, 9); /* LSN unchanged */
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"warning\":\"lost_flush\""));
	rig_done(&r);
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_WRITE_ERROR, 0x1234, 9);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"warning\":\"write_error\"")); /* write_error wins */
	rig_done(&r);

	/* a corrupt entry may still be moved away (section 3.5), with the strong warning */
	rig_init(&r);
	{
		char path[300];
		FILE *fp;

		snprintf(path, sizeof path, "%s/%016llX", r.jdir, (unsigned long long)SERIAL);
		fp = fopen(path, "w");
		CHECK(fp != NULL);
		if (fp != NULL) {
			fputs("not an entry", fp);
			fclose(fp);
			chmod(path, 0600);
		}
	}
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"warning\":\"write_error\""));
	CHECK(!entry_exists(&r));
	rig_done(&r);

	/* a tombstone with the same name (same second) makes the removal fail: said, entry kept */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 10);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_IO);
	CHECK(has(&r, "\"error\":\"failed\"") && has(&r, "\"reason\":\"journal\""));
	CHECK(entry_exists(&r));
	rig_done(&r);
}

/* ---------------- 03 ---------------- */

static void test_clone(void)
{
	rig r;

	/* a second disk with the same serial (a clone): the entry belongs to a live rw session */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 4242);
	r.f.live_id = 4242;
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "live_session");
	CHECK(entry_exists(&r) && tombstones(&r) == 0);
	/* the session ends: the same request is accepted */
	r.f.live_id = 0;
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);
}

/* ---------------- 03b ---------------- */

/* The entry the gate checked is replaced by a new session's entry before the removal. */
static void test_entry_race(void)
{
	rig r;
	ntfsmac_journal_entry e;

	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.swap_on_live = true; /* the registry is asked between the gate and the removal */
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "entry_changed");
	CHECK(ntfsmac_journal_get(r.j, SERIAL, 131072, &e) == NTFSMAC_JOURNAL_OK && e.session_id == 99);
	rig_done(&r);

	/* repair: the entry is swapped while volmark runs; the repair stands, the new entry stays */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.swap_in_clear = true;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"journal_entry\":\"kept\""));
	CHECK(ntfsmac_journal_get(r.j, SERIAL, 131072, &e) == NTFSMAC_JOURNAL_OK && e.session_id == 99);
	rig_done(&r);

	/* ntfsmac_journal_remove_if directly: same session and creation time only */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK(ntfsmac_journal_get(r.j, SERIAL, 131072, &e) == NTFSMAC_JOURNAL_OK);
	e.session_id = 10;
	CHECK_EQ_INT(ntfsmac_journal_remove_if(r.j, &e, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR, NOW0),
		     NTFSMAC_JOURNAL_ERR_PATH_CONDITION);
	e.session_id = 9;
	e.created++;
	CHECK_EQ_INT(ntfsmac_journal_remove_if(r.j, &e, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR, NOW0),
		     NTFSMAC_JOURNAL_ERR_PATH_CONDITION);
	e.created--;
	CHECK_EQ_INT(ntfsmac_journal_remove_if(r.j, &e, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR, NOW0),
		     NTFSMAC_JOURNAL_OK);
	CHECK_EQ_INT(ntfsmac_journal_remove_if(r.j, &e, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR, NOW0 + 1),
		     NTFSMAC_JOURNAL_ERR_NOT_FOUND);
	rig_done(&r);
}

/* ---------------- 04 ---------------- */

/* The test hook of the journal (src/journal/journal_internal.h): a non-zero answer is the errno of a failed sync. */
extern int (*ntfsmac_journal_synchook)(const char *point);

static int fail_removal_sync(const char *point)
{
	return strcmp(point, "remove.dir_synced") == 0 ? EIO : 0;
}

/*
 * U-DMN-PRV-13 (T-M7-151): only the last sync of the removal fails. The entry is in cleared/, so a repair does
 * not say `kept`; journal_clear says that it failed, and the next request finds no entry.
 */
static void test_removal_not_synced(void)
{
	rig r;

	rig_init(&r);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	ntfsmac_journal_synchook = fail_removal_sync;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	ntfsmac_journal_synchook = NULL;
	CHECK(has(&r, "\"journal_entry\":\"removed\"") && has(&r, "\"warning\":\"journal_entry\""));
	CHECK(!entry_exists(&r) && tombstones(&r) == 1);
	rig_done(&r);

	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	ntfsmac_journal_synchook = fail_removal_sync;
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_IO);
	ntfsmac_journal_synchook = NULL;
	CHECK(has(&r, "\"error\":\"failed\"") && has(&r, "\"reason\":\"journal\""));
	refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "no_entry");
	rig_done(&r);
}

static void test_repair(void)
{
	rig r;

	/* accepted: dirty_flag, nothing else, not mounted */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"result\":\"repaired\"") && has(&r, "\"journal_entry\":\"none\"") &&
	      has(&r, "\"warning\":\"none\""));
	CHECK_EQ_INT(r.f.clears, 1);
	CHECK(strcmp(r.f.clear_bsd, "disk4s1") == 0 && r.f.clear_serial == SERIAL);
	rig_done(&r);

	/* dirty-chkdsk-flag keeps its informational flag: accepted */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.verdict.volume_flags |= NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_MODIFIED_BY_CHKDSK);
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);

	/* with a journal entry: removed (path 4), and the extra warning */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"journal_entry\":\"removed\"") && has(&r, "\"warning\":\"journal_entry\""));
	CHECK(!entry_exists(&r) && tombstones(&r) == 1);
	rig_done(&r);

	/* the entry belongs to a live session of another disk: refused before any write */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 77);
	r.f.live_id = 77;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "live_session");
	CHECK_EQ_INT(r.f.clears, 0);
	CHECK(entry_exists(&r));
	rig_done(&r);

	/* refusals leave the image alone (clear_dirty is never called) */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.verdict.state = NTFSMAC_PROBE_STATE_CLEAN;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_not_dirty_flag");
	r.f.verdict = dirty_verdict();
	r.f.verdict.state = NTFSMAC_PROBE_STATE_UNCLEAN_LOG;
	r.f.verdict.logfile = NTFSMAC_PROBE_LOGFILE_UNCLEAN;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_not_dirty_flag");
	r.f.verdict = dirty_verdict();
	r.f.verdict.logfile = NTFSMAC_PROBE_LOGFILE_UNCLEAN;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "log_not_clean");
	r.f.verdict = dirty_verdict();
	r.f.verdict.hiberfile = NTFSMAC_PROBE_HIBERFILE_HIBERNATED;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "hiberfile");
	r.f.verdict = dirty_verdict();
	r.f.verdict.volume_flags |= NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_REPAIR_OBJECT_ID);
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "flags");
	r.f.verdict = dirty_verdict();
	r.f.vol.mounted = true; /* mounted in any mode */
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "mounted");
	r.f.vol.mounted = false;
	refused(&r, rp(&r, CLEAR_DIRTY, "wrong", GOOD_SERIAL), "confirmation");
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, "00000000"), "confirmation");
	r.f.known = false;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "no_volume");
	r.f.known = true;
	r.f.probe_fails = true;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_failed");
	CHECK_EQ_INT(r.f.clears, 0);
	rig_done(&r);

	/* the bound write refuses (another mount, a swapped device): reported, nothing removed */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.clear_status = NTFSMAC_DMN_E_DENIED;
	r.f.clear_exit = 15;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "binding");
	CHECK(entry_exists(&r));
	/* volmark refused (exit 13): nothing was written, so it is a denial; the entry is kept */
	r.f.clear_status = NTFSMAC_DMN_E_IO;
	r.f.clear_exit = 13;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "volmark_refused");
	CHECK(entry_exists(&r));
	/* a time-out after the go byte: failed, the entry is kept (every other code: test_volmark_table) */
	r.f.clear_status = NTFSMAC_DMN_E_TIMEOUT;
	r.f.clear_exit = -2;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(has(&r, "\"error\":\"failed\"") && has(&r, "\"reason\":\"volmark_failed\""));
	CHECK(entry_exists(&r));
	rig_done(&r);
}

/* ---------------- 05 ---------------- */

static void test_confirmation(void)
{
	rig r;

	/* the typed label is the sanitised one `list` shows: a hostile label is typed as shown */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	snprintf(r.f.verdict.label, sizeof r.f.verdict.label, "A\x1b[2JB");
	r.f.verdict.label_len = strlen(r.f.verdict.label);
	refused(&r, jc(&r, "A\x1b[2JB", GOOD_SERIAL), "confirmation"); /* the raw bytes do not match */
	CHECK(strchr(r.reply, '\x1b') == NULL);                       /* and are never echoed */
	CHECK_EQ_INT(jc(&r, "A__2JB", GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);

	/* an empty label becomes the fallback NTFS-<last 8 hex digits> */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.verdict.label[0] = '\0';
	r.f.verdict.label_len = 0;
	CHECK_EQ_INT(jc(&r, "NTFS-55667788", GOOD_SERIAL), NTFSMAC_DMN_OK);
	rig_done(&r);
}

/* The `journal` member of a status reply: what the CLI shows before the confirmation. */
static void test_journal_member(void)
{
	ntfsmac_journal_entry e;
	ntfsmac_probe_verdict v = clean_verdict();
	char buf[256];

	memset(&e, 0, sizeof e);
	e.serial = SERIAL;
	e.created = 1700000000;
	e.logfile_lsn_at_start = 0x1234;
	e.marker = NTFSMAC_JOURNAL_MARKER_SET;
	CHECK(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "\"marker\":\"set\"") && strstr(buf, "\"warning\":\"lost_flush\"") &&
	      strstr(buf, "\"left_open\":\"2023-11-14T22:13:20Z\""));
	e.state = NTFSMAC_JOURNAL_STATE_WRITE_ERROR;
	CHECK(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf) > 0 && strstr(buf, "\"warning\":\"write_error\""));
	e.state = NTFSMAC_JOURNAL_STATE_OPEN;
	v.logfile_lsn = 0x9999;
	CHECK(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf) > 0 && strstr(buf, "\"warning\":\"none\""));
	CHECK(ntfsmac_priv_journal_member(&e, false, NULL, buf, sizeof buf) > 0);
	CHECK_EQ_INT(ntfsmac_priv_journal_member(NULL, false, &v, buf, sizeof buf), 0);
	CHECK_EQ_INT(ntfsmac_priv_journal_member(&e, false, &v, buf, 10), 0);
}

/*
 * U-DMN-PRV-12 (T-M7-103): what `status` says about an entry that is there but corrupt or not readable.
 * It must not look like "no entry", and it has no marker and no time.
 */
static void test_entry_unreadable(void)
{
	static const char only[] = "\"journal\":{\"state\":\"unreadable\",\"warning\":\"unreadable\"}";
	ntfsmac_probe_verdict v = clean_verdict();
	ntfsmac_session_decision d;
	ntfsmac_session_config cfg;
	ntfsmac_journal_entry e;
	char buf[256], path[300];
	FILE *fp;
	rig r;

	rig_init(&r);
	CHECK_EQ_INT(ntfsmac_session_entry(r.j, SERIAL, v.total_sectors, &e), NTFSMAC_ENTRY_NONE);

	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(ntfsmac_session_entry(r.j, SERIAL, v.total_sectors, &e), NTFSMAC_ENTRY_READ);
	CHECK_EQ_INT(e.session_id, 9);
	CHECK(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "\"left_open\":\"") != NULL && strstr(buf, "unreadable") == NULL);

	/* garbage in the file, then a file that cannot be opened: one answer for both */
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	snprintf(path, sizeof path, "%s/%016llX", r.jdir, (unsigned long long)SERIAL);
	fp = fopen(path, "w");
	CHECK(fp != NULL);
	if (fp != NULL) {
		fputs("not an entry", fp);
		fclose(fp);
	}
	for (int i = 0; i < 2; i++) {
		CHECK_EQ_INT(chmod(path, i == 0 ? 0600 : 0), 0);
		memset(&e, 0xA5, sizeof e);
		CHECK_EQ_INT(ntfsmac_session_entry(r.j, SERIAL, v.total_sectors, &e),
			     NTFSMAC_ENTRY_UNREADABLE);
		CHECK(e.serial == SERIAL && e.total_sectors == v.total_sectors);
		CHECK_EQ_INT(e.marker, NTFSMAC_JOURNAL_MARKER_FAILED);
		CHECK_EQ_INT(e.state, NTFSMAC_JOURNAL_STATE_WRITE_ERROR);
		CHECK_EQ_INT(e.session_id, 0);
		CHECK_EQ_INT(ntfsmac_priv_journal_member(&e, true, &v, buf, sizeof buf), strlen(only));
		CHECK_STR(buf, only);
		/* the rules see the stand-in as before: read-only, and nothing removes the file */
		memset(&cfg, 0, sizeof cfg);
		cfg.evidence_rule_enabled = true;
		CHECK_EQ_INT(ntfsmac_session_decide(&cfg, r.j, &v, true, false, 1700000000, NULL, NULL, &d),
			     NTFSMAC_DMN_OK);
		CHECK_EQ_INT(d.policy.decision, NTFSMAC_POLICY_RO);
		CHECK(d.entry_corrupt && !d.evidence_removed && access(path, F_OK) == 0);
	}
	CHECK_EQ_INT(ntfsmac_priv_journal_member(&e, true, &v, buf, sizeof only - 1), 0); /* no room for the NUL */
	CHECK_EQ_INT(ntfsmac_priv_journal_member(NULL, true, &v, buf, sizeof buf), 0);
	rig_done(&r);
}

/* ---------------- 06, 07, 08 ---------------- */

/* ---------------- 07 ---------------- */

static ntfsmac_probe_verdict split_verdict(void)
{
	ntfsmac_probe_verdict v = clean_verdict();

	v.state = NTFSMAC_PROBE_STATE_MIRROR_SPLIT;
	v.reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_MFTMIRR_STALE);
	return v;
}

/*
 * U-DMN-PRV-10 (T-M7-81): the probe at the attach found damage; the one made for the repair is slower
 * and runs out of time before it comes there. Both repairs are refused, and nothing is written.
 */
static void test_earlier_finding(void)
{
	const uint32_t late = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	const uint32_t failed = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_CHECK_FAILED);
	const ntfsmac_ctl_repair_action act[2] = {CLEAR_DIRTY, SYNC_MIRROR};
	rig r;
	int i;

	for (i = 0; i < 2; i++) {
		const ntfsmac_probe_verdict show = i ? split_verdict() : dirty_verdict();
		ntfsmac_probe_verdict seen = show;

		rig_init(&r);
		r.f.after_set = true;
		r.f.after_verdict = clean_verdict();
		/* the attach: damage; the repair: out of time */
		seen.reason_codes |= failed;
		CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &seen), NTFSMAC_DMN_OK);
		r.f.verdict = show;
		r.f.verdict.reason_codes |= late;
		refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "earlier_finding");
		CHECK_EQ_INT(r.f.known_calls, 1);
		CHECK(strcmp(r.f.known_bsd, "disk4s1") == 0);
		/* ... and with a mount in between, whose probe ran out of time too */
		seen = r.f.verdict;
		CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &seen), NTFSMAC_DMN_OK);
		refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "earlier_finding");
		CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
		/* the probe of this request is complete: it decides alone, as before */
		r.f.verdict = show;
		CHECK_EQ_INT(rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(r.f.clears + r.f.syncs, 1);
		rig_done(&r);

		/* damage that only the probe of a refused repair met: the next request knows it */
		rig_init(&r);
		r.f.after_set = true;
		r.f.after_verdict = clean_verdict();
		CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &show), NTFSMAC_DMN_OK);
		r.f.verdict = show;
		r.f.verdict.reason_codes |= failed;
		refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL),
			i ? "probe_not_mirror_split" : "probe_not_dirty_flag");
		r.f.verdict = show;
		r.f.verdict.reason_codes |= late;
		refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "earlier_finding");
		CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
		rig_done(&r);

		/* the disk was unplugged in between: nothing is known (a stated remaining risk) */
		rig_init(&r);
		r.f.after_set = true;
		r.f.after_verdict = clean_verdict();
		CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &seen), NTFSMAC_DMN_OK);
		(void)ntfsmac_volrec_add_codes(&r.f.rec, failed);
		ntfsmac_volrec_reset(&r.f.rec);
		r.f.verdict = show;
		r.f.verdict.reason_codes |= late;
		CHECK_EQ_INT(rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
		rig_done(&r);

		/* a daemon without the callback: as an unknown disk */
		rig_init(&r);
		r.f.after_set = true;
		r.f.after_verdict = clean_verdict();
		r.sys.known_codes = NULL;
		r.f.verdict = show;
		r.f.verdict.reason_codes |= late;
		CHECK_EQ_INT(rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
		rig_done(&r);
	}

	/* A split that was repaired is no reason against the second repair of a slow volume ... */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.verdict.reason_codes |= late;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &r.f.verdict), NTFSMAC_DMN_OK);
	r.f.after_set = true;
	r.f.after_verdict = dirty_verdict();
	r.f.after_verdict.reason_codes |= late;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(r.f.clears, 1);
	rig_done(&r);
	/* ... but damage that the probe after the first repair met is */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.after_set = true;
	r.f.after_verdict = dirty_verdict();
	r.f.after_verdict.reason_codes |= failed;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	r.f.after_verdict = dirty_verdict();
	r.f.after_verdict.reason_codes |= late;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "earlier_finding");
	/* a probe that gave no verdict adds nothing */
	r.f.known_calls = 0;
	r.f.probe_fails = true;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_failed");
	CHECK_EQ_INT(r.f.known_calls, 0);
	rig_done(&r);
}

/*
 * U-DMN-PRV-11 (T-M7-81): an attach is probing the disk, for the first time or again, while a repair is
 * asked for. What it will find is not known, so no repair is made: not when it runs at the start of
 * the request (no second probe then), and not when it runs after the probe of the request, whether
 * that one ran out of time or not. When the attach has its verdict, that decides as before.
 */
static void test_attach_is_probing(void)
{
	const uint32_t late = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	const uint32_t failed = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_CHECK_FAILED);
	const ntfsmac_ctl_repair_action act[2] = {CLEAR_DIRTY, SYNC_MIRROR};
	rig r;
	int i, slow;

	for (i = 0; i < 2; i++)
		for (slow = 0; slow < 2; slow++) {
			const ntfsmac_probe_verdict show = i ? split_verdict() : dirty_verdict();
			ntfsmac_probe_verdict seen = show;

			rig_init(&r);
			r.f.after_set = true;
			r.f.after_verdict = clean_verdict();
			r.f.verdict = show;
			r.f.verdict.reason_codes |= slow ? late : 0;
			r.f.vol.probing = true;
			refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "mounted");
			CHECK_EQ_INT(r.f.probes, 0);
			r.f.vol.probing = false;
			r.f.attach_probes = true;
			refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "mounted");
			CHECK_EQ_INT(r.f.probes, 1);
			CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
			/* the attach has ended: it found damage */
			r.f.attach_probes = false;
			seen.reason_codes |= failed;
			CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &seen), NTFSMAC_DMN_OK);
			if (slow) {
				refused(&r, rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), "earlier_finding");
				CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
				/* or nothing but the time */
				CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&r.f.rec, &show), NTFSMAC_DMN_OK);
			}
			CHECK_EQ_INT(rp(&r, act[i], GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
			CHECK_EQ_INT(r.f.clears + r.f.syncs, 1);
			rig_done(&r);
		}
}

/*
 * U-DMN-PRV-09 (T-M7-81): the name walk of the fresh probe ran out of time. Both repairs are made,
 * through the real gates, and the reply says so (`name_check`), which is what the CLI warns about.
 * With CHECK_FAILED (a read error or damage, also when the time ran out as well), or with the code
 * alone, nothing is written.
 */
static void test_name_check_timed_out(void)
{
	const uint32_t late = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	const uint32_t bad = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_CHECK_FAILED);
	const char *said = "\"name_check\":\"timed_out\"";
	rig r;

	/* --clear-dirty */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.verdict.reason_codes |= late;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"result\":\"repaired\"") && has(&r, said));
	CHECK_EQ_INT(r.f.clears, 1);
	rig_done(&r);
	rig_init(&r); /* a walk that finished: not said */
	r.f.verdict = dirty_verdict();
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(!has(&r, "name_check"));
	rig_done(&r);

	/* --sync-mirror: said for the probe before the write ... */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.verdict.reason_codes |= late;
	r.f.after_set = true;
	r.f.after_verdict = clean_verdict();
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"state\":\"clean\"") && has(&r, said));
	CHECK_EQ_INT(r.f.syncs, 1);
	/* ... and for the one after it, whose state is then `unknown` */
	r.f.verdict = split_verdict();
	r.f.probes = r.f.syncs = 0;
	r.f.after_verdict = clean_verdict();
	r.f.after_verdict.state = NTFSMAC_PROBE_STATE_UNKNOWN;
	r.f.after_verdict.reason_codes = late;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"state\":\"unknown\"") && has(&r, said));
	r.f.probes = r.f.syncs = 0;
	r.f.after_verdict = clean_verdict();
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(!has(&r, "name_check"));
	rig_done(&r);

	/* a check that failed, with and without the time-out: refused, nothing written */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.verdict.reason_codes |= bad;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_not_dirty_flag");
	r.f.verdict.reason_codes |= late;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_not_dirty_flag");
	r.f.verdict = split_verdict();
	r.f.verdict.reason_codes |= bad;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_not_mirror_split");
	r.f.verdict.reason_codes |= late;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_not_mirror_split");
	/* the code alone: an otherwise clean volume, nothing to repair */
	r.f.verdict = clean_verdict();
	r.f.verdict.state = NTFSMAC_PROBE_STATE_UNKNOWN;
	r.f.verdict.reason_codes = late;
	refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "probe_not_dirty_flag");
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_not_mirror_split");
	CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
	rig_done(&r);
}

static void test_sync_mirror(void)
{
	rig r;
	size_t i;

	/* accepted: the write runs once, then a second probe whose state is in the reply */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.after_set = true;
	r.f.after_verdict = clean_verdict();
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"ok\":true") && has(&r, "\"result\":\"repaired\"") && has(&r, "\"state\":\"clean\"") &&
	      has(&r, "\"journal_entry\":\"untouched\""));
	CHECK_EQ_INT(r.f.syncs, 1);
	CHECK_EQ_INT(r.f.clears, 0);
	CHECK_EQ_INT(r.f.probes, 2);
	CHECK(strcmp(r.f.sync_bsd, "disk4s1") == 0 && r.f.sync_serial == SERIAL);
	rig_done(&r);

	/* a split with the dirty flag set (record 3): the volume comes back dirty_flag, as reported */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.verdict.reason_codes |= NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_FLAG_DIRTY) |
				    NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_NOT_NFC);
	r.f.verdict.volume_flags = NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_DIRTY);
	r.f.after_set = true;
	r.f.after_verdict = dirty_verdict();
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"state\":\"dirty_flag\""));
	rig_done(&r);

	/* the journal is untouched: an entry (also of a live session) stays, no tombstone */
	rig_init(&r);
	r.f.verdict = split_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_WRITE_ERROR, 0x1000, 77);
	r.f.live_id = 77;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(entry_exists(&r) && tombstones(&r) == 0);
	CHECK(has(&r, "\"journal_entry\":\"untouched\""));
	rig_done(&r);

	/* the probe after the write fails: the repair happened, the state is unknown */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.after_probe_fails = true;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"state\":\"unknown\""));
	rig_done(&r);

	/* refusals: the write is never called, and only one probe ran */
	rig_init(&r);
	r.f.known = false;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "no_volume");
	CHECK_EQ_INT(r.f.probes, 0);
	r.f.known = true;
	r.f.probe_fails = true;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_failed");
	r.f.probe_fails = false;
	r.f.verdict = split_verdict();
	r.f.vol.mounted = true;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "mounted");
	r.f.vol.mounted = false;
	refused(&r, rp(&r, SYNC_MIRROR, "Other", GOOD_SERIAL), "confirmation");
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, "00000000"), "confirmation");
	r.f.verdict.logfile = NTFSMAC_PROBE_LOGFILE_UNCLEAN;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "log_not_clean");
	r.f.verdict = split_verdict();
	r.f.verdict.hiberfile = NTFSMAC_PROBE_HIBERFILE_HIBERNATED;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "hiberfile");
	/* other states and other codes beside MFTMIRR_STALE */
	{
		static const ntfsmac_probe_state states[] = {
			NTFSMAC_PROBE_STATE_CLEAN,      NTFSMAC_PROBE_STATE_DIRTY_FLAG,
			NTFSMAC_PROBE_STATE_CORRUPT,    NTFSMAC_PROBE_STATE_UNCLEAN_LOG,
			NTFSMAC_PROBE_STATE_HIBERNATED, NTFSMAC_PROBE_STATE_UNKNOWN};

		for (i = 0; i < sizeof states / sizeof states[0]; i++) {
			r.f.verdict = split_verdict();
			r.f.verdict.state = states[i];
			refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_not_mirror_split");
		}
	}
	r.f.verdict = split_verdict();
	r.f.verdict.reason_codes |= NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_LOG_UNCLEAN);
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "probe_not_mirror_split");
	CHECK_EQ_INT(r.f.syncs, 0);
	rig_done(&r);

	/* volmark refused before `w` (exits 10, 13, no go byte: 3, timeout or signal before it: -1): denied, nothing written, state shown */
	{
		static const struct {
			ntfsmac_dmn_status st;
			int exit;
		} before_go[] = { { NTFSMAC_DMN_E_IO, 10 }, { NTFSMAC_DMN_E_IO, 13 }, { NTFSMAC_DMN_E_IO, 3 },
				  { NTFSMAC_DMN_E_TIMEOUT, -1 }, { NTFSMAC_DMN_E_IO, -1 } };

		for (i = 0; i < sizeof before_go / sizeof before_go[0]; i++) {
			rig_init(&r);
			r.f.verdict = split_verdict();
			r.f.sync_status = before_go[i].st;
			r.f.sync_exit = before_go[i].exit;
			CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
			CHECK(has(&r, "\"reason\":\"volmark_refused\"") && has(&r, "\"state\":\"mirror_split\""));
			CHECK_EQ_INT(r.f.syncs, 1);
			CHECK_EQ_INT(r.f.probes, 2); /* the gate probe and the fresh one */
			rig_done(&r);
		}
	}
	/* the binding failed in volmark (15) or in the daemon: reason binding */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.sync_status = NTFSMAC_DMN_E_IO;
	r.f.sync_exit = 15;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "binding");
	CHECK(has(&r, "\"state\":"));
	r.f.syncs = 0;
	r.f.sync_status = NTFSMAC_DMN_E_DENIED;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "binding");
	/* E_DENIED without that code: volmark could not be started, which says nothing about the device */
	r.f.syncs = 0;
	r.f.sync_exit = -3;
	refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "volmark_refused");
	rig_done(&r);

	/* interrupted or failed after the go byte (timeout -2, exits 12 and 14, signal 143, sector 0 changed, busy): failed, may be torn */
	{
		static const struct {
			ntfsmac_dmn_status st;
			int exit;
		} after_w[] = { { NTFSMAC_DMN_E_TIMEOUT, -2 }, { NTFSMAC_DMN_E_IO, 12 }, { NTFSMAC_DMN_E_IO, 14 },
				{ NTFSMAC_DMN_E_IO, 143 }, { NTFSMAC_DMN_E_IO, 0 },
				{ NTFSMAC_DMN_E_BUSY, -4 } };

		for (i = 0; i < sizeof after_w / sizeof after_w[0]; i++) {
			rig_init(&r);
			r.f.verdict = split_verdict();
			r.f.sync_status = after_w[i].st;
			r.f.sync_exit = after_w[i].exit;
			r.f.after_set = true;
			r.f.after_verdict = split_verdict();
			r.f.after_verdict.state = NTFSMAC_PROBE_STATE_CORRUPT;
			CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), after_w[i].st);
			/* busy (-4): the volmark may still write, so no fresh probe; the state is unknown */
			bool held = after_w[i].st == NTFSMAC_DMN_E_BUSY;

			CHECK(has(&r, "\"error\":\"failed\"") && has(&r, "\"reason\":\"volmark_failed\"") &&
			      has(&r, held ? "\"state\":\"unknown\"" : "\"state\":\"corrupt\""));
			CHECK(!has(&r, "repaired"));
			CHECK_EQ_INT(r.f.probes, held ? 1 : 2);
			rig_done(&r);
		}
	}

	/* a daemon without the write seam answers "not implemented" and probes nothing */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.sys.sync_mirror = NULL;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_NOTIMPL);
	CHECK_EQ_INT(r.f.probes, 0);
	rig_done(&r);
}

/*
 * U-DMN-VMK-01 (T-M7-76), repair part: every row of the table for `clear_dirty` and `sync_mirror`. The
 * reply, and the text the CLI shows for it, must say "nothing was changed" exactly when nothing was
 * written. The entry stays in every case, and an unreaped volmark (-4) gets no new probe.
 */
static void test_volmark_table(void)
{
	static const ntfsmac_ctl_repair_action actions[] = {CLEAR_DIRTY, SYNC_MIRROR};
	size_t i, k;

	for (i = 0; i < VMK_NROWS; i++)
		for (k = 0; k < 2; k++) {
			const vmk_row *row = &vmk_rows[i];
			const bool held = row->st == NTFSMAC_DMN_E_BUSY;
			const char *word = row->effect == VMK_NOTHING	? "volmark_refused"
					   : row->effect == VMK_BINDING ? "binding"
									: "volmark_failed";
			const char *text;
			ntfsmac_dmn_status st;
			int before = g_failures;
			char want[64];
			rig r;

			rig_init(&r);
			r.f.verdict = k == 0 ? dirty_verdict() : split_verdict();
			make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
			r.f.clear_status = r.f.sync_status = row->st;
			r.f.clear_exit = r.f.sync_exit = vmk_code(row);
			st = rp(&r, actions[k], GOOD_LABEL, GOOD_SERIAL);
			snprintf(want, sizeof want, "\"reason\":\"%s\"", word);
			CHECK(has(&r, "\"ok\":false") && has(&r, want));
			CHECK_EQ_INT(st, row->effect == VMK_MAYBE ? row->st : NTFSMAC_DMN_E_DENIED);
			CHECK(has(&r, row->effect == VMK_MAYBE ? "\"error\":\"failed\"" : "\"error\":\"denied\""));
			CHECK_EQ_INT(r.f.clears + r.f.syncs, 1);
			CHECK_EQ_INT(r.f.held_calls, held ? 1 : 0);
			CHECK_EQ_INT(r.f.probes, k == 1 && !held ? 2 : 1);
			CHECK(entry_exists(&r) && tombstones(&r) == 0);
			rig_done(&r);

			/* what the user reads */
			text = ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_REPAIR, word);
			CHECK(text != NULL);
			if (text == NULL)
				continue;
			CHECK(strstr(text, "probably not changed") == NULL);
			CHECK((strstr(text, "Nothing was changed") != NULL) == (row->effect == VMK_NOTHING));
			CHECK((strstr(text, "not the volume that was checked") != NULL) == (row->effect == VMK_BINDING));
			CHECK((strstr(text, "partly written") != NULL) == (row->effect == VMK_MAYBE));
			if (row->effect == VMK_MAYBE)
				CHECK(strstr(text, "`ntfsmac status`") != NULL && strstr(text, "Windows chkdsk") != NULL);
			VMK_NAME_ROW(before, row, ntfsmac_ctl_repair_action_name(actions[k]));
		}
}

static void test_names_and_args(void)
{
	rig r;
	int g;
	ntfsmac_ctl_peer p = peer();

	for (g = 0; g <= (int)NTFSMAC_GATE_EARLIER_FINDING; g++) {
		const char *n = ntfsmac_priv_gate_name((ntfsmac_policy_gate)g);
		int k;

		CHECK(n != NULL && n[0] != '\0');
		/* the user reads a sentence, not the word */
		CHECK(g == (int)NTFSMAC_GATE_ALLOWED || ntfsmac_cli_gate_text(n) != NULL);
		for (k = 0; k < g; k++)
			CHECK(strcmp(n, ntfsmac_priv_gate_name((ntfsmac_policy_gate)k)) != 0);
	}
	CHECK(ntfsmac_priv_gate_name((ntfsmac_policy_gate)99) != NULL);

	/* an action this daemon does not know: nothing is probed, nothing is written */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	CHECK_EQ_INT(rp(&r, NTFSMAC_CTL_REPAIR_NONE, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_NOTIMPL);
	CHECK(r.reply[0] == '\0');
	CHECK_EQ_INT(rp(&r, NTFSMAC_CTL_REPAIR_COUNT_, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_NOTIMPL);
	CHECK(r.reply[0] == '\0');
	CHECK_EQ_INT(r.f.probes + r.f.clears + r.f.syncs, 0);
	rig_done(&r);

	/* NULL and empty arguments fail closed */
	rig_init(&r);
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(NULL, &p, "disk4s1", "L", "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(&r.priv, NULL, "disk4s1", "L", "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(&r.priv, &p, NULL, "L", "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(&r.priv, &p, "disk4s1", NULL, "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(&r.priv, &p, "disk4s1", "L", "00000001", NULL, 0),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_repair(&r.priv, &p, "disk4s1", CLEAR_DIRTY, NULL, "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_priv_repair(NULL, &p, "disk4s1", CLEAR_DIRTY, "L", "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	r.priv.journal = NULL;
	CHECK_EQ_INT(ntfsmac_priv_journal_clear(&r.priv, &p, "disk4s1", "L", "00000001", r.reply, sizeof r.reply),
		     NTFSMAC_DMN_E_INVAL);
	r.priv.journal = r.j;
	CHECK_EQ_INT(r.f.probes, 0);
	rig_done(&r);
}

/*
 * U-DMN-PRV-ID (T-M7-13): two volumes with one serial and different total_sectors each have their
 * entry; journal-clear of one clears that one and leaves the other; a volume whose only entry with
 * its serial is another volume's has nothing to clear.
 */
static void test_identity(void)
{
	rig r;
	ntfsmac_journal_entry e;
	const uint64_t other = 262144;

	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	memset(&e, 0, sizeof e);
	e.serial = SERIAL;
	snprintf(e.label, sizeof e.label, "My Disk");
	e.total_sectors = other;
	e.session_id = 10;
	e.created = e.updated = NOW0 - 900;
	e.logfile_lsn_at_start = 0x1000;
	e.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	CHECK_EQ_INT(ntfsmac_journal_create(r.j, &e), NTFSMAC_JOURNAL_OK);
	/* the probed volume is (SERIAL, 131072): its entry goes, the other one stays */
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"result\":\"cleared\""));
	CHECK(!entry_exists(&r));
	CHECK(ntfsmac_journal_get(r.j, SERIAL, other, &e) == NTFSMAC_JOURNAL_OK && e.session_id == 10);
	/* again for the same volume: no entry of its own, the other volume's is not touched */
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
	CHECK(has(&r, "no_entry"));
	CHECK(ntfsmac_journal_get(r.j, SERIAL, other, &e) == NTFSMAC_JOURNAL_OK && e.session_id == 10);
	/* the other volume clears its own (a second later: tombstones are named by the second) */
	r.f.verdict.total_sectors = other;
	r.f.later = 1;
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK(ntfsmac_journal_get(r.j, SERIAL, other, &e) == NTFSMAC_JOURNAL_ERR_NOT_FOUND);
	CHECK_EQ_INT(tombstones(&r), 2);
	rig_done(&r);
}

/*
 * U-CTL-PRIV-HELD-1 (M7-F06, T-M7-66): a volume whose record says a process may still hold the
 * device (`held`: volmark_held or device_busy) refuses both repair actions with `device_busy`,
 * before the fresh probe: no probe, no write, the entry stays.
 * U-CTL-PRIV-HELD-2: a repair write that returns E_BUSY with -4 (its volmark was killed and not
 * reaped) calls the volmark_held callback once, for that BSD name, and the reply is a failure (for
 * sync_mirror with state `unknown`, and no fresh probe after the write); any other failure
 * (E_TIMEOUT with -2, E_BUSY with another code) does not call it.
 */
static void test_held(void)
{
	static const ntfsmac_ctl_repair_action actions[] = {CLEAR_DIRTY, SYNC_MIRROR};
	rig r;
	size_t i;

	for (i = 0; i < 2; i++) {
		rig_init(&r);
		r.f.verdict = i == 0 ? dirty_verdict() : split_verdict();
		r.f.vol.held = true;
		make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
		refused(&r, rp(&r, actions[i], GOOD_LABEL, GOOD_SERIAL), NTFSMAC_CTL_REASON_DEVICE_BUSY);
		CHECK_EQ_INT(r.f.probes, 0);
		CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
		CHECK_EQ_INT(r.f.held_calls, 0);
		CHECK(entry_exists(&r));
		rig_done(&r);
	}

	/* HELD-2: E_BUSY with -4 from the write reaches volmark_held once */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.clear_status = NTFSMAC_DMN_E_BUSY;
	r.f.clear_exit = -4;
	CHECK(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL) != NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"ok\":false"));
	CHECK_EQ_INT(r.f.clears, 1);
	CHECK_EQ_INT(r.f.held_calls, 1);
	CHECK(strcmp(r.f.held_bsd, "disk4s1") == 0);
	rig_done(&r);

	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.sync_status = NTFSMAC_DMN_E_BUSY;
	r.f.sync_exit = -4;
	CHECK(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL) != NTFSMAC_DMN_OK);
	CHECK(has(&r, "\"reason\":\"volmark_failed\""));
	CHECK(has(&r, "\"state\":\"unknown\""));
	CHECK_EQ_INT(r.f.probes, 1); /* no fresh probe after the write: it may still be writing */
	CHECK_EQ_INT(r.f.syncs, 1);
	CHECK_EQ_INT(r.f.held_calls, 1);
	CHECK(strcmp(r.f.held_bsd, "disk4s1") == 0);
	rig_done(&r);

	/* other failures: no call */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	r.f.clear_status = NTFSMAC_DMN_E_TIMEOUT;
	r.f.clear_exit = -2;
	CHECK(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL) != NTFSMAC_DMN_OK);
	CHECK_EQ_INT(r.f.held_calls, 0);
	rig_done(&r);

	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.sync_status = NTFSMAC_DMN_E_BUSY;
	r.f.sync_exit = 12;
	CHECK(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL) != NTFSMAC_DMN_OK);
	CHECK_EQ_INT(r.f.held_calls, 0);
	rig_done(&r);

	/* no callback set (a harness without a registry): nothing breaks */
	rig_init(&r);
	r.sys.volmark_held = NULL;
	r.f.verdict = dirty_verdict();
	r.f.clear_status = NTFSMAC_DMN_E_BUSY;
	r.f.clear_exit = -4;
	CHECK(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL) != NTFSMAC_DMN_OK);
	CHECK_EQ_INT(r.f.held_calls, 0);
	rig_done(&r);
}

/*
 * U-CTL-PRIV-BEGUN (M7-D03, T-M7-74): a privileged request that runs on the journal queue right after
 * an attach's session began. The attach has not applied DECIDED yet, so the record is in Deciding;
 * the volume is dirty (our marker), with the entry of that session. The facts of the request come from
 * the rules that main.c uses for its two callbacks. Then a failed start: the record is in Failed
 * while its session is not ended yet. Both actions and journal-clear are refused, with no write and
 * the entry kept. When the session has ended the repair is judged as before.
 */
static void test_begun_session(void)
{
	static const ntfsmac_vol_state states[] = {NTFSMAC_VOL_DECIDING, NTFSMAC_VOL_FAILED};
	ntfsmac_volume sm;
	bool in_use, rw;
	size_t i;
	int op;
	rig r;

	for (i = 0; i < 2; i++)
		for (op = 0; op < 3; op++) {
			ntfsmac_volume_init(&sm);
			sm.state = states[i];
			rig_init(&r);
			ntfsmac_volume_in_use(&sm, NTFSMAC_VMODE_RW, &r.f.vol.mounted, &r.f.vol.mounted_rw);
			r.f.live_id = ntfsmac_volume_session_live(9, 9) ? 9 : 0;
			make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
			if (op == 0) {
				r.f.verdict = dirty_verdict();
				refused(&r, rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), "mounted");
			} else if (op == 1) {
				r.f.verdict = split_verdict();
				refused(&r, rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), "mounted");
			} else {
				refused(&r, jc(&r, GOOD_LABEL, GOOD_SERIAL), "mounted_rw");
			}
			CHECK_EQ_INT(r.f.clears + r.f.syncs, 0);
			CHECK(entry_exists(&r));
			rig_done(&r);
		}

	/* a read-only session counts as in use, not as rw; the mount's own mode wins once it is there */
	ntfsmac_volume_init(&sm);
	sm.state = NTFSMAC_VOL_DECIDING;
	ntfsmac_volume_in_use(&sm, NTFSMAC_VMODE_RO, &in_use, &rw);
	CHECK(in_use && !rw);
	sm.state = NTFSMAC_VOL_MOUNTED;
	sm.mode = NTFSMAC_VMODE_RO;
	ntfsmac_volume_in_use(&sm, NTFSMAC_VMODE_RW, &in_use, &rw);
	CHECK(in_use && !rw);
	sm.mode = NTFSMAC_VMODE_NONE;
	sm.state = NTFSMAC_VOL_MOUNTING;
	sm.planned_mode = NTFSMAC_VMODE_RW;
	ntfsmac_volume_in_use(&sm, NTFSMAC_VMODE_RW, &in_use, &rw);
	CHECK(in_use && rw);

	/* the session has ended (or never began): not refused for ever */
	ntfsmac_volume_init(&sm);
	sm.state = NTFSMAC_VOL_FAILED;
	CHECK(!ntfsmac_volume_session_live(0, 9));
	CHECK(!ntfsmac_volume_session_live(0, 0));
	CHECK(!ntfsmac_volume_session_live(8, 9));
	rig_init(&r);
	ntfsmac_volume_in_use(&sm, NTFSMAC_VMODE_NONE, &r.f.vol.mounted, &r.f.vol.mounted_rw);
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(r.f.clears, 1);
	CHECK(!entry_exists(&r));
	rig_done(&r);
}

/*
 * U-CTL-WIRE-02 (T-M7-105): every form of a reply of the two operations and of the `journal` member, byte
 * for byte. The expected lines are written out and never made from ctl_proto.h: an `ntfsmac` of another
 * version reads them.
 */
static void test_wire(void)
{
	static const char *const marker[] = {"pending", "set", "failed", "none"};
	static const char *const state[] = {"open", "write_error"};
	const uint32_t late = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	ntfsmac_journal_entry e;
	ntfsmac_probe_verdict v;
	char buf[256], want[256];
	rig r;
	int m, s;

	/* journal_clear */
	rig_init(&r);
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	CHECK_EQ_INT(jc(&r, "wrong", GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"confirmation\"}");
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"cleared\",\"warning\":\"none\"}");
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1234, 10);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_IO); /* the tombstone of this second is there */
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"failed\",\"status\":\"I/O error\",\"reason\":\"journal\"}");
	r.f.later = 1;
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"cleared\",\"warning\":\"lost_flush\"}");
	r.f.later = 2;
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_WRITE_ERROR, 0x1000, 11);
	CHECK_EQ_INT(jc(&r, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"cleared\",\"warning\":\"write_error\"}");
	rig_done(&r);

	/* repair --clear-dirty */
	rig_init(&r);
	r.f.verdict = dirty_verdict();
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"journal_entry\":\"none\",\"warning\":\"none\"}");
	r.f.verdict.reason_codes |= late;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"journal_entry\":\"none\",\"warning\":\"none\","
			   "\"name_check\":\"timed_out\"}");
	r.f.verdict = dirty_verdict();
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.clear_status = NTFSMAC_DMN_E_IO;
	r.f.clear_exit = 10;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"volmark_refused\"}");
	r.f.clear_exit = 12;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_IO);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"failed\",\"status\":\"I/O error\",\"reason\":\"volmark_failed\"}");
	r.f.clear_status = NTFSMAC_DMN_OK;
	r.f.clear_exit = 0;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"journal_entry\":\"removed\","
			   "\"warning\":\"journal_entry\"}");
	r.f.later = 1;
	make_entry(&r, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN, 0x1000, 9);
	r.f.swap_in_clear = true;
	CHECK_EQ_INT(rp(&r, CLEAR_DIRTY, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"journal_entry\":\"kept\","
			   "\"warning\":\"journal_entry\"}");
	rig_done(&r);

	/* repair --sync-mirror */
	rig_init(&r);
	r.f.verdict = split_verdict();
	r.f.sync_status = NTFSMAC_DMN_E_IO;
	r.f.sync_exit = 10;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"volmark_refused\",\"state\":\"mirror_split\"}");
	r.f.sync_exit = 15;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_DENIED);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"binding\",\"state\":\"mirror_split\"}");
	r.f.sync_status = NTFSMAC_DMN_E_BUSY;
	r.f.sync_exit = -4;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_E_BUSY);
	CHECK_STR(r.reply, "{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"reason\":\"volmark_failed\","
			   "\"state\":\"unknown\"}");
	r.f.sync_status = NTFSMAC_DMN_OK;
	r.f.sync_exit = 0;
	r.f.syncs = 0;
	r.f.after_set = true;
	r.f.after_verdict = clean_verdict();
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"state\":\"clean\",\"journal_entry\":\"untouched\"}");
	r.f.syncs = 0;
	r.f.after_probe_fails = true;
	r.f.verdict.reason_codes |= late;
	CHECK_EQ_INT(rp(&r, SYNC_MIRROR, GOOD_LABEL, GOOD_SERIAL), NTFSMAC_DMN_OK);
	CHECK_STR(r.reply, "{\"ok\":true,\"result\":\"repaired\",\"state\":\"unknown\",\"journal_entry\":\"untouched\","
			   "\"name_check\":\"timed_out\"}");
	rig_done(&r);

	/* the `journal` member of `status`: every marker with every state */
	v = clean_verdict();
	memset(&e, 0, sizeof e);
	e.serial = SERIAL;
	e.total_sectors = 131072;
	e.session_id = 9;
	e.created = 1700000000;
	e.logfile_lsn_at_start = 0x1000;
	for (m = 0; m < 4; m++)
		for (s = 0; s < 2; s++) {
			e.marker = (ntfsmac_journal_marker)m;
			e.state = (ntfsmac_journal_state)s;
			snprintf(want, sizeof want,
				 "\"journal\":{\"marker\":\"%s\",\"state\":\"%s\",\"warning\":\"%s\","
				 "\"left_open\":\"2023-11-14T22:13:20Z\"}",
				 marker[m], state[s], s == 1 ? "write_error" : "none");
			CHECK_EQ_INT(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf), strlen(want));
			CHECK_STR(buf, want);
		}
	/* a time that is no date */
	e.created = INT64_MAX;
	CHECK(ntfsmac_priv_journal_member(&e, false, &v, buf, sizeof buf) > 0);
	CHECK_STR(buf, "\"journal\":{\"marker\":\"none\",\"state\":\"write_error\",\"warning\":\"write_error\","
		       "\"left_open\":\"unknown\"}");
}

int main(void)
{
	const char *t = getenv("TMPDIR");

	snprintf(g_dir, sizeof g_dir, "%s%sntfsmac-prv-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	CHECK(mkdtemp(g_dir) != NULL);
	test_clear_refusals();
	test_clear_accept();
	test_identity();
	test_clone();
	test_entry_race();
	test_repair();
	test_removal_not_synced();
	test_sync_mirror();
	test_name_check_timed_out();
	test_earlier_finding();
	test_attach_is_probing();
	test_volmark_table();
	test_held();
	test_begun_session();
	test_confirmation();
	test_names_and_args();
	test_journal_member();
	test_entry_unreadable();
	test_wire();
	rm_tree(g_dir);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
