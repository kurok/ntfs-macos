/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-PROBE-STOP-01 (T-M7-81): the probe leaves the name walk out when probe_repairs_refused() holds
 * (src/probe/state.c). This test compares that rule with the policy it relies on, the table and the
 * gates of src/policy/policy.c, for every set of reason codes the checks before the walk could give
 * and every way the walk could have ended:
 *   - the decision, the journal action and the answer of each gate are the same without the walk;
 *   - where the walk is left out, no gate allows anything and nothing is mounted read/write;
 *   - where it is not left out, its result matters: the volume is clean so far, or a repair gate
 *     accepts it.
 * The same checks must fail for wrong rules (the negative controls in main()).
 */
#include "ntfsmac/policy.h"
#include "state.h"

#include <stdio.h>
#include <string.h>

#define RS(x) NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_##x)
#define VF(x) NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_##x)
#define ALL_CODES ((UINT32_C(1) << NTFSMAC_PROBE_REASON_COUNT_) - 1)

/* Codes that are never set when the walk is about to start: the first two end the probe at check 1,
 * the other three come from the walk itself. */
#define NOT_BEFORE_THE_WALK \
	(RS(NOT_NTFS) | RS(BITLOCKER) | RS(CHECK_FAILED) | RS(NAMES_NOT_NFC) | RS(NAMES_TIMED_OUT))

static int failures;

#define CHECK(cond)                                                                     \
	do {                                                                            \
		if (!(cond)) {                                                          \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			failures++;                                                     \
		}                                                                       \
	} while (0)

typedef bool (*stop_rule)(uint32_t reasons);

/* The ways the walk can end, and the codes of the verdict after it. */
enum { WALK_NOTHING, WALK_NAMES, WALK_NOT_FINISHED, WALK_TIMED_OUT, WALK_BAD_ROOT_ENTRY, NWALK };
#define HIBER_CODES (RS(HIBER_SIGNATURE) | RS(HIBER_WAKE) | RS(HIBER_SHORT) | RS(HIBER_UNREADABLE))

static uint32_t after_the_walk(uint32_t before, int end)
{
	switch (end) {
	case WALK_NAMES:
		return before | RS(NAMES_NOT_NFC);
	case WALK_NOT_FINISHED:
		return before | RS(CHECK_FAILED);
	case WALK_TIMED_OUT:
		return before | RS(NAMES_TIMED_OUT);
	case WALK_BAD_ROOT_ENTRY: /* the answer of check 5 is dropped as well */
		return (before & ~HIBER_CODES) | RS(HIBER_UNREADABLE) | RS(CHECK_FAILED);
	default:
		return before;
	}
}

/*
 * The verdict for a set of codes. `kind` 0: the other fields say what the codes say, as the probe
 * fills them. `kind` 1: they are the ones the gates like best, so that only the codes can refuse.
 */
static void make_verdict(ntfsmac_probe_verdict *v, uint32_t codes, int kind)
{
	memset(v, 0, sizeof(*v));
	v->is_ntfs = true;
	v->has_ntfs_version = true;
	v->ntfs_version_major = 3;
	v->ntfs_version_minor = 1;
	v->serial = 7;
	v->total_sectors = 1000;
	v->cluster_size = 4096;
	v->sector_size = 512;
	v->logfile = NTFSMAC_PROBE_LOGFILE_CLEAN;
	v->has_logfile_lsn = true;
	v->logfile_lsn = 2;
	v->hiberfile = NTFSMAC_PROBE_HIBERFILE_ABSENT;
	v->reason_codes = codes;
	v->state = probe_state_of_reasons(codes);
	if (codes & RS(NAMES_NOT_NFC)) {
		v->nonnfc_count = 1;
		v->nonnfc_path_count = 1;
	}
	if (codes & RS(FLAG_DIRTY))
		v->volume_flags |= VF(DIRTY);
	if (kind == 1)
		return;
	if (codes & RS(FLAG_CHKDSK_UNDERWAY))
		v->volume_flags |= VF(CHKDSK_UNDERWAY);
	if (codes & RS(FLAG_PENDING_WORK))
		v->volume_flags |= VF(RESIZE_LOG_FILE);
	if (codes & RS(FLAG_UNKNOWN_BITS))
		v->volume_flags |= VF(UNKNOWN_BITS);
	if (codes & RS(LOG_UNCLEAN))
		v->logfile = NTFSMAC_PROBE_LOGFILE_UNCLEAN;
	if (codes & RS(LOG_V2))
		v->logfile = NTFSMAC_PROBE_LOGFILE_V2_FAST_STARTUP;
	if (codes & RS(LOG_UNREADABLE)) {
		v->logfile = NTFSMAC_PROBE_LOGFILE_UNREADABLE;
		v->has_logfile_lsn = false;
		v->logfile_lsn = 0;
	}
	if (codes & RS(HIBER_UNREADABLE))
		v->hiberfile = NTFSMAC_PROBE_HIBERFILE_UNREADABLE;
	if (codes & (RS(HIBER_SIGNATURE) | RS(HIBER_WAKE) | RS(HIBER_SHORT)))
		v->hiberfile = NTFSMAC_PROBE_HIBERFILE_HIBERNATED;
	v->has_ntfs_version = (codes & RS(VERSION_UNKNOWN)) == 0;
}

/* Everything the daemon asks the policy about one verdict. */
#define NDECIDE (2 * 3 * 2) /* mode; no entry, an entry with evidence, one without; evidence rule */
#define NREPAIR 8           /* mounted, peer, confirmation */

typedef struct answers {
	unsigned char decision[NDECIDE], action[NDECIDE], note[NDECIDE];
	unsigned char clear_dirty[NREPAIR], sync_mirror[NREPAIR];
	unsigned char journal_clear;
} answers;

static void ask(uint32_t codes, int kind, answers *a)
{
	ntfsmac_probe_verdict v;
	ntfsmac_journal_entry e;
	ntfsmac_policy_input in;
	ntfsmac_policy_repair_input rp;
	ntfsmac_policy_journal_clear_input jc;
	int i;

	make_verdict(&v, codes, kind);
	memset(a, 0, sizeof(*a));
	memset(&e, 0, sizeof(e));
	e.serial = v.serial;
	e.total_sectors = v.total_sectors;
	e.session_id = 1;
	e.logfile_lsn_at_start = 1;
	e.state = NTFSMAC_JOURNAL_STATE_OPEN;
	in.verdict = &v;
	for (i = 0; i < NDECIDE; i++) {
		ntfsmac_policy_result r;

		e.marker = i / 4 == 1 ? NTFSMAC_JOURNAL_MARKER_SET : NTFSMAC_JOURNAL_MARKER_PENDING;
		in.mode = i & 1 ? NTFSMAC_POLICY_MODE_RO : NTFSMAC_POLICY_MODE_AUTO;
		in.evidence_rule_enabled = (i & 2) != 0;
		in.journal = i / 4 == 0 ? NULL : &e;
		r = ntfsmac_policy_decide(&in);
		a->decision[i] = (unsigned char)r.decision;
		a->action[i] = (unsigned char)r.journal_action;
		a->note[i] = (unsigned char)r.note;
	}
	rp.probe = &v;
	for (i = 0; i < NREPAIR; i++) {
		rp.mounted = (i & 1) != 0;
		rp.peer_authorised = (i & 2) == 0;
		rp.confirmation_ok = (i & 4) == 0;
		a->clear_dirty[i] = (unsigned char)ntfsmac_policy_gate_repair(&rp);
		a->sync_mirror[i] = (unsigned char)ntfsmac_policy_gate_sync_mirror(&rp);
	}
	jc.entry = &e;
	jc.probe = &v;
	jc.mounted_rw = false;
	jc.live_session_owns_entry = false;
	jc.peer_authorised = true;
	jc.confirmation_ok = true;
	a->journal_clear = (unsigned char)ntfsmac_policy_gate_journal_clear(&jc);
}

static bool allows_repair(const answers *a)
{
	int i;

	for (i = 0; i < NREPAIR; i++)
		if (a->clear_dirty[i] == NTFSMAC_GATE_ALLOWED || a->sync_mirror[i] == NTFSMAC_GATE_ALLOWED)
			return true;
	return false;
}

static bool allows_rw(const answers *a)
{
	int i;

	for (i = 0; i < NDECIDE; i++)
		if (a->decision[i] == NTFSMAC_POLICY_RW)
			return true;
	return false;
}

typedef struct tally {
	long sets;     /* sets of codes looked at */
	long left_out; /* of them, the walk is left out */
	long changed;  /* a decision, a journal action or a gate answers differently without the walk */
	long unsafe;   /* left out although a gate would allow something, or a read/write mount */
	long needless; /* walked although nothing depends on it */
	long notes;    /* only the note of the decision differs */
	long bad_note; /* ... in another way than the one that is known, see below */
} tally;

static tally compare(stop_rule stop)
{
	tally t;
	uint32_t before;

	memset(&t, 0, sizeof(t));
	for (before = 0; before <= ALL_CODES; before++) {
		answers now;
		int kind, w;

		t.sets++;
		if (!stop(before)) {
			/* The probe walks: the verdict is the one it always gave. Is the walk needed? */
			if (before & NOT_BEFORE_THE_WALK)
				continue;
			ask(before, 1, &now);
			if (!allows_repair(&now) && !allows_rw(&now))
				t.needless++;
			continue;
		}
		t.left_out++;
		for (kind = 0; kind < 2; kind++) {
			ask(before, kind, &now);
			if (allows_repair(&now) || allows_rw(&now) ||
			    now.journal_clear == NTFSMAC_GATE_ALLOWED)
				t.unsafe++;
			for (w = 0; w < NWALK; w++) {
				uint32_t with = after_the_walk(before, w);
				answers was;

				ask(with, kind, &was);
				if (allows_repair(&was) || allows_rw(&was) ||
				    was.journal_clear == NTFSMAC_GATE_ALLOWED)
					t.unsafe++;
				if (memcmp(was.decision, now.decision, sizeof(was.decision)) != 0 ||
				    memcmp(was.action, now.action, sizeof(was.action)) != 0 ||
				    memcmp(was.clear_dirty, now.clear_dirty, sizeof(was.clear_dirty)) != 0 ||
				    memcmp(was.sync_mirror, now.sync_mirror, sizeof(was.sync_mirror)) != 0 ||
				    was.journal_clear != now.journal_clear)
					t.changed++;
				if (memcmp(was.note, now.note, sizeof(was.note)) == 0)
					continue;
				/*
				 * The note chooses the text for the user. Two differences are known, both
				 * on a volume that is read-only with and without the walk:
				 * - `names_not_nfc` ranks above `unknown`, so a volume that is `unknown`
				 *   before the walk is no longer called `names_not_nfc`;
				 * - a hibernated volume with a damaged entry in the root is `hibernated`
				 *   now; it was `dirty_flag`, `unclean_log` or `unknown`, depending on
				 *   its flags and its log.
				 */
				t.notes++;
				if (now.decision[0] != NTFSMAC_POLICY_RO ||
				    !((w == WALK_NAMES &&
				       probe_state_of_reasons(before) == NTFSMAC_PROBE_STATE_UNKNOWN) ||
				      (w == WALK_BAD_ROOT_ENTRY &&
				       probe_state_of_reasons(before) == NTFSMAC_PROBE_STATE_HIBERNATED)))
					t.bad_note++;
			}
		}
	}
	return t;
}

/* The codes that are in at least one set a repair gate allows. All others are refused in any case. */
static uint32_t codes_a_gate_accepts(void)
{
	uint32_t codes, accepted = 0;

	for (codes = 0; codes <= ALL_CODES; codes++) {
		answers a;

		ask(codes, 1, &a);
		if (allows_repair(&a))
			accepted |= codes;
	}
	return accepted;
}

/*
 * U-PROBE-STOP-02 (T-M7-81, ADR-023 amendment of 2026-12-22): what the end of the walk means, for
 * every set of codes before it:
 *   - a walk that ran out of time (NAMES_TIMED_OUT) leaves both repair gates as they are when the
 *     walk finds nothing, and every mount decision as it is with CHECK_FAILED;
 *   - a walk that failed (CHECK_FAILED), also when the time ran out as well, closes both gates.
 * `gates` and `mounts` count the sets where that is not so; `opened` the ones a gate accepts.
 */
static void check_the_time_out(long *gates, long *mounts, long *failed, long *opened)
{
	uint32_t before;

	*gates = *mounts = *failed = *opened = 0;
	for (before = 0; before <= ALL_CODES; before++) {
		answers done, late, bad, both;

		if (before & NOT_BEFORE_THE_WALK)
			continue;
		ask(before, 1, &done);
		ask(before | RS(NAMES_TIMED_OUT), 1, &late);
		ask(before | RS(CHECK_FAILED), 1, &bad);
		ask(before | RS(CHECK_FAILED) | RS(NAMES_TIMED_OUT), 1, &both);
		if (memcmp(late.clear_dirty, done.clear_dirty, sizeof(late.clear_dirty)) != 0 ||
		    memcmp(late.sync_mirror, done.sync_mirror, sizeof(late.sync_mirror)) != 0)
			(*gates)++;
		if (memcmp(late.decision, bad.decision, sizeof(late.decision)) != 0 ||
		    memcmp(late.action, bad.action, sizeof(late.action)) != 0 ||
		    memcmp(late.note, bad.note, sizeof(late.note)) != 0 ||
		    late.journal_clear != bad.journal_clear || late.journal_clear == NTFSMAC_GATE_ALLOWED ||
		    allows_rw(&late))
			(*mounts)++;
		if (allows_repair(&bad) || allows_repair(&both))
			(*failed)++;
		if (allows_repair(&late))
			(*opened)++;
	}
}

/* ---- wrong rules, for the negative controls ------------------------------------------------ */

/* The simple fix that is not safe: any finding at all. A dirty volume with a damaged directory would
 * then get FLAG_DIRTY alone, and `repair --clear-dirty` would be allowed. */
static bool stop_on_any_code(uint32_t reasons)
{
	return reasons != 0;
}

static bool stop_on_stale_mirror_too(uint32_t reasons)
{
	return probe_repairs_refused(reasons) || (reasons & RS(MFTMIRR_STALE)) != 0;
}

/* The probe before T-M7-81. */
static bool never_stop(uint32_t reasons)
{
	(void)reasons;
	return false;
}

int main(void)
{
	static const struct {
		const char *name;
		uint32_t code;
		bool stops;
	} table[] = {
		{ "NOT_NTFS", RS(NOT_NTFS), false },     /* the probe has ended at check 1 */
		{ "BITLOCKER", RS(BITLOCKER), false },   /* the same */
		{ "MOUNT_FAILED", RS(MOUNT_FAILED), true }, /* larger than the device, but it mounted */
		{ "FLAG_DIRTY", RS(FLAG_DIRTY), false }, /* --clear-dirty and --sync-mirror accept it */
		{ "FLAG_CHKDSK_UNDERWAY", RS(FLAG_CHKDSK_UNDERWAY), true },
		{ "FLAG_PENDING_WORK", RS(FLAG_PENDING_WORK), true },
		{ "FLAG_UNKNOWN_BITS", RS(FLAG_UNKNOWN_BITS), true },
		{ "LOG_UNCLEAN", RS(LOG_UNCLEAN), true },
		{ "LOG_V2", RS(LOG_V2), true },
		{ "LOG_UNREADABLE", RS(LOG_UNREADABLE), true },
		{ "HIBER_SIGNATURE", RS(HIBER_SIGNATURE), true },
		{ "HIBER_WAKE", RS(HIBER_WAKE), true },
		{ "HIBER_SHORT", RS(HIBER_SHORT), true },
		{ "HIBER_UNREADABLE", RS(HIBER_UNREADABLE), true },
		{ "VERSION_UNKNOWN", RS(VERSION_UNKNOWN), true },
		{ "CHECK_FAILED", RS(CHECK_FAILED), false },   /* comes from the walk */
		{ "MFTMIRR_STALE", RS(MFTMIRR_STALE), false }, /* --sync-mirror accepts it */
		{ "NAMES_NOT_NFC", RS(NAMES_NOT_NFC), false }, /* comes from the walk */
		{ "NAMES_TIMED_OUT", RS(NAMES_TIMED_OUT), false }, /* the same */
	};
	uint32_t listed = 0, stops = 0, accepted = codes_a_gate_accepts(), codes;
	size_t i;
	tally t;
	long gates, mounts, failed, opened;

	/* Every code once, by hand, and the list against the gates themselves. */
	for (i = 0; i < sizeof(table) / sizeof(table[0]); i++) {
		listed |= table[i].code;
		if (table[i].stops)
			stops |= table[i].code;
		if (probe_repairs_refused(table[i].code) != table[i].stops) {
			fprintf(stderr, "FAIL %s: want %d\n", table[i].name, table[i].stops);
			failures++;
		}
	}
	CHECK(listed == ALL_CODES);
	CHECK(accepted == (RS(FLAG_DIRTY) | RS(MFTMIRR_STALE) | RS(NAMES_NOT_NFC) | RS(NAMES_TIMED_OUT)));
	CHECK(stops == (ALL_CODES & ~accepted & ~NOT_BEFORE_THE_WALK));
	CHECK(!probe_repairs_refused(0));
	for (codes = 0; codes <= ALL_CODES; codes++)
		if (probe_repairs_refused(codes) != ((codes & stops) != 0)) {
			CHECK(0 && "one refused code in the set is enough, whatever else it holds");
			break;
		}

	/* All sets of codes. */
	t = compare(probe_repairs_refused);
	printf("%ld sets of codes, walk left out for %ld: changed %ld, unsafe %ld, needless walks %ld, "
	       "other note %ld (unexpected %ld)\n",
	       t.sets, t.left_out, t.changed, t.unsafe, t.needless, t.notes, t.bad_note);
	CHECK(t.sets == (long)ALL_CODES + 1 && t.left_out > 0 && t.left_out < t.sets);
	CHECK(t.changed == 0);
	CHECK(t.unsafe == 0);
	CHECK(t.needless == 0);
	CHECK(t.bad_note == 0);

	/* The end of the walk. Three sets of codes before it are repaired: the dirty flag, the stale
	 * mirror, and both. */
	check_the_time_out(&gates, &mounts, &failed, &opened);
	printf("time out: gate changed %ld, mount changed %ld, failed walk repaired %ld, repaired %ld\n", gates,
	       mounts, failed, opened);
	CHECK(gates == 0 && mounts == 0 && failed == 0 && opened == 3);

	/* The comparison sees a rule that stops too often, and one that stops too seldom. */
	t = compare(stop_on_any_code);
	CHECK(t.changed > 0 && t.unsafe > 0);
	t = compare(stop_on_stale_mirror_too);
	CHECK(t.changed > 0 && t.unsafe > 0);
	t = compare(never_stop);
	CHECK(t.needless > 0);

	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	return 0;
}
