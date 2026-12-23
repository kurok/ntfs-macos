/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-UMV-*: the verify-after rule for unmount answers (main.c unmount_run and its callers have
 * no seam of their own, so the rule is the pure helper ntfsmac_unmount_verify() and this test
 * replays the decision of unmount_run with the unmount hooks, a fake mount list and the real
 * volume state machine), and the 30 s bound of the Unmounting safety net.
 *
 * U-DMN-UMV-01 (T-M7-60): the decision after an unmount call, ntfsmac_unmount_outcome_of(), for
 * every status with the mount present and gone. U-DMN-UMV-02 (T-M7-60): the same decision replayed
 * as unmount_run() takes it, with the real state machine: a time-out with the mount gone keeps the
 * volume Unmounting, refuses a `mount` with "unmount_running" and shows that reason, and the
 * worker's end then takes it to Appeared (or Gone); a busy or timed-out call with the mount present
 * goes back to Mounted. U-DMN-UMV-03 (T-M7-60): the tick's look at a Mounted volume whose mount
 * left the mount table while the worker runs (ntfsmac_mount_gone_while_mounted()).
 */
#include <errno.h>
#include <string.h>

#include "check.h"
#include "statemachine_common.h"
#include "unmount_impl.h"

typedef struct fake {
	int err;         /* errno of unmount(2); 0 = it returns 0 */
	bool mounted;    /* the fake mount table still lists the mount */
	bool drop_on_ok; /* a successful unmount(2) removes the mount */
	unsigned calls;
} fake;

static int f_unmount(void *ctx, const char *path, bool force)
{
	fake *f = ctx;

	(void)path;
	(void)force;
	f->calls++;
	if (f->err != 0) {
		errno = f->err;
		return -1;
	}
	if (f->drop_on_ok)
		f->mounted = false;
	return 0;
}

/* The decision of unmount_run: Mounted -> Unmounting, the call, the verified answer, UNMOUNT_BUSY. */
static ntfsmac_dmn_status replay(fake *f, ntfsmac_volume *v)
{
	ntfsmac_unmount_hooks h = { f_unmount, NULL, NULL, f };
	ntfsmac_unmount_opts o = { false, 0, false };
	ntfsmac_vol_event_arg a = { NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE };
	ntfsmac_dmn_status st;

	ntfsmac_dmn_status raw;

	must(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE);
	raw = ntfsmac_unmount_run("/Volumes/X", &o, NULL, &h);
	st = ntfsmac_unmount_verify(raw, f->mounted);
	if (ntfsmac_unmount_outcome_of(raw, f->mounted) == NTFSMAC_UMO_MOUNTED)
		CHECK_EQ_INT(ntfsmac_volume_apply(v, NTFSMAC_VEV_UNMOUNT_BUSY, &a), NTFSMAC_VRES_OK);
	return st;
}

/*
 * The decision of unmount_run() for an answer that the hooks cannot give (a time-out comes from the
 * bound of the child, mountwatch.c): Mounted -> Unmounting, the answer, UNMOUNT_BUSY only when the
 * outcome is MOUNTED.
 */
static void replay_answer(ntfsmac_volume *v, ntfsmac_dmn_status answer, bool mounted)
{
	ntfsmac_vol_event_arg a = { NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE };

	ntfsmac_vol_event ev;

	must(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE);
	ev = ntfsmac_unmount_failed_event(answer, mounted); /* what unmount_settle() in main.c applies */
	if (ev != NTFSMAC_VEV_COUNT_)
		CHECK_EQ_INT(ntfsmac_volume_apply(v, ev, &a), NTFSMAC_VRES_OK);
}

static bool streq(const char *a, const char *b)
{
	return a != NULL && b != NULL && strcmp(a, b) == 0;
}

/* U-DMN-UMV-01 */
static void test_outcome_table(void)
{
	static const ntfsmac_dmn_status not_ok[] = { NTFSMAC_DMN_E_TIMEOUT, NTFSMAC_DMN_E_BUSY,
						     NTFSMAC_DMN_E_IO,      NTFSMAC_DMN_E_DENIED,
						     NTFSMAC_DMN_E_INVAL,   NTFSMAC_DMN_E_NOTIMPL,
						     NTFSMAC_DMN_E_RANGE };
	size_t i;

	/* the four rows of the finding */
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_E_TIMEOUT, false), NTFSMAC_UMO_STILL_RUNNING);
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_E_BUSY, true), NTFSMAC_UMO_MOUNTED);
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_E_TIMEOUT, true), NTFSMAC_UMO_MOUNTED);
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_OK, false), NTFSMAC_UMO_UNMOUNTING);
	/* the verify-after rule stays: OK with the mount present is busy, "not a mount" with it gone OK */
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_OK, true), NTFSMAC_UMO_MOUNTED);
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_E_STATE, false), NTFSMAC_UMO_UNMOUNTING);
	CHECK_EQ_INT(ntfsmac_unmount_outcome_of(NTFSMAC_DMN_E_STATE, true), NTFSMAC_UMO_MOUNTED);
	/* every other failure: the mount table decides */
	for (i = 0; i < sizeof not_ok / sizeof not_ok[0]; i++) {
		CHECK_EQ_INT(ntfsmac_unmount_outcome_of(not_ok[i], false), NTFSMAC_UMO_STILL_RUNNING);
		CHECK_EQ_INT(ntfsmac_unmount_outcome_of(not_ok[i], true), NTFSMAC_UMO_MOUNTED);
		/* the event main.c applies: none with the mount gone, UNMOUNT_BUSY with it present */
		CHECK_EQ_INT(ntfsmac_unmount_failed_event(not_ok[i], false), NTFSMAC_VEV_COUNT_);
		CHECK_EQ_INT(ntfsmac_unmount_failed_event(not_ok[i], true), NTFSMAC_VEV_UNMOUNT_BUSY);
	}
	CHECK_EQ_INT(ntfsmac_unmount_failed_event(NTFSMAC_DMN_OK, true), NTFSMAC_VEV_UNMOUNT_BUSY);
	CHECK_EQ_INT(ntfsmac_unmount_failed_event(NTFSMAC_DMN_OK, false), NTFSMAC_VEV_COUNT_);
}

/* U-DMN-UMV-03: the tick's look at a Mounted volume whose mount went without the daemon's call */
static bool look(unsigned *n, ntfsmac_vol_state st, bool mp, bool alive, int seen)
{
	return ntfsmac_mount_gone_while_mounted(n, st, mp, alive, seen);
}

static void test_gone_while_mounted(void)
{
	ntfsmac_volume v;
	ntfsmac_vol_event_arg a = { NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE };
	unsigned s, n;

	/* two looks in a row that find the mount gone: the first never acts (one read can miss it) */
	n = 0;
	CHECK(!look(&n, NTFSMAC_VOL_MOUNTED, true, true, 0));
	CHECK_EQ_INT(n, 1);
	CHECK(look(&n, NTFSMAC_VOL_MOUNTED, true, true, 0));
	CHECK_EQ_INT(n, 0);
	/* a look in between that finds it present, an unreadable table or no live worker starts over */
	{
		static const struct {
			ntfsmac_vol_state st;
			bool mp, alive;
			int seen;
		} reset[] = { { NTFSMAC_VOL_MOUNTED, true, true, 1 },
			      { NTFSMAC_VOL_MOUNTED, true, true, -1 },
			      { NTFSMAC_VOL_MOUNTED, false, true, 0 },
			      { NTFSMAC_VOL_MOUNTED, true, false, 0 },
			      { NTFSMAC_VOL_MOUNTING, true, true, 0 },
			      { NTFSMAC_VOL_UNMOUNTING, true, true, 0 } };
		size_t i;

		for (i = 0; i < sizeof reset / sizeof reset[0]; i++) {
			n = 0;
			CHECK(!look(&n, NTFSMAC_VOL_MOUNTED, true, true, 0));
			CHECK(!look(&n, reset[i].st, reset[i].mp, reset[i].alive, reset[i].seen));
			CHECK_EQ_INT(n, 0);
			CHECK(!look(&n, NTFSMAC_VOL_MOUNTED, true, true, 0));
			CHECK(look(&n, NTFSMAC_VOL_MOUNTED, true, true, 0));
		}
	}
	/* never in any other state, however often */
	for (s = 0; s < (unsigned)NTFSMAC_VOL_STATE_COUNT_; s++)
		if (s != (unsigned)NTFSMAC_VOL_MOUNTED) {
			n = 0;
			CHECK(!look(&n, (ntfsmac_vol_state)s, true, true, 0));
			CHECK(!look(&n, (ntfsmac_vol_state)s, true, true, 0));
			CHECK(!look(&n, (ntfsmac_vol_state)s, true, true, 0));
		}
	/* what the tick then does: UNMOUNT, so the status says unmount_running; the teardown ends it */
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	n = 0;
	CHECK(!look(&n, v.state, true, true, 0));
	CHECK(look(&n, v.state, true, true, 0));
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_UNMOUNT, &a), NTFSMAC_VRES_OK);
	CHECK(streq(ntfsmac_volume_shown_reason(&v), "unmount_running"));
	CHECK(!look(&n, v.state, true, true, 0)); /* not again in Unmounting */
	CHECK(!look(&n, v.state, true, true, 0));
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_UNMOUNTED, &a), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_APPEARED);
}

/* U-DMN-UMV-02 */
static void test_outcome_replay(void)
{
	ntfsmac_volume v;
	ntfsmac_vol_event_arg a = { NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE };

	/* (timeout, gone): Unmounting, as for an OK; never back to Mounted */
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	CHECK(ntfsmac_volume_shown_reason(&v) == NULL);
	replay_answer(&v, NTFSMAC_DMN_E_TIMEOUT, false);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);
	CHECK_EQ_INT(v.mode, NTFSMAC_VMODE_RW); /* list still says rw while the data is written */
	CHECK(streq(ntfsmac_volume_mount_refusal(&v), "unmount_running"));
	CHECK(!ntfsmac_volume_accepts_mount(&v));
	CHECK(streq(ntfsmac_volume_shown_reason(&v), "unmount_running"));
	/* the worker ends: the teardown's UNMOUNTED */
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_UNMOUNTED, &a), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_APPEARED);
	CHECK(ntfsmac_volume_mount_refusal(&v) == NULL);
	CHECK(ntfsmac_volume_shown_reason(&v) == NULL);

	/* (timeout, gone) and then the disk goes: still Unmounting until the teardown, then Gone */
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	replay_answer(&v, NTFSMAC_DMN_E_TIMEOUT, false);
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_DISK_GONE, &a), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);
	CHECK(streq(ntfsmac_volume_mount_refusal(&v), "unmount_running"));
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_UNMOUNTED, &a), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_GONE);

	/* (busy, present) and (timeout, present): back to Mounted, as before */
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	replay_answer(&v, NTFSMAC_DMN_E_BUSY, true);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_MOUNTED);
	CHECK(streq(ntfsmac_volume_mount_refusal(&v), "wrong_state"));
	CHECK(ntfsmac_volume_shown_reason(&v) == NULL);
	replay_answer(&v, NTFSMAC_DMN_E_TIMEOUT, true);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_MOUNTED);

	/* (OK, gone): Unmounting as before; the same reason is shown */
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RO, false);
	replay_answer(&v, NTFSMAC_DMN_OK, false);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);
	CHECK(streq(ntfsmac_volume_shown_reason(&v), "unmount_running"));
	CHECK(ntfsmac_volume_shown_reason(NULL) == NULL);
}

int main(void)
{
	fake f;
	ntfsmac_volume v;

	test_outcome_table();
	test_outcome_replay();
	test_gone_while_mounted();

	/* the helper */
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_OK, false), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_OK, true), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_STATE, false), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_STATE, true), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_BUSY, true), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_BUSY, false), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_TIMEOUT, false), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(ntfsmac_unmount_verify(NTFSMAC_DMN_E_DENIED, true), NTFSMAC_DMN_E_DENIED);

	/* (a) EINVAL while the mount is still listed: back to Mounted; a later unmount works */
	memset(&f, 0, sizeof f);
	f.err = EINVAL;
	f.mounted = true;
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	CHECK_EQ_INT(replay(&f, &v), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_MOUNTED);
	f.err = 0;
	f.drop_on_ok = true;
	CHECK_EQ_INT(replay(&f, &v), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);
	CHECK(!f.mounted);

	/* (b) unmount(2) returns 0 but the mount stays: the same */
	memset(&f, 0, sizeof f);
	f.mounted = true;
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	CHECK_EQ_INT(replay(&f, &v), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_MOUNTED);
	f.drop_on_ok = true;
	CHECK_EQ_INT(replay(&f, &v), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);

	/* (c) EINVAL with the mount gone: Unmounting, as before */
	memset(&f, 0, sizeof f);
	f.err = EINVAL;
	v = volume_in(NTFSMAC_VOL_MOUNTED, NTFSMAC_VMODE_RW, false);
	CHECK_EQ_INT(replay(&f, &v), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_UNMOUNTING);

	/* (d) the safety net's bound */
	CHECK(!ntfsmac_unmount_stuck(0, 100000, 30000)); /* not tracked */
	CHECK(!ntfsmac_unmount_stuck(1000, 30999, 30000));
	CHECK(ntfsmac_unmount_stuck(1000, 31000, 30000));
	CHECK(!ntfsmac_unmount_stuck(5000, 1000, 30000)); /* a clock that went back */

	/* rule 3: the evidence takes the raw answer (main.c: answer == OK ? verified : answer) */
	{
		ntfsmac_unmount_ev e;
		ntfsmac_dmn_status raw;

		ntfsmac_uev_begin(&e, 7);
		raw = NTFSMAC_DMN_E_STATE; /* EINVAL, mount gone: verified OK, but the mount merely vanished */
		CHECK_EQ_INT(ntfsmac_unmount_verify(raw, false), NTFSMAC_DMN_OK);
		ntfsmac_uev_note_unmount_call(&e, raw == NTFSMAC_DMN_OK ? NTFSMAC_DMN_OK : raw, false);
		CHECK(!e.requested);
		raw = NTFSMAC_DMN_OK; /* a real OK with the mount gone */
		ntfsmac_uev_note_unmount_call(&e, ntfsmac_unmount_verify(raw, false), false);
		CHECK(e.requested);
		ntfsmac_uev_note_unmount_call(&e, ntfsmac_unmount_verify(raw, true), true); /* OK, mount stays */
		CHECK(!e.requested);
	}

	if (g_failures != 0)
		return 1;
	printf("unmount_verify_test: ok\n");
	return 0;
}
