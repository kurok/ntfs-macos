/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_PROBE_NAMES_H
#define NTFSMAC_PROBE_NAMES_H

/*
 * Two checks on the directory indexes (docs/ARCHITECTURE.md section 3.1):
 *   check 5   /hiberfil.sys in the root, matched ignoring case (U19): one
 *             listing of the root, before anything else;
 *   check 5a  names that are not NFC (ADR-023): one pass over $MFT, then a walk
 *             of every directory from the root. Left out when a code is set that
 *             both repair gates refuse (T-M7-81).
 */

#include <stdbool.h>
#include <stdint.h>

#include <ntfs-3g/volume.h>

#include "ntfsmac/probe.h"

typedef struct names_result {
	/* check 5 */
	ntfsmac_probe_hiberfile hiberfile;
	uint32_t hiber_reasons; /* NTFSMAC_PROBE_REASON_BIT() of HIBER_* */
	/* check 5a */
	uint32_t nonnfc_count;
	uint32_t path_count;
	char paths[NTFSMAC_PROBE_MAX_NONNFC_PATHS][NTFSMAC_PROBE_NONNFC_PATH_MAX_BYTES + 1];
	/* false: the walk did not finish (I/O error, damaged index, limit, time budget), or left_out */
	bool complete;
	/* the walk did not finish, the time budget was the only cause, and everything that was read
	 * until then was judged and was good (the rule at the top of names.c); false for every other
	 * cause, also when the time ran out as well */
	bool timed_out;
	/* check 5a was not started: the root was listed, and probe_repairs_refused() holds for the
	 * codes of the caller and of check 5 */
	bool left_out;
	/* what the walk saw: directories listed and names compared (for the debug log) */
	uint64_t dirs_listed, names_seen;
	/* records in the root with a name that is hiberfil.sys, any case and namespace (debug log) */
	unsigned hiber_records;
} names_result;

/*
 * Run both checks. `budget_ms` is the time allowed for them (negative: the default
 * of probe_core.h; 0: already spent). `reasons` holds the reason codes of the checks
 * before. The volume is only read.
 */
void names_scan(ntfs_volume *vol, int64_t budget_ms, uint32_t reasons, names_result *r);

#endif /* NTFSMAC_PROBE_NAMES_H */
