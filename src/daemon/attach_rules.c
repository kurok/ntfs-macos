/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The decisions of an attach, see attach_rules.h (T-M7-86). */
#include <errno.h>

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

ntfsmac_vol_reason ntfsmac_attach_open_reason(int err)
{
	return err == EPERM ? NTFSMAC_VREASON_DISK_ACCESS : NTFSMAC_VREASON_PROBE_FAILED;
}

static ntfsmac_attach_notice notice_of(ntfsmac_vol_reason why)
{
	switch (why) {
	case NTFSMAC_VREASON_NONE:
		return NTFSMAC_ATTACH_NOTICE_NONE; /* not an end */
	case NTFSMAC_VREASON_STOPPING:
		/* not a failure of the volume: the daemon attaches it when it starts again */
		return NTFSMAC_ATTACH_NOTICE_NONE;
	case NTFSMAC_VREASON_UNMOUNT:
		/* the last session is not over: the retries of its unmount go on */
		return NTFSMAC_ATTACH_NOTICE_NONE;
	case NTFSMAC_VREASON_PROBE_FAILED:
		/* the disk was not looked at, so it is not known to be NTFS: no noise */
		return NTFSMAC_ATTACH_NOTICE_NONE;
	case NTFSMAC_VREASON_DISK_ACCESS:
		/* not looked at either, but only the user can change it, and macOS says nothing */
		return NTFSMAC_ATTACH_NOTICE_REASON;
	case NTFSMAC_VREASON_NOT_NTFS:
		/* none of our business: the system handles it */
		return NTFSMAC_ATTACH_NOTICE_NONE;
	case NTFSMAC_VREASON_NO_CONSOLE_USER:
		/* nobody is there to read it, and the login attaches the volume */
		return NTFSMAC_ATTACH_NOTICE_NONE;
	case NTFSMAC_VREASON_POLICY_REFUSED:
		return NTFSMAC_ATTACH_NOTICE_STATE;
	default:
		return NTFSMAC_ATTACH_NOTICE_REASON;
	}
}

ntfsmac_attach_end ntfsmac_attach_end_of(ntfsmac_vol_reason why, bool held, bool stray)
{
	ntfsmac_attach_end e;

	e.notice = stray ? NTFSMAC_ATTACH_NOTICE_STRAY : notice_of(why);
	e.device_free = !held;
	return e;
}
