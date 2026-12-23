/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * What a volume record knows of the disk that is there now (T-M7-16; docs/ARCHITECTURE.md
 * section 5). Pure C, no locking: the caller holds the lock of the record.
 *
 * A BSD name is reused by the next disk that appears after the last one went. Everything here
 * belongs to the disk, not to the name: ntfsmac_volrec_reset() runs when a disk appears and when
 * it goes, so `status` never shows the serial, flags or file names of an earlier disk, never
 * looks up its journal entry, and `list` never hides a disk because of what an earlier disk was.
 * A record without a verdict says so (NULL); it is never a zeroed verdict, which could read as
 * clean.
 */
#include <stdlib.h>
#include <string.h>

#include "da_filter.h"
#include "internal.h"

void ntfsmac_volrec_reset(ntfsmac_volrec *r)
{
	if (r == NULL)
		return;
	free(r->verdict);
	r->verdict = NULL;
	r->codes = 0;
	r->kind[0] = '\0';
	r->we_unmounted = false;
}

void ntfsmac_volrec_set_kind(ntfsmac_volrec *r, const char *kind)
{
	size_t n;

	if (r == NULL)
		return;
	n = kind != NULL ? strnlen(kind, sizeof r->kind) : 0;
	if (n >= sizeof r->kind) {
		strcpy(r->kind, NTFSMAC_DA_KIND_UNREADABLE); /* a kind, not one we can keep: never "none" */
		return;
	}
	memcpy(r->kind, kind != NULL ? kind : "", n);
	r->kind[n] = '\0';
}

ntfsmac_dmn_status ntfsmac_volrec_set_verdict(ntfsmac_volrec *r, const ntfsmac_probe_verdict *pv)
{
	if (r == NULL || pv == NULL)
		return NTFSMAC_DMN_E_INVAL;
	/* A walk that ran out of time takes nothing back (T-M7-81); any other verdict stands alone. */
	if ((pv->reason_codes & NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT)) == 0)
		r->codes = 0;
	(void)ntfsmac_volrec_add_codes(r, pv->reason_codes);
	if (r->verdict == NULL)
		r->verdict = malloc(sizeof *r->verdict);
	if (r->verdict == NULL)
		return NTFSMAC_DMN_E_IO;
	memcpy(r->verdict, pv, sizeof *pv);
	return NTFSMAC_DMN_OK;
}

uint32_t ntfsmac_volrec_add_codes(ntfsmac_volrec *r, uint32_t codes)
{
	if (r == NULL)
		return 0;
	r->codes |= codes;
	return r->codes;
}

const ntfsmac_probe_verdict *ntfsmac_volrec_verdict(const ntfsmac_volrec *r)
{
	return r != NULL ? r->verdict : NULL;
}

bool ntfsmac_volrec_keep_mount(bool still_mounted)
{
	/* A mount that is still there stays this volume's own: forgetting it would make it stray. */
	return still_mounted;
}

bool ntfsmac_volrec_may_be_mounted(int seen)
{
	/* Only a table that was read and does not list the mount says "gone" (T-M7-67). */
	return seen != 0;
}

bool ntfsmac_volrec_keep_after_look(int seen, int after)
{
	return ntfsmac_volrec_may_be_mounted(seen) && ntfsmac_volrec_may_be_mounted(after);
}

bool ntfsmac_volrec_own_mount(bool left_table, bool has_id, uint64_t own, uint64_t id, bool other_live)
{
	return !left_table || (!other_live && (!has_id || id == own));
}

ntfsmac_teardown_note ntfsmac_teardown_notice(const ntfsmac_teardown_facts *f)
{
	ntfsmac_teardown_note n = {true, NTFSMAC_NOTIFY_SESSION_UNCLEAN, NULL};

	if (f->stray) {
		n.kind = NTFSMAC_NOTIFY_STRAY_MOUNT;
		return n;
	}
	if (f->unchecked) {
		n.kind = NTFSMAC_NOTIFY_MOUNTS_UNCHECKED;
		return n;
	}
	if (!f->settled) {
		n.post = false;
		return n;
	}
	if (f->clear_interrupted) {
		n.kind = NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED;
		n.reason = "The dirty marker could not be cleared. If the volume does not mount, run ntfsmac repair "
			   "--sync-mirror or Windows chkdsk.";
		return n;
	}
	switch (f->report) {
	case NTFSMAC_SREPORT_CLEAN:
		n.kind = NTFSMAC_NOTIFY_UNMOUNTED_CLEAN;
		break;
	case NTFSMAC_SREPORT_CLEAN_NO_FLUSH:
		n.kind = NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM;
		break;
	case NTFSMAC_SREPORT_UNCLEAN:
	case NTFSMAC_SREPORT_CLEAR_FAILED:
		if (f->device_held)
			n.reason = "A program still had the drive open; see the log.";
		else if (f->write_error_told)
			n.post = false;
		else if (f->report == NTFSMAC_SREPORT_CLEAR_FAILED)
			n.reason = "The dirty marker could not be cleared.";
		else if (f->entry_gone)
			n.kind = NTFSMAC_NOTIFY_END_NOT_SAVED;
		break;
	case NTFSMAC_SREPORT_RO_CLOSED:
	default:
		n.post = false;
		break;
	}
	return n;
}

bool ntfsmac_teardown_eject_clean(const ntfsmac_teardown_facts *f, bool by_force, bool killed, int exit_status)
{
	if (f->stray || f->unchecked || !f->settled || f->clear_interrupted || f->device_held ||
	    f->write_error_told || by_force || killed || exit_status != 0)
		return false;
	return f->report == NTFSMAC_SREPORT_CLEAN || f->report == NTFSMAC_SREPORT_CLEAN_NO_FLUSH ||
	       f->report == NTFSMAC_SREPORT_RO_CLOSED;
}

ntfsmac_teardown_end ntfsmac_teardown_event(bool stray, bool unchecked, bool still_mounted)
{
	ntfsmac_teardown_end e = {NTFSMAC_VEV_UNMOUNTED, NTFSMAC_VREASON_NONE};

	if (stray)
		e.reason = NTFSMAC_VREASON_STRAY_MOUNT;
	else if (unchecked)
		e.reason = NTFSMAC_VREASON_MOUNTS_UNCHECKED;
	else if (still_mounted)
		e.reason = NTFSMAC_VREASON_UNMOUNT;
	if (e.reason != NTFSMAC_VREASON_NONE)
		e.ev = NTFSMAC_VEV_UNMOUNT_FAILED;
	return e;
}
