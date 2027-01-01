/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The registry of the volumes (registry.h): find, hold, release, use again, forget, view, and the state of a record.
 */
#include "../common/posix.h"

#include "registry.h"

#if defined(__APPLE__)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ntfsmac/log.h"

pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
vol *g_vols;
static size_t g_nvols;
static uint64_t g_gone_seq; /* (m) */

/* Caller holds g_mu. */
vol *vol_find_locked(const char *bsd)
{
	vol *v;

	for (v = g_vols; v != NULL; v = v->next)
		if (v->recycled ? strcmp(v->next_bsd, bsd) == 0 : strcmp(v->bsd, bsd) == 0)
			return v;
	return NULL;
}

vol *vol_find(const char *bsd)
{
	vol *v;

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	pthread_mutex_unlock(&g_mu);
	return v;
}

/* The record has no session any more: the gates of repair and journal_clear are open. Caller holds g_mu. */
void session_forget(vol *v)
{
	v->session_id = 0;
	v->session_mode = NTFSMAC_VMODE_NONE;
}

/*
 * The worker handle describes one disk's device: a new disk must not be checked against it. The
 * record no longer describes that worker, so its re-check is dropped (T-M7-33). A pid still in
 * the handle cannot be above 1 here (the teardown and the failed start let go of it first); if it
 * were, it goes to the list of unreaped children, not away. Caller holds g_mu.
 */
static void worker_forget(vol *v)
{
	(void)ntfsmac_child_abandon(&v->worker);
	ntfsmac_unreaped_reset(&v->unreaped);
	memset(&v->worker, 0, sizeof v->worker);
	v->worker.pid = -1;
	v->worker.dev_known = false;
}

/*
 * Forget what the record knows of its disk. This is the one list of these fields: a new field that says something
 * about the disk, and not about the name or a session, goes here. It is called when a disk appears, when it goes,
 * and when the record is taken over for another name; what one of these does besides has its reason there.
 * Caller holds g_mu.
 */
static void disk_facts_forget_locked(vol *v)
{
	v->label[0] = '\0';
	v->reason_token[0] = '\0';
	v->apple_mounted = false;
	v->dissent = false;
	memset(&v->keep, 0, sizeof v->keep);
	ntfsmac_volrec_reset(&v->rec);          /* the last probe was of another disk (T-M7-16) */
	ntfsmac_devbusy_reset(&v->device_busy);
	memset(&v->relook, 0, sizeof v->relook);
	v->volmark_held = false;                /* T-M7-30: the hold of a volmark ends with its disk */
	memset(&v->console_ask, 0, sizeof v->console_ask); /* the next disk gets the automatic attach */
	memset(&v->console_disk, 0, sizeof v->console_disk);
}

/*
 * Take over a Gone record for `bsd` when the table is full (T-M7-15; ntfsmac_vol_reuse_pick()).
 * The memory is reused in place and never freed, so a pointer that a block or a request still
 * holds stays valid. A record is taken only when nothing can act on it any more (no live worker,
 * no appearance or stray action queued, no request holding it); a block queued for the old name
 * before this point runs before the new appearance (same serial queue) and sees state Gone, in which
 * no block does anything with the volume. (stray_run() still unmounts the stray mounts it was given,
 * T-M7-78; it takes them from its own argument.) The record is found by the new name at once; the name
 * itself (`bsd`, read by the queue's blocks without the lock) and the fields the queue owns are
 * changed by appeared_run(), on that queue (vol_recycled_reset). The queue keeps its first label.
 * Caller holds g_mu.
 */
static vol *vol_reuse_locked(const char *bsd)
{
	ntfsmac_vol_slot slots[MAX_VOLS];
	vol *recs[MAX_VOLS];
	size_t n = 0;
	long k;
	vol *v;

	for (v = g_vols; v != NULL && n < MAX_VOLS; v = v->next) {
		memset(&slots[n], 0, sizeof slots[n]);
		slots[n].state = v->sm.state;
		slots[n].worker_live = v->wk_live;
		/* T-M7-27: a record that still has a mount point (a mount left after its teardown) is
		 * pending: the watcher knows that mount as this record's own */
		slots[n].pending = v->holds != 0 || v->stray_pending || v->recycled || v->mountpoint[0] != '\0' ||
				   v->mp_kept || v->recheck_queued; /* T-M7-33: the re-check reads the worker handle */
		slots[n].not_ntfs = v->gone_not_ntfs;
		slots[n].gone_seq = v->gone_seq;
		recs[n++] = v;
	}
	k = ntfsmac_vol_reuse_pick(slots, n);
	if (k < 0)
		return NULL;
	v = recs[k];
	NTFSMAC_LOGI("%s: the volume table is full; the record of %s (gone) is reused", bsd, v->bsd);
	disk_facts_forget_locked(v);
	/* the new name; appeared_run() makes it the record's own */
	copy_str(v->next_bsd, sizeof v->next_bsd, bsd);
	v->recycled = true;
	/* Gone until the first appearance under that name */
	ntfsmac_volume_init(&v->sm);
	v->sm.state = NTFSMAC_VOL_GONE;
	v->gone_not_ntfs = false; /* what the disk that went was: the choice above used it */
	/* the last session of the old name and its worker; a record with a mount point is not taken (above) */
	session_forget(v);
	ntfsmac_uev_reset(&v->uev);
	worker_forget(v);
	v->mountpoint[0] = '\0';
	return v;
}

/* On the volume's queue: the fields the queue owns, after a takeover by a new name. */
static void vol_recycled_reset(vol *v)
{
	bool recycled;

	pthread_mutex_lock(&g_mu);
	recycled = v->recycled;
	if (recycled)
		copy_str(v->bsd, sizeof v->bsd, v->next_bsd);
	v->recycled = false;
	pthread_mutex_unlock(&g_mu);
	if (!recycled)
		return;
	v->life++; /* a deferred job of the old name (um_retry) sees it and does nothing */
	ntfsmac_umwait_cancel(&v->um);
	v->write_error_noted = false;
	v->want_unmount = false;
	v->unmount_tries = 0;
	v->um_child = 0;
	v->um_end = 0;
	v->tick_count = 0;
	v->unmounting_since = 0;
	v->gone_reads = 0;
}

/*
 * The record of a BSD name lives as long as the daemon: a name that comes back (names are reused)
 * gets the same record, so a queued block never points at freed memory. With the table full, a
 * Gone record that nothing holds is taken over (vol_reuse_locked). The record is returned held
 * (`holds`): the caller queues the appearance and appeared_run() lets go of it.
 */
vol *vol_get_or_create(const char *bsd)
{
	vol *v;
	char qname[64];

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v == NULL && g_nvols < MAX_VOLS) {
		v = calloc(1, sizeof *v);
		if (v != NULL) {
			copy_str(v->bsd, sizeof v->bsd, bsd);
			snprintf(qname, sizeof qname, "org.ntfs-macos.vol.%s", bsd);
			v->q = dispatch_queue_create(qname, DISPATCH_QUEUE_SERIAL);
			if (v->q == NULL) {
				free(v);
				v = NULL;
			} else {
				ntfsmac_volume_init(&v->sm);
				v->sm.state = NTFSMAC_VOL_GONE; /* until the first appearance */
				v->errrd = -1;
				v->worker.pid = -1;
				v->next = g_vols;
				g_vols = v;
				g_nvols++;
			}
		}
	} else if (v == NULL) {
		v = vol_reuse_locked(bsd);
	}
	if (v != NULL)
		v->holds++;
	pthread_mutex_unlock(&g_mu);
	return v;
}

/* A control request's hold on a record, so that it is not taken over while the request runs. */
vol *vol_hold(const char *bsd)
{
	vol *v;

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL)
		v->holds++;
	pthread_mutex_unlock(&g_mu);
	return v;
}

void vol_release(vol *v)
{
	pthread_mutex_lock(&g_mu);
	if (v->holds > 0)
		v->holds--;
	pthread_mutex_unlock(&g_mu);
}

vol_ask vol_ask_locked(const vol *v, const uint64_t *serial)
{
	return (vol_ask){ .set = serial != NULL, .serial = serial != NULL ? *serial : 0, .gone_seq = v->gone_seq };
}

bool vol_is_asked_locked(const vol *v, const vol_ask *a)
{
	const ntfsmac_probe_verdict *pv = ntfsmac_volrec_verdict(&v->rec);

	if (!a->set)
		return true;
	return v->sm.state != NTFSMAC_VOL_GONE && v->gone_seq == a->gone_seq && pv != NULL && pv->serial != 0 &&
	       pv->serial == a->serial;
}

ntfsmac_mount_rq_state vol_mount_rq_locked(const vol *v, unsigned id, const vol_ask *a)
{
	if (v->mount_rq_changed == id) /* before `started`: the attach can find it out after its start */
		return NTFSMAC_MOUNT_RQ_DISK_CHANGED;
	if (v->mount_rq_started == id)
		return NTFSMAC_MOUNT_RQ_BEGUN;
	if (v->mount_rq_skipped == id)
		return NTFSMAC_MOUNT_RQ_NOT_STARTED;
	/* still queued, and its disk went: it will not start, and what the record shows is another disk's */
	return vol_is_asked_locked(v, a) ? NTFSMAC_MOUNT_RQ_WAITING : NTFSMAC_MOUNT_RQ_DISK_CHANGED;
}

/* The record part of sm_apply(). Caller holds g_mu; `*before` is the state the event found. */
ntfsmac_vol_result sm_apply_locked(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode,
				   ntfsmac_vol_reason reason, const char *token,
				   ntfsmac_vol_state *before_out)
{
	ntfsmac_vol_event_arg arg;
	ntfsmac_vol_result r;
	ntfsmac_vol_state before;
	ntfsmac_vol_reason before_reason;

	arg.mode = mode;
	arg.reason = reason;
	before = v->sm.state;
	before_reason = v->sm.reason;
	r = ntfsmac_volume_apply(&v->sm, ev, &arg);
	if (r == NTFSMAC_VRES_OK && v->sm.state == NTFSMAC_VOL_GONE && before != NTFSMAC_VOL_GONE) {
		v->gone_seq = ++g_gone_seq; /* the order of reuse (T-M7-15) */
		/* taken now: the record forgets the verdict of a disk that went (T-M7-16); "not NTFS"
		 * is the reason NOT_NTFS, from the volume kind or from the probe (T-M7-11) */
		v->gone_not_ntfs = before_reason == NTFSMAC_VREASON_NOT_NTFS ||
				   (ntfsmac_volrec_verdict(&v->rec) != NULL &&
				    !ntfsmac_volrec_verdict(&v->rec)->is_ntfs);
	}
	if (r == NTFSMAC_VRES_OK) {
		if (token != NULL)
			copy_str(v->reason_token, sizeof v->reason_token, token);
		else if (v->sm.reason != NTFSMAC_VREASON_NONE)
			copy_str(v->reason_token, sizeof v->reason_token,
				 ntfsmac_report_vreason_token(v->sm.reason));
		else if (ev == NTFSMAC_VEV_START || v->sm.state == NTFSMAC_VOL_APPEARED ||
			 v->sm.state == NTFSMAC_VOL_GONE)
			v->reason_token[0] = '\0';
	}
	*before_out = before;
	return r;
}

/* The log part of sm_apply(), after g_mu is released. */
ntfsmac_dmn_status sm_applied(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_state before,
			      ntfsmac_vol_result r)
{
	if (r != NTFSMAC_VRES_OK) {
		NTFSMAC_LOGW("%s: event %s refused in state %s: %s", v->bsd, ntfsmac_vol_event_name(ev),
			     ntfsmac_vol_state_name(before), ntfsmac_vol_result_name(r));
		return r == NTFSMAC_VRES_MODE_MISMATCH ? NTFSMAC_DMN_E_DENIED : NTFSMAC_DMN_E_STATE;
	}
	NTFSMAC_LOGI("%s: %s -> %s", v->bsd, ntfsmac_vol_event_name(ev),
		     ntfsmac_vol_state_name(v->sm.state));
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status sm_apply(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode,
			    ntfsmac_vol_reason reason, const char *token)
{
	ntfsmac_vol_result r;
	ntfsmac_vol_state before;

	pthread_mutex_lock(&g_mu);
	r = sm_apply_locked(v, ev, mode, reason, token, &before);
	pthread_mutex_unlock(&g_mu);
	return sm_applied(v, ev, before, r);
}

/*
 * Failed to Failed with another reason in one critical section (ntfsmac_volume_refail), so
 * `list`, `status` and a `mount` request never see the Probing in between; one log line.
 */
void sm_refail(vol *v, ntfsmac_vol_reason reason, const char *why)
{
	ntfsmac_vol_result r;

	pthread_mutex_lock(&g_mu);
	r = ntfsmac_volume_refail(&v->sm, reason);
	if (r == NTFSMAC_VRES_OK)
		copy_str(v->reason_token, sizeof v->reason_token, ntfsmac_report_vreason_token(reason));
	pthread_mutex_unlock(&g_mu);
	if (r == NTFSMAC_VRES_OK)
		NTFSMAC_LOGI("%s: -> Failed %s (%s)", v->bsd, ntfsmac_report_vreason_token(reason), why);
	else
		NTFSMAC_LOGW("%s: Failed %s refused: %s", v->bsd, ntfsmac_report_vreason_token(reason),
			     ntfsmac_vol_result_name(r));
}

ntfsmac_vol_state vol_state(vol *v)
{
	ntfsmac_vol_state s;

	pthread_mutex_lock(&g_mu);
	s = v->sm.state;
	pthread_mutex_unlock(&g_mu);
	return s;
}

/*
 * A disk appeared under the name of this record: it is a new disk, whatever the name had before
 * (T-M7-16), so everything that describes a disk is forgotten first. Caller holds g_mu.
 */
static void vol_reset_for_appearance(vol *v, const appeared_arg *ap)
{
	disk_facts_forget_locked(v);
	/* what Disk Arbitration says of the new disk */
	v->apple_mounted = ap->has_volume_path;
	v->dissent = ap->dissent;
	ntfsmac_volrec_set_kind(&v->rec, ap->volume_kind);
	ntfsmac_volume_init(&v->sm); /* Appeared */
	/* T-M7-27: a mount point kept because its mount outlived the teardown stays, with its identity */
	if (!v->mp_valid) {
		v->mountpoint[0] = '\0';
		v->mnt_has_id = false;
	}
	session_forget(v); /* none runs on a new disk: the gates of repair and journal_clear are open */
	worker_forget(v);  /* its device was that of the old disk */
}

/*
 * On the volume's queue, at the start of the handling of an appearance: the record is that of a new disk, in state
 * Appeared. False: the disk is known already (the record is not Gone), and nothing was changed.
 */
bool vol_appeared(vol *v, const appeared_arg *ap)
{
	vol_recycled_reset(v);
	pthread_mutex_lock(&g_mu);
	if (v->sm.state != NTFSMAC_VOL_GONE) {
		pthread_mutex_unlock(&g_mu);
		return false;
	}
	vol_reset_for_appearance(v, ap);
	pthread_mutex_unlock(&g_mu);
	return true;
}

/*
 * On the volume's queue, at the end of the handling of a disk that went: forget what the record knows of it, unless
 * its teardown still runs.
 */
void vol_gone_forget(vol *v)
{
	pthread_mutex_lock(&g_mu);
	if (v->sm.state == NTFSMAC_VOL_GONE) {
		disk_facts_forget_locked(v);
		/*
		 * Its device is never checked again (T-M7-33). The worker handle itself stays until the next disk: no
		 * check reads it in state Gone. A session that ran was ended, and forgotten, by the teardown before.
		 */
		ntfsmac_unreaped_reset(&v->unreaped);
	}
	pthread_mutex_unlock(&g_mu);
}

/* Caller holds g_mu. */
void vol_view_locked(const vol *v, vol_view *o)
{
	copy_str(o->bsd, sizeof o->bsd, v->bsd);
	copy_str(o->label, sizeof o->label, v->label);
	copy_str(o->mountpoint, sizeof o->mountpoint, v->mountpoint);
	copy_str(o->reason, sizeof o->reason, v->reason_token);
	o->state = ntfsmac_vol_state_name(v->sm.state);
	o->mount = "none";
	if (v->sm.state == NTFSMAC_VOL_MOUNTED || v->sm.state == NTFSMAC_VOL_UNMOUNTING)
		o->mount = v->sm.mode == NTFSMAC_VMODE_RW ? "rw" : "ro";
	if (v->sm.state == NTFSMAC_VOL_FAILED && o->reason[0] == '\0')
		copy_str(o->reason, sizeof o->reason, ntfsmac_report_vreason_token(v->sm.reason));
	/* Unmounting: the unmount is still running, do not unplug the disk (T-M7-60) */
	if (ntfsmac_volume_shown_reason(&v->sm) != NULL)
		copy_str(o->reason, sizeof o->reason, ntfsmac_volume_shown_reason(&v->sm));
}

void vol_view_report(const vol_view *o, ntfsmac_report_vol *r)
{
	r->bsd = o->bsd;
	r->label = o->label;
	r->state = o->state;
	r->mount = o->mount;
	r->mountpoint = o->mountpoint;
	r->reason = o->reason;
}

#else

/* No libdispatch: nothing to build (the daemon is macOS only). */
typedef int ntfsmac_registry_unused;

#endif
