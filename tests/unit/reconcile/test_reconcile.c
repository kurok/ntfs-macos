/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * T-M4-05: restart reconciliation (U-DMN-RC-01..05; T-M7-15: 06; T-M7-12 and #9: 07..09).
 *   01  which mount point belongs to which entry
 *   02  decision matrix: every marker, every state, every kind of live mount
 *   03  ambiguity: several entries or several mounts for one label
 *   04  bad arguments and capacity
 *   05  run over a real journal in a temporary directory; entries unchanged
 *   06  more entries than one listing holds: the run goes on with those read (T-M7-15)
 *   10  an unreadable entry file and a failed run mark the run incomplete (T-M7-43)
 *   11  the second look: its filter, and a mount that came after the first look (T-M7-43)
 *   12  a recorded mount that comes back after the first look (T-M7-145)
 *
 * REQUIRE (check.h) and REQUIRE_ST (jtest.h) stop the test at the first failure.
 */
#include "jtest.h"

#include "internal.h"
#include "mountwatch.h"

#define OWNER 501u
#define FSID 0x1000000AF5ull
#define FROM "ntfs-3g@macfuse0"

static ntfsmac_journal_entry mk_entry(uint64_t serial, const char *label,
				      ntfsmac_journal_marker marker,
				      ntfsmac_journal_state state)
{
	ntfsmac_journal_entry e = jt_entry(serial);

	snprintf(e.label, sizeof e.label, "%s", label);
	e.marker = marker;
	e.state = state;
	/* the mount the session's worker made, as recorded at mount time (T-M7-12) */
	e.has_mount = true;
	e.mount_owner = OWNER;
	e.mount_fsid = FSID;
	snprintf(e.mount_from, sizeof e.mount_from, "%s", FROM);
	return e;
}

static ntfsmac_live_mount mk_mount(const char *path, bool ro, pid_t pid)
{
	ntfsmac_live_mount m;

	memset(&m, 0, sizeof m);
	snprintf(m.mount_point, sizeof m.mount_point, "%s", path);
	m.read_only = ro;
	m.worker_pid = pid;
	m.owner = OWNER; /* the same mount as mk_entry() recorded */
	m.fsid = FSID;
	snprintf(m.from, sizeof m.from, "%s", FROM);
	return m;
}

/* ---- 01 ------------------------------------------------------------ */

static void test_match(void)
{
	ntfsmac_journal_entry e = mk_entry(1, "DATA", NTFSMAC_JOURNAL_MARKER_SET,
					   NTFSMAC_JOURNAL_STATE_OPEN);
	char big[200];

	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 2"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 9"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 10"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 99"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 1"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 0"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 02"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 100"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 2x"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA "));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA2"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATAX"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DAT"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/data"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA/sub"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/DATA 2/sub"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/../DATA"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/tmp/DATA"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "Volumes/DATA"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "//Volumes/DATA"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, ""));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, NULL));
	REQUIRE(!ntfsmac_reconcile_name_matches(NULL, "/Volumes/DATA"));

	/* A label with a space inside is matched whole. */
	e = mk_entry(1, "MY DATA", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/MY DATA"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/MY DATA 3"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/MY"));

	/* An empty label gets the fallback leaf of ADR-016 (last 8 hex digits). */
	e = mk_entry(0x1122334455667788ull, "", NTFSMAC_JOURNAL_MARKER_SET,
		     NTFSMAC_JOURNAL_STATE_OPEN);
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/NTFS-55667788"));
	REQUIRE(ntfsmac_reconcile_name_matches(&e, "/Volumes/NTFS-55667788 2"));
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, "/Volumes/NTFS-55667789"));

	/* A path that is too long for any leaf never matches and never overflows. */
	memset(big, 'A', sizeof big);
	memcpy(big, "/Volumes/", 9);
	big[sizeof big - 1] = '\0';
	REQUIRE(!ntfsmac_reconcile_name_matches(&e, big));

	/* A 64-byte label (the cap) with the longest suffix. */
	{
		char label[65], path[160];

		memset(label, 'L', 64);
		label[64] = '\0';
		e = mk_entry(2, label, NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
		snprintf(path, sizeof path, "/Volumes/%s 99", label);
		REQUIRE(ntfsmac_reconcile_name_matches(&e, path));
		snprintf(path, sizeof path, "/Volumes/%s", label);
		REQUIRE(ntfsmac_reconcile_name_matches(&e, path));
	}
}

/* ---- 02 ------------------------------------------------------------ */

enum mount_kind { MK_NONE, MK_RO, MK_RW_WORKER, MK_RW_NO_WORKER, MK_RO_WORKER };

static ntfsmac_reconcile_action expected(ntfsmac_journal_marker mk, enum mount_kind kind)
{
	switch (kind) {
	case MK_RW_WORKER:
		if (mk == NTFSMAC_JOURNAL_MARKER_SET || mk == NTFSMAC_JOURNAL_MARKER_NONE)
			return NTFSMAC_RECONCILE_READOPT;
		return NTFSMAC_RECONCILE_FORCE_UNMOUNT; /* pending, failed */
	case MK_RW_NO_WORKER:
		return NTFSMAC_RECONCILE_FORCE_UNMOUNT;
	case MK_NONE:
	case MK_RO:
	case MK_RO_WORKER:
	default:
		return NTFSMAC_RECONCILE_KEEP_ENTRY;
	}
}

static void test_matrix(void)
{
	static const ntfsmac_journal_marker markers[] = {
		NTFSMAC_JOURNAL_MARKER_PENDING, NTFSMAC_JOURNAL_MARKER_SET,
		NTFSMAC_JOURNAL_MARKER_FAILED, NTFSMAC_JOURNAL_MARKER_NONE};
	static const ntfsmac_journal_state states[] = {NTFSMAC_JOURNAL_STATE_OPEN,
						       NTFSMAC_JOURNAL_STATE_WRITE_ERROR};
	unsigned mi, si, k, cases = 0;

	for (mi = 0; mi < 4; mi++)
		for (si = 0; si < 2; si++)
			for (k = MK_NONE; k <= MK_RO_WORKER; k++) {
				ntfsmac_journal_entry e = mk_entry(7, "VOL", markers[mi], states[si]);
				ntfsmac_live_mount m;
				ntfsmac_reconcile_item items[4];
				size_t n, nm = 1;

				switch (k) {
				case MK_RO:
					m = mk_mount("/Volumes/VOL", true, 0);
					break;
				case MK_RO_WORKER:
					m = mk_mount("/Volumes/VOL", true, 4242);
					break;
				case MK_RW_WORKER:
					m = mk_mount("/Volumes/VOL", false, 4242);
					break;
				case MK_RW_NO_WORKER:
					m = mk_mount("/Volumes/VOL", false, 0);
					break;
				default:
					m = mk_mount("/Volumes/OTHER", false, 4242);
					nm = k == MK_NONE ? 0 : 1;
					break;
				}
				n = ntfsmac_reconcile_plan(&e, 1, &m, nm, items, 4);
				REQUIRE(n == 1);
				REQUIRE(items[0].entry_index == 0);
				REQUIRE(items[0].action == expected(markers[mi], (enum mount_kind)k));
				if (items[0].action == NTFSMAC_RECONCILE_KEEP_ENTRY)
					REQUIRE(items[0].mount_index == -1);
				else
					REQUIRE(items[0].mount_index == 0);
				cases++;
			}
	REQUIRE(cases == 4 * 2 * 5);

	/* A writable mount of another name never touches the entry. */
	{
		ntfsmac_journal_entry e = mk_entry(7, "VOL", NTFSMAC_JOURNAL_MARKER_SET,
						   NTFSMAC_JOURNAL_STATE_OPEN);
		ntfsmac_live_mount m = mk_mount("/Volumes/OTHER", false, 4242);
		ntfsmac_reconcile_item it;

		REQUIRE(ntfsmac_reconcile_plan(&e, 1, &m, 1, &it, 2) == 1);
		REQUIRE(it.action == NTFSMAC_RECONCILE_KEEP_ENTRY);
	}

	/* No entries: nothing to decide. */
	{
		ntfsmac_live_mount m = mk_mount("/Volumes/VOL", false, 4242);
		ntfsmac_reconcile_item it;

		REQUIRE(ntfsmac_reconcile_plan(NULL, 0, &m, 1, &it, 4) == 0);
	}
}

/* ---- 03 ------------------------------------------------------------ */

static void test_ambiguity(void)
{
	ntfsmac_reconcile_item it[8];
	size_t n;

	/* Same label on two entries, one writable mount with a worker: cannot
	 * tell whose it is. Force unmount once; the second entry is kept. */
	{
		ntfsmac_journal_entry e[2] = {
			mk_entry(1, "DATA", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN),
			mk_entry(2, "DATA", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN)};
		ntfsmac_live_mount m = mk_mount("/Volumes/DATA", false, 100);

		n = ntfsmac_reconcile_plan(e, 2, &m, 1, it, 8);
		REQUIRE(n == 2);
		REQUIRE(it[0].entry_index == 0 && it[0].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
		REQUIRE(it[0].mount_index == 0);
		REQUIRE(it[1].entry_index == 1 && it[1].action == NTFSMAC_RECONCILE_KEEP_ENTRY);
		REQUIRE(it[1].mount_index == -1);
	}

	/* One entry, two writable mounts (DATA and DATA 2), both with workers:
	 * both are force-unmounted, none re-adopted. */
	{
		ntfsmac_journal_entry e = mk_entry(1, "DATA", NTFSMAC_JOURNAL_MARKER_SET,
						   NTFSMAC_JOURNAL_STATE_OPEN);
		ntfsmac_live_mount m[2] = {mk_mount("/Volumes/DATA", false, 100),
					   mk_mount("/Volumes/DATA 2", false, 101)};

		n = ntfsmac_reconcile_plan(&e, 1, m, 2, it, 8);
		REQUIRE(n == 2);
		REQUIRE(it[0].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT && it[0].mount_index == 0);
		REQUIRE(it[1].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT && it[1].mount_index == 1);
	}

	/* One entry, a writable mount and a read-only mount of the same label:
	 * not unique, so no re-adoption; the writable one is force-unmounted,
	 * the read-only one is left alone. */
	{
		ntfsmac_journal_entry e = mk_entry(1, "DATA", NTFSMAC_JOURNAL_MARKER_SET,
						   NTFSMAC_JOURNAL_STATE_OPEN);
		ntfsmac_live_mount m[2] = {mk_mount("/Volumes/DATA", true, 0),
					   mk_mount("/Volumes/DATA 2", false, 101)};

		n = ntfsmac_reconcile_plan(&e, 1, m, 2, it, 8);
		REQUIRE(n == 1);
		REQUIRE(it[0].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT && it[0].mount_index == 1);
	}

	/* Different labels, each with its own writable mount and worker: both
	 * are re-adopted. Order follows the entries. */
	{
		ntfsmac_journal_entry e[2] = {
			mk_entry(1, "A", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN),
			mk_entry(2, "B", NTFSMAC_JOURNAL_MARKER_NONE,
				 NTFSMAC_JOURNAL_STATE_WRITE_ERROR)};
		ntfsmac_live_mount m[2] = {mk_mount("/Volumes/B", false, 201),
					   mk_mount("/Volumes/A", false, 200)};

		n = ntfsmac_reconcile_plan(e, 2, m, 2, it, 8);
		REQUIRE(n == 2);
		REQUIRE(it[0].entry_index == 0 && it[0].action == NTFSMAC_RECONCILE_READOPT &&
			it[0].mount_index == 1);
		REQUIRE(it[1].entry_index == 1 && it[1].action == NTFSMAC_RECONCILE_READOPT &&
			it[1].mount_index == 0);
	}

	/* A, "A 2" as a name of its own: label "A" claims "A 2" too, so the
	 * mount "A 2" is shared by the entries "A" and "A 2" and is not
	 * re-adopted by either. */
	{
		ntfsmac_journal_entry e[2] = {
			mk_entry(1, "A", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN),
			mk_entry(2, "A 2", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN)};
		ntfsmac_live_mount m = mk_mount("/Volumes/A 2", false, 300);

		n = ntfsmac_reconcile_plan(e, 2, &m, 1, it, 8);
		REQUIRE(n == 2);
		REQUIRE(it[0].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT && it[0].mount_index == 0);
		REQUIRE(it[1].action == NTFSMAC_RECONCILE_KEEP_ENTRY);
	}

	/* Every entry appears in the output at least once, in entry order. */
	{
		ntfsmac_journal_entry e[3] = {
			mk_entry(1, "X", NTFSMAC_JOURNAL_MARKER_PENDING, NTFSMAC_JOURNAL_STATE_OPEN),
			mk_entry(2, "Y", NTFSMAC_JOURNAL_MARKER_FAILED, NTFSMAC_JOURNAL_STATE_OPEN),
			mk_entry(3, "Z", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN)};
		ntfsmac_live_mount m = mk_mount("/Volumes/Y", false, 9);

		n = ntfsmac_reconcile_plan(e, 3, &m, 1, it, 8);
		REQUIRE(n == 3);
		REQUIRE(it[0].entry_index == 0 && it[0].action == NTFSMAC_RECONCILE_KEEP_ENTRY);
		REQUIRE(it[1].entry_index == 1 && it[1].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
		REQUIRE(it[2].entry_index == 2 && it[2].action == NTFSMAC_RECONCILE_KEEP_ENTRY);
	}
}

/* ---- 04 ------------------------------------------------------------ */

static void test_args(void)
{
	ntfsmac_journal_entry e = mk_entry(1, "A", NTFSMAC_JOURNAL_MARKER_SET,
					   NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_live_mount m = mk_mount("/Volumes/A", false, 5);
	ntfsmac_reconcile_item it[4];

	REQUIRE(ntfsmac_reconcile_plan(&e, 1, &m, 1, it, 1) == 0); /* cap below bound 2 */
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, &m, 1, NULL, 4) == 0);
	REQUIRE(ntfsmac_reconcile_plan(NULL, 1, &m, 1, it, 4) == 0);
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, NULL, 1, it, 4) == 0);
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, NULL, 0, it, 4) == 1);
	REQUIRE(it[0].action == NTFSMAC_RECONCILE_KEEP_ENTRY);
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, &m, 1, it, 2) == 1);

	REQUIRE(ntfsmac_reconcile_run_with(NULL, &m, 1, NULL, NULL) == NTFSMAC_DMN_E_INVAL);
	REQUIRE(ntfsmac_reconcile_run(NULL, NULL, NULL) == NTFSMAC_DMN_E_INVAL);
}

/* ---- 05 ------------------------------------------------------------ */

typedef struct seen {
	unsigned n;
	uint64_t serial[8];
	ntfsmac_reconcile_action action[8];
	char mount[8][128];
	unsigned stop_after;
} seen;

static int record(const ntfsmac_journal_entry *e, ntfsmac_reconcile_action a,
		  const ntfsmac_live_mount *m, void *ctx)
{
	seen *s = ctx;

	REQUIRE(s->n < 8);
	s->serial[s->n] = e->serial;
	s->action[s->n] = a;
	if (m != NULL)
		snprintf(s->mount[s->n], sizeof s->mount[s->n], "%s", m->mount_point);
	else
		s->mount[s->n][0] = '\0';
	s->n++;
	return s->stop_after != 0 && s->n >= s->stop_after;
}

/* create allows only open/pending or open/none; the rest goes through update. */
static void put_entry(ntfsmac_journal *j, const ntfsmac_journal_entry *e)
{
	ntfsmac_journal_entry c = *e;

	c.state = NTFSMAC_JOURNAL_STATE_OPEN;
	if (c.marker != NTFSMAC_JOURNAL_MARKER_NONE)
		c.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	REQUIRE_ST(ntfsmac_journal_create(j, &c), NTFSMAC_JOURNAL_OK);
	if (c.marker != e->marker || c.state != e->state)
		REQUIRE_ST(ntfsmac_journal_update(j, e), NTFSMAC_JOURNAL_OK);
}

static unsigned find_serial(const seen *s, uint64_t serial)
{
	unsigned i;

	for (i = 0; i < s->n; i++)
		if (s->serial[i] == serial)
			return i;
	REQUIRE(0);
	return 0;
}

static void test_run(void)
{
	char base[PATH_MAX_T], jdir[PATH_MAX_T];
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry e1, e2, e3, g1, g2, g3;
	ntfsmac_live_mount m[2];
	seen s;
	unsigned i;

	jt_jdir(base, sizeof base, jdir, sizeof jdir);
	REQUIRE_ST(ntfsmac_journal_open(jdir, &j), NTFSMAC_JOURNAL_OK);

	/* Empty journal: OK, no callback. */
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_with(j, NULL, 0, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 0);

	e1 = mk_entry(0xA1, "ONE", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	e2 = mk_entry(0xA2, "TWO", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_WRITE_ERROR);
	e3 = mk_entry(0xA3, "THREE", NTFSMAC_JOURNAL_MARKER_FAILED, NTFSMAC_JOURNAL_STATE_OPEN);
	put_entry(j, &e1);
	put_entry(j, &e2);
	put_entry(j, &e3);

	/* No live mounts at all: every entry is kept. */
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_with(j, NULL, 0, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 3);
	for (i = 0; i < 3; i++)
		REQUIRE(s.action[i] == NTFSMAC_RECONCILE_KEEP_ENTRY && s.mount[i][0] == '\0');

	/* ONE: writable, worker alive: re-adopt. TWO: writable, no worker:
	 * force unmount. THREE: no mount: kept. */
	m[0] = mk_mount("/Volumes/ONE", false, 77);
	m[1] = mk_mount("/Volumes/TWO", false, 0);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_with(j, m, 2, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 3);
	REQUIRE(s.action[find_serial(&s, 0xA1)] == NTFSMAC_RECONCILE_READOPT);
	REQUIRE(strcmp(s.mount[find_serial(&s, 0xA1)], "/Volumes/ONE") == 0);
	REQUIRE(s.action[find_serial(&s, 0xA2)] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
	REQUIRE(strcmp(s.mount[find_serial(&s, 0xA2)], "/Volumes/TWO") == 0);
	REQUIRE(s.action[find_serial(&s, 0xA3)] == NTFSMAC_RECONCILE_KEEP_ENTRY);

	/* The callback can stop the run. */
	memset(&s, 0, sizeof s);
	s.stop_after = 1;
	REQUIRE(ntfsmac_reconcile_run_with(j, m, 2, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1);

	/* The journal is untouched by reconciliation, whatever the actions. */
	REQUIRE_ST(ntfsmac_journal_get(j, 0xA1, JT_TS, &g1), NTFSMAC_JOURNAL_OK);
	REQUIRE_ST(ntfsmac_journal_get(j, 0xA2, JT_TS, &g2), NTFSMAC_JOURNAL_OK);
	REQUIRE_ST(ntfsmac_journal_get(j, 0xA3, JT_TS, &g3), NTFSMAC_JOURNAL_OK);
	REQUIRE(jt_entry_eq(&g1, &e1));
	REQUIRE(jt_entry_eq(&g2, &e2));
	REQUIRE(jt_entry_eq(&g3, &e3));

	/*
	 * U-DMN-RC-06 (T-M7-15): more entries than the bound of one listing (2 here): the run still
	 * goes on, on the entries it read, and says how many it left out; the journal is untouched.
	 */
	{
		size_t unlisted = 99;

		memset(&s, 0, sizeof s);
		REQUIRE(ntfsmac_reconcile_run_limit(j, m, 2, 2, record, &s, &unlisted, NULL) == NTFSMAC_DMN_OK);
		REQUIRE(s.n == 2);
		REQUIRE(unlisted == 1);
		/* the two lowest serials are read; a cut listing adopts nothing: ONE (writable, worker
		 * alive, re-adopted with the full listing) is force-unmounted instead */
		REQUIRE(s.action[find_serial(&s, 0xA1)] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
		REQUIRE(s.action[find_serial(&s, 0xA2)] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
		memset(&s, 0, sizeof s);
		REQUIRE(ntfsmac_reconcile_run_limit(j, m, 2, 0, record, &s, &unlisted, NULL) == NTFSMAC_DMN_OK);
		REQUIRE(s.n == 3 && unlisted == 0);
		REQUIRE(s.action[find_serial(&s, 0xA1)] == NTFSMAC_RECONCILE_READOPT); /* full listing: adopted */
		REQUIRE_ST(ntfsmac_journal_get(j, 0xA3, JT_TS, &g3), NTFSMAC_JOURNAL_OK);
		REQUIRE(jt_entry_eq(&g3, &e3));
	}

	/* The real lister (macOS) works and finds no mount of these names;
	 * elsewhere it reports "not implemented". */
	memset(&s, 0, sizeof s);
	{
		ntfsmac_dmn_status st = ntfsmac_reconcile_run(j, record, &s);
#if defined(__APPLE__)
		REQUIRE(st == NTFSMAC_DMN_OK);
		REQUIRE(s.n == 3);
		for (i = 0; i < 3; i++)
			REQUIRE(s.action[i] == NTFSMAC_RECONCILE_KEEP_ENTRY);
#else
		REQUIRE(st == NTFSMAC_DMN_E_NOTIMPL);
#endif
	}

	ntfsmac_journal_close(j);
	jt_rmrf(base);
}

/*
 * U-DMN-RC-07 (T-M7-12): a macFUSE mount with the entry's name is that session's mount only when
 * owner, f_fsid and source are the ones recorded. Any one different, or nothing recorded
 * (format 1, or no record yet), and it is not unmounted; a fully matching one still is.
 */
static void test_identity(void)
{
	ntfsmac_journal_entry e = mk_entry(1, "DATA", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_live_mount m[1], ok = mk_mount("/Volumes/DATA", false, 0);
	ntfsmac_reconcile_item it[2];
	int k;

	REQUIRE(ntfsmac_reconcile_mount_matches(&e, &ok));
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, &ok, 1, it, 2) == 1);
	REQUIRE(it[0].action == NTFSMAC_RECONCILE_FORCE_UNMOUNT && it[0].mount_index == 0);
	ok.worker_pid = 77;
	REQUIRE(ntfsmac_reconcile_plan(&e, 1, &ok, 1, it, 2) == 1);
	REQUIRE(it[0].action == NTFSMAC_RECONCILE_READOPT);
	ok.worker_pid = 0;

	for (k = 0; k < 7; k++) {
		ntfsmac_journal_entry x = e;

		m[0] = ok;
		switch (k) {
		case 0: m[0].owner = OWNER + 1; break;          /* another user's mount */
		case 1: m[0].fsid = FSID + 1; break;            /* another mount instance */
		case 2: snprintf(m[0].from, sizeof m[0].from, "sshfs@host"); break; /* another source */
		case 3: m[0].from[0] = '\0'; break;             /* source not readable */
		case 4: x.has_mount = false; break;             /* nothing recorded */
		case 5: x.legacy = true; break;                 /* format 1 */
		default: snprintf(m[0].mount_point, sizeof m[0].mount_point, "/Volumes/OTHER"); break;
		}
		REQUIRE(!ntfsmac_reconcile_mount_matches(&x, &m[0]));
		REQUIRE(ntfsmac_reconcile_plan(&x, 1, m, 1, it, 2) == 1);
		REQUIRE(it[0].action == NTFSMAC_RECONCILE_KEEP_ENTRY && it[0].mount_index == -1);
		/* U-DMN-RC-09 (#9): left mounted, and counted, only when it has the entry's name */
		REQUIRE(ntfsmac_reconcile_left_alone(&x, 1, &m[0]) == (k != 6));
		REQUIRE(ntfsmac_reconcile_count_left(&x, 1, m, 1) == (k != 6 ? 1u : 0u));
		m[0].read_only = true; /* a read-only mount is never a warning */
		REQUIRE(!ntfsmac_reconcile_left_alone(&x, 1, &m[0]));
	}
	/* U-DMN-RC-09: the session's own mount is acted on, not left; nor when another entry
	 * without a record has the same name */
	REQUIRE(!ntfsmac_reconcile_left_alone(&e, 1, &ok));
	{
		ntfsmac_journal_entry two[2];

		two[0] = e;
		two[0].has_mount = false;
		two[1] = e;
		REQUIRE(!ntfsmac_reconcile_left_alone(two, 2, &ok));
		REQUIRE(ntfsmac_reconcile_count_left(two, 2, &ok, 1) == 0);
	}
	REQUIRE(!ntfsmac_reconcile_left_alone(&e, 1, NULL));
	REQUIRE(ntfsmac_reconcile_count_left(&e, 1, NULL, 3) == 0);
	REQUIRE(!ntfsmac_reconcile_mount_matches(NULL, &ok));
	REQUIRE(!ntfsmac_reconcile_mount_matches(&e, NULL));

	/* the source copy of the lister: printable and short only */
	{
		char d[8], src[16];

		ntfsmac_mount_from_copy(d, sizeof d, "abc", 4);
		REQUIRE(strcmp(d, "abc") == 0);
		ntfsmac_mount_from_copy(d, sizeof d, "abcdefgh", 9); /* does not fit */
		REQUIRE(d[0] == '\0');
		memcpy(src, "a\tb", 4);
		ntfsmac_mount_from_copy(d, sizeof d, src, 4);
		REQUIRE(d[0] == '\0');
		ntfsmac_mount_from_copy(d, sizeof d, "", 1);
		REQUIRE(d[0] == '\0');
		ntfsmac_mount_from_copy(d, sizeof d, NULL, 0);
		REQUIRE(d[0] == '\0');
	}
}

/*
 * U-DMN-RC-08 (T-M7-12): over a real journal. An entry of format 1 (no record) whose label is
 * the name of a writable macFUSE mount: the mount stays, the entry stays and still applies to
 * every volume of its serial (the next mount is read-only, U-POL-IDENT). The recorded fields
 * survive the journal (format 2) and match the mount they were taken from.
 */
static void test_run_identity(void)
{
	char base[PATH_MAX_T], jdir[PATH_MAX_T], path[PATH_MAX_T + 32];
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry e = mk_entry(0xB1, "VAULT", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN),
			      g;
	ntfsmac_live_mount m[2];
	seen s;
	FILE *fp;

	jt_jdir(base, sizeof base, jdir, sizeof jdir);
	REQUIRE_ST(ntfsmac_journal_open(jdir, &j), NTFSMAC_JOURNAL_OK);
	put_entry(j, &e);
	REQUIRE_ST(ntfsmac_journal_get(j, 0xB1, JT_TS, &g), NTFSMAC_JOURNAL_OK);
	REQUIRE(g.has_mount && g.mount_owner == OWNER && g.mount_fsid == FSID && strcmp(g.mount_from, FROM) == 0);
	/* the record cannot be changed once written */
	g.mount_fsid++;
	REQUIRE_ST(ntfsmac_journal_update(j, &g), NTFSMAC_JOURNAL_ERR_IMMUTABLE);

	snprintf(path, sizeof path, "%s/%016llX", jdir, 0xB2ull);
	fp = fopen(path, "w");
	REQUIRE(fp != NULL);
	if (fp != NULL) {
		fputs("ntfsmac-journal 1\nserial 00000000000000B2\nlabel 7363616e\ntotal_sectors 2048\n"
		      "session_id 5\ncreated 1\nupdated 1\nlogfile_lsn_at_start 1\nmarker set\n"
		      "state open\nend\n", fp);
		fclose(fp);
		chmod(path, 0600);
	}
	m[0] = mk_mount("/Volumes/scan", false, 0);  /* a FUSE volume of the user named like the label */
	m[1] = mk_mount("/Volumes/VAULT", false, 0); /* the session's own mount */
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_with(j, m, 2, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 2);
	REQUIRE(s.action[find_serial(&s, 0xB2)] == NTFSMAC_RECONCILE_KEEP_ENTRY);
	REQUIRE(s.action[find_serial(&s, 0xB1)] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
	REQUIRE(strcmp(s.mount[find_serial(&s, 0xB1)], "/Volumes/VAULT") == 0);
	/* U-DMN-RC-09: the mount of the user is counted for doctor and status; a run without it is 0 */
	REQUIRE(ntfsmac_reconcile_left_mounted() == 1);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_with(j, &m[1], 1, record, &s) == NTFSMAC_DMN_OK);
	REQUIRE(ntfsmac_reconcile_left_mounted() == 0);
	REQUIRE_ST(ntfsmac_journal_get(j, 0xB2, 4096, &g), NTFSMAC_JOURNAL_OK);
	REQUIRE(g.legacy && !g.has_mount);
	ntfsmac_journal_close(j);
	jt_rmrf(base);
}

#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
static int fail_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	(void)buf;
	(void)bufsize;
	(void)flags;
	errno = EIO;
	return -1;
}
#endif

/*
 * U-DMN-RC-10 (T-M7-43): an entry file that cannot be read is skipped by the listing, so its
 * session is neither planned nor counted. The run says how many it skipped and marks itself
 * incomplete (doctor and status show it); a run that reads everything clears the mark. A run that
 * fails (here the mount table cannot be read: a getfsstat that always fails, through the test seam
 * of mountwatch.c; off macOS the lister is not implemented) marks it too, with 0 skipped. (A
 * journal directory removed under the open handle lists as empty on macOS, so it cannot make the
 * run fail.) Before T-M7-43 the skipped entry was a silent OK.
 */
static void test_incomplete(void)
{
	char base[PATH_MAX_T], jdir[PATH_MAX_T], path[PATH_MAX_T + 32];
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry e = mk_entry(0xC1, "GOOD", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_live_mount m[1];
	size_t skipped = 99, sk = 99;
	seen s;
	static const char junk[] = "not a journal entry\n";

	jt_jdir(base, sizeof base, jdir, sizeof jdir);
	REQUIRE_ST(ntfsmac_journal_open(jdir, &j), NTFSMAC_JOURNAL_OK);
	put_entry(j, &e);
	/* an entry name (format 1) whose file is not an entry */
	snprintf(path, sizeof path, "%s/%016llX", jdir, 0xC2ull);
	jt_write_file(path, junk, sizeof junk - 1, 0600);
	m[0] = mk_mount("/Volumes/GOOD", false, 0);

	ntfsmac_reconcile_set_incomplete(false, 0);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_limit(j, m, 1, 0, record, &s, NULL, &skipped) == NTFSMAC_DMN_OK);
	REQUIRE(skipped == 1);
	REQUIRE(s.n == 1 && s.serial[0] == 0xC1 && s.action[0] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
	REQUIRE(ntfsmac_reconcile_incomplete(&sk));
	REQUIRE(sk == 1);
	REQUIRE(ntfsmac_reconcile_incomplete(NULL));

	/* every entry read: not incomplete */
	REQUIRE(unlink(path) == 0);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_limit(j, m, 1, 0, record, &s, NULL, &skipped) == NTFSMAC_DMN_OK);
	REQUIRE(skipped == 0 && s.n == 1);
	REQUIRE(!ntfsmac_reconcile_incomplete(&sk) && sk == 0);

	/* a failed run */
	memset(&s, 0, sizeof s);
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_mounts_set_getfsstat(fail_getfsstat);
	REQUIRE(ntfsmac_reconcile_run(j, record, &s) == NTFSMAC_DMN_E_IO);
	ntfsmac_mounts_set_getfsstat(NULL);
	REQUIRE(s.n == 0);
	REQUIRE(ntfsmac_reconcile_incomplete(&sk) && sk == 0);
#elif !defined(__APPLE__)
	REQUIRE(ntfsmac_reconcile_run(j, record, &s) == NTFSMAC_DMN_E_NOTIMPL);
	REQUIRE(ntfsmac_reconcile_incomplete(&sk) && sk == 0);
#else
	fprintf(stderr, "U-DMN-RC-10: NOTE: no test seams in this build; the failed run is not tested\n");
#endif
	/* the entry is untouched */
	{
		ntfsmac_journal_entry g;

		REQUIRE_ST(ntfsmac_journal_get(j, 0xC1, JT_TS, &g), NTFSMAC_JOURNAL_OK);
		REQUIRE(jt_entry_eq(&g, &e));
	}
	ntfsmac_reconcile_set_incomplete(false, 0);
	ntfsmac_journal_close(j);
	jt_rmrf(base);
}

/*
 * U-DMN-RC-11 (T-M7-43): the second look. The pure filter takes out the entries of this daemon's
 * live sessions and the mounts at their mount points. Over a real journal: the first look keeps an
 * entry with marker `set` and no mount record and says a mount may still come; the worker of the
 * earlier daemon then mounts at the entry's name, and this daemon has a session of its own whose
 * recorded mount is live. The second look counts the late mount (left mounted: no record), never
 * touches this daemon's session, and keeps the larger count and an earlier incomplete mark.
 */
static void test_second_look(void)
{
	char base[PATH_MAX_T], jdir[PATH_MAX_T];
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry live_e = mk_entry(0xD1, "LIVE", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_journal_entry late_e = mk_entry(0xD2, "LATE", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_journal_entry ev[3];
	ntfsmac_live_mount mv[3];
	ntfsmac_reconcile_live live[1];
	ntfsmac_reconcile_opts o;
	ntfsmac_reconcile_out out;
	size_t ne, nm, sk = 0;
	seen s;

	live_e.session_id = 7;
	late_e.session_id = 9;
	late_e.has_mount = false; /* the earlier daemon died before the mount appeared */
	late_e.mount_owner = 0;
	late_e.mount_fsid = 0;
	late_e.mount_from[0] = '\0';
	memset(live, 0, sizeof live);
	live[0].session_id = 7;
	snprintf(live[0].mount_point, sizeof live[0].mount_point, "/Volumes/LIVE");

	/* the pure filter */
	ev[0] = live_e;
	ev[1] = late_e;
	mv[0] = mk_mount("/Volumes/LIVE", false, 0);
	mv[1] = mk_mount("/Volumes/LATE", false, 0);
	mv[2] = mk_mount("/Volumes/OTHER", false, 0);
	ne = 2;
	nm = 3;
	REQUIRE(ntfsmac_reconcile_drop_live(ev, &ne, mv, &nm, live, 1) == 2);
	REQUIRE(ne == 1 && ev[0].serial == 0xD2);
	REQUIRE(nm == 2 && strcmp(mv[0].mount_point, "/Volumes/LATE") == 0 &&
		strcmp(mv[1].mount_point, "/Volumes/OTHER") == 0);
	/* session id 0 and an empty mount point name nothing */
	{
		ntfsmac_reconcile_live none;

		memset(&none, 0, sizeof none);
		ev[0] = live_e;
		ev[0].session_id = 0;
		ne = 1;
		nm = 2;
		REQUIRE(ntfsmac_reconcile_drop_live(ev, &ne, mv, &nm, &none, 1) == 0 && ne == 1 && nm == 2);
	}
	ne = 1;
	REQUIRE(ntfsmac_reconcile_drop_live(ev, &ne, NULL, NULL, NULL, 0) == 0 && ne == 1);
	REQUIRE(ntfsmac_reconcile_drop_live(NULL, NULL, mv, &nm, live, 1) == 0 && nm == 2);

	/* which entries may still get a mount */
	REQUIRE(ntfsmac_reconcile_mount_may_come(&late_e));
	ev[0] = late_e;
	ev[0].marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	REQUIRE(ntfsmac_reconcile_mount_may_come(&ev[0]));
	ev[0].marker = NTFSMAC_JOURNAL_MARKER_FAILED;
	REQUIRE(!ntfsmac_reconcile_mount_may_come(&ev[0]));
	ev[0].marker = NTFSMAC_JOURNAL_MARKER_NONE;
	REQUIRE(!ntfsmac_reconcile_mount_may_come(&ev[0]));
	REQUIRE(!ntfsmac_reconcile_mount_may_come(&live_e)); /* its mount was recorded */
	ev[0] = live_e;
	ev[0].legacy = true;
	REQUIRE(ntfsmac_reconcile_mount_may_come(&ev[0]));
	REQUIRE(!ntfsmac_reconcile_mount_may_come(NULL));

	/* over a real journal */
	jt_jdir(base, sizeof base, jdir, sizeof jdir);
	REQUIRE_ST(ntfsmac_journal_open(jdir, &j), NTFSMAC_JOURNAL_OK);
	put_entry(j, &late_e);

	/* the first look: no mount yet, so nothing is left mounted; a mount may still come */
	ntfsmac_reconcile_set_incomplete(false, 0);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, NULL, 0, NULL, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.action[0] == NTFSMAC_RECONCILE_KEEP_ENTRY);
	REQUIRE(out.late == 1 && out.left_mounted == 0);
	REQUIRE(ntfsmac_reconcile_left_mounted() == 0);

	/* then: this daemon's own rw session (entry and recorded mount), and the late mount */
	put_entry(j, &live_e);
	mv[0] = mk_mount("/Volumes/LIVE", false, 0);
	mv[1] = mk_mount("/Volumes/LATE", false, 0);
	memset(&o, 0, sizeof o);
	o.live = live;
	o.n_live = 1;
	o.second = true;
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 2, &o, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.serial[0] == 0xD2 && s.action[0] == NTFSMAC_RECONCILE_KEEP_ENTRY);
	REQUIRE(out.left_mounted == 1);
	REQUIRE(ntfsmac_reconcile_left_mounted() == 1);
	REQUIRE(!ntfsmac_reconcile_incomplete(NULL));

	/* the second look keeps the larger count and the first look's incomplete mark */
	ntfsmac_reconcile_set_left_mounted(3);
	ntfsmac_reconcile_set_incomplete(true, 2);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 2, &o, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(out.left_mounted == 1);
	REQUIRE(ntfsmac_reconcile_left_mounted() == 3);
	REQUIRE(ntfsmac_reconcile_incomplete(&sk) && sk == 2);

	/* without the filter this daemon's own mount would be taken for the earlier daemon's */
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 2, NULL, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 2 && s.action[find_serial(&s, 0xD1)] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
	REQUIRE(strcmp(s.mount[find_serial(&s, 0xD1)], "/Volumes/LIVE") == 0);

	ntfsmac_reconcile_set_left_mounted(0);
	ntfsmac_reconcile_set_incomplete(false, 0);
	ntfsmac_journal_close(j);
	jt_rmrf(base);
}

/*
 * U-DMN-RC-12 (T-M7-145): a recorded mount that is out of the table at the first look and comes back. Over a
 * real journal: the first look asks for the look for such mounts; that look removes the mount by its record,
 * and leaves alone: a mount with the same name and another f_fsid, which it does not count as left mounted
 * either; a mount at the mount point of a session of this daemon; and the mount of an entry that is older than
 * the start of the Mac.
 */
static void test_returned(void)
{
	char base[PATH_MAX_T], jdir[PATH_MAX_T];
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry e = mk_entry(0xE1, "BACK", NTFSMAC_JOURNAL_MARKER_SET, NTFSMAC_JOURNAL_STATE_OPEN);
	ntfsmac_journal_entry x;
	ntfsmac_live_mount mv[2];
	ntfsmac_reconcile_live live[1];
	ntfsmac_reconcile_opts first, later;
	ntfsmac_reconcile_out out;
	seen s;

	e.session_id = 9;
	/* the rule */
	REQUIRE(ntfsmac_reconcile_mount_may_return(&e, 0));
	REQUIRE(ntfsmac_reconcile_mount_may_return(&e, e.updated));
	REQUIRE(!ntfsmac_reconcile_mount_may_return(&e, e.updated + 1)); /* written before the Mac started */
	x = e;
	x.has_mount = false;
	REQUIRE(!ntfsmac_reconcile_mount_may_return(&x, 0));
	x = e;
	x.legacy = true;
	REQUIRE(!ntfsmac_reconcile_mount_may_return(&x, 0));
	REQUIRE(!ntfsmac_reconcile_mount_may_return(NULL, 0));

	jt_jdir(base, sizeof base, jdir, sizeof jdir);
	REQUIRE_ST(ntfsmac_journal_open(jdir, &j), NTFSMAC_JOURNAL_OK);
	put_entry(j, &e);
	ntfsmac_reconcile_set_incomplete(false, 0);
	memset(&first, 0, sizeof first);
	first.boot = e.updated - 100;
	later = first;
	later.second = true;
	later.back = true;

	/* the first look: the mount is not there, and the entry asks for the later look (not for the 35 s one) */
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, NULL, 0, &first, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.action[0] == NTFSMAC_RECONCILE_KEEP_ENTRY);
	REQUIRE(out.back == 1 && out.late == 0);

	/* the later look: the mount is back, and beside it one of the same name that is not the session's */
	mv[0] = mk_mount("/Volumes/BACK", false, 0);
	mv[1] = mk_mount("/Volumes/BACK 2", false, 0);
	mv[1].fsid++;
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 2, &later, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.serial[0] == 0xE1 && s.action[0] == NTFSMAC_RECONCILE_FORCE_UNMOUNT);
	REQUIRE(strcmp(s.mount[0], "/Volumes/BACK") == 0);
	REQUIRE(out.left_mounted == 0 && ntfsmac_reconcile_left_mounted() == 0);

	/* a session of this daemon has the path: left alone, whatever the record says */
	memset(live, 0, sizeof live);
	live[0].session_id = 7;
	snprintf(live[0].mount_point, sizeof live[0].mount_point, "/Volumes/BACK");
	later.live = live;
	later.n_live = 1;
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 1, &later, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.action[0] == NTFSMAC_RECONCILE_KEEP_ENTRY);
	later.live = NULL;
	later.n_live = 0;

	/* the Mac was started after the entry was written: no later look, and it would touch nothing */
	first.boot = later.boot = e.updated + 1;
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, NULL, 0, &first, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(out.back == 0);
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 1, &later, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 0);

	/* a mount that the first look unmounts can come back too: that unmount can be the one that hangs */
	first.boot = 0;
	memset(&s, 0, sizeof s);
	REQUIRE(ntfsmac_reconcile_run_opts(j, mv, 1, &first, record, &s, &out) == NTFSMAC_DMN_OK);
	REQUIRE(s.n == 1 && s.action[0] == NTFSMAC_RECONCILE_FORCE_UNMOUNT && out.back == 1);

	ntfsmac_reconcile_set_left_mounted(0);
	ntfsmac_journal_close(j);
	jt_rmrf(base);
}

int main(void)
{
	test_match();
	test_identity();
	test_matrix();
	test_ambiguity();
	test_args();
	test_run();
	test_run_identity();
	test_incomplete();
	test_second_look();
	test_returned();
	puts("ok");
	return 0;
}
