/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-RP-01..09: the replies of `list`, `status`, `doctor`, `mount` and `unmount` and the fixed reason tokens
 * (src/daemon/report.c, T-M4-08). Every reply is parsed back with the CLI's own reader, so the
 * test shows that the CLI can read what the daemon writes.
 */
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "check.h"
#include "json.h"
#include "ntfsmac/ctl_proto.h"
#include "report.h"

static const json_node *parse(const char *s, json_doc **doc)
{
	*doc = json_parse(s, strlen(s));
	return *doc != NULL ? json_root(*doc) : NULL;
}

/* U-DMN-RP-01: list is one object with a volumes array the CLI table can read. */
static void test_list(void)
{
	char buf[1024];
	ntfsmac_report_vol v[2];
	json_doc *d;
	const json_node *root, *vols;

	memset(v, 0, sizeof v);
	v[0] = (ntfsmac_report_vol){"disk4s1", "clean64m4k", "Mounted", "rw", "/Volumes/clean64m4k", ""};
	v[1] = (ntfsmac_report_vol){"disk5s1", "q\"uote\\back\x01", "Failed", NULL, NULL, "policy_refused"};
	CHECK(ntfsmac_report_list(v, 2, false, buf, sizeof buf) > 0);
	root = parse(buf, &d);
	CHECK(root != NULL);
	if (root != NULL) {
		CHECK(strcmp(json_member_str(root, "automount"), "auto") == 0);
		vols = json_member(root, "volumes");
		CHECK(vols != NULL && vols->type == JSON_ARRAY && vols->first != NULL);
		CHECK(strcmp(json_member_str(vols->first, "bsd"), "disk4s1") == 0);
		CHECK(strcmp(json_member_str(vols->first, "mount"), "rw") == 0);
		CHECK(strcmp(json_member_str(vols->first->next, "label"), "q\"uote\\back\x01") == 0);
		CHECK(strcmp(json_member_str(vols->first->next, "mount"), "none") == 0);
		CHECK(strcmp(json_member_str(vols->first->next, "reason"), "policy_refused") == 0);
	}
	json_free(d);
	CHECK(strchr(buf, '\n') == NULL);

	CHECK(ntfsmac_report_list(NULL, 0, true, buf, sizeof buf) > 0 && strstr(buf, "\"automount\":\"ro\",\"volumes\":[]") != NULL);
	CHECK_EQ_INT(ntfsmac_report_list(v, 2, false, buf, 40), 0);
	CHECK(buf[0] == '\0');
}

/* U-DMN-RP-02: status carries the volume, the last probe and the `journal` member of the CLI. */
static void test_status(void)
{
	static char buf[NTFSMAC_CTL_REPLY_MAX];
	static ntfsmac_probe_verdict pv;
	ntfsmac_report_vol v = {"disk4s1", "Disk", "Mounted", "ro", "/Volumes/Disk", "dirty_flag"};
	ntfsmac_journal_entry e;
	json_doc *d;
	const json_node *root, *p, *j;

	memset(&pv, 0, sizeof pv);
	ntfsmac_probe_verdict_unknown(&pv);
	pv.serial = 0x123456789ABCDEF0ull;
	pv.state = NTFSMAC_PROBE_STATE_DIRTY_FLAG;
	pv.reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_FLAG_DIRTY) |
			  NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_NOT_NFC);
	pv.volume_flags = NTFSMAC_PROBE_VOLFLAG_BIT(NTFSMAC_PROBE_VOLFLAG_DIRTY);
	pv.nonnfc_count = 1;
	pv.nonnfc_path_count = 1;
	snprintf(pv.nonnfc_paths[0], sizeof pv.nonnfc_paths[0], "/a\\b\n\"q\"");
	memset(&e, 0, sizeof e);
	e.serial = pv.serial;
	e.created = 1700000000;
	e.marker = NTFSMAC_JOURNAL_MARKER_SET;
	e.state = NTFSMAC_JOURNAL_STATE_OPEN;

	CHECK(ntfsmac_report_status_ex(&v, &pv, &e, false, 0, false, buf, sizeof buf) > 0);
	root = parse(buf, &d);
	CHECK(root != NULL);
	if (root != NULL) {
		p = json_member(root, "probe");
		j = json_member(root, "journal");
		CHECK(json_member(root, "volume") != NULL);
		CHECK(p != NULL && strcmp(json_member_str(p, "state"), "dirty_flag") == 0);
		CHECK(p != NULL && strcmp(json_member_str(p, "serial"), "0x123456789ABCDEF0") == 0);
		CHECK(p != NULL && json_member(p, "reason_codes") != NULL &&
		      json_member(p, "reason_codes")->first != NULL);
		CHECK(p != NULL && json_member(p, "nonnfc_paths")->first != NULL);
		/* the CLI reads marker, state, warning and left_open from this member */
		CHECK(j != NULL && strcmp(json_member_str(j, "marker"), "set") == 0);
		CHECK(j != NULL && strcmp(json_member_str(j, "state"), "open") == 0);
		CHECK(j != NULL && json_member_str(j, "warning") != NULL);
		CHECK(j != NULL && strcmp(json_member_str(j, "left_open"), "2023-11-14T22:13:20Z") == 0);
	}
	json_free(d);
	/* The path went through the display sanitiser: no raw control byte or bare backslash. */
	CHECK(strchr(buf, '\n') == NULL && strstr(buf, "u{005C}") != NULL);

	/* T-M7-81: a name walk that ran out of time, as the CLI looks for it before a repair. */
	pv.reason_codes = NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_FLAG_DIRTY) |
			  NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT);
	pv.nonnfc_count = 0;
	pv.nonnfc_path_count = 0;
	CHECK(ntfsmac_report_status_ex(&v, &pv, NULL, false, 0, false, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "\"reason_codes\":[\"FLAG_DIRTY\",\"NAMES_TIMED_OUT\"]") != NULL);

	/* No probe, no entry: only the volume. */
	CHECK(ntfsmac_report_status_ex(&v, NULL, NULL, false, 0, false, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "\"probe\"") == NULL && strstr(buf, "\"journal\"") == NULL);
	CHECK(strstr(buf, "restart_left_mounted") == NULL);
	CHECK_EQ_INT(ntfsmac_report_status_ex(NULL, NULL, NULL, false, 0, false, buf, sizeof buf), 0);

	/* T-M7-103: an entry that could not be read is not "no entry", and its times are not known. */
	e.created = 0;
	CHECK(ntfsmac_report_status_ex(&v, &pv, &e, true, 0, false, buf, sizeof buf) > 0);
	root = parse(buf, &d);
	j = root != NULL ? json_member(root, "journal") : NULL;
	CHECK(j != NULL && strcmp(json_member_str(j, "state"), "unreadable") == 0);
	CHECK(j != NULL && strcmp(json_member_str(j, "warning"), "unreadable") == 0);
	CHECK(j != NULL && json_member(j, "left_open") == NULL && json_member(j, "marker") == NULL);
	json_free(d);

	/* #9: the restart left writable mounts mounted: a daemon-wide count, valid JSON. */
	CHECK(ntfsmac_report_status_ex(&v, NULL, NULL, false, 2, false, buf, sizeof buf) > 0);
	d = json_parse(buf, strlen(buf));
	CHECK(d != NULL && json_root(d) != NULL);
	{
		const json_node *n = json_member(json_root(d), "restart_left_mounted");

		CHECK(n != NULL && n->type == JSON_NUMBER && strcmp(n->text, "2") == 0);
	}
	json_free(d);
	CHECK(ntfsmac_report_status_ex(&v, NULL, NULL, false, 0, false, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "restart_left_mounted") == NULL);
	CHECK(strstr(buf, "restart_reconcile_incomplete") == NULL);

	/* T-M7-43: the restart could not check every entry: a daemon-wide flag, valid JSON. */
	CHECK(ntfsmac_report_status_ex(&v, NULL, NULL, false, 0, true, buf, sizeof buf) > 0);
	d = json_parse(buf, strlen(buf));
	CHECK(d != NULL && json_root(d) != NULL);
	{
		const json_node *n = json_member(json_root(d), "restart_reconcile_incomplete");

		CHECK(n != NULL && n->type == JSON_BOOL && n->boolean);
		CHECK(json_member(json_root(d), "restart_left_mounted") == NULL);
	}
	json_free(d);
}

/* U-DMN-RP-03: a path list that does not fit is cut at a whole path; the reply stays valid. */
static void test_status_cut(void)
{
	static char buf[1400];
	static ntfsmac_probe_verdict pv;
	ntfsmac_report_vol v = {"disk4s1", "Disk", "Appeared", "none", "", ""};
	json_doc *d;
	const json_node *root, *paths;
	unsigned i;
	size_t n;

	ntfsmac_probe_verdict_unknown(&pv);
	pv.state = NTFSMAC_PROBE_STATE_NAMES_NOT_NFC;
	pv.nonnfc_count = 16;
	pv.nonnfc_path_count = 16;
	for (i = 0; i < 16; i++) {
		memset(pv.nonnfc_paths[i], 'x', 400);
		pv.nonnfc_paths[i][0] = '/';
		pv.nonnfc_paths[i][400] = '\0';
	}
	n = ntfsmac_report_status_ex(&v, &pv, NULL, false, 0, false, buf, sizeof buf);
	CHECK(n > 0 && n < sizeof buf);
	root = parse(buf, &d);
	CHECK(root != NULL);
	if (root != NULL) {
		paths = json_member(json_member(root, "probe"), "nonnfc_paths");
		CHECK(paths != NULL && paths->first != NULL);
		CHECK(strlen(paths->first->text) == 400);
	}
	json_free(d);
}

/* The codes and the names of the `doctor` findings, written out: a client compares them. */
static const struct {
	int code;
	const char *name;
} doctor_names[] = {
	{1, "macfuse_installed"}, {2, "macfuse_version"}, {3, "macfuse_extension"},
	{4, "conflict_none"}, {5, "conflict_paragon"}, {6, "conflict_tuxera"},
	{7, "conflict_other"}, {8, "conflict_unreadable"}, {9, "journal_entries"},
	{10, "journal_corrupt"}, {11, "journal_cleared"}, {12, "journal_unreadable"},
	{13, "notify_delivery"}, {14, "journal_large"}, {15, "reconcile_left_mounted"},
	{16, "libfuse_root_only"}, {17, "reconcile_incomplete"}, {18, "disk_access"},
};
#define DOCTOR_NAMES (sizeof doctor_names / sizeof doctor_names[0])

/* U-DMN-RP-04: doctor findings. */
static void test_doctor(void)
{
	char buf[512];
	ntfsmac_doctor_finding f[2] = {{NTFSMAC_DOCTOR_MACFUSE_INSTALLED, true, 0},
				       {NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 3}};
	size_t n = ntfsmac_report_doctor(f, 2, buf, sizeof buf);

	CHECK_EQ_INT(n, strlen(buf));
	CHECK(strcmp(buf, "{\"ok\":true,\"findings\":["
			  "{\"code\":1,\"ok\":true,\"value\":0,\"name\":\"macfuse_installed\"},"
			  "{\"code\":9,\"ok\":false,\"value\":3,\"name\":\"journal_entries\"}]}") == 0);
	CHECK_EQ_INT(ntfsmac_report_doctor(f, 2, buf, 30), 0);
	CHECK(buf[0] == '\0');
}

/* U-DMN-RP-08 (T-M7-168): every finding has its own name; a code that is not known has the name "unknown". */
static void test_doctor_names(void)
{
	static const int bad[] = {INT_MIN, -1, 0, (int)DOCTOR_NAMES + 1, INT_MAX};
	char buf[256];
	size_t i;

	for (i = 0; i < DOCTOR_NAMES; i++) {
		const char *t = ntfsmac_report_doctor_name(doctor_names[i].code);

		CHECK_EQ_INT(doctor_names[i].code, (int)i + 1);
		if (strcmp(t, doctor_names[i].name) != 0)
			fprintf(stderr, "code %d: \"%s\", want \"%s\"\n", doctor_names[i].code, t, doctor_names[i].name);
		CHECK(strcmp(t, doctor_names[i].name) == 0);
		CHECK(t[0] != '\0' && strspn(t, "abcdefghijklmnopqrstuvwxyz0123456789_") == strlen(t));
	}
	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		ntfsmac_doctor_finding f = {bad[i], false, 7};
		json_doc *d;
		const json_node *root;

		CHECK(strcmp(ntfsmac_report_doctor_name(bad[i]), "unknown") == 0);
		CHECK(ntfsmac_report_doctor(&f, 1, buf, sizeof buf) > 0);
		CHECK(strstr(buf, ",\"ok\":false,\"value\":7,\"name\":\"unknown\"}]}") != NULL);
		root = parse(buf, &d);
		CHECK(root != NULL && json_member(root, "findings") != NULL);
		json_free(d);
	}
}

/*
 * U-DMN-RP-10 (T-M7-178): the cause of a finding, written out: a client compares the words. NULL: no member
 * `cause`, because the name and `ok` say all. The numbers of `value` are those of the daemon's enums.
 */
static void test_doctor_causes(void)
{
	static const struct {
		ntfsmac_doctor_finding f;
		const char *cause;
	} t[] = {
		{{2, true, 50500}, NULL}, {{2, false, 0}, "unreadable"}, {{2, false, 40900}, "too_old"},
		{{2, false, -1}, "unknown"},
		{{3, true, 1}, NULL}, {{3, false, 0}, "not_determined"}, {{3, false, 2}, "turned_off"},
		{{3, false, 3}, "not_found"}, {{3, false, 4}, "unknown"}, {{3, false, LONG_MIN}, "unknown"},
		{{13, true, 0}, "none_sent"}, {{13, true, 1000}, NULL}, {{13, false, 2000}, "helper_not_started"},
		{{13, false, 3001}, "sudo_refused"}, {{13, false, 4000}, "timed_out"},
		{{13, false, 5001}, "helper_failed"}, {{13, true, 5011}, "turned_off"}, {{13, false, 5255}, "helper_failed"},
		{{13, false, 6000}, "unknown"}, {{13, false, -1}, "unknown"}, {{13, false, LONG_MIN}, "unknown"},
		{{16, true, 0}, NULL}, {{16, false, 1}, "bad_path"}, {{16, false, 2}, "unreadable"},
		{{16, false, 3}, "folder_is_link"}, {{16, false, 4}, "not_a_folder"},
		{{16, false, 5}, "folder_not_protected"}, {{16, false, 6}, "relative_link"},
		{{16, false, 7}, "link_to_link"}, {{16, false, 8}, "no_file"}, {{16, false, 9}, "file_not_protected"},
		{{16, false, 10}, "unknown"}, {{16, false, 0}, "unknown"}, {{16, false, LONG_MIN}, "unknown"},
		{{17, true, 0}, NULL}, {{17, false, 0}, "check_failed"}, {{17, false, 1}, "entries_skipped"},
		{{17, false, LONG_MAX}, "entries_skipped"}, {{17, false, -1}, "unknown"},
		{{18, true, 0}, NULL}, {{18, false, 1}, "no_access"}, {{18, false, 2}, "disk_refused"},
		{{18, true, 3}, "not_determined"}, {{18, false, 4}, "unknown"}, {{18, false, LONG_MIN}, "unknown"},
	};
	static const int six[] = {2, 3, 13, 16, 17, 18};
	char buf[256], want[256];
	size_t i, k;
	int code;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		const char *c = ntfsmac_report_doctor_cause(&t[i].f);

		if ((c == NULL) != (t[i].cause == NULL) || (c != NULL && strcmp(c, t[i].cause) != 0)) {
			fprintf(stderr, "code %d, value %ld: cause \"%s\", want \"%s\"\n", t[i].f.code, t[i].f.value,
				c != NULL ? c : "-", t[i].cause != NULL ? t[i].cause : "-");
			CHECK(!"cause");
		}
		CHECK(ntfsmac_report_doctor(&t[i].f, 1, buf, sizeof buf) > 0);
		snprintf(want, sizeof want,
			 "{\"ok\":true,\"findings\":[{\"code\":%d,\"ok\":%s,\"value\":%ld,\"name\":\"%s\"%s%s%s}]}",
			 t[i].f.code, t[i].f.ok ? "true" : "false", t[i].f.value, doctor_names[t[i].f.code - 1].name,
			 t[i].cause != NULL ? ",\"cause\":\"" : "", t[i].cause != NULL ? t[i].cause : "",
			 t[i].cause != NULL ? "\"" : "");
		CHECK(strcmp(buf, want) == 0);
	}
	/* every other finding, and a code without a name: never a cause */
	for (code = -1; code <= (int)DOCTOR_NAMES + 1; code++) {
		for (k = 0; k < sizeof six / sizeof six[0] && six[k] != code; k++)
			;
		if (k < sizeof six / sizeof six[0])
			continue;
		for (i = 0; i < 4; i++)
			CHECK(ntfsmac_report_doctor_cause(&(ntfsmac_doctor_finding){code, i % 2 == 0, (long)(i / 2)}) ==
			      NULL);
	}
}

/*
 * U-DMN-RP-09 (T-M7-168, T-M7-178): as many findings as the daemon keeps, each with the longest numbers, any of
 * the names and as long a cause as there is, fit in a reply with its newline and end, and the CLI's reader takes them.
 */
static void test_doctor_longest(void)
{
	static char buf[NTFSMAC_CTL_REPLY_MAX];
	static ntfsmac_doctor_finding f[NTFSMAC_REPORT_DOCTOR_MAX];
	size_t longest = 0, i, k, n;

	CHECK(DOCTOR_NAMES <= NTFSMAC_REPORT_DOCTOR_MAX);
	for (k = 0; k <= DOCTOR_NAMES; k++) {
		json_doc *d;
		const json_node *root, *list, *c;

		for (i = 0; i < NTFSMAC_REPORT_DOCTOR_MAX; i++)
			f[i] = (ntfsmac_doctor_finding){k == 0 ? INT_MIN : (int)k, false, LONG_MIN};
		n = ntfsmac_report_doctor(f, NTFSMAC_REPORT_DOCTOR_MAX, buf, sizeof buf - 2);
		CHECK(n > 0);
		/* as if each had no cause yet and then got the longest word, which has 20 characters */
		n += NTFSMAC_REPORT_DOCTOR_MAX * strlen(",\"cause\":\"folder_not_protected\"");
		CHECK(n < sizeof buf - 2);
		if (n > longest)
			longest = n;
		root = parse(buf, &d);
		list = root != NULL ? json_member(root, "findings") : NULL;
		CHECK(list != NULL);
		for (i = 0, c = list != NULL ? list->first : NULL; c != NULL; c = c->next) {
			const char *t = json_member_str(c, "name");

			i += t != NULL && strcmp(t, ntfsmac_report_doctor_name(f[0].code)) == 0;
		}
		CHECK_EQ_INT(i, NTFSMAC_REPORT_DOCTOR_MAX);
		json_free(d);
	}
	printf("longest doctor reply: %zu of %u bytes\n", longest, NTFSMAC_CTL_REPLY_MAX);
}

/* U-DMN-RP-05: every token of the three enums has a fixed text; NONE has no token (T-M7-23: no_console_user). */
static void test_tokens(void)
{
	int i;

	for (i = 1; i < (int)NTFSMAC_VREASON_COUNT_; i++) {
		const char *t = ntfsmac_report_vreason_token((ntfsmac_vol_reason)i);

		CHECK(t[0] != '\0' && ntfsmac_report_reason_text(t)[0] != '\0');
	}
	/* these two enums have no count: past the last value that is known here, a new one with a token needs a text */
	for (i = 1; i < 64; i++) {
		const char *t = ntfsmac_report_policy_note_token((ntfsmac_policy_note)i);
		const char *u = ntfsmac_report_session_reason_token((ntfsmac_session_reason)i);

		CHECK(t[0] != '\0' || i > (int)NTFSMAC_POLICY_NOTE_NAMES_NOT_NFC);
		CHECK(t[0] == '\0' || ntfsmac_report_reason_text(t)[0] != '\0');
		CHECK(u[0] != '\0' || i > (int)NTFSMAC_SREASON_BINDING_AFTER_MARK);
		CHECK(u[0] == '\0' || ntfsmac_report_reason_text(u)[0] != '\0');
	}
	/* T-M7-89: a check of the mounts that could not decide has a word and a text of its own, not those of a stray mount */
	CHECK(strcmp(ntfsmac_report_vreason_token(NTFSMAC_VREASON_MOUNTS_UNCHECKED), "mounts_unchecked") == 0);
	CHECK(strstr(ntfsmac_report_reason_text("mounts_unchecked"), "could not be checked") != NULL);
	CHECK(strstr(ntfsmac_report_reason_text("mounts_unchecked"), "file system") == NULL);
	CHECK(strstr(ntfsmac_report_reason_text("stray_mount"), "mounted another file system") != NULL);
	CHECK(ntfsmac_report_vreason_token(NTFSMAC_VREASON_NONE)[0] == '\0');
	CHECK(ntfsmac_report_policy_note_token(NTFSMAC_POLICY_NOTE_NONE)[0] == '\0');
	CHECK(ntfsmac_report_session_reason_token(NTFSMAC_SREASON_NONE)[0] == '\0');
	CHECK(strstr(ntfsmac_report_reason_text("external_check"), "re-attach") != NULL);
	/* T-M7-146: every step, chkdsk first: journal-clear cannot tell whether chkdsk was run, and it leaves
	 * the present mount read-only */
	CHECK(strstr(ntfsmac_report_reason_text("unclean_session"),
		     "run chkdsk /f on Windows, then `sudo ntfsmac journal-clear` on this Mac, then unmount and "
		     "mount it again") != NULL);
	/* T-M7-141: the two words that have a notification of their own name the repair that exists for them */
	CHECK(strstr(ntfsmac_report_reason_text("mirror_split"), "ntfsmac repair --sync-mirror") != NULL);
	CHECK(strstr(ntfsmac_report_reason_text("marker_interrupted"), "ntfsmac repair --sync-mirror") != NULL);
	/* a notification holds 159 bytes of reason; unmount_running is in none */
	for (i = 0; ntfsmac_report_reason_word((size_t)i) != NULL; i++) {
		const char *t = ntfsmac_report_reason_word((size_t)i);

		if (strcmp(t, "unmount_running") != 0 && strlen(ntfsmac_report_reason_text(t)) > 159)
			fprintf(stderr, "%s: %zu bytes\n", t, strlen(ntfsmac_report_reason_text(t)));
		CHECK(strcmp(t, "unmount_running") == 0 || strlen(ntfsmac_report_reason_text(t)) <= 159);
	}
	/* T-M7-23: no user at the console has a token of its own, not probe_failed, and a text */
	CHECK(strcmp(ntfsmac_report_vreason_token(NTFSMAC_VREASON_NO_CONSOLE_USER), "no_console_user") == 0);
	CHECK(strstr(ntfsmac_report_reason_text("no_console_user"), "logs in") != NULL);
	/* passive mode at login: a token of its own that promises no attach */
	CHECK(strcmp(ntfsmac_report_vreason_token(NTFSMAC_VREASON_PASSIVE_MODE), "passive_mode") == 0);
	CHECK(strstr(ntfsmac_report_reason_text("passive_mode"), "logs in") == NULL);
	/*
	 * reasons with several causes: the text is true for each. mount_point: also a mount of another
	 * program at the path; spawn: nothing was started (an unreaped volmark may hold the disk, for
	 * one), or the worker ended; policy_refused: the decision itself failed, a damaged volume has
	 * the token `refused`
	 */
	CHECK(strstr(ntfsmac_report_reason_text("mount_point"), "or another mount is there") != NULL);
	CHECK(strstr(ntfsmac_report_reason_text("spawn"), "was not started, or it did not") != NULL);
	CHECK(strstr(ntfsmac_report_reason_text("policy_refused"), "damaged") == NULL);
	CHECK(strstr(ntfsmac_report_reason_text("refused"), "damaged") != NULL);
	CHECK(ntfsmac_report_reason_text("nope")[0] == '\0' && ntfsmac_report_reason_text(NULL)[0] == '\0');
}

static bool starts(const char *s, const char *prefix)
{
	return strncmp(s, prefix, strlen(prefix)) == 0;
}

static bool member_is(const json_node *obj, const char *key, const char *want)
{
	const char *v = json_member_str(obj, key);

	return v != NULL && strcmp(v, want) == 0;
}

/* U-DMN-RP-06 (T-M7-37): the reply of `mount` follows the volume's state; Failed is a failure. */
static void test_mount_reply(void)
{
	char buf[1024];
	ntfsmac_report_vol v = {"disk4s1", "Disk", "Failed", "none", "", "hibernated"};
	json_doc *d;
	const json_node *root, *vol;

	/* Failed: not ok, error failed, the volume's reason token, the volume, a failing status */
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_E_STATE);
	CHECK(starts(buf, "{\"ok\":false,\"error\":\"failed\""));
	CHECK(strchr(buf, '\n') == NULL && strlen(buf) < NTFSMAC_CTL_REPLY_MAX);
	root = parse(buf, &d);
	CHECK(root != NULL && root->type == JSON_OBJECT);
	if (root != NULL) {
		CHECK(json_member(root, "ok") != NULL && !json_member(root, "ok")->boolean);
		CHECK(member_is(root, "error", "failed"));
		CHECK(member_is(root, "reason", "hibernated"));
		CHECK(json_member(root, "result") == NULL);
		vol = json_member(root, "volume");
		CHECK(vol != NULL && vol->type == JSON_OBJECT);
		if (vol != NULL) {
			CHECK(member_is(vol, "bsd", "disk4s1"));
			CHECK(member_is(vol, "state", "Failed"));
			CHECK(member_is(vol, "reason", "hibernated"));
		}
	}
	json_free(d);

	/* Failed without a token: no reason member */
	v.reason = "";
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_E_STATE);
	CHECK(starts(buf, "{\"ok\":false,\"error\":\"failed\",\"volume\":{"));
	root = parse(buf, &d);
	CHECK(root != NULL && json_member(root, "reason") == NULL);
	json_free(d);

	/* Mounted: as before, ok and result mounted */
	v = (ntfsmac_report_vol){"disk4s1", "Disk", "Mounted", "rw", "/Volumes/Disk", ""};
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_OK);
	CHECK(strcmp(buf, "{\"ok\":true,\"result\":\"mounted\",\"volume\":{\"bsd\":\"disk4s1\",\"label\":\"Disk\","
		     "\"state\":\"Mounted\",\"mount\":\"rw\",\"mountpoint\":\"/Volumes/Disk\",\"reason\":\"\"}}") == 0);
	root = parse(buf, &d);
	CHECK(root != NULL && json_member(root, "ok")->boolean);
	json_free(d);

	/* a state in between: ok and result started */
	{
		static const ntfsmac_vol_state between[] = {NTFSMAC_VOL_APPEARED, NTFSMAC_VOL_PROBING,
							    NTFSMAC_VOL_DECIDING, NTFSMAC_VOL_MOUNTING,
							    NTFSMAC_VOL_UNMOUNTING};
		size_t k;

		v.state = "Probing";
		v.mount = "none";
		for (k = 0; k < sizeof between / sizeof between[0]; k++) {
			CHECK_EQ_INT(ntfsmac_report_mount_reply(between[k], NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_OK);
			CHECK(starts(buf, "{\"ok\":true,\"result\":\"started\",\"volume\":{"));
			root = parse(buf, &d);
			CHECK(root != NULL && root->type == JSON_OBJECT);
			json_free(d);
		}
	}

	/*
	 * a Failed seen before this request's attach started is the one from before: "started"; the
	 * same state once it has started is this request's failure (the wait may end before the
	 * attach's clean-up does)
	 */
	v = (ntfsmac_report_vol){"disk4s1", "Disk", "Failed", "none", "", "spawn"};
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_WAITING, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_OK);
	CHECK(starts(buf, "{\"ok\":true,\"result\":\"started\",\"volume\":{"));
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_E_STATE);
	CHECK(starts(buf, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"spawn\""));
	/* the other states do not depend on it */
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_WAITING, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_OK);
	CHECK(starts(buf, "{\"ok\":true,\"result\":\"mounted\""));
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_PROBING, NTFSMAC_MOUNT_RQ_WAITING, NULL, &v, buf, sizeof buf), NTFSMAC_DMN_OK);
	CHECK(starts(buf, "{\"ok\":true,\"result\":\"started\""));

	/*
	 * every state with every outcome of the request's attach: an attach that ended without
	 * starting is a failure with the refusal token (wrong_state without one), unless the volume
	 * is Mounted; a Failed is this request's only once its attach began
	 */
	{
		static const ntfsmac_vol_state all[] = {NTFSMAC_VOL_APPEARED, NTFSMAC_VOL_PROBING,
							NTFSMAC_VOL_DECIDING, NTFSMAC_VOL_MOUNTING,
							NTFSMAC_VOL_MOUNTED, NTFSMAC_VOL_UNMOUNTING,
							NTFSMAC_VOL_FAILED, NTFSMAC_VOL_GONE};
		static const ntfsmac_mount_rq_state rss[] = {NTFSMAC_MOUNT_RQ_WAITING, NTFSMAC_MOUNT_RQ_BEGUN,
							     NTFSMAC_MOUNT_RQ_NOT_STARTED};
		size_t k, r;

		v = (ntfsmac_report_vol){"disk4s1", "Disk", "Failed", "none", "", "spawn"};
		for (k = 0; k < sizeof all / sizeof all[0]; k++) {
			for (r = 0; r < sizeof rss / sizeof rss[0]; r++) {
				ntfsmac_vol_state st = all[k];
				ntfsmac_mount_rq_state rs = rss[r];
				bool fail = (st == NTFSMAC_VOL_FAILED && rs == NTFSMAC_MOUNT_RQ_BEGUN) ||
					    (st != NTFSMAC_VOL_MOUNTED && rs == NTFSMAC_MOUNT_RQ_NOT_STARTED);
				const char *want = fail ? "{\"ok\":false,\"error\":\"failed\",\"reason\":\""
						   : st == NTFSMAC_VOL_MOUNTED ? "{\"ok\":true,\"result\":\"mounted\",\"volume\":{"
									       : "{\"ok\":true,\"result\":\"started\",\"volume\":{";

				CHECK_EQ_INT(ntfsmac_report_mount_reply(st, rs, "not_ntfs", &v, buf, sizeof buf),
					     fail ? NTFSMAC_DMN_E_STATE : NTFSMAC_DMN_OK);
				if (!starts(buf, want))
					fprintf(stderr, "state %d, request %d: %s\n", (int)st, (int)rs, buf);
				CHECK(starts(buf, want));
				if (fail)
					CHECK(starts(buf + strlen(want), rs == NTFSMAC_MOUNT_RQ_BEGUN ? "spawn\"" : "not_ntfs\""));
				root = parse(buf, &d);
				CHECK(root != NULL && json_member(root, "volume") != NULL);
				json_free(d);
			}
		}
		/* T-M7-174: another disk than the one the request named: in each state the same line, without that disk */
		for (k = 0; k < sizeof all / sizeof all[0]; k++) {
			CHECK_EQ_INT(ntfsmac_report_mount_reply(all[k], NTFSMAC_MOUNT_RQ_DISK_CHANGED, "not_ntfs", &v, buf, sizeof buf),
				     NTFSMAC_DMN_E_STATE);
			CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"disk_changed\"}") == 0);
		}
		/* no refusal token: wrong_state */
		CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_GONE, NTFSMAC_MOUNT_RQ_NOT_STARTED, NULL, &v, buf, sizeof buf),
			     NTFSMAC_DMN_E_STATE);
		CHECK(starts(buf, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"wrong_state\",\"volume\":{"));
	}

	/* no record, or no room for it: the line without the volume, the same status */
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_MOUNTED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, NULL, buf, sizeof buf), NTFSMAC_DMN_OK);
	CHECK(strcmp(buf, "{\"ok\":true,\"result\":\"mounted\"}") == 0);
	v.reason = "policy_refused";
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, 64), NTFSMAC_DMN_E_STATE);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"policy_refused\"}") == 0);
	CHECK_EQ_INT(ntfsmac_report_mount_reply(NTFSMAC_VOL_FAILED, NTFSMAC_MOUNT_RQ_BEGUN, NULL, &v, buf, 8), NTFSMAC_DMN_E_STATE);
	CHECK(buf[0] == '\0');
}

/* U-DMN-RP-07 (T-M7-91): a refused request, and every answer of `unmount`: the text and the status. */
static void test_unmount_reply(void)
{
	static const struct {
		ntfsmac_report_unmount a;
		const char *want;
	} c[] = {
		{ { .st = NTFSMAC_DMN_OK }, "{\"ok\":true,\"result\":\"unmounting\"}" },
		{ { .st = NTFSMAC_DMN_OK, .waiting = true }, "{\"ok\":true,\"result\":\"started\"}" },
		{ { .st = NTFSMAC_DMN_E_BUSY, .busy = 4711 },
		  "{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":4711}" },
		{ { .st = NTFSMAC_DMN_E_BUSY }, "{\"ok\":false,\"error\":\"failed\",\"status\":\"busy\",\"busy_pid\":0}" },
		{ { .st = NTFSMAC_DMN_E_STATE, .stopping = true },
		  "{\"ok\":false,\"error\":\"failed\",\"reason\":\"stopping\"}" },
		{ { .st = NTFSMAC_DMN_E_STATE, .running = true },
		  "{\"ok\":false,\"error\":\"failed\",\"reason\":\"unmount_running\"}" },
		{ { .st = NTFSMAC_DMN_E_STATE, .changed = true },
		  "{\"ok\":false,\"error\":\"failed\",\"reason\":\"disk_changed\"}" },
		{ { .st = NTFSMAC_DMN_E_STATE }, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"wrong_state\"}" },
		{ { .st = NTFSMAC_DMN_E_TIMEOUT }, "" },
		{ { .st = NTFSMAC_DMN_E_IO }, "" },
	};
	char buf[256];
	json_doc *d;
	size_t i;

	for (i = 0; i < sizeof c / sizeof c[0]; i++) {
		snprintf(buf, sizeof buf, "old");
		CHECK_EQ_INT(ntfsmac_report_unmount_reply(&c[i].a, buf, sizeof buf), c[i].a.st);
		if (strcmp(buf, c[i].want) != 0)
			fprintf(stderr, "case %zu: %s\n", i, buf);
		CHECK(strcmp(buf, c[i].want) == 0);
		if (buf[0] == '\0')
			continue;
		CHECK(parse(buf, &d) != NULL);
		json_free(d);
	}
	CHECK_EQ_INT(ntfsmac_report_failed(NTFSMAC_DMN_E_INVAL, NTFSMAC_CTL_REASON_NO_VOLUME, buf, sizeof buf), NTFSMAC_DMN_E_INVAL);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"no_volume\"}") == 0);
	CHECK_EQ_INT(ntfsmac_report_failed(NTFSMAC_DMN_E_DENIED, NTFSMAC_CTL_REASON_PASSIVE_MODE, buf, sizeof buf), NTFSMAC_DMN_E_DENIED);
	CHECK(strcmp(buf, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"passive_mode\"}") == 0);
}

int main(void)
{
	test_list();
	test_status();
	test_status_cut();
	test_doctor();
	test_doctor_names();
	test_doctor_causes();
	test_doctor_longest();
	test_tokens();
	test_mount_reply();
	test_unmount_reply();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
