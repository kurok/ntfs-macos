/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Per-session bookkeeping of rule 3 of the clean-session proof (ARCHITECTURE section 7): what the
 * daemon knows about the unmount of one session. Pure, no locking (the caller holds g_mu).
 */
#include "internal.h"

#include <stdio.h>
#include <string.h>

void ntfsmac_uev_begin(ntfsmac_unmount_ev *e, uint64_t session_id)
{
	memset(e, 0, sizeof *e);
	e->session_id = session_id;
}

void ntfsmac_uev_reset(ntfsmac_unmount_ev *e)
{
	memset(e, 0, sizeof *e);
}

void ntfsmac_uev_note_unmount_call(ntfsmac_unmount_ev *e, ntfsmac_dmn_status st, bool still_mounted)
{
	/* Only a call that returned OK and left no mount counts; a timeout or a busy answer never. */
	e->requested = st == NTFSMAC_DMN_OK && !still_mounted;
}

void ntfsmac_uev_unmount_failed(ntfsmac_unmount_ev *e)
{
	e->requested = false;
}

ntfsmac_dmn_status ntfsmac_unmount_verify(ntfsmac_dmn_status st, bool still_mounted)
{
	if (st != NTFSMAC_DMN_OK && st != NTFSMAC_DMN_E_STATE)
		return st;
	return still_mounted ? NTFSMAC_DMN_E_BUSY : NTFSMAC_DMN_OK;
}

ntfsmac_unmount_outcome ntfsmac_unmount_outcome_of(ntfsmac_dmn_status answer, bool still_mounted)
{
	if (ntfsmac_unmount_verify(answer, still_mounted) == NTFSMAC_DMN_OK)
		return NTFSMAC_UMO_UNMOUNTING;
	return still_mounted ? NTFSMAC_UMO_MOUNTED : NTFSMAC_UMO_STILL_RUNNING;
}

ntfsmac_vol_event ntfsmac_unmount_failed_event(ntfsmac_dmn_status answer, bool still_mounted)
{
	return ntfsmac_unmount_outcome_of(answer, still_mounted) == NTFSMAC_UMO_MOUNTED ? NTFSMAC_VEV_UNMOUNT_BUSY
											 : NTFSMAC_VEV_COUNT_;
}

bool ntfsmac_mount_gone_while_mounted(unsigned *gone_reads, ntfsmac_vol_state state, bool mp_valid,
				      bool worker_alive, int mount_seen)
{
	if (state != NTFSMAC_VOL_MOUNTED || !mp_valid || !worker_alive || mount_seen != 0) {
		*gone_reads = 0;
		return false;
	}
	if (*gone_reads < NTFSMAC_GONE_READS)
		(*gone_reads)++;
	if (*gone_reads < NTFSMAC_GONE_READS)
		return false;
	*gone_reads = 0;
	return true;
}

bool ntfsmac_unmount_stuck(uint64_t since_ms, uint64_t now_ms, uint64_t bound_ms)
{
	return since_ms != 0 && now_ms >= since_ms && now_ms - since_ms >= bound_ms;
}

bool ntfsmac_uev_bind(ntfsmac_unmount_ev *e, uint64_t current_session, const char *bsd)
{
	if (e->session_id == 0 || e->session_id != current_session || bsd == NULL || bsd[0] == '\0' ||
	    strlen(bsd) >= sizeof e->fuse_bsd)
		return false;
	if (e->fuse_bsd[0] != '\0') /* bound already: keep the first disk (T-M7-59) */
		return strcmp(e->fuse_bsd, bsd) == 0;
	strcpy(e->fuse_bsd, bsd);
	return true;
}

bool ntfsmac_uev_da_gone(ntfsmac_unmount_ev *e, uint64_t current_session, const char *bsd)
{
	if (e->session_id == 0 || e->session_id != current_session || e->fuse_bsd[0] == '\0' ||
	    bsd == NULL || strcmp(e->fuse_bsd, bsd) != 0)
		return false;
	e->da_seen = true;
	return true;
}

bool ntfsmac_uev_have(const ntfsmac_unmount_ev *e)
{
	return e->requested || e->da_seen;
}

const void *ntfsmac_fuse_bind_target(const void *first, const ntfsmac_fuse_bind_ops *ops,
				     const char *mount_path, unsigned *matches)
{
	const void *v, *found = NULL;
	const char *mp;
	unsigned n = 0;

	if (ops != NULL && mount_path != NULL)
		for (v = first; v != NULL; v = ops->next(v)) {
			mp = ops->live_mountpoint(v);
			if (mp != NULL && mp[0] != '\0' && ntfsmac_da_same_path(mp, mount_path)) {
				found = v;
				n++;
			}
		}
	if (matches != NULL)
		*matches = n;
	return n == 1 ? found : NULL;
}

bool ntfsmac_uev_wait_more(const ntfsmac_unmount_ev *e, unsigned waited_ms, unsigned max_ms,
			   bool stopping)
{
	return !ntfsmac_uev_have(e) && !stopping && waited_ms < max_ms;
}
