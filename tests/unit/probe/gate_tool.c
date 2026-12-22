/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M7-81: what the daemon does with a verdict that the real probe wrote. Reads one JSON verdict from
 * stdin and gives it to the daemon's own parser (src/sanitize/verdict.c) and policy
 * (src/policy/policy.c), as for a volume that is not mounted, with a correct confirmation and no
 * journal entry. Prints one line:
 *   parse=ok decision=ro clear_dirty=allowed sync_mirror=probe_not_mirror_split
 * test_probe.py uses it, so that a scan of an image, and not a verdict made by hand, is what the
 * repair gates answer to. Exit 0; 2 for a read error.
 */
#include "ntfsmac/policy.h"
#include "ntfsmac/probe.h"

#include <stdio.h>
#include <string.h>

static const char *gate_name(ntfsmac_policy_gate g)
{
	switch (g) {
	case NTFSMAC_GATE_ALLOWED:
		return "allowed";
	case NTFSMAC_GATE_PROBE_NOT_DIRTY_FLAG:
		return "probe_not_dirty_flag";
	case NTFSMAC_GATE_PROBE_NOT_MIRROR_SPLIT:
		return "probe_not_mirror_split";
	default:
		return "refused";
	}
}

int main(void)
{
	static char buf[NTFSMAC_PROBE_MAX_JSON_BYTES + 1];
	static ntfsmac_probe_verdict v;
	ntfsmac_policy_repair_input rp;
	ntfsmac_policy_input in;
	size_t n = fread(buf, 1, sizeof(buf), stdin);
	bool parsed;

	if (ferror(stdin))
		return 2;
	/* on an error `v` is the fail-closed verdict, as in the daemon */
	parsed = ntfsmac_probe_parse(buf, n, &v) == NTFSMAC_PROBE_OK;
	memset(&in, 0, sizeof(in));
	in.verdict = &v;
	in.mode = NTFSMAC_POLICY_MODE_AUTO;
	memset(&rp, 0, sizeof(rp));
	rp.probe = &v;
	rp.peer_authorised = true;
	rp.confirmation_ok = true;
	printf("parse=%s decision=%s clear_dirty=%s sync_mirror=%s\n", parsed ? "ok" : "refused",
	       ntfsmac_policy_decision_name(ntfsmac_policy_decide(&in).decision),
	       gate_name(ntfsmac_policy_gate_repair(&rp)), gate_name(ntfsmac_policy_gate_sync_mirror(&rp)));
	return 0;
}
