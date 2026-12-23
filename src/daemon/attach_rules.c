/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The decisions of an attach, see attach_rules.h (T-M7-86). */
#include "attach_rules.h"

#include "report.h"

bool ntfsmac_attach_retry_ok(const ntfsmac_retry_facts *f, ntfsmac_retry_look last)
{
	if (!f->exit_refused)
		return false;
	if (last >= NTFSMAC_RETRY_LOOK_STOP && f->stopping)
		return false;
	if (last >= NTFSMAC_RETRY_LOOK_CHANNEL &&
	    (!f->channel_read || (f->channel_flags & ~(uint32_t)NTFSMAC_EW_EOF) != 0))
		return false;
	if (last >= NTFSMAC_RETRY_LOOK_MOUNT && ntfsmac_volrec_may_be_mounted(f->mount_seen)) /* T-M7-67 */
		return false;
	if (last >= NTFSMAC_RETRY_LOOK_DEVICE && !f->device_ok)
		return false;
	if (last >= NTFSMAC_RETRY_LOOK_TABLE && (!f->table_judged || f->stray))
		return false;
	return true;
}

const char *ntfsmac_attach_ro_token(const ntfsmac_session_decision *d, ntfsmac_session_reason begun,
				    bool engine_ro)
{
	const char *token = ntfsmac_report_policy_note_token(d->policy.note);

	if (d->evidence_removed)
		token = ntfsmac_report_policy_note_token(NTFSMAC_POLICY_NOTE_EXTERNAL_CHECK);
	if (ntfsmac_session_serial_token(d) != NULL)
		token = ntfsmac_session_serial_token(d);
	if (begun != NTFSMAC_SREASON_NONE)
		token = ntfsmac_report_session_reason_token(begun);
	if (engine_ro)
		token = "engine_ro";
	return token;
}

ntfsmac_vol_reason ntfsmac_attach_fail_reason(ntfsmac_dmn_status st, bool marked)
{
	if (marked)
		return NTFSMAC_VREASON_STRAY_MOUNT;
	if (st == NTFSMAC_DMN_E_DENIED)
		return NTFSMAC_VREASON_ARGV_REJECTED;
	return st == NTFSMAC_DMN_E_TIMEOUT ? NTFSMAC_VREASON_MOUNT_TIMEOUT : NTFSMAC_VREASON_SPAWN;
}
