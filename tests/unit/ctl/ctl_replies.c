/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-REC-01..05 (T-M7-172, T-M7-173): the recorded replies in tests/replies, which the daemon, the CLI and
 * a later Mac app share (ADR-030).
 *   01 the daemon: each reply, made by the functions of the daemon from fixed input, is the file byte for byte;
 *      each word that these requests can get has a file, and each file is used
 *   02 the client: the CLI reads and shows every file
 *   03 the client: replies of a newer daemon do not stop it
 *   04 the document: the table of the members in docs/ARCHITECTURE.md, section 3.4, and the files agree
 *   05 (T-M7-183) the requests that the app sends, tests/requests/app.txt: the parser of the daemon takes each
 * Nothing here writes a file. A test that fails prints the line that it got.
 */
#include <dirent.h>

#include "check.h"
#include "cli.h"
#include "fakes.h"
#include "json.h"
#include "report.h"

static char g_reply[NTFSMAC_CTL_REPLY_MAX];
static char g_file[NTFSMAC_CTL_REPLY_MAX + 2];
static char g_used[256][64]; /* the files that 01 has compared */
static size_t g_nused;

/* ---------------- files ---------------- */

/* The one line of NTFSMAC_REPLIES_DIR/<dir>/<name>.json in g_file, without its line end. */
static bool load(const char *dir, const char *name)
{
	char path[1024];
	size_t n;
	FILE *f;

	snprintf(path, sizeof path, "%s/%s/%s.json", NTFSMAC_REPLIES_DIR, dir, name);
	f = fopen(path, "r");
	if (f == NULL) {
		g_file[0] = '\0';
		return false;
	}
	n = fread(g_file, 1, sizeof g_file - 1, f);
	fclose(f);
	g_file[n] = '\0';
	if (n == 0 || strlen(g_file) != n || strchr(g_file, '\n') != g_file + n - 1) {
		fprintf(stderr, "%s: not one line with a line end\n", path);
		CHECK(!"one line");
		return false;
	}
	g_file[n - 1] = '\0';
	return true;
}

static bool used(const char *name)
{
	size_t i;

	for (i = 0; i < g_nused; i++)
		if (strcmp(g_used[i], name) == 0)
			return true;
	return false;
}

/*
 * Calls `fn` for each file of the directory, by its name without ".json". Any other file is a failure. `fn` NULL:
 * the directory "." above them.
 */
static void each_file(const char *dir, void (*fn)(const char *name))
{
	char path[1024], name[64];
	struct dirent *e;
	DIR *d;

	snprintf(path, sizeof path, "%s/%s", NTFSMAC_REPLIES_DIR, dir);
	d = opendir(path);
	REQUIRE(d != NULL);
	while ((e = readdir(d)) != NULL) {
		size_t n = strlen(e->d_name);

		if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0 || strcmp(e->d_name, ".DS_Store") == 0)
			continue;
		if (fn == NULL) { /* the directory above: only the README and the two directories */
			bool known = strcmp(e->d_name, "README.md") == 0 || strcmp(e->d_name, "daemon") == 0 ||
				     strcmp(e->d_name, "newer") == 0;

			if (!known)
				fprintf(stderr, "%s/%s: does not belong here\n", path, e->d_name);
			CHECK(known);
			continue;
		}
		if (n < 6 || n - 5 >= sizeof name || strcmp(e->d_name + n - 5, ".json") != 0) {
			fprintf(stderr, "%s/%s: not a reply\n", path, e->d_name);
			CHECK(!"a file that is not a reply");
			continue;
		}
		snprintf(name, sizeof name, "%.*s", (int)(n - 5), e->d_name);
		fn(name);
	}
	closedir(d);
}

/* ---------------- 01: the daemon ---------------- */

/* g_reply: what the socket answers to `line` when the operation returns `st` and wrote `text` ("": nothing). */
static void serve(const char *line, ntfsmac_dmn_status st, const char *text)
{
	ntfsmac_ctl_peer peer = good_peer();
	ntfsmac_ctl_ops ops = fake_ops();
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	ntfsmac_ctl_sys sys;
	fake_sys_state s;
	fake_ops_state o;

	memset(&env, 0, sizeof env);
	memset(&o, 0, sizeof o);
	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	env.sys = &sys;
	env.replay = &replay;
	o.status = st;
	o.reply = text[0] != '\0' ? text : NULL;
	(void)ntfsmac_ctl_handle_line_env(&env, &ops, &o, &peer, line, strlen(line), g_reply, sizeof g_reply - 1);
}

/* g_reply is the file `name`. */
static void same(const char *name)
{
	bool there = load("daemon", name);

	if (!there || strcmp(g_reply, g_file) != 0) {
		fprintf(stderr, "tests/replies/daemon/%s.json: %s\n  the daemon: %s\n  the file:   %s\n", name,
			there ? "another reply" : "no such file", g_reply, g_file);
		g_failures++;
	}
	if (!used(name)) {
		REQUIRE(g_nused < sizeof g_used / sizeof g_used[0] && strlen(name) < sizeof g_used[0]);
		snprintf(g_used[g_nused++], sizeof g_used[0], "%s", name);
	}
}

/* `<a>-<b>` as the name of a file. */
static const char *join(const char *a, const char *b)
{
	static char name[128];

	snprintf(name, sizeof name, "%s-%s", a, b);
	return name;
}

#define LIST "{\"cmd\":\"list\"}"
#define STATUS "{\"cmd\":\"status\",\"bsd\":\"disk4s1\"}"
#define MOUNT "{\"cmd\":\"mount\",\"bsd\":\"disk4s1\"}"
#define MOUNT_RO "{\"cmd\":\"mount\",\"bsd\":\"disk4s1\",\"mode\":\"ro\"}"
#define UNMOUNT "{\"cmd\":\"unmount\",\"bsd\":\"disk4s1\"}"
#define DOCTOR "{\"cmd\":\"doctor\"}"

static char g_text[NTFSMAC_CTL_REPLY_MAX]; /* what an operation writes */

static void make_version(void)
{
	static const char now[] = "\"version\":\"" NTFSMAC_TEST_VERSION "\"", rec[] = "\"version\":\"1.2.3\"";
	char *at;

	/* the product version is not part of the form: the file has a version of its own */
	serve("{\"cmd\":\"version\"}", NTFSMAC_DMN_E_IO, "");
	at = strstr(g_reply, now);
	CHECK(at != NULL);
	if (at != NULL) {
		snprintf(g_text, sizeof g_text, "%s%s", rec, at + strlen(now));
		snprintf(at, sizeof g_reply - (size_t)(at - g_reply), "%s", g_text);
	}
	same("version");
}

static void list(const ntfsmac_report_vol *v, size_t n, const char *name)
{
	CHECK(ntfsmac_report_list(v, n, n == 0, g_text, sizeof g_text) > 0);
	serve(LIST, NTFSMAC_DMN_OK, g_text);
	same(name);
}

static void make_list(void)
{
	static const ntfsmac_report_vol mounts[] = {
		{"disk4s1", "Photos", "Mounted", "rw", "/Volumes/Photos", ""},
		{"disk5s1", "Backup", "Mounted", "ro", "/Volumes/Backup", "dirty_flag"},
		{"disk6s2", "Old", "Appeared", "none", "", ""},
	};
	/* a quote and a backslash, control bytes, characters of 2, 3 and 4 bytes, no label */
	static const ntfsmac_report_vol labels[] = {
		{"disk4s1", "a\"b\\c/d", "Mounted", "rw", "/Volumes/a\"b\\c", ""},
		{"disk5s1", "\x01\t\x1f\x7f", "Appeared", "none", "", ""},
		{"disk6s1", "Caf\xc3\xa9 \xe6\x97\xa5 \xf0\x9f\x98\x80", "Appeared", "none", "", ""},
		{"disk7s1", "", "Appeared", "none", "", ""},
	};
	static ntfsmac_report_vol v[64];
	static char bsd[64][16];
	const char *w;
	size_t n;
	int s;

	list(NULL, 0, "list-empty");
	list(mounts, 3, "list-mounts");
	list(labels, 4, "list-labels");

	for (s = 0, n = 0; s < (int)NTFSMAC_VOL_STATE_COUNT_; s++) {
		bool mounted = s == NTFSMAC_VOL_MOUNTED || s == NTFSMAC_VOL_UNMOUNTING;

		if (s == NTFSMAC_VOL_GONE)
			continue; /* only a reply of `mount` can have it: mount-started-gone */
		snprintf(bsd[n], sizeof bsd[n], "disk%zus1", n + 4);
		v[n] = (ntfsmac_report_vol){bsd[n], "Disk", ntfsmac_vol_state_name((ntfsmac_vol_state)s),
					    mounted ? "rw" : "none", mounted ? "/Volumes/Disk" : "",
					    s == NTFSMAC_VOL_FAILED	     ? "spawn"
					    : s == NTFSMAC_VOL_UNMOUNTING ? "unmount_running"
									     : ""};
		n++;
	}
	list(v, n, "list-states");

	/* every reason of a volume; the state is not the one that goes with each */
	for (n = 0; (w = ntfsmac_report_reason_word(n)) != NULL; n++) {
		REQUIRE(n < sizeof v / sizeof v[0]);
		snprintf(bsd[n], sizeof bsd[n], "disk%zus1", n + 4);
		v[n] = (ntfsmac_report_vol){bsd[n], "Disk", "Failed", "none", "", w};
	}
	list(v, n, "list-reasons");
}

static const ntfsmac_report_vol disk = {"disk4s1", "Disk", "Mounted", "ro", "/Volumes/Disk", "unclean_session"};

static void status(const ntfsmac_probe_verdict *pv, const ntfsmac_journal_entry *e, bool unreadable,
		   size_t left_mounted, bool incomplete, const char *name)
{
	CHECK(ntfsmac_report_status_ex(&disk, pv, e, unreadable, left_mounted, incomplete, g_text, sizeof g_text) > 0);
	serve(STATUS, NTFSMAC_DMN_OK, g_text);
	same(name);
}

static void make_status(void)
{
	static const struct {
		ntfsmac_journal_marker m;
		const char *word;
	} markers[] = {
#define X(id, word) {NTFSMAC_JOURNAL_MARKER_##id, word},
		NTFSMAC_CTL_JOURNAL_MARKER_LIST(X)
#undef X
	};
	static ntfsmac_probe_verdict pv;
	ntfsmac_journal_entry e;
	size_t i;

	status(NULL, NULL, false, 0, false, "status-volume");
	status(NULL, NULL, false, 2, false, "status-restart_left_mounted");
	status(NULL, NULL, false, 0, true, "status-restart_reconcile_incomplete");

	/* every state of the check, and with them every word for the log and for the hibernation file */
	_Static_assert((int)NTFSMAC_PROBE_STATE_COUNT_ >= (int)NTFSMAC_PROBE_LOGFILE_COUNT_ &&
			       (int)NTFSMAC_PROBE_STATE_COUNT_ >= (int)NTFSMAC_PROBE_HIBERFILE_COUNT_,
		       "every word is in a file");
	for (i = 0; i < NTFSMAC_PROBE_STATE_COUNT_; i++) {
		ntfsmac_probe_verdict_unknown(&pv);
		pv.state = (ntfsmac_probe_state)i;
		pv.serial = i == NTFSMAC_PROBE_STATE_UNKNOWN ? 0 : 0x123456789ABCDEF0ull; /* 0: not read */
		pv.reason_codes = 0;
		pv.volume_flags = 0;
		pv.logfile = (ntfsmac_probe_logfile)(i % NTFSMAC_PROBE_LOGFILE_COUNT_);
		pv.hiberfile = (ntfsmac_probe_hiberfile)(i % NTFSMAC_PROBE_HIBERFILE_COUNT_);
		status(&pv, NULL, false, 0, false, join("status-probe", ntfsmac_probe_state_name(pv.state)));
	}

	ntfsmac_probe_verdict_unknown(&pv);
	pv.state = NTFSMAC_PROBE_STATE_CLEAN;
	pv.serial = 0x123456789ABCDEF0ull;
	pv.reason_codes = 0;
	pv.logfile = NTFSMAC_PROBE_LOGFILE_CLEAN;
	pv.has_logfile_lsn = true;
	pv.logfile_lsn = 0x1000;
	pv.hiberfile = NTFSMAC_PROBE_HIBERFILE_ABSENT;
	memset(&e, 0, sizeof e);
	e.serial = pv.serial;
	e.created = 1700000000;
	e.logfile_lsn_at_start = 0x1234;
	for (i = 0; i < sizeof markers / sizeof markers[0]; i++) {
		e.marker = markers[i].m;
		status(&pv, &e, false, 0, false, join("status-journal-marker", markers[i].word));
	}
	e.marker = NTFSMAC_JOURNAL_MARKER_SET;
	e.logfile_lsn_at_start = pv.logfile_lsn; /* nobody has checked the volume since */
	status(&pv, &e, false, 0, false, "status-journal-lost_flush");
	e.state = NTFSMAC_JOURNAL_STATE_WRITE_ERROR;
	status(&pv, &e, false, 0, false, "status-journal-write_error");
	e.created = INT64_MAX;
	status(&pv, &e, false, 0, false, "status-journal-no_time");
	status(&pv, &e, true, 0, false, "status-journal-unreadable");

	/* every member at once, with every reason code and volume flag */
	e.created = 1700000000;
	pv.state = NTFSMAC_PROBE_STATE_CORRUPT;
	pv.reason_codes = (UINT32_C(1) << NTFSMAC_PROBE_REASON_COUNT_) - 1u;
	pv.volume_flags = (UINT32_C(1) << NTFSMAC_PROBE_VOLFLAG_COUNT_) - 1u;
	pv.nonnfc_count = 3;
	pv.nonnfc_path_count = 2;
	snprintf(pv.nonnfc_paths[0], sizeof pv.nonnfc_paths[0], "/Cafe\xcc\x81/a.txt");
	snprintf(pv.nonnfc_paths[1], sizeof pv.nonnfc_paths[1], "/a\\b\n\"q\"");
	status(&pv, &e, false, 1, true, "status-all_members");
}

static void mount(const char *line, ntfsmac_vol_state s, ntfsmac_mount_rq_state rs, const char *refusal,
		  const ntfsmac_report_vol *v, const char *name)
{
	ntfsmac_dmn_status st = ntfsmac_report_mount_reply(s, rs, refusal, v, g_text, sizeof g_text);

	serve(line, st, g_text);
	same(name);
}

static void make_mount(void)
{
	ntfsmac_report_vol v = {"disk4s1", "Disk", "Mounted", "rw", "/Volumes/Disk", ""};

	mount(MOUNT, NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-mounted-rw");
	mount(MOUNT, NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, NULL, "mount-mounted-no_volume");
	v.mount = "ro";
	v.reason = "ro_requested";
	mount(MOUNT_RO, NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-mounted-ro");
	v = (ntfsmac_report_vol){"disk4s1", "Disk", "Mounting", "none", "", ""};
	mount(MOUNT, NTFSMAC_VOL_MOUNTING, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-started");
	v.state = "Failed";
	v.reason = "macfuse";
	mount(MOUNT, NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-failed-volume");
	/* the request still waits: the state and the reason are those of the attach before it */
	mount(MOUNT, NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_WAITING, NULL, &v, "mount-started-earlier_failed");
	v.reason = "not_ntfs";
	mount(MOUNT, NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_NOT_STARTED, "not_ntfs", &v, "mount-failed-not_started");
	v.reason = "";
	mount(MOUNT, NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-failed-no_reason");
	/* the disk went away during the request: after the attach began, and before it */
	v = (ntfsmac_report_vol){"disk4s1", "", ntfsmac_vol_state_name(NTFSMAC_VOL_GONE), "none", "", ""};
	mount(MOUNT, NTFSMAC_VOL_GONE, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, "mount-started-gone");
	mount(MOUNT, NTFSMAC_VOL_GONE, NTFSMAC_MOUNT_RQ_NOT_STARTED, "wrong_state", &v, "mount-failed-gone");
	/* another disk has the name that the request gave with a serial number: its volume is not in the reply */
	mount(MOUNT, NTFSMAC_VOL_APPEARED, NTFSMAC_MOUNT_RQ_DISK_CHANGED, NULL, &v, "mount-failed-disk_changed");
}

static void unmount(ntfsmac_report_unmount a, const char *name)
{
	serve(UNMOUNT, ntfsmac_report_unmount_reply(&a, g_text, sizeof g_text), g_text);
	same(name);
}

static void make_unmount(void)
{
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_OK}, "unmount-unmounting");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_OK, .waiting = true}, "unmount-started");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_BUSY, .busy = 4711}, "unmount-failed-busy");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_BUSY}, "unmount-failed-busy_no_pid");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_STATE}, "unmount-failed-wrong_state");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_STATE, .running = true}, "unmount-failed-unmount_running");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_STATE, .changed = true}, "unmount-failed-disk_changed");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_STATE, .stopping = true}, "unmount-failed-stopping");
	unmount((ntfsmac_report_unmount){.st = NTFSMAC_DMN_E_TIMEOUT}, "error-failed-timeout");
}

/* Each finding as `doctor` can send it: with `ok`, and as a problem. A value of -1: never so. */
static const struct {
	ntfsmac_doctor_code code;
	long good, bad;
} findings[] = {
	{NTFSMAC_DOCTOR_MACFUSE_INSTALLED, 0, 0},
	{NTFSMAC_DOCTOR_MACFUSE_VERSION, 50500, 40900},
	{NTFSMAC_DOCTOR_MACFUSE_EXTENSION, 1, 2},
	{NTFSMAC_DOCTOR_CONFLICT_NONE, 0, -1},
	{NTFSMAC_DOCTOR_CONFLICT_PARAGON, -1, 0},
	{NTFSMAC_DOCTOR_CONFLICT_TUXERA, -1, 0},
	{NTFSMAC_DOCTOR_CONFLICT_OTHER, -1, 0},
	{NTFSMAC_DOCTOR_CONFLICT_UNREADABLE, -1, 0},
	{NTFSMAC_DOCTOR_JOURNAL_ENTRIES, 0, 2},
	{NTFSMAC_DOCTOR_JOURNAL_CORRUPT, 0, 1},
	{NTFSMAC_DOCTOR_JOURNAL_CLEARED, 3, -1},
	{NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, -1, 0},
	{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, 1000, 3001},
	{NTFSMAC_DOCTOR_JOURNAL_LARGE, -1, 5000},
	{NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, 0, 1},
	{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, 0, 9},
	{NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, 0, 1},
	{NTFSMAC_DOCTOR_DISK_ACCESS, 0, 2},
};
#define FINDINGS (sizeof findings / sizeof findings[0])

static void doctor(const ntfsmac_doctor_finding *f, size_t n, const char *name)
{
	CHECK(ntfsmac_report_doctor(f, n, g_text, sizeof g_text) > 0);
	serve(DOCTOR, NTFSMAC_DMN_OK, g_text);
	same(name);
}

static void make_doctor(void)
{
	/* each cause of a finding; no daemon sends one finding twice (T-M7-178) */
	static const ntfsmac_doctor_finding causes[] = {
		{NTFSMAC_DOCTOR_MACFUSE_VERSION, false, 0},
		{NTFSMAC_DOCTOR_MACFUSE_VERSION, false, 50402},
		{NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_UNKNOWN},
		{NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_NOT_APPROVED},
		{NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_NOT_FOUND},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, true, 1000 * NTFSMAC_BANNER_NEVER},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 1000 * NTFSMAC_BANNER_START_FAILED},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 1000 * NTFSMAC_BANNER_SUDO_REFUSED + 1},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 1000 * NTFSMAC_BANNER_TIMEOUT},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 1000 * NTFSMAC_BANNER_NONZERO_EXIT + 127},
		{NTFSMAC_DOCTOR_NOTIFY_DELIVERY, true, 1000 * NTFSMAC_BANNER_NONZERO_EXIT + NTFSMAC_BANNER_APP_OFF},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_BAD_PATH},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_UNREADABLE},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_DIR_LINK},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_NOT_DIR},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_DIR_WRITABLE},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_LINK_RELATIVE},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_LINK_TO_LINK},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_NOT_FILE},
		{NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, false, NTFSMAC_LIB_FILE_WRITABLE},
		{NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, false, 0},
		{NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, false, 3},
		{NTFSMAC_DOCTOR_DISK_ACCESS, false, NTFSMAC_ACCESS_MISSING},
		{NTFSMAC_DOCTOR_DISK_ACCESS, false, NTFSMAC_ACCESS_REFUSED},
		{NTFSMAC_DOCTOR_DISK_ACCESS, true, NTFSMAC_ACCESS_UNKNOWN},
	};
	/* a code that the daemon has no name for, and a value that it has no cause for */
	static const ntfsmac_doctor_finding none[] = {{1000, false, 7}, {NTFSMAC_DOCTOR_DISK_ACCESS, false, 1000}};
	ntfsmac_doctor_finding good[FINDINGS], bad[FINDINGS];
	size_t i, k, ng = 0, nb = 0, named = 0;

	for (i = 0; i < FINDINGS; i++) {
		if (findings[i].good >= 0)
			good[ng++] = (ntfsmac_doctor_finding){findings[i].code, true, findings[i].good};
		if (findings[i].bad >= 0)
			bad[nb++] = (ntfsmac_doctor_finding){findings[i].code, false, findings[i].bad};
	}
	doctor(good, ng, "doctor-ok");
	doctor(bad, nb, "doctor-problems");
	doctor(none, 2, "doctor-unknown");
	doctor(causes, sizeof causes / sizeof causes[0], "doctor-causes");

	/* a finding that is new in the daemon has to be in the table above, and so in a file */
	for (k = 1; k < 1000; k++)
		if (strcmp(ntfsmac_report_doctor_name((int)k), "unknown") != 0) {
			named++;
			for (i = 0; i < FINDINGS && (size_t)findings[i].code != k; i++)
				;
			if (i == FINDINGS)
				fprintf(stderr, "finding %zu is in no recorded reply\n", k);
			CHECK(i < FINDINGS);
		}
	CHECK_EQ_INT(named, FINDINGS);
}

/* Every `error` but `failed`. No default: a new error without a reply here must not compile (-Wswitch). */
static void make_error(ntfsmac_ctl_error e)
{
	static char longest[NTFSMAC_CTL_LINE_MAX + 2];

	switch (e) {
	case NTFSMAC_CTL_ERR_BAD_JSON: serve("{\"cmd\":", NTFSMAC_DMN_OK, ""); break;
	case NTFSMAC_CTL_ERR_LINE_TOO_LONG:
		memset(longest, ' ', sizeof longest - 1);
		serve(longest, NTFSMAC_DMN_OK, "");
		break;
	case NTFSMAC_CTL_ERR_UNKNOWN_COMMAND: serve("{\"cmd\":\"eject\"}", NTFSMAC_DMN_OK, ""); break;
	case NTFSMAC_CTL_ERR_BAD_FIELD: serve("{\"cmd\":\"mount\"}", NTFSMAC_DMN_OK, ""); break;
	case NTFSMAC_CTL_ERR_DENIED: /* the privileged requests on the socket: wrong_channel */
		serve("{\"cmd\":\"journal_clear\",\"bsd\":\"disk4s1\",\"confirm_label\":\"Disk\","
		      "\"confirm_serial\":\"12345678\"}", NTFSMAC_DMN_OK, "");
		break;
	case NTFSMAC_CTL_ERR_NOT_IMPLEMENTED: serve(LIST, NTFSMAC_DMN_E_NOTIMPL, ""); break;
	case NTFSMAC_CTL_ERR_INTERNAL:
		CHECK_EQ_INT(ntfsmac_ctl_handle_line_env(NULL, NULL, NULL, NULL, LIST, strlen(LIST), g_reply,
							 sizeof g_reply), NTFSMAC_DMN_E_INVAL);
		break;
	case NTFSMAC_CTL_ERR_FAILED: /* make_failed() */
	case NTFSMAC_CTL_ERR_COUNT_: return;
	}
	same(join("error", ntfsmac_ctl_error_name(e)));
}

/* Every word of a failed reply of the requests of the contract, from the lists of ctl_proto.h. */
static void make_failed(void)
{
	static const struct {
		bool is_status;
		const char *word;
		ntfsmac_ctl_cmd cmd;
	} op[] = {
#define IS_STATUS_REASON false
#define IS_STATUS_STATUS true
#define X(member, word, cmd) {IS_STATUS_##member, word, NTFSMAC_CTL_CMD_##cmd},
		NTFSMAC_CTL_OP_WORD_LIST(X)
#undef X
#undef IS_STATUS_REASON
#undef IS_STATUS_STATUS
	};
	static const struct {
		ntfsmac_dmn_status st;
		const char *word;
	} st[] = {
#define X(id, word) {NTFSMAC_DMN_E_##id, word},
		NTFSMAC_CTL_STATUS_LIST(X)
#undef X
	};
	char kind[32];
	size_t i;

	for (i = 0; i < sizeof op / sizeof op[0]; i++) {
		const char *cmd = ntfsmac_ctl_cmd_name(op[i].cmd);

		if (op[i].cmd == NTFSMAC_CTL_CMD_JOURNAL_CLEAR || op[i].cmd == NTFSMAC_CTL_CMD_REPAIR)
			continue; /* not in the contract: U-CTL-WIRE-02 */
		snprintf(kind, sizeof kind, "%s-failed", cmd);
		if (op[i].is_status) { /* made by make_unmount() */
			CHECK(used(join(kind, op[i].word)));
			continue;
		}
		/* main.c: passive_mode with E_DENIED, every other word with another status */
		serve(op[i].cmd == NTFSMAC_CTL_CMD_MOUNT     ? MOUNT
		      : op[i].cmd == NTFSMAC_CTL_CMD_UNMOUNT ? UNMOUNT
							     : STATUS,
		      ntfsmac_report_failed(strcmp(op[i].word, NTFSMAC_CTL_REASON_PASSIVE_MODE) == 0
						    ? NTFSMAC_DMN_E_DENIED
						    : NTFSMAC_DMN_E_STATE,
					    op[i].word, g_text, sizeof g_text),
		      g_text);
		same(join(kind, op[i].word));
	}
	/* an operation that fails without a reply of its own, for every request */
	for (i = 0; i < sizeof st / sizeof st[0]; i++)
		if (st[i].st != NTFSMAC_DMN_E_NOTIMPL) { /* `error` is not_implemented then */
			serve(LIST, st[i].st, "");
			same(join("error-failed", st[i].word));
		}
}

static void check_used(const char *name)
{
	if (!used(name))
		fprintf(stderr, "tests/replies/daemon/%s.json: no test makes this reply\n", name);
	CHECK(used(name));
}

/* U-CTL-REC-01 */
static void test_daemon(void)
{
	int e;

	make_version();
	make_list();
	make_status();
	make_mount();
	make_unmount();
	make_doctor();
	for (e = 0; e < (int)NTFSMAC_CTL_ERR_COUNT_; e++)
		make_error((ntfsmac_ctl_error)e);
	make_failed();
	each_file("daemon", check_used);
	each_file(".", NULL);
}

/* ---------------- 02: the client ---------------- */

static char g_out[2 * NTFSMAC_CTL_REPLY_MAX], g_err[2 * NTFSMAC_CTL_REPLY_MAX];

static void slurp_to(FILE *f, char *buf, size_t cap)
{
	size_t n;

	rewind(f);
	n = fread(buf, 1, cap - 1, f);
	buf[n] = '\0';
	fclose(f);
}

/* What `ntfsmac` prints for the reply in g_file, in g_out and g_err; returns its exit status. */
static int show(ntfsmac_ctl_cmd cmd)
{
	ntfsmac_cli_ctx ctx = {.out = tmpfile(), .err = tmpfile()};
	const char *c;
	int rc;

	REQUIRE(ctx.out != NULL && ctx.err != NULL);
	rc = ntfsmac_cli_render(&ctx, cmd, g_file);
	slurp_to(ctx.out, g_out, sizeof g_out);
	slurp_to(ctx.err, g_err, sizeof g_err);
	for (c = g_out; *c != '\0'; c++)
		CHECK(*c == '\n' || ((unsigned char)*c >= 0x20 && *c != 0x7f));
	return rc;
}

/* The request of a file: the first word of its name, or -1 for "error" (any request). */
static int request_of(const char *name)
{
	size_t n = strcspn(name, "-");
	int c;

	for (c = 0; c < (int)NTFSMAC_CTL_CMD_COUNT_; c++) {
		const char *w = ntfsmac_ctl_cmd_name((ntfsmac_ctl_cmd)c);

		if (strlen(w) == n && strncmp(w, name, n) == 0)
			return c;
	}
	CHECK(strncmp(name, "error-", 6) == 0);
	return -1;
}

static unsigned g_ok_files; /* a bit for each request with a file that is not a failure */

static void client_reads(const char *name)
{
	int cmd = request_of(name), c;
	const json_node *ok, *v;
	json_doc *d;

	if (!load("daemon", name))
		return;
	CHECK(strlen(g_file) < NTFSMAC_CTL_REPLY_MAX - 1);
	d = json_parse(g_file, strlen(g_file));
	ok = json_member(json_root(d), "ok");
	if (ok == NULL || ok->type != JSON_BOOL) {
		fprintf(stderr, "%s: the CLI cannot read it\n", name);
		CHECK(!"readable");
		json_free(d);
		return;
	}
	if (ok->boolean && cmd >= 0)
		g_ok_files |= 1u << cmd;
	for (c = 0; c < (int)NTFSMAC_CTL_CMD_COUNT_; c++) {
		const char *err = json_member_str(json_root(d), "error");
		int rc;

		if (cmd >= 0 ? c != cmd : c == NTFSMAC_CTL_CMD_JOURNAL_CLEAR || c == NTFSMAC_CTL_CMD_REPAIR)
			continue;
		rc = show((ntfsmac_ctl_cmd)c);
		CHECK_EQ_INT(rc, ok->boolean ? NTFSMAC_CLI_EXIT_OK
				 : err != NULL && strcmp(err, "not_implemented") == 0 ? NTFSMAC_CLI_EXIT_UNAVAILABLE
										      : NTFSMAC_CLI_EXIT_FAILED);
		CHECK((g_out[0] != '\0') == ok->boolean);
		CHECK((g_err[0] != '\0') == !ok->boolean);
	}
	/* `list`: a line for each volume, with its state */
	v = json_member(json_root(d), "volumes");
	for (v = v != NULL ? v->first : NULL; v != NULL; v = v->next) {
		const char *bsd = json_member_str(v, "bsd"), *state = json_member_str(v, "state"), *at;

		REQUIRE(bsd != NULL && state != NULL);
		at = strstr(g_out, bsd);
		CHECK(at != NULL && strstr(at, state) != NULL && strstr(at, state) < at + strcspn(at, "\n"));
	}
	json_free(d);
}

/* U-CTL-REC-02 */
static void test_client(void)
{
	int c;

	each_file("daemon", client_reads);
	/* each request of the contract has a file with a good reply: a new request needs one too */
	for (c = 0; c < (int)NTFSMAC_CTL_CMD_COUNT_; c++) {
		bool want = c != NTFSMAC_CTL_CMD_JOURNAL_CLEAR && c != NTFSMAC_CTL_CMD_REPAIR;

		if (((g_ok_files >> c) & 1u) != want)
			fprintf(stderr, "recorded replies of `%s`\n", ntfsmac_ctl_cmd_name((ntfsmac_ctl_cmd)c));
		CHECK(((g_ok_files >> c) & 1u) == want);
	}
}

/* ---------------- 03: a newer daemon ---------------- */

/* Members in another order, members and words that this version does not know (ADR-030, rule 2). */
static const struct {
	const char *name;
	int rc;
	const char *want[4]; /* parts of what is printed */
} newer[] = {
	{"version-members", 0, {"version: 9.9.9", "protocol: 1"}},
	{"list-words", 0, {"Checking", "too_cold", "disk5s1", "Photos"}},
	{"status-words", 0, {"state: Checking", "state: sleepy", "TOO_COLD", "state: archived"}},
	{"mount-result", 0, {"result: queued", "state: Checking"}},
	{"mount-reason", 1, {"The request failed. (reason: too_cold)", "state: Checking"}},
	{"unmount-result", 0, {"result: ejecting"}},
	{"unmount-status", 1, {"The request failed. (status: held)"}},
	{"list-error", 1, {"the request failed (overloaded)"}},
	{"doctor-findings", 0,
	 {"ok: macFUSE is installed.\n", "problem: finding 20, clock_skew (value 3)\n",
	  "problem: 2 volume(s) were left open by this Mac", "problem: It could not be determined if the macFUSE"}},
};

static void check_newer(const char *name)
{
	size_t i, k;
	int rc;

	for (i = 0; i < sizeof newer / sizeof newer[0] && strcmp(newer[i].name, name) != 0; i++)
		;
	if (i == sizeof newer / sizeof newer[0]) {
		fprintf(stderr, "tests/replies/newer/%s.json: no test reads it\n", name);
		CHECK(!"used");
		return;
	}
	if (!load("newer", name))
		return;
	rc = show((ntfsmac_ctl_cmd)request_of(name));
	CHECK_EQ_INT(rc, newer[i].rc);
	for (k = 0; k < 4 && newer[i].want[k] != NULL; k++) {
		const char *text = rc == 0 ? g_out : g_err;

		if (strstr(text, newer[i].want[k]) == NULL)
			fprintf(stderr, "%s: no \"%s\" in:\n%s", name, newer[i].want[k], text);
		CHECK(strstr(text, newer[i].want[k]) != NULL);
	}
	/* an unknown finding with `ok` true is ignored: no line for it */
	CHECK(strcmp(name, "doctor-findings") != 0 || strstr(g_out, "19") == NULL);
}

/* U-CTL-REC-03 */
static void test_newer(void)
{
	size_t i;

	each_file("newer", check_newer);
	for (i = 0; i < sizeof newer / sizeof newer[0]; i++)
		CHECK(load("newer", newer[i].name));
}

/* ---------------- 04: the document ---------------- */

#define COLS 5
enum { OBJECT, MEMBER, TYPE, MISSING, VALUES };

/* One row of the table, and what the files say about it. */
typedef struct doc_row {
	char col[COLS][1024];
	size_t objects; /* how often its object is in the files */
	size_t present; /* how often with this member */
	size_t typed;   /* how often its type was seen: an empty array has no type */
	uint32_t words; /* the words of "One of:" that were seen */
} doc_row;

static doc_row g_rows[64];
static size_t g_nrows;

/* Reads the table: its head is fixed, each row has COLS cells, a member is in backticks. */
static void read_table(void)
{
	static const char head[] = "\n| Object | Member | Type | Can be missing | Values |\n|---|---|---|---|---|\n";
	static char doc[512 * 1024];
	FILE *f = fopen(NTFSMAC_ARCHITECTURE_DOC, "r");
	char *at;
	size_t n;

	REQUIRE(f != NULL);
	n = fread(doc, 1, sizeof doc - 1, f);
	fclose(f);
	REQUIRE(n < sizeof doc - 1);
	doc[n] = '\0';
	at = strstr(doc, head);
	if (at == NULL) {
		fprintf(stderr, "docs/ARCHITECTURE.md: no table of the members of the replies\n");
		CHECK(!"table");
		return;
	}
	for (at += sizeof head - 1; *at == '|'; at += strcspn(at, "\n"), at += *at == '\n') {
		doc_row *r = &g_rows[g_nrows];
		const char *c = at;
		int i;

		REQUIRE(g_nrows < sizeof g_rows / sizeof g_rows[0]);
		for (i = 0; i < COLS; i++) {
			size_t len = strcspn(++c, "|\n"); /* " text " */

			REQUIRE(len >= 2 && len - 2 < sizeof r->col[i] && c[len] == '|');
			snprintf(r->col[i], sizeof r->col[i], "%.*s", (int)(len - 2), c + 1);
			c += len;
		}
		CHECK(c[1] == '\n');
		g_nrows++;
	}
}

/* The bit of `word` in a cell "One of: `a`, `b`. ..."; 0 when it is not there. `all`: the bits of each word. */
static uint32_t word_bit(const char *cell, const char *word, uint32_t *all)
{
	const char *end = cell + strcspn(cell, "."), *c = cell;
	uint32_t bit = 1, found = 0;

	*all = 0;
	while ((c = strchr(c, '`')) != NULL && c < end) {
		size_t n = strcspn(++c, "`");

		REQUIRE(bit != 0);
		if (strlen(word) == n && strncmp(word, c, n) == 0)
			found = bit;
		*all |= bit;
		bit <<= 1;
		c += n + 1;
	}
	return found;
}

/* One value of a member: its words, when the row lists them all. */
static void member_word(const char *name, doc_row *r, const json_node *v)
{
	uint32_t all, bit;

	if (strncmp(r->col[VALUES], "One of: ", 8) != 0)
		return;
	REQUIRE(v->type == JSON_STRING);
	bit = word_bit(r->col[VALUES], v->text, &all);
	if (bit == 0)
		fprintf(stderr, "%s: %s of `%s` has no word `%s` in docs/ARCHITECTURE.md\n", name, r->col[MEMBER],
			r->col[OBJECT], v->text);
	CHECK(bit != 0);
	r->words |= bit;
}

static const char *type_of(const json_node *v, const char *key)
{
	switch (v->type) {
	case JSON_BOOL: return "boolean";
	case JSON_STRING: return "string";
	case JSON_NUMBER: return strpbrk(v->text, ".eE") == NULL ? "integer" : "number";
	case JSON_OBJECT: return key; /* the name of the object in the table */
	case JSON_NULL:
	case JSON_ARRAY: break;
	}
	return "?";
}

/* The members of one object of a file against the rows of `object`. */
static void members(const char *name, const char *object, const json_node *o)
{
	const json_node *m, *e;
	size_t i;

	for (i = 0; i < g_nrows; i++)
		if (strcmp(g_rows[i].col[OBJECT], object) == 0)
			g_rows[i].objects++;
	for (m = o->first; m != NULL; m = m->next) {
		char type[64], quoted[64];
		doc_row *r = NULL;

		snprintf(quoted, sizeof quoted, "`%s`", m->key);
		for (i = 0; i < g_nrows; i++)
			if (strcmp(g_rows[i].col[OBJECT], object) == 0 && strcmp(g_rows[i].col[MEMBER], quoted) == 0)
				r = &g_rows[i];
		if (r == NULL) {
			/* `ok` of the line itself has one row for all replies */
			if (strcmp(m->key, "ok") == 0 && strcmp(object, "finding") != 0)
				continue;
			fprintf(stderr, "%s: the member `%s` of `%s` is not in docs/ARCHITECTURE.md\n", name, m->key,
				object);
			CHECK(!"documented");
			continue;
		}
		r->present++;
		if (m->type == JSON_ARRAY) {
			for (e = m->first; e != NULL; e = e->next) {
				const char *of = e->type == JSON_OBJECT && strncmp(r->col[TYPE], "array of ", 9) == 0
							 ? r->col[TYPE] + 9
							 : type_of(e, "object");

				snprintf(type, sizeof type, "array of %s", of);
				CHECK(strcmp(type, r->col[TYPE]) == 0);
				r->typed++;
				member_word(name, r, e);
				if (e->type == JSON_OBJECT)
					members(name, of, e);
			}
			CHECK(strncmp(r->col[TYPE], "array of ", 9) == 0);
			continue;
		}
		if (strcmp(type_of(m, m->key), r->col[TYPE]) != 0)
			fprintf(stderr, "%s: `%s` of `%s` is %s, in docs/ARCHITECTURE.md %s\n", name, m->key, object,
				type_of(m, m->key), r->col[TYPE]);
		CHECK(strcmp(type_of(m, m->key), r->col[TYPE]) == 0);
		r->typed++;
		member_word(name, r, m);
		if (m->type == JSON_OBJECT)
			members(name, m->key, m);
	}
}

static void document_has(const char *name)
{
	const json_node *ok;
	json_doc *d;
	int cmd = request_of(name);

	if (!load("daemon", name))
		return;
	d = json_parse(g_file, strlen(g_file));
	ok = json_member(json_root(d), "ok");
	REQUIRE(ok != NULL);
	REQUIRE(!ok->boolean || cmd >= 0);
	members(name, "every reply", &(json_node){.first = &(json_node){.type = ok->type, .key = "ok"}});
	members(name, ok->boolean ? ntfsmac_ctl_cmd_name((ntfsmac_ctl_cmd)cmd) : "failed reply", json_root(d));
	json_free(d);
}

/* U-CTL-REC-04 (T-M7-173) */
static void test_document(void)
{
	size_t i;

	read_table();
	each_file("daemon", document_has);
	for (i = 0; i < g_nrows; i++) {
		const doc_row *r = &g_rows[i];
		bool never = strcmp(r->col[MISSING], "never") == 0, good;
		uint32_t all = 0;

		if (strncmp(r->col[VALUES], "One of: ", 8) == 0)
			(void)word_bit(r->col[VALUES], "", &all);
		/* in a file, with a type; always there when it is never missing, else also missing once */
		good = r->typed > 0 && (r->present == r->objects) == never && r->words == all;
		if (!good)
			fprintf(stderr, "docs/ARCHITECTURE.md: %s of `%s` (can be missing: %s) is in %zu of %zu "
				"recorded objects; words that no file has: %#x\n", r->col[MEMBER], r->col[OBJECT],
				r->col[MISSING], r->present, r->objects, (unsigned)(all & ~r->words));
		CHECK(good);
	}
}

/* ------------------------------------------------------------------ */
/* U-CTL-REC-05: the requests of the app                               */
/* ------------------------------------------------------------------ */

static void test_requests(void)
{
	FILE *f = fopen(NTFSMAC_REQUESTS_FILE, "r");
	static char line[NTFSMAC_CTL_LINE_MAX + 2];
	unsigned cmds = 0, serials = 0, forced = 0, ro = 0;

	REQUIRE(f != NULL);
	while (fgets(line, sizeof line, f) != NULL) {
		size_t n = strlen(line);
		ntfsmac_ctl_request rq;

		REQUIRE(n > 1 && line[n - 1] == '\n');
		if (ntfsmac_ctl_parse_request(line, n - 1, &rq) != NTFSMAC_CTL_PARSE_OK) {
			fprintf(stderr, "the daemon refuses this request of the app: %s", line);
			g_failures++;
			continue;
		}
		cmds |= 1u << rq.cmd;
		serials += rq.has_serial && rq.serial == 0x123456789ABCDEF0u;
		forced += rq.force;
		ro += rq.read_only;
	}
	fclose(f);
	/* each request of the contract, and the fields that matter most, as the client means them */
	CHECK(cmds == ((1u << NTFSMAC_CTL_CMD_VERSION) | (1u << NTFSMAC_CTL_CMD_LIST) | (1u << NTFSMAC_CTL_CMD_STATUS) |
		       (1u << NTFSMAC_CTL_CMD_DOCTOR) | (1u << NTFSMAC_CTL_CMD_MOUNT) | (1u << NTFSMAC_CTL_CMD_UNMOUNT)));
	CHECK(serials == 4);
	CHECK(forced == 1);
	CHECK(ro == 1);
}

int main(void)
{
	test_daemon();
	test_client();
	test_newer();
	test_document();
	test_requests();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
