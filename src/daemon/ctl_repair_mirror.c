/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `repair` with action `sync_mirror` (T-M4-16, docs/ARCHITECTURE.md sections 3.2, 3.4 and 3.7,
 * ADR-021).
 *
 * By the time this runs, checks 1 to 4 of ADR-019 have passed on the XPC door (ctl.c refuses the
 * privileged requests on the socket, and ctl_peer.c does the checks before any operation is
 * called). What is left is check 5, as for `repair --clear-dirty`: the volume exists, a probe run
 * for this request shows what the gate needs, and the typed label and serial match what that
 * fresh probe says. Then the one write, `ntfsmac-volmark sync-mirror` on the descriptor bound to
 * the probed volume (volmark re-checks the binding and the whole rule itself), and a second fresh
 * probe whose state goes back in the reply.
 *
 * This request never reads, writes or removes a journal entry (ADR-021 item 5): the next attach
 * goes through the policy table, so a volume that comes back with the dirty flag set is `ro`.
 * It never mounts the volume. Every refusal is a fixed word, as in ctl_journal.c.
 */
#include <stdio.h>
#include <string.h>

#include "internal.h"
#include "ntfsmac/ctl_proto.h"

/*
 * State of a fresh probe, as a fixed word; "unknown" if it cannot be run. `*name_check` becomes the
 * member of ntfsmac_priv_name_check_member() if the name walk of this probe ran out of time.
 */
static const char *fresh_state(const ntfsmac_priv *p, const char *bsd, const char **name_check)
{
	static ntfsmac_probe_verdict after; /* serialised by the caller's mutex */
	ntfsmac_priv_bind b;
	const char *state = ntfsmac_probe_state_name(NTFSMAC_PROBE_STATE_UNKNOWN);

	memset(&after, 0, sizeof after);
	b.fd = -1;
	if (ntfsmac_priv_probe(p, bsd, &after, &b, NULL) == NTFSMAC_DMN_OK) {
		const char *n = ntfsmac_probe_state_name(after.state);

		if (n != NULL)
			state = n;
		if (*ntfsmac_priv_name_check_member(&after) != '\0')
			*name_check = ntfsmac_priv_name_check_member(&after);
	}
	ntfsmac_priv_release_bind(p, &b);
	return state;
}

ntfsmac_dmn_status ntfsmac_priv_repair_mirror(ntfsmac_priv *p, const char *bsd,
					      const char *confirm_label, const char *confirm_serial,
					      char *reply, size_t cap)
{
	ntfsmac_priv_volume vol;
	ntfsmac_priv_bind bind;
	ntfsmac_policy_repair_input in;
	ntfsmac_policy_gate gate;
	ntfsmac_probe_verdict *v;
	ntfsmac_volmark_effect effect;
	ntfsmac_dmn_status ws;
	const char *state, *reason, *name_check;
	int vexit = -3;
	/* About 10 KiB each; the caller holds the mutex of the privileged requests. */
	static ntfsmac_probe_verdict before;

	if (reply == NULL || cap == 0)
		return NTFSMAC_DMN_E_INVAL;
	reply[0] = '\0';
	if (p == NULL || p->sys == NULL || bsd == NULL || confirm_label == NULL || confirm_serial == NULL)
		return NTFSMAC_DMN_E_INVAL;
	if (p->sys->sync_mirror == NULL)
		return NTFSMAC_DMN_E_NOTIMPL;
	v = &before;
	memset(&vol, 0, sizeof vol);
	if (!p->sys->volume(p->sys->ctx, bsd, &vol))
		return ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_NO_VOLUME);
	if (vol.held) /* M7-F06: a process may still hold the device; no probe, no write */
		return ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_DEVICE_BUSY);
	if (vol.probing) /* T-M7-81: what the attach finds is not known yet */
		return ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(NTFSMAC_GATE_MOUNTED));
	memset(v, 0, sizeof *v);
	memset(&in, 0, sizeof in);
	in.mounted = vol.mounted;
	bind.fd = -1;
	if (ntfsmac_priv_probe(p, bsd, v, &bind, &in) != NTFSMAC_DMN_OK) {
		ntfsmac_priv_release_bind(p, &bind);
		return ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_PROBE_FAILED);
	}

	in.probe = v;
	in.peer_authorised = true; /* checks 1 to 4 ran before this function was called */
	in.confirmation_ok = ntfsmac_priv_confirmation_ok(v, confirm_label, confirm_serial);
	gate = ntfsmac_policy_gate_sync_mirror(&in);
	if (gate != NTFSMAC_GATE_ALLOWED) {
		ntfsmac_priv_release_bind(p, &bind);
		return ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(gate));
	}

	name_check = ntfsmac_priv_name_check_member(v);
	/* The write takes over and closes the descriptor, whatever it returns. */
	ws = p->sys->sync_mirror(p->sys->ctx, bsd, v, &bind, &vexit);
	bind.fd = -1;
	ntfsmac_priv_note_write(p, bsd, ws, vexit);
	/*
	 * M7-F06 review: a volmark killed and not reaped (E_BUSY, -4) may still be writing the device:
	 * no new probe on it; the state is unknown.
	 */
	state = ws == NTFSMAC_DMN_E_BUSY && vexit == -4 ? ntfsmac_probe_state_name(NTFSMAC_PROBE_STATE_UNKNOWN)
							: fresh_state(p, bsd, &name_check);
	if (ws == NTFSMAC_DMN_OK) {
		snprintf(reply, cap,
			 "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_REPAIRED
			 "\",\"state\":\"%s\",\"journal_entry\":\"" NTFSMAC_CTL_ENTRY_UNTOUCHED "\"%s}",
			 state, name_check);
		return NTFSMAC_DMN_OK;
	}
	/*
	 * Not repaired. Say whether nothing was written or a mirror record may be torn, and what a
	 * fresh probe shows now.
	 */
	effect = ntfsmac_volmark_classify(vexit);
	reason = ntfsmac_priv_write_reason(effect);
	if (effect != NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN) {
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\",\"reason\":\"%s\",\"state\":\"%s\"}",
			 ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_DENIED), reason, state);
		return NTFSMAC_DMN_E_DENIED;
	}
	snprintf(reply, cap,
		 "{\"ok\":false,\"error\":\"%s\",\"status\":\"%s\",\"reason\":\"%s\",\"state\":\"%s\"}",
		 ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_FAILED), ntfsmac_dmn_status_name(ws), reason, state);
	return ws;
}
