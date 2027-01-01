/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-VR-01..08 (T-M7-15, T-M7-91, T-M7-174): the registry of the volumes (src/daemon/registry.c) and the reuse of a record
 * when its table (64 records) is full. A scripted sequence of appearances and disappearances goes through the
 * functions that main.c calls for them; only the queue of a volume is this thread.
 *   01 after 64 distinct BSD names appeared and went, a 65th disk is handled (gets a record)
 *   02 a record with a live worker, something queued or a request holding it is never reused
 *   03 order: a record whose probe found no NTFS first, then the one that went Gone first
 *   04 nothing reusable: the new disk is not handled (as before), nothing else is touched
 *   05 a takeover: the record has the new name at once for a search, and for its queue from the first appearance; the
 *      old disk, its session and its deferred jobs are forgotten
 *   06 a disk that comes back, one that is known already, and one that goes while its teardown runs
 *   07 what `list` and `status` show of a record
 *   08 is the disk of a record the one that a request named by its serial number, now and when its turn comes
 * The rule behind 02 and 03 (ntfsmac_vol_reuse_pick()) is also tested alone, on every system; the rest is macOS only
 * (each record has a dispatch queue).
 */
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "internal.h"
#include "registry.h"

static void test_never_reused(void)
{
	ntfsmac_vol_slot s[4];

	/* 02: every record is Gone and the oldest is held by something: it is skipped. */
	memset(s, 0, sizeof s);
	for (int i = 0; i < 4; i++) {
		s[i].state = NTFSMAC_VOL_GONE;
		s[i].gone_seq = (uint64_t)(i + 1);
	}
	s[0].worker_live = true; /* a worker not yet reaped */
	s[1].pending = true;     /* an appearance queued, a stray action, or a request */
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 4), 2);
	s[2].pending = true;
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 4), 3);
	/* a record that is not Gone, in any state, is never taken */
	for (int st = 0; st < (int)NTFSMAC_VOL_STATE_COUNT_; st++) {
		if (st == (int)NTFSMAC_VOL_GONE)
			continue;
		s[3].state = (ntfsmac_vol_state)st;
		CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 4), -1);
	}
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(NULL, 4), -1);
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 0), -1);
}

static void test_order(void)
{
	ntfsmac_vol_slot s[3];

	/* 03: the not-NTFS candidate first, even when another went Gone earlier. */
	memset(s, 0, sizeof s);
	s[0].state = s[1].state = s[2].state = NTFSMAC_VOL_GONE;
	s[0].gone_seq = 1;
	s[1].gone_seq = 5;
	s[2].gone_seq = 3;
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 3), 0);
	s[1].not_ntfs = true;
	s[2].not_ntfs = true;
	CHECK_EQ_INT(ntfsmac_vol_reuse_pick(s, 3), 2);
}

#if defined(__APPLE__)

/* cb_disk_appeared() and appeared_run() of main.c without Disk Arbitration and without the attach. */
static vol *appear_as(const char *bsd, const char *kind)
{
	appeared_arg ap;
	vol *v = vol_get_or_create(bsd);

	if (v == NULL)
		return NULL;
	memset(&ap, 0, sizeof ap);
	ap.v = v;
	ap.dissent = true;
	copy_str(ap.volume_kind, sizeof ap.volume_kind, kind);
	CHECK(vol_appeared(v, &ap));
	vol_release(v);
	return v;
}

static vol *appear(const char *bsd)
{
	return appear_as(bsd, "ntfs");
}

/* disk_gone_run() of main.c without a teardown. */
static void gone(vol *v)
{
	CHECK_EQ_INT(sm_apply(v, NTFSMAC_VEV_DISK_GONE, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL), NTFSMAC_DMN_OK);
	vol_gone_forget(v);
}

static size_t count(void)
{
	size_t n = 0;
	vol *v;

	for (v = g_vols; v != NULL; v = v->next)
		n++;
	return n;
}

static vol *g_first, *g_second; /* the records of disk10s1 and disk11s1 */

static void test_full_table(void)
{
	char name[32];
	vol *v;
	unsigned i;

	/* 01: 64 names appear and go; the 65th is handled, by the record that went first. */
	for (i = 0; i < MAX_VOLS; i++) {
		snprintf(name, sizeof name, "disk%us1", 10 + i);
		v = appear(name);
		CHECK(v != NULL && strcmp(v->bsd, name) == 0);
		CHECK_EQ_INT(count(), i + 1);
		if (i == 0)
			g_first = v;
		else if (i == 1)
			g_second = v;
		gone(v);
	}
	v = appear("disk99s1");
	CHECK(v == g_first && strcmp(v->bsd, "disk99s1") == 0);
	CHECK(vol_find("disk10s1") == NULL && vol_find("disk99s1") == v);
	CHECK_EQ_INT(count(), MAX_VOLS);
	/* the old name that comes back later is a new disk too: it takes the next oldest */
	CHECK(appear("disk10s1") == g_second);
	/* a name that is known keeps its record */
	gone(g_second);
	CHECK(appear("disk10s1") == g_second);
	CHECK_EQ_INT(count(), MAX_VOLS);
}

/* 04, and 02 and 03 with the records: every volume is present, then one or two are Gone. */
static void test_none(void)
{
	static ntfsmac_probe_verdict pv;
	vol *v, *w;

	for (v = g_vols; v != NULL; v = v->next)
		if (v->sm.state == NTFSMAC_VOL_GONE)
			CHECK(appear(v->bsd) == v);
	CHECK(vol_get_or_create("disk98s1") == NULL);
	CHECK_EQ_INT(count(), MAX_VOLS);

	gone(g_second);
#define HELD(set, clear)                                       \
	do {                                                   \
		set;                                           \
		CHECK(vol_get_or_create("disk98s1") == NULL);  \
		CHECK(strcmp(g_second->bsd, "disk10s1") == 0); \
		clear;                                         \
	} while (0)
	HELD(g_second->wk_live = true, g_second->wk_live = false);
	HELD(CHECK(vol_hold("disk10s1") == g_second), vol_release(g_second));
	HELD(g_second->stray_pending = true, g_second->stray_pending = false);
	HELD(copy_str(g_second->mountpoint, sizeof g_second->mountpoint, "/Volumes/X"), g_second->mountpoint[0] = '\0');
	HELD(g_second->mp_kept = true, g_second->mp_kept = false);
	HELD(g_second->recheck_queued = true, g_second->recheck_queued = false);
	vol_release(g_second); /* one too many: the count stays 0 */
	CHECK_EQ_INT(g_second->holds, 0);

	/* not NTFS, by the probe: taken first, although it went later */
	w = vol_find("disk20s1");
	CHECK(w != NULL);
	if (w == NULL)
		return;
	ntfsmac_probe_verdict_unknown(&pv);
	pv.is_ntfs = false;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&w->rec, &pv), NTFSMAC_DMN_OK);
	gone(w);
	CHECK(w->gone_not_ntfs && w->gone_seq > g_second->gone_seq);
	CHECK(appear("disk98s1") == w && !w->gone_not_ntfs);
	CHECK(vol_hold("disk97s1") == NULL && vol_find("disk20s1") == NULL);
}

static void test_takeover(void)
{
	appeared_arg ap;
	vol *v = g_second, *w;
	unsigned life = v->life, gen;

	/* 05: what the last disk left in the record (it is Gone, test_none()) */
	CHECK_EQ_INT(vol_state(v), NTFSMAC_VOL_GONE);
	v->session_id = 77;
	v->session_mode = NTFSMAC_VMODE_RW;
	v->volmark_held = v->device_busy = v->apple_mounted = true;
	v->keep.busy = v->relook.wanted = v->console_ask.manual = v->console_disk.set = true;
	v->uev.requested = true;
	copy_str(v->label, sizeof v->label, "OLD");
	v->want_unmount = v->write_error_noted = true;
	v->unmount_tries = v->tick_count = v->gone_reads = 3;
	v->um_end = v->unmounting_since = 9;
	v->um_child = -1;
	v->um.waiting = true;
	gen = v->um.gen;

	w = vol_get_or_create("disk96s1");
	CHECK(w == v && v->holds == 1);
	CHECK(vol_find("disk96s1") == v && vol_find("disk10s1") == NULL);
	CHECK(vol_get_or_create("disk96s1") == v); /* a second appearance before the first one is handled */
	vol_release(v);
	/* the queue of the old name can still have a job: its fields and the name are as before */
	CHECK(strcmp(v->bsd, "disk10s1") == 0 && v->life == life && v->um.waiting && v->want_unmount);
	/* everything else is forgotten */
	CHECK_EQ_INT(vol_state(v), NTFSMAC_VOL_GONE);
	CHECK(v->session_id == 0 && v->session_mode == NTFSMAC_VMODE_NONE && !v->uev.requested);
	CHECK(!v->volmark_held && !v->device_busy && !v->apple_mounted && v->label[0] == '\0');
	CHECK(!v->keep.busy && !v->relook.wanted && !v->console_ask.manual && !v->console_disk.set);

	memset(&ap, 0, sizeof ap);
	ap.v = v;
	ap.has_volume_path = true;
	copy_str(ap.volume_kind, sizeof ap.volume_kind, "exfat");
	CHECK(vol_appeared(v, &ap));
	vol_release(v);
	CHECK(strcmp(v->bsd, "disk96s1") == 0 && !v->recycled && v->holds == 0);
	CHECK_EQ_INT(vol_state(v), NTFSMAC_VOL_APPEARED);
	CHECK(v->life == life + 1 && !v->um.waiting && v->um.gen != gen);
	CHECK(!v->want_unmount && !v->write_error_noted && v->unmount_tries == 0 && v->tick_count == 0);
	CHECK(v->gone_reads == 0 && v->um_end == 0 && v->unmounting_since == 0 && v->um_child == 0);
	CHECK(v->apple_mounted && !v->dissent && strcmp(v->rec.kind, "exfat") == 0);
}

static void test_same_name(void)
{
	appeared_arg ap;
	vol *v = g_second;
	unsigned life = v->life;

	/* 06: the disk is known: nothing changes */
	copy_str(v->label, sizeof v->label, "NOW");
	memset(&ap, 0, sizeof ap);
	ap.v = v;
	ap.dissent = true;
	CHECK(!vol_appeared(v, &ap));
	CHECK(strcmp(v->label, "NOW") == 0 && !v->dissent && v->apple_mounted);
	/* its teardown still runs when the disk is gone: nothing is forgotten yet */
	v->volmark_held = true;
	vol_gone_forget(v);
	CHECK(v->volmark_held && strcmp(v->label, "NOW") == 0);
	/* gone, and another disk with the same name: a new disk, the same life of the record */
	gone(v);
	CHECK(!v->volmark_held && v->label[0] == '\0' && !v->apple_mounted);
	v->session_id = 78;
	v->mp_valid = true; /* a mount point that is kept stays (T-M7-27) */
	copy_str(v->mountpoint, sizeof v->mountpoint, "/Volumes/KEPT");
	CHECK(appear("disk96s1") == v);
	CHECK(v->session_id == 0 && v->dissent && v->life == life && strcmp(v->mountpoint, "/Volumes/KEPT") == 0);
	gone(v);
	v->mp_valid = false;
	CHECK(appear("disk96s1") == v && v->mountpoint[0] == '\0');
}

static void test_view(void)
{
	vol *v = g_second;
	vol_view o;
	ntfsmac_report_vol r;

#define EV(ev, mode, reason) CHECK_EQ_INT(sm_apply(v, (ev), (mode), (reason), NULL), NTFSMAC_DMN_OK)
#define SHOWN(st, mnt, why)                                                                               \
	do {                                                                                              \
		vol_view_locked(v, &o);                                                                   \
		vol_view_report(&o, &r);                                                                  \
		CHECK(strcmp(r.state, (st)) == 0 && strcmp(r.mount, (mnt)) == 0 && strcmp(r.reason, (why)) == 0); \
	} while (0)
	/* 07: this thread is the only one, so the lock is not needed */
	copy_str(v->label, sizeof v->label, "LABEL");
	SHOWN("Appeared", "none", "");
	CHECK(strcmp(r.bsd, "disk96s1") == 0 && strcmp(r.label, "LABEL") == 0 && r.mountpoint[0] == '\0');
	EV(NTFSMAC_VEV_START, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE);
	EV(NTFSMAC_VEV_PROBE_FAILED, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NO_CONSOLE_USER);
	SHOWN("Failed", "none", "no_console_user");
	sm_refail(v, NTFSMAC_VREASON_PASSIVE_MODE, "test");
	SHOWN("Failed", "none", "passive_mode");
	/* an event that the state refuses changes nothing */
	CHECK_EQ_INT(sm_apply(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL), NTFSMAC_DMN_E_STATE);
	SHOWN("Failed", "none", "passive_mode");
	EV(NTFSMAC_VEV_START, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE);
	SHOWN("Probing", "none", "");
	EV(NTFSMAC_VEV_PROBE_DONE, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE);
	CHECK_EQ_INT(sm_apply(v, NTFSMAC_VEV_DECIDED, NTFSMAC_VMODE_RO, NTFSMAC_VREASON_NONE, "dirty_flag"), NTFSMAC_DMN_OK);
	EV(NTFSMAC_VEV_MOUNTED, NTFSMAC_VMODE_RO, NTFSMAC_VREASON_NONE);
	SHOWN("Mounted", "ro", "dirty_flag");
	EV(NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE);
	SHOWN("Unmounting", "ro", "unmount_running");
	EV(NTFSMAC_VEV_UNMOUNTED, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE);
	SHOWN("Appeared", "none", "");
}

/* The check of the disk ends: what attach_run() stores. */
static void checked(vol *v, uint64_t serial)
{
	static ntfsmac_probe_verdict pv;

	ntfsmac_probe_verdict_unknown(&pv);
	pv.is_ntfs = true;
	pv.serial = serial;
	CHECK_EQ_INT(ntfsmac_volrec_set_verdict(&v->rec, &pv), NTFSMAC_DMN_OK);
}

static bool asked(const vol *v, uint64_t serial)
{
	vol_ask a = vol_ask_locked(v, &serial);

	return vol_is_asked_locked(v, &a);
}

static void test_asked_disk(void)
{
	const uint64_t mine = 0x0123456789ABCDEFull, other = 0x0123456789ABCDEEull;
	vol *v = g_second;
	vol_ask a, none;

	/* 08: at the request. The disk was not checked yet, its number was not read, it is another one, it is the one */
	gone(v);
	CHECK(appear("disk96s1") == v);
	CHECK(!asked(v, mine) && !asked(v, 0));
	checked(v, 0);
	CHECK(!asked(v, mine) && !asked(v, 0));
	checked(v, other);
	CHECK(!asked(v, mine) && !asked(v, 0));
	checked(v, mine);
	CHECK(asked(v, mine) && !asked(v, other) && !asked(v, 0));

	/* between the request and its turn the check of the same disk can change its number */
	a = vol_ask_locked(v, &mine);
	none = vol_ask_locked(v, NULL);
	CHECK(vol_is_asked_locked(v, &a) && vol_is_asked_locked(v, &none));
	checked(v, other);
	CHECK(!vol_is_asked_locked(v, &a) && vol_is_asked_locked(v, &none));
	checked(v, mine);
	CHECK(vol_is_asked_locked(v, &a));

	/* what became of a `mount` request: this one, an earlier one, and each end */
	v->mount_rq_started = v->mount_rq_skipped = v->mount_rq_changed = 6;
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &a), NTFSMAC_MOUNT_RQ_WAITING);
	v->mount_rq_skipped = 7;
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &a), NTFSMAC_MOUNT_RQ_NOT_STARTED);
	v->mount_rq_skipped = 6;
	v->mount_rq_started = 7;
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &a), NTFSMAC_MOUNT_RQ_BEGUN);
	v->mount_rq_changed = 7; /* found out after the start */
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &a), NTFSMAC_MOUNT_RQ_DISK_CHANGED);
	v->mount_rq_started = v->mount_rq_changed = 6;

	/* the disk goes: also while the record still has its verdict */
	CHECK_EQ_INT(sm_apply(v, NTFSMAC_VEV_DISK_GONE, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL), NTFSMAC_DMN_OK);
	CHECK(!vol_is_asked_locked(v, &a) && !asked(v, mine));
	CHECK(vol_is_asked_locked(v, &none));
	vol_gone_forget(v);
	CHECK(!vol_is_asked_locked(v, &a));
	/* another disk gets the name, and then it is a clone with the same number: not the disk of that request */
	CHECK(appear("disk96s1") == v);
	CHECK(!vol_is_asked_locked(v, &a));
	checked(v, mine);
	CHECK(!vol_is_asked_locked(v, &a) && vol_is_asked_locked(v, &none));
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &a), NTFSMAC_MOUNT_RQ_DISK_CHANGED);
	CHECK_EQ_INT(vol_mount_rq_locked(v, 7, &none), NTFSMAC_MOUNT_RQ_WAITING);
	/* a request that comes now names what has the name now: the number cannot tell a clone from the first disk */
	CHECK(asked(v, mine));
}

#endif /* __APPLE__ */

int main(void)
{
	test_never_reused();
	test_order();
#if defined(__APPLE__)
	test_full_table();
	test_none();
	test_takeover();
	test_same_name();
	test_view();
	test_asked_disk();
#endif
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
