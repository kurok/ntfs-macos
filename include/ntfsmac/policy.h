/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_POLICY_H
#define NTFSMAC_POLICY_H

/*
 * Policy contract (T-M3-00). Frozen: changes only through a
 * coordinator-scheduled task.
 *
 * Source of truth: docs/ARCHITECTURE.md section 3.2 (policy table, evidence
 * rule, `journal-clear` and `repair` gates), section 3.5 (evidence rule and
 * warnings), section 3.4 (the peer and confirmation checks the gates take as
 * inputs), ADR-005 (no override from an unsafe state to rw), ADR-017.
 *
 * The library is pure C: no I/O, no clock, no environment. Implemented in
 * src/policy/ (T-M3-03). Declarations only.
 *
 * Invariant (unit-tested): rw is produced only for verdict state `clean`, no
 * journal entry that applies to the volume (ntfsmac_policy_entry_applies()),
 * and `mode=auto`. `recover` and
 * `remove_hiberfile` are not representable here.
 */

#include <stdbool.h>
#include <stdint.h>

#include "ntfsmac/journal.h"
#include "ntfsmac/probe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Request column of the table (section 3.2): `mode=auto` or `mode=ro`. */
typedef enum ntfsmac_policy_mode {
	NTFSMAC_POLICY_MODE_AUTO = 0,
	NTFSMAC_POLICY_MODE_RO
} ntfsmac_policy_mode;

/* Decision (section 3.2). `ro` means O_RDONLY descriptor and worker `-o ro`. */
typedef enum ntfsmac_policy_decision {
	NTFSMAC_POLICY_RW = 0,
	NTFSMAC_POLICY_RO,
	NTFSMAC_POLICY_REFUSE
} ntfsmac_policy_decision;

/* Journal action of the decision (section 3.2: `keep` or `remove`). */
typedef enum ntfsmac_policy_journal_action {
	NTFSMAC_POLICY_JOURNAL_KEEP = 0,
	NTFSMAC_POLICY_JOURNAL_REMOVE /* removal path 2, section 3.5 */
} ntfsmac_policy_journal_action;

/*
 * Which row of the table fired, so that the daemon and the CLI choose their
 * own text (probe-supplied text is never shown, ADR-016). This is the
 * "Notes" column of section 3.2 as codes.
 */
typedef enum ntfsmac_policy_note {
	NTFSMAC_POLICY_NOTE_NONE = 0,             /* clean, no entry, auto: rw */
	NTFSMAC_POLICY_NOTE_MODE_RO_REQUESTED,    /* clean, no entry, ro request */
	NTFSMAC_POLICY_NOTE_EXTERNAL_CHECK,       /* clean, entry, evidence holds */
	NTFSMAC_POLICY_NOTE_UNCLEAN_SESSION,      /* clean, entry, no evidence */
	NTFSMAC_POLICY_NOTE_DIRTY_FLAG,           /* dirty_flag, no entry */
	NTFSMAC_POLICY_NOTE_DIRTY_FLAG_JOURNAL,   /* dirty_flag, entry present */
	NTFSMAC_POLICY_NOTE_UNCLEAN_LOG,          /* unclean_log */
	NTFSMAC_POLICY_NOTE_HIBERNATED,           /* hibernated or fast_startup */
	NTFSMAC_POLICY_NOTE_UNKNOWN,              /* unknown (and any invalid input) */
	NTFSMAC_POLICY_NOTE_REFUSED,              /* corrupt or unsupported */
	NTFSMAC_POLICY_NOTE_MIRROR_SPLIT,         /* mirror_split: refused; text names
	                                           * `repair --sync-mirror` and chkdsk (ADR-021) */
	NTFSMAC_POLICY_NOTE_NAMES_NOT_NFC         /* names_not_nfc: ro; text says the volume
	                                           * holds names this Mac cannot open and to
	                                           * rename them elsewhere (ADR-023) */
} ntfsmac_policy_note;

/*
 * Inputs of the decision.
 *
 * `journal` is the entry for the verdict's volume, or NULL if none (the
 * "Journal entry for this serial" column). An entry that belongs to another
 * volume with the same serial (ntfsmac_policy_entry_applies() false) counts as
 * none: it does not downgrade this volume (T-M7-13). `evidence_rule_enabled` is the
 * configuration switch of section 3.5 ("compiled in but disabled by
 * configuration" until U12 is resolved; U13 was confirmed by T-M3-01); when false the evidence rule
 * never holds. The evidence itself is computed here, from the verdict and the
 * entry, by ntfsmac_policy_evidence_holds().
 */
typedef struct ntfsmac_policy_input {
	const ntfsmac_probe_verdict *verdict;
	const ntfsmac_journal_entry *journal;
	ntfsmac_policy_mode mode;
	bool evidence_rule_enabled;
} ntfsmac_policy_input;

typedef struct ntfsmac_policy_result {
	ntfsmac_policy_decision decision;
	ntfsmac_policy_journal_action journal_action;
	ntfsmac_policy_note note;
} ntfsmac_policy_result;

/*
 * Volume identity (section 3.5, T-M7-13): true if the journal entry `e` belongs to
 * the probed volume `v`. An entry of format 1 (`legacy`) has no identity and
 * applies to every volume, as does an entry without total_sectors (a stand-in
 * for a corrupt one); any other entry applies only when its serial and
 * total_sectors are the verdict's. False for a NULL argument.
 */
bool ntfsmac_policy_entry_applies(const ntfsmac_probe_verdict *v, const ntfsmac_journal_entry *e);

/*
 * The external-check evidence rule (section 3.5 removal path 2), conditions
 * only, without the configuration switch. True if all hold: entry marker is
 * `set`; verdict state is exactly `clean`; the verdict has an LSN and it
 * differs from `logfile_lsn_at_start`; verdict serial and total_sectors equal
 * the entry's. NULL arguments give false.
 */
bool ntfsmac_policy_evidence_holds(const ntfsmac_probe_verdict *v,
				   const ntfsmac_journal_entry *e);

/*
 * Section 3.2 table. Fail closed: a NULL input or verdict, or an enum value
 * out of range, gives the `unknown` row (decision ro, journal keep, note
 * UNKNOWN), never rw and never remove.
 *
 * Choice (ambiguity A6): journal action `remove` is produced only in the
 * `mode=auto` column of the evidence row, as the table is written; a
 * `mode=ro` request on the same row gives ro with `keep`.
 */
ntfsmac_policy_result ntfsmac_policy_decide(const ntfsmac_policy_input *in);

/*
 * Gate results. The first failing check in the order of the gate table in
 * section 3.2 is returned; ALLOWED is 0.
 */
typedef enum ntfsmac_policy_gate {
	NTFSMAC_GATE_ALLOWED = 0,
	NTFSMAC_GATE_INVALID_INPUT,     /* NULL or out-of-range argument */
	NTFSMAC_GATE_NO_ENTRY,          /* journal-clear: no journal entry */
	NTFSMAC_GATE_PROBE_NOT_CLEAN,   /* journal-clear: state is not exactly clean */
	NTFSMAC_GATE_MOUNTED_RW,        /* journal-clear: volume mounted read/write */
	NTFSMAC_GATE_LIVE_SESSION,      /* journal-clear: a live session owns the entry */
	NTFSMAC_GATE_PROBE_NOT_DIRTY_FLAG, /* repair: state is not exactly dirty_flag */
	NTFSMAC_GATE_LOG_NOT_CLEAN,     /* repair: logfile is not `clean` */
	NTFSMAC_GATE_HIBERFILE,         /* repair: hiberfile not absent or inactive */
	NTFSMAC_GATE_FLAGS,             /* repair: DIRTY missing or another flag set */
	NTFSMAC_GATE_MOUNTED,           /* repair: volume is mounted (any mode) */
	NTFSMAC_GATE_PEER,              /* peer checks 1 to 4 of section 3.4 failed */
	NTFSMAC_GATE_CONFIRMATION,      /* typed label or serial does not match */
	NTFSMAC_GATE_PROBE_NOT_MIRROR_SPLIT, /* repair --sync-mirror: state is not exactly mirror_split
						with MFTMIRR_STALE */
	NTFSMAC_GATE_EARLIER_FINDING    /* repair: this probe ran out of time, and an earlier one of the
					   same attached disk found what no repair accepts */
} ntfsmac_policy_gate;

/*
 * `journal-clear` gate (section 3.2). The daemon computes the booleans: it
 * ran the probe for this request (`probe`), knows the volume's mount mode and
 * every volume's session ids, and ran the peer checks of section 3.4 (checks
 * 1 to 4: admin, not a spawned process, signed CLI, administrator
 * authorisation) and compared the typed label and serial (check 5 second
 * half). Choice (ambiguity A7): confirmation is an input so that every
 * condition of an accepted request is in one tested place.
 */
typedef struct ntfsmac_policy_journal_clear_input {
	const ntfsmac_journal_entry *entry;  /* NULL: no entry */
	const ntfsmac_probe_verdict *probe;  /* probe run for this request */
	bool mounted_rw;                     /* mounted read/write now (ro is fine) */
	bool live_session_owns_entry;        /* any volume Mounting or Mounted with entry->session_id */
	bool peer_authorised;
	bool confirmation_ok;
} ntfsmac_policy_journal_clear_input;

ntfsmac_policy_gate ntfsmac_policy_gate_journal_clear(const ntfsmac_policy_journal_clear_input *in);

/*
 * `repair --clear-dirty` gate (section 3.2, ADR-017). Allowed only when the
 * probe state is exactly `dirty_flag`, logfile `clean`, hiberfile `absent` or
 * `inactive`, volume_flags contains DIRTY and otherwise only
 * MODIFIED_BY_CHKDSK or MOUNTED_ON_NT4, the volume is not mounted in any
 * mode, the peer checks passed and the confirmation matches. A journal entry
 * is not required. The reason codes must hold FLAG_DIRTY and nothing else but
 * NAMES_NOT_NFC, which is not a damage finding (ADR-023 item 5), and
 * NAMES_TIMED_OUT, the name walk that only the time limit ended (ADR-023
 * amendment of 2026-12-22): the part of the volume that was not read may hold
 * damage, and the CLI says so. Any other code (CHECK_FAILED, VERSION_UNKNOWN,
 * ...) gives NTFSMAC_GATE_PROBE_NOT_DIRTY_FLAG. With NAMES_TIMED_OUT, what an
 * earlier probe found counts too (ntfsmac_policy_earlier_finding() below,
 * NTFSMAC_GATE_EARLIER_FINDING).
 * The `repair --sync-mirror` gate (T-M4-16) uses the same pattern.
 */
typedef struct ntfsmac_policy_repair_input {
	const ntfsmac_probe_verdict *probe;  /* probe run for this request */
	uint32_t earlier_codes;              /* reason codes that the daemon knows from earlier probes of
						this attached disk; 0: there was none */
	bool mounted;                        /* mounted in any mode */
	bool peer_authorised;
	bool confirmation_ok;
} ntfsmac_policy_repair_input;

ntfsmac_policy_gate ntfsmac_policy_gate_repair(const ntfsmac_policy_repair_input *in);

/*
 * T-M7-81: would a repair forget known damage? A name walk that ran out of time says nothing about
 * the part that it did not reach, and an earlier probe of the same attached disk may have found the
 * damage there: how far a walk comes in its time is not the same twice. True when `fresh` (the codes
 * of the probe run for the request) holds NAMES_TIMED_OUT and `earlier` holds a code that no repair
 * accepts; both repair gates refuse then. Without NAMES_TIMED_OUT the fresh probe is complete, or
 * holds such a code itself, and decides alone.
 *
 * FLAG_DIRTY and MFTMIRR_STALE do not count, for either gate: the checks that give them come before
 * the walk and are complete in every probe, so when they are not in `fresh`, the volume does not have
 * them any more (`repair --sync-mirror`, then `repair --clear-dirty`). Pure.
 */
bool ntfsmac_policy_earlier_finding(uint32_t fresh, uint32_t earlier);

/*
 * `repair --sync-mirror` gate (section 3.2, ADR-021, T-M4-16). Same input as the gate above.
 * Allowed only when the probe state is exactly `mirror_split`, the reason codes hold
 * MFTMIRR_STALE and otherwise at most FLAG_DIRTY (a split of record 3 carries the flag),
 * NAMES_NOT_NFC and NAMES_TIMED_OUT (as for the gate above); any other code (LOG_UNCLEAN,
 * HIBER_SIGNATURE, CHECK_FAILED, ...) gives NTFSMAC_GATE_PROBE_NOT_MIRROR_SPLIT. Then
 * ntfsmac_policy_earlier_finding(), `logfile` clean, `hiberfile` absent or inactive, the volume not
 * mounted in any mode, the peer checks passed and the confirmation matching. A journal entry is
 * neither required nor looked at. The checks run in this order and the first failure is returned.
 * Gate only: the rule M1 to M6 itself is volmark's.
 */
ntfsmac_policy_gate ntfsmac_policy_gate_sync_mirror(const ntfsmac_policy_repair_input *in);

/*
 * The stronger warnings of section 3.5 path 3, for the CLI text. Pure.
 *   WRITE_ERROR  entry state is write_error
 *   LOST_FLUSH   marker `set`, fresh probe `clean` and its LSN equals
 *                logfile_lsn_at_start ("nothing shows this volume was checked")
 * WRITE_ERROR wins if both hold (choice A8: the section says "a stronger
 * warning" for each and does not rank them).
 */
typedef enum ntfsmac_policy_clear_warning {
	NTFSMAC_CLEAR_WARNING_NONE = 0,
	NTFSMAC_CLEAR_WARNING_WRITE_ERROR,
	NTFSMAC_CLEAR_WARNING_LOST_FLUSH
} ntfsmac_policy_clear_warning;

ntfsmac_policy_clear_warning ntfsmac_policy_journal_clear_warning(
	const ntfsmac_journal_entry *entry, const ntfsmac_probe_verdict *probe);

/* Short stable names for logs and tests ("rw", "ro", "refuse"); NULL if out of range. */
const char *ntfsmac_policy_decision_name(ntfsmac_policy_decision d);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_POLICY_H */
