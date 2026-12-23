/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Another driver's mount at attach time (T-M7-11; docs/ARCHITECTURE.md section 4.1 steps 3 and
 * 5, ADR-003). Pure C: the Disk Arbitration calls go through ntfsmac_claim_ops.
 *
 * A candidate of the filter of step 1 is not necessarily NTFS: MBR type 07 is also exFAT, the
 * GPT basic-data GUID is also FAT32 and exFAT. The probe cannot look before a mount is removed
 * (EBUSY on the open, U18), so the volume kind of Disk Arbitration decides alone whether a mount
 * may be removed: only Apple's NTFS driver ("ntfs") or a kind that is unknown. Whatever the
 * daemon took, it gives back: the dissent is released at every end of the attach flow that is not
 * our own mount, and a mount the daemon removed is asked for again.
 */
#include <string.h>

#include "da_filter.h"
#include "internal.h"

static bool has_ntfs(const char *s)
{
	size_t i, n = strlen(s);

	for (i = 0; i + 4 <= n; i++) {
		char a = s[i], b = s[i + 1], c = s[i + 2], d = s[i + 3];

		if ((a == 'n' || a == 'N') && (b == 't' || b == 'T') && (c == 'f' || c == 'F') &&
		    (d == 's' || d == 'S'))
			return true;
	}
	return false;
}

ntfsmac_kind_class ntfsmac_kind_classify(const char *kind)
{
	if (kind == NULL || kind[0] == '\0')
		return NTFSMAC_KIND_UNKNOWN; /* only "no kind at all" */
	if (strcmp(kind, "ntfs") == 0 || strcmp(kind, "NTFS") == 0)
		return NTFSMAC_KIND_NTFS;
	if (has_ntfs(kind))
		return NTFSMAC_KIND_OTHER_NTFS;
	if (strcmp(kind, NTFSMAC_DA_KIND_UNREADABLE) == 0)
		return NTFSMAC_KIND_OTHER;
	return NTFSMAC_KIND_NOT_NTFS;
}

ntfsmac_claim_result ntfsmac_claim_take(const ntfsmac_claim_ops *ops, const char *bsd, bool mounted,
					const char *kind, bool *we_unmounted)
{
	ntfsmac_kind_class k = ntfsmac_kind_classify(kind);
	ntfsmac_dmn_status st;

	if (we_unmounted != NULL)
		*we_unmounted = false;
	/* Known to be another file system, mounted or not: never unmounted, never probed. */
	if (k == NTFSMAC_KIND_NOT_NTFS)
		return NTFSMAC_CLAIM_NOT_NTFS;
	if (!mounted)
		return NTFSMAC_CLAIM_FREE;
	if (k == NTFSMAC_KIND_OTHER_NTFS || k == NTFSMAC_KIND_OTHER)
		return NTFSMAC_CLAIM_OTHER_DRIVER; /* not Apple's: left alone (section 8.4) */
	if (ops == NULL || ops->unmount == NULL)
		return NTFSMAC_CLAIM_UNMOUNT_FAILED;
	st = ops->unmount(ops->ctx, bsd);
	if (st == NTFSMAC_DMN_OK) {
		if (we_unmounted != NULL)
			*we_unmounted = true;
		return NTFSMAC_CLAIM_FREE;
	}
	if (st == NTFSMAC_DMN_E_STATE)
		return NTFSMAC_CLAIM_FREE; /* it was gone already: nothing of ours to give back */
	return NTFSMAC_CLAIM_UNMOUNT_FAILED;
}

bool ntfsmac_claim_finish(const ntfsmac_claim_ops *ops, const char *bsd, ntfsmac_vol_state end,
			  bool we_unmounted, bool device_free)
{
	if (end == NTFSMAC_VOL_MOUNTING || end == NTFSMAC_VOL_MOUNTED || end == NTFSMAC_VOL_UNMOUNTING)
		return false; /* our own volume keeps its dissent until the disk is gone */
	if (!device_free)
		return false; /* a worker may still hold the device: no other driver may mount it */
	if (ops == NULL || ops->release == NULL)
		return false;
	(void)ops->release(ops->ctx, bsd, we_unmounted);
	return true;
}

bool ntfsmac_claim_end(const ntfsmac_claim_ops *ops, const char *bsd, ntfsmac_vol_state end,
		       bool we_unmounted, bool device_free, ntfsmac_claim_keep *keep)
{
	bool ours = end == NTFSMAC_VOL_MOUNTING || end == NTFSMAC_VOL_MOUNTED || end == NTFSMAC_VOL_UNMOUNTING;
	bool unmounted = we_unmounted || (keep != NULL && keep->we_unmounted);
	bool released = ntfsmac_claim_finish(ops, bsd, end, unmounted, device_free);

	if (keep != NULL) {
		keep->busy = !released && !device_free && !ours;
		keep->we_unmounted = keep->busy && unmounted;
	}
	return released;
}

ntfsmac_claim_keep ntfsmac_claim_keep_merge(ntfsmac_claim_keep now, ntfsmac_claim_keep result,
					    bool same_request, bool released)
{
	if (same_request)
		return result;
	if (!released)
		now.we_unmounted = now.we_unmounted || result.we_unmounted;
	return now;
}

bool ntfsmac_verdict_not_ntfs(const ntfsmac_probe_verdict *pv)
{
	return pv != NULL && !pv->is_ntfs && !pv->bitlocker &&
	       (pv->reason_codes & NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NOT_NTFS)) != 0;
}

/* The device check found no holder, or knows no device (no worker of this volume ever had it). */
static bool check_free(ntfsmac_dmn_status check)
{
	return check == NTFSMAC_DMN_OK || check == NTFSMAC_DMN_E_STATE;
}

bool ntfsmac_settle_device_free(ntfsmac_dmn_status check, bool mount_left, bool volmark_free)
{
	return check_free(check) && !mount_left && volmark_free;
}

void ntfsmac_devbusy_note(bool *busy, ntfsmac_dmn_status check, bool mount_left)
{
	if (busy == NULL)
		return;
	if (mount_left || !check_free(check))
		*busy = true;
	else if (check == NTFSMAC_DMN_OK)
		*busy = false;
}

ntfsmac_dmn_status ntfsmac_devbusy_after_start(bool unreaped, ntfsmac_dmn_status check)
{
	return unreaped ? NTFSMAC_DMN_E_BUSY : check;
}

void ntfsmac_unreaped_hand_over(ntfsmac_unreaped_rec *r, pid_t pid, bool earlier_pending)
{
	if (r == NULL)
		return;
	if (pid <= 1 || (r->pid > 1 && earlier_pending))
		r->lost = true;
	if (pid > 1)
		r->pid = pid;
	r->gen++;
}

bool ntfsmac_unreaped_may_hold(const ntfsmac_unreaped_rec *r, bool pending)
{
	return r == NULL || r->lost || (r->pid > 1 && pending);
}

void ntfsmac_unreaped_reset(ntfsmac_unreaped_rec *r)
{
	if (r == NULL)
		return;
	r->pid = 0;
	r->lost = false;
}

bool ntfsmac_repair_recheck_wanted(bool busy, bool volmark_held)
{
	return busy && !volmark_held;
}

void ntfsmac_devbusy_reset(bool *busy)
{
	if (busy != NULL)
		*busy = false;
}

bool ntfsmac_relook_undecided(ntfsmac_dmn_status check)
{
	return check == NTFSMAC_DMN_E_TIMEOUT || check == NTFSMAC_DMN_E_IO;
}

void ntfsmac_relook_note(ntfsmac_relook *r, ntfsmac_dmn_status check, pid_t look_pid, bool again,
			 uint64_t now_ms)
{
	const unsigned made = again ? r->made + 1u : 0;
	const pid_t held = check == NTFSMAC_DMN_E_TIMEOUT ? look_pid : 0; /* E_IO leaves no child of its own */
	const bool stuck = again && held > 1 && held == r->pid; /* the same child: no new look was made */

	memset(r, 0, sizeof *r);
	if (!ntfsmac_relook_undecided(check))
		return;
	r->made = made;
	r->wanted = made < NTFSMAC_RELOOKS_MAX && !stuck;
	r->pid = held;
	r->stuck_ms = now_ms + NTFSMAC_RELOOK_STUCK_MS;
	r->not_before_ms = now_ms + (r->wanted && made > 0 ? 2000u << made : 0u);
}

bool ntfsmac_relook_due(const ntfsmac_relook *r, bool pending, uint64_t now_ms)
{
	return r->wanted && now_ms >= (r->pid > 1 && pending ? r->stuck_ms : r->not_before_ms);
}

bool ntfsmac_devbusy_free(bool busy, bool this_attach_free)
{
	return this_attach_free && !busy;
}

bool ntfsmac_devbusy_recheck_due(pid_t unreaped_pid, bool still_pending)
{
	return unreaped_pid > 1 && !still_pending;
}

bool ntfsmac_claim_device_free(bool busy, bool volmark_held, bool this_attach_free)
{
	return ntfsmac_devbusy_free(busy, this_attach_free) && !volmark_held;
}

ntfsmac_vol_reason ntfsmac_begin_gate(bool stopping, bool volmark_held)
{
	if (stopping)
		return NTFSMAC_VREASON_STOPPING;
	return volmark_held ? NTFSMAC_VREASON_SPAWN : NTFSMAC_VREASON_NONE;
}

ntfsmac_claim_look ntfsmac_claim_last_look(bool mount_requested, unsigned repairs)
{
	if (mount_requested)
		return NTFSMAC_CLAIM_LOOK_DROP;
	return repairs != 0 ? NTFSMAC_CLAIM_LOOK_LATER : NTFSMAC_CLAIM_LOOK_RELEASE;
}

ntfsmac_vol_mode ntfsmac_begin_publish(ntfsmac_dmn_status st, const ntfsmac_session_start *res, bool *held)
{
	*held = st != NTFSMAC_DMN_OK && !ntfsmac_session_device_free(res);
	if (st != NTFSMAC_DMN_OK)
		return NTFSMAC_VMODE_NONE;
	return res->mode == NTFSMAC_VMODE_RW ? NTFSMAC_VMODE_RW : NTFSMAC_VMODE_RO;
}

bool ntfsmac_session_device_free(const ntfsmac_session_start *res)
{
	return res != NULL && !res->device_held;
}

bool ntfsmac_session_end_device_free(const ntfsmac_session_end_result *res)
{
	return res != NULL && !res->device_held;
}
