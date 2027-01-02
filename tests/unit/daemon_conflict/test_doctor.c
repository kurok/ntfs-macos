/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-DOC-01..14: version and plist helpers (pure), and each doctor check against temporary
 * directories. U-DMN-DOC-12 (T-M7-42): the journal check changes nothing in the journal
 * directory. U-DMN-DOC-13 (T-M7-43): the restart reconciliation was incomplete.
 * U-DMN-DOC-14 (T-M7-50): only root can replace the macFUSE library, on a temporary tree.
 * U-DMN-DOC-15 (T-M7-150): the entry of a volume that is mounted read/write now is not "left open".
 */
#include "tmpdir.h"

#include "check.h"
#include "internal.h"
#include "report.h"

#include "ntfsmac/journal.h"

#define MAXF 16

typedef struct {
	ntfsmac_doctor_finding f[MAXF];
	unsigned n;
	unsigned stop_after; /* 0: never */
} collected;

static int collect(const ntfsmac_doctor_finding *f, void *ctx)
{
	collected *c = ctx;

	CHECK(strcmp(ntfsmac_report_doctor_name(f->code), "unknown") != 0); /* T-M7-168 */
	if (c->n < MAXF)
		c->f[c->n++] = *f;
	return c->stop_after != 0 && c->n >= c->stop_after;
}

static const ntfsmac_doctor_finding *find(const collected *c, ntfsmac_doctor_code code)
{
	for (unsigned i = 0; i < c->n; i++)
		if (c->f[i].code == (int)code)
			return &c->f[i];
	return NULL;
}

/* Expect a finding with this code, ok flag and value. */
#define EXPECT(c, code, okv, val)                                              \
	do {                                                                   \
		const ntfsmac_doctor_finding *f_ = find(&(c), (code));         \
		CHECK(f_ != NULL);                                             \
		if (f_ != NULL) {                                              \
			CHECK_EQ_INT(f_->ok, (okv));                           \
			CHECK_EQ_INT(f_->value, (val));                        \
		}                                                              \
	} while (0)

static ntfsmac_doctor_ext_state ext_enabled(void *ctx)
{
	(void)ctx;
	return NTFSMAC_EXT_ENABLED;
}

static ntfsmac_doctor_ext_state ext_not_approved(void *ctx)
{
	(void)ctx;
	return NTFSMAC_EXT_NOT_APPROVED;
}

static void test_version(void)
{
	ntfsmac_version a, b;
	char out[16];
	const char *plist =
		"<?xml version=\"1.0\"?>\n<plist><dict>\n"
		"\t<key>CFBundleName</key>\n\t<string>macFUSE</string>\n"
		"\t<key>CFBundleShortVersionString</key>\n\t<string>5.5.0</string>\n"
		"</dict></plist>\n";

	/* U-DMN-DOC-01 */
	CHECK(ntfsmac_version_parse("5.5.0", &a) && a.major == 5 && a.minor == 5 && a.patch == 0);
	CHECK(ntfsmac_version_parse("5.5", &a) && a.major == 5 && a.minor == 5 && a.patch == 0);
	CHECK(ntfsmac_version_parse("12", &a) && a.major == 12 && a.minor == 0);
	CHECK(ntfsmac_version_parse("5.5.1-beta2", &a) && a.patch == 1);
	CHECK(ntfsmac_version_parse("5.5.0.9", &a) && a.patch == 0);
	CHECK(!ntfsmac_version_parse("", &a));
	CHECK(!ntfsmac_version_parse("x5.5", &a));
	CHECK(!ntfsmac_version_parse("5..5", &a));
	CHECK(!ntfsmac_version_parse(".5", &a));
	CHECK(!ntfsmac_version_parse("5.", &a));
	CHECK(!ntfsmac_version_parse("1234567.1", &a));
	CHECK(!ntfsmac_version_parse(NULL, &a));
	CHECK(!ntfsmac_version_parse("5", NULL));

	ntfsmac_version_parse("5.5.0", &a);
	ntfsmac_version_parse("5.4.9", &b);
	CHECK_EQ_INT(ntfsmac_version_cmp(&b, &a), -1);
	CHECK_EQ_INT(ntfsmac_version_cmp(&a, &b), 1);
	CHECK_EQ_INT(ntfsmac_version_cmp(&a, &a), 0);
	ntfsmac_version_parse("5.5.1", &b);
	CHECK_EQ_INT(ntfsmac_version_cmp(&a, &b), -1);
	ntfsmac_version_parse("6.0.0", &b);
	CHECK_EQ_INT(ntfsmac_version_cmp(&a, &b), -1);
	ntfsmac_version_parse("4.99.99", &b);
	CHECK_EQ_INT(ntfsmac_version_cmp(&b, &a), -1);

	/* U-DMN-DOC-02: the plist reader. */
	CHECK(ntfsmac_plist_string(plist, strlen(plist), "CFBundleShortVersionString", out,
				   sizeof out));
	CHECK(strcmp(out, "5.5.0") == 0);
	CHECK(ntfsmac_plist_string(plist, strlen(plist), "CFBundleName", out, sizeof out));
	CHECK(strcmp(out, "macFUSE") == 0);
	CHECK(!ntfsmac_plist_string(plist, strlen(plist), "Missing", out, sizeof out));
	CHECK(!ntfsmac_plist_string(plist, strlen(plist), "CFBundleName", out, 4)); /* too small */
	CHECK(!ntfsmac_plist_string("bplist00\x01\x02", 10, "CFBundleName", out, sizeof out));
	/* A key whose value is not a string. */
	CHECK(!ntfsmac_plist_string("<key>A</key><integer>5</integer>", 32, "A", out, sizeof out));
	/* A truncated value. */
	CHECK(!ntfsmac_plist_string("<key>A</key><string>5.5", 23, "A", out, sizeof out));
	/* The length bounds the search: text after `len` is not read. */
	CHECK(!ntfsmac_plist_string("<key>A</key><string>5</string>", 20, "A", out, sizeof out));
	CHECK(!ntfsmac_plist_string(NULL, 0, "A", out, sizeof out));
}

static void test_no_macfuse_no_journal(void)
{
	char fs[PATH_MAX], jd[PATH_MAX];
	char base[PATH_MAX];
	collected c = {.n = 0};
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	struct stat st;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	/* U-DMN-DOC-03: macFUSE missing; no other driver; no journal directory. */
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_INSTALLED, false, 0);
	CHECK(find(&c, NTFSMAC_DOCTOR_MACFUSE_VERSION) == NULL);
	CHECK(find(&c, NTFSMAC_DOCTOR_MACFUSE_EXTENSION) == NULL);
	CHECK(find(&c, NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY) == NULL); /* T-M7-50: one cause, one problem */
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_NONE, true, 0);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, true, 0);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, true, 0);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, 0);
	/* T-M7-06: no banner was ever sent: "unknown", reported as ok, never as a failure. */
	EXPECT(c, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, true, 0);
	/* #9: no restart left a writable mount mounted. */
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, true, 0);
	/* Doctor only reads: it must not create the journal directory. */
	CHECK(lstat(jd, &st) != 0 && errno == ENOENT);
	tmp_rmrf(base);
}

/* A banner that starts and ends now, with the outcome `o`. */
static void banner_record(const ntfsmac_banner_outcome *o)
{
	(void)ntfsmac_banner_record_seq(ntfsmac_banner_begin(), o);
}

/* U-DMN-DOC-09 (T-M7-06): the last banner outcome is a finding of its own. */
static void test_notify_delivery(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	ntfsmac_banner_outcome ok = {NTFSMAC_BANNER_OK, 0};
	ntfsmac_banner_outcome sr = {NTFSMAC_BANNER_SUDO_REFUSED, 1};
	ntfsmac_banner_outcome to = {NTFSMAC_BANNER_TIMEOUT, 0};
	ntfsmac_banner_outcome off = {NTFSMAC_BANNER_NONZERO_EXIT, NTFSMAC_BANNER_APP_OFF};
	ntfsmac_banner_outcome never = {NTFSMAC_BANNER_NEVER, 0};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	memset(&c, 0, sizeof c);
	banner_record(&sr);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 3001);
	memset(&c, 0, sizeof c);
	banner_record(&to);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, false, 4000);
	memset(&c, 0, sizeof c);
	banner_record(&ok);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, true, 1000);
	memset(&c, 0, sizeof c);
	banner_record(&off);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, true, 5011);
	banner_record(&never);
	tmp_rmrf(base);
}

/* U-DMN-DOC-11 (#9, owner decision 2026-11-26): a restart left writable mounts mounted. */
static void test_left_mounted(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	memset(&c, 0, sizeof c);
	ntfsmac_reconcile_set_left_mounted(2);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, false, 2);
	memset(&c, 0, sizeof c);
	ntfsmac_reconcile_set_left_mounted(0);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, true, 0);
	tmp_rmrf(base);
}

/*
 * U-DMN-DOC-13 (T-M7-43): the restart reconciliation could not check every entry. Not ok with the
 * skipped entries as the value, or 0 for a run that failed; ok and 0 otherwise.
 */
static void test_reconcile_incomplete(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	memset(&c, 0, sizeof c);
	ntfsmac_reconcile_set_incomplete(true, 3);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, false, 3);
	memset(&c, 0, sizeof c);
	ntfsmac_reconcile_set_incomplete(true, 0);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, false, 0);
	memset(&c, 0, sizeof c);
	ntfsmac_reconcile_set_incomplete(false, 5); /* the count goes with the mark */
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, true, 0);
	tmp_rmrf(base);
}

static void test_macfuse(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX], p[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, ext_enabled, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	tmp_mkdir(fs, "macfuse.fs");
	tmp_mkdir(fs, "macfuse.fs/Contents");
	PATHF(p, "macfuse.fs/Contents/Info.plist");

	/* U-DMN-DOC-04: version 5.5.0 and an enabled extension: all ok. */
	tmp_write(fs, p,
		  "<plist><dict><key>CFBundleShortVersionString</key>"
		  "<string>5.5.0</string></dict></plist>");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_INSTALLED, true, 0);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_VERSION, true, 50500);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_EXTENSION, true, NTFSMAC_EXT_ENABLED);

	/* Too old. */
	tmp_write(fs, p,
		  "<plist><dict><key>CFBundleShortVersionString</key>"
		  "<string>5.4.9</string></dict></plist>");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_VERSION, false, 50409);

	/* A newer one, with only CFBundleVersion present. */
	tmp_write(fs, p, "<plist><dict><key>CFBundleVersion</key><string>6.1.2</string></dict></plist>");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_VERSION, true, 60102);

	/* Unreadable version: a binary plist, then no plist at all. */
	tmp_write(fs, p, "bplist00garbage");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_VERSION, false, 0);
	{
		char full[PATH_MAX];

		PATHF(full, "%s/%s", fs, p);
		CHECK(unlink(full) == 0);
	}
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_VERSION, false, 0);

	/* U-DMN-DOC-05: extension state from the hook; unknown without a hook. */
	env.ext_fn = ext_not_approved;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_NOT_APPROVED);
	env.ext_fn = NULL;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_UNKNOWN);
	tmp_rmrf(base);
}

/* U-DMN-DOC-08 (T-M7-163): the answers of NTFSMAC_EXT_QUERY_ARGV, as recorded in a macOS 27.2 guest. */
#define MT_END "mount: Unable to invoke task\n"
#define MT_ON "mount: Probing resource: The operation couldn\xe2\x80\x99t be completed. No such file or directory\n"
#define MT_OFF "Module io.macfuse.app.fsmodule.macfuse-local is disabled!\n"

static ntfsmac_doctor_ext_state ext_parse(const char *s)
{
	return ntfsmac_doctor_ext_parse(s, strlen(s));
}

static void test_ext_parse(void)
{
	static char big[NTFSMAC_EXT_OUT_MAX + 64];
	char *argv[] = NTFSMAC_EXT_QUERY_ARGV;
	size_t n;

	CHECK_EQ_INT(ext_parse(MT_ON MT_END), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ext_parse("mount: Probing resource: in another language\n" MT_END), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ext_parse(MT_OFF MT_END), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(ext_parse(MT_END), NTFSMAC_EXT_NOT_FOUND);
	/* from the program text of mount(8): this line stands alone */
	CHECK_EQ_INT(ext_parse("mount: File system named macfuse-local not found\n"), NTFSMAC_EXT_NOT_FOUND);
	CHECK_EQ_INT(ext_parse("mount: File system named macfuse-local not found\n" MT_ON MT_END), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse("mount: File system named other not found\n"), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse("FSKit unavailable\n"), NTFSMAC_EXT_UNKNOWN);
	/* a line of sudo or launchctl before the answer; alone with the end it is no "not registered" */
	CHECK_EQ_INT(ext_parse("sudo: a warning\n" MT_ON MT_END), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ext_parse("sudo: a warning\n" MT_OFF MT_END), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(ext_parse("sudo: a warning\n" MT_END), NTFSMAC_EXT_UNKNOWN);
	/* nothing, no end, a cut end, both answers, an answer twice, two ends */
	CHECK_EQ_INT(ext_parse(""), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse("\n"), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ntfsmac_doctor_ext_parse(NULL, 5), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_ON), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_OFF), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_OFF "mount: Unable to invoke task"), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_ON MT_OFF MT_END), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_OFF MT_OFF MT_END), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse(MT_END MT_END), NTFSMAC_EXT_UNKNOWN);
	/* another module, and the text inside a longer line */
	CHECK_EQ_INT(ext_parse("Module io.macfuse.app.fsmodule.macfuse is disabled!\n" MT_END), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse("x" MT_OFF MT_END), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ext_parse("usage: mount\n"), NTFSMAC_EXT_UNKNOWN);
	/* the mark of pluginkit says nothing */
	CHECK_EQ_INT(ext_parse("+    io.macfuse.app.fsmodule.macfuse-local((null))\tx\n (1 plug-in)\n"), NTFSMAC_EXT_UNKNOWN);
	/* too long */
	memset(big, 'x', sizeof big);
	n = strlen(MT_OFF MT_END);
	memcpy(big, MT_OFF MT_END, n);
	big[sizeof big - 1] = '\n';
	CHECK_EQ_INT(ntfsmac_doctor_ext_parse(big, n), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(ntfsmac_doctor_ext_parse(big, sizeof big), NTFSMAC_EXT_UNKNOWN);
	/* the question can mount nothing: its source is below a directory of root, and is not there */
	CHECK(strcmp(argv[0], "/sbin/mount") == 0 && strcmp(argv[4], "/var/empty/none") == 0 && argv[6] == NULL);
}

static int g_access_errno;
static int access_answer(void)
{
	return g_access_errno;
}

/* U-DMN-DOC-16 (T-M7-162): Full Disk Access, by the sign and by what happened to the last disk. */
static void test_disk_access(void)
{
	static const struct {
		int e;
		bool refused, ok;
		ntfsmac_disk_access value;
	} t[] = {
		{0, false, true, NTFSMAC_ACCESS_OK},
		{EPERM, false, false, NTFSMAC_ACCESS_MISSING},
		{EACCES, false, true, NTFSMAC_ACCESS_UNKNOWN},
		{ENOENT, false, true, NTFSMAC_ACCESS_UNKNOWN},
		{0, true, false, NTFSMAC_ACCESS_REFUSED},
		{EPERM, true, false, NTFSMAC_ACCESS_REFUSED},
		{ENOENT, true, false, NTFSMAC_ACCESS_REFUSED},
	};
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, access_answer};
	collected c;
	size_t i;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		g_access_errno = t[i].e;
		ntfsmac_disk_access_note(t[i].refused);
		memset(&c, 0, sizeof c);
		CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
		EXPECT(c, NTFSMAC_DOCTOR_DISK_ACCESS, t[i].ok, t[i].value);
	}
	ntfsmac_disk_access_note(false);
	tmp_rmrf(base);
}

static void test_conflicts(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	/* U-DMN-DOC-06: a dummy Paragon bundle is named; fuse-t is not a conflict. */
	tmp_mkdir(fs, "fuse-t.fs");
	tmp_mkdir(fs, "ufsd_NTFS.fs");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_PARAGON, false, 0);
	CHECK(find(&c, NTFSMAC_DOCTOR_CONFLICT_NONE) == NULL);
	CHECK(find(&c, NTFSMAC_DOCTOR_CONFLICT_TUXERA) == NULL);

	tmp_mkdir(fs, "tuxera_ntfs.fs");
	tmp_mkdir(fs, "acme-ntfs.fs");
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_PARAGON, false, 0);
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_TUXERA, false, 0);
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_OTHER, false, 0);

	/* An unreadable bundle directory (a file instead): reported, not ignored. */
	tmp_write(base, "notdir", "x");
	PATHF(fs, "%s/notdir", base);
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_CONFLICT_UNREADABLE, false, 0);
	tmp_rmrf(base);
}

static void make_journal_entry(ntfsmac_journal *j, uint64_t serial)
{
	ntfsmac_journal_entry e;

	memset(&e, 0, sizeof e);
	e.serial = serial;
	strcpy(e.label, "TESTVOL");
	e.total_sectors = 2048;
	e.session_id = 1;
	e.created = 1700000000;
	e.updated = 1700000000;
	e.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	e.state = NTFSMAC_JOURNAL_STATE_OPEN;
	CHECK_EQ_INT(ntfsmac_journal_create(j, &e), NTFSMAC_JOURNAL_OK);
}

static void test_journal(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX], name[NTFSMAC_JOURNAL_NAME_SIZE];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	ntfsmac_journal *j = NULL;
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	/* U-DMN-DOC-07: two entries, one unreadable, one tombstone. */
	CHECK_EQ_INT(ntfsmac_journal_open(jd, &j), NTFSMAC_JOURNAL_OK);
	make_journal_entry(j, 0x11);
	make_journal_entry(j, 0x22);
	make_journal_entry(j, 0x33);
	CHECK_EQ_INT(ntfsmac_journal_remove(j, 0x33, 2048, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR,
					    1700000100),
		     NTFSMAC_JOURNAL_OK);
	CHECK_EQ_INT(ntfsmac_journal_format_name(name, sizeof name, 0x44), 0);
	tmp_write(jd, name, "this is not a journal entry\n");
	ntfsmac_journal_close(j);

	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 2);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, false, 1);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, 1);

	/* No warning about the size of a small journal. */
	CHECK(find(&c, NTFSMAC_DOCTOR_JOURNAL_LARGE) == NULL);

	/*
	 * U-DMN-DOC-10 (T-M7-15): more entries than one listing holds (a bound of 1 here) is not
	 * "unreadable": the entries listed are counted and a fixed warning names journal-clear.
	 */
	env.journal_list_max = 1;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	CHECK(find(&c, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE) == NULL);
	CHECK(find(&c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES) != NULL);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_LARGE, false, 3); /* 2 entries and the unreadable one */
	env.journal_list_max = 0;
	/* The soft limit (2 here) warns even when everything was listed. */
	env.journal_soft_max = 2;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 2);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_LARGE, false, 3);
	env.journal_soft_max = 0;

	/* A journal path that is a file: unreadable, reported. */
	tmp_write(base, "jfile", "x");
	PATHF(jd, "%s/jfile", base);
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
	CHECK(find(&c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES) == NULL);
	tmp_rmrf(base);
}

/*
 * U-DMN-DOC-12 (T-M7-42): doctor runs next to the journal queue, so its journal check only reads.
 * A temporary file (of a write in progress) stays, and a missing cleared/ is not created.
 */
static void test_journal_read_only(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX], p[PATH_MAX];
	char tmp[NTFSMAC_JOURNAL_IDTMPNAME_SIZE];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	ntfsmac_journal *j = NULL;
	struct stat st;
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	CHECK_EQ_INT(ntfsmac_journal_open(jd, &j), NTFSMAC_JOURNAL_OK);
	make_journal_entry(j, 0x55);
	ntfsmac_journal_close(j);
	PATHF(p, "%s/cleared", jd);
	CHECK(rmdir(p) == 0);
	CHECK_EQ_INT(ntfsmac_journal_format_idtmpname(tmp, sizeof tmp, 0x66, 2048), 0);
	tmp_write(jd, tmp, "a write in progress\n");

	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	PATHF(p, "%s/%s", jd, tmp);
	CHECK(lstat(p, &st) == 0); /* the temporary file is still there */
	PATHF(p, "%s/cleared", jd);
	CHECK(lstat(p, &st) != 0 && errno == ENOENT); /* cleared/ was not created */
	CHECK(find(&c, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE) == NULL);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 1);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, true, 0);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, 0);
	tmp_rmrf(base);
}

/* U-DMN-DOC-15: the daemon says that the session of entry 0x71 and of entry 0x72 is mounted read/write. */
static bool in_use_7x(void *ctx, const ntfsmac_journal_entry *e)
{
	(*(unsigned *)ctx)++;
	return e->serial == 0x71 || e->serial == 0x72;
}

static void test_journal_in_use(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	ntfsmac_journal *j = NULL;
	ntfsmac_journal_entry e;
	unsigned asked = 0;
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	CHECK_EQ_INT(ntfsmac_journal_open(jd, &j), NTFSMAC_JOURNAL_OK);
	make_journal_entry(j, 0x71);
	env.in_use = in_use_7x;
	env.in_use_ctx = &asked;

	/* only the healthy volume: nothing was left open */
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, true, 0);
	CHECK_EQ_INT(asked, 1);

	/* a mounted one with a write error counts without a question, and so does one that is not mounted */
	make_journal_entry(j, 0x72);
	CHECK_EQ_INT(ntfsmac_journal_get(j, 0x72, 2048, &e), NTFSMAC_JOURNAL_OK);
	e.state = NTFSMAC_JOURNAL_STATE_WRITE_ERROR;
	CHECK_EQ_INT(ntfsmac_journal_update(j, &e), NTFSMAC_JOURNAL_OK);
	make_journal_entry(j, 0x73);
	asked = 0;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 2);
	CHECK_EQ_INT(asked, 2);

	/* nobody to ask: every entry counts */
	env.in_use = NULL;
	memset(&c, 0, sizeof c);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	EXPECT(c, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 3);
	ntfsmac_journal_close(j);
	tmp_rmrf(base);
}

/* ---- U-DMN-DOC-14 (T-M7-50) ---- */

/* A base directory whose own chain from / passes for `me` (root or me, not group/other-writable). */
static bool lib_base(char *out, size_t cap, uid_t me)
{
	const char *cand[3];
	char probe[PATH_MAX], real[PATH_MAX], cwd[PATH_MAX];
	ntfsmac_lib_check c;
	size_t i;

	cand[0] = getenv("TMPDIR");
	cand[1] = getcwd(cwd, sizeof cwd);
	cand[2] = getenv("HOME");
	for (i = 0; i < 3; i++) {
		if (cand[i] == NULL || realpath(cand[i], real) == NULL)
			continue;
		PATHF(probe, "%s/x", real); /* only the directories are walked before the file is missing */
		(void)ntfsmac_lib_root_only(probe, me, &c);
		if (c.fail != NTFSMAC_LIB_NOT_FILE)
			continue;
		PATHF(probe, "%s/ntfsmac-lib-XXXXXX", real);
		if (mkdtemp(probe) == NULL)
			continue;
		if (snprintf(out, cap, "%s", probe) >= (int)cap) {
			(void)rmdir(probe);
			continue;
		}
		return true;
	}
	return false;
}

static void mkdir_mode(const char *path, mode_t m)
{
	CHECK(mkdir(path, 0700) == 0);
	CHECK(chmod(path, m) == 0);
}

static void file_mode(const char *path, mode_t m)
{
	FILE *f = fopen(path, "w");

	CHECK(f != NULL);
	if (f != NULL)
		fclose(f);
	CHECK(chmod(path, m) == 0);
}

static void lib_case(const char *what, const char *path, uid_t owner, bool want_ok, ntfsmac_lib_fail want);

/*
 * One case, run for this user: the exported walk and the doctor finding give the same answer;
 * and (not as root, which is always accepted) for another expected owner, for whom every case of
 * the tree fails at its first directory owned by this user.
 */
static void lib_case_me(const char *what, const char *path, bool want_ok, ntfsmac_lib_fail want)
{
	char other_what[160];

	lib_case(what, path, getuid(), want_ok, want);
	if (getuid() == 0)
		return;
	snprintf(other_what, sizeof other_what, "%s, another expected owner", what);
	lib_case(other_what, path, getuid() + 1, false, NTFSMAC_LIB_DIR_WRITABLE);
}

/* One case: the exported walk and the doctor finding give the same answer. */
static void lib_case(const char *what, const char *path, uid_t owner, bool want_ok, ntfsmac_lib_fail want)
{
	ntfsmac_lib_check c;
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, path, owner, NULL, NULL, NULL};
	collected col;
	bool ok = ntfsmac_lib_root_only(path, owner, &c);

	if (ok != want_ok || c.fail != want)
		fprintf(stderr, "U-DMN-DOC-14 %s: ok %d fail %d (%s) at %s\n", what, ok, (int)c.fail,
			ntfsmac_lib_fail_name(c.fail), c.bad);
	CHECK_EQ_INT(ok, want_ok);
	CHECK_EQ_INT(c.fail, want);
	CHECK(ok ? c.bad[0] == '\0' : c.bad[0] == '/');
	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");
	tmp_mkdir(fs, "macfuse.fs"); /* the finding is sent only when the macFUSE bundle is there */
	memset(&col, 0, sizeof col);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &col), NTFSMAC_DMN_OK);
	EXPECT(col, NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, want_ok, (long)want);
	tmp_rmrf(base);
}

static void test_libfuse_root_only(void)
{
	uid_t me = getuid();
	char b[PATH_MAX], p[PATH_MAX], q[PATH_MAX], t[PATH_MAX];
	ntfsmac_lib_check c;

	/* the path rules need no tree */
	CHECK(!ntfsmac_lib_root_only("lib/libfuse.2.dylib", 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only("/usr/local/../lib/x", 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only("/usr//lib/x", 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only("/usr/./lib/x", 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only("/usr/lib/", 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only(NULL, 0, &c) && c.fail == NTFSMAC_LIB_BAD_PATH);
	CHECK(!ntfsmac_lib_root_only("/", 0, NULL));

	if (!lib_base(b, sizeof b, me)) {
#if defined(__APPLE__)
		/* the per-user $TMPDIR of macOS always qualifies (not so for root): not finding one fails */
		if (me != 0)
			CHECK(0 && "U-DMN-DOC-14: no usable base directory");
		else
			fprintf(stderr, "U-DMN-DOC-14: NOTE: run as root and no usable base directory; tree "
					"cases not run\n");
#else
		fprintf(stderr, "U-DMN-DOC-14: NOTE: no temporary directory whose chain from / is owned by "
				"root or this user and not writable by group or others; tree cases not run\n");
#endif
		return;
	}
	/* <b>/ok/lib/libfuse.2.dylib: dirs 0755, file 0644 */
	PATHF(p, "%s/ok", b);
	mkdir_mode(p, 0755);
	PATHF(p, "%s/ok/lib", b);
	mkdir_mode(p, 0755);
	PATHF(p, "%s/ok/lib/libfuse.2.dylib", b);
	file_mode(p, 0644);
	lib_case_me("regular file, dirs 0755", p, true, NTFSMAC_LIB_OK);
	/* a missing file */
	PATHF(q, "%s/ok/lib/missing.dylib", b);
	lib_case_me("missing file", q, false, NTFSMAC_LIB_NOT_FILE);
	/* a file of mode 0664, and one of 0646 */
	PATHF(q, "%s/ok/lib/gw.dylib", b);
	file_mode(q, 0664);
	lib_case_me("file 0664", q, false, NTFSMAC_LIB_FILE_WRITABLE);
	PATHF(q, "%s/ok/lib/ow.dylib", b);
	file_mode(q, 0646);
	lib_case_me("file 0646", q, false, NTFSMAC_LIB_FILE_WRITABLE);
	/* not a regular file: a directory at the library's name */
	PATHF(q, "%s/ok/lib/dir.dylib", b);
	mkdir_mode(q, 0755);
	lib_case_me("a directory at the name", q, false, NTFSMAC_LIB_NOT_FILE);
	/* a link to a file in the same directory: ok; the same with another owner: not */
	PATHF(q, "%s/ok/lib/same.dylib", b);
	CHECK(symlink("libfuse.2.dylib", q) == 0);
	lib_case_me("link to a name in the same directory", q, true, NTFSMAC_LIB_OK);
	/* an absolute link to the good file: ok */
	PATHF(q, "%s/ok/lib/abs.dylib", b);
	CHECK(symlink(p, q) == 0);
	lib_case_me("absolute link to a good file", q, true, NTFSMAC_LIB_OK);
	/* a link to a link, a relative link with a slash, a link to `..` */
	PATHF(q, "%s/ok/lib/l2l.dylib", b);
	CHECK(symlink("same.dylib", q) == 0);
	lib_case_me("link to a link", q, false, NTFSMAC_LIB_LINK_TO_LINK);
	PATHF(q, "%s/ok/lib/rel.dylib", b);
	CHECK(symlink("../lib/libfuse.2.dylib", q) == 0);
	lib_case_me("relative link with a slash", q, false, NTFSMAC_LIB_LINK_RELATIVE);
	PATHF(q, "%s/ok/lib/dots.dylib", b);
	CHECK(symlink("..", q) == 0);
	lib_case_me("link to ..", q, false, NTFSMAC_LIB_LINK_RELATIVE);
	/* a dangling link by name, and an absolute link into a directory that does not exist */
	PATHF(q, "%s/ok/lib/dangling.dylib", b);
	CHECK(symlink("nothere.dylib", q) == 0);
	lib_case_me("dangling link by name", q, false, NTFSMAC_LIB_NOT_FILE);
	PATHF(t, "%s/nodir/libfuse.2.dylib", b);
	PATHF(q, "%s/ok/lib/nodir.dylib", b);
	CHECK(symlink(t, q) == 0);
	lib_case_me("link into a missing directory", q, false, NTFSMAC_LIB_NOT_FILE);
	/* a link to a file in a group-writable directory */
	PATHF(t, "%s/gwdir", b);
	mkdir_mode(t, 0775);
	PATHF(t, "%s/gwdir/libfuse.2.dylib", b);
	file_mode(t, 0644);
	lib_case_me("file in a 0775 directory", t, false, NTFSMAC_LIB_DIR_WRITABLE);
	PATHF(q, "%s/ok/lib/togw.dylib", b);
	CHECK(symlink(t, q) == 0);
	lib_case_me("link to a file in a 0775 directory", q, false, NTFSMAC_LIB_DIR_WRITABLE);
	/* a 0775 directory higher on the way */
	PATHF(t, "%s/gwtop", b);
	mkdir_mode(t, 0775);
	PATHF(t, "%s/gwtop/lib", b);
	mkdir_mode(t, 0755);
	PATHF(t, "%s/gwtop/lib/libfuse.2.dylib", b);
	file_mode(t, 0644);
	lib_case_me("0775 directory two levels up", t, false, NTFSMAC_LIB_DIR_WRITABLE);
	/* a directory on the way that is a symbolic link (to a good directory) */
	PATHF(t, "%s/linkdir", b);
	PATHF(q, "%s/ok/lib", b);
	CHECK(symlink(q, t) == 0);
	PATHF(t, "%s/linkdir/libfuse.2.dylib", b);
	lib_case_me("a directory that is a link", t, false, NTFSMAC_LIB_DIR_LINK);
	/* a file on the way where a directory should be */
	PATHF(t, "%s/ok/lib/libfuse.2.dylib/x", b);
	lib_case_me("a file as a directory", t, false, NTFSMAC_LIB_NOT_DIR);
	tmp_rmrf(b);
}

static void test_run_control(void)
{
	char fs[PATH_MAX], jd[PATH_MAX], base[PATH_MAX];
	ntfsmac_doctor_env env = {fs, jd, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	collected c;

	tmp_make(base, sizeof base);
	PATHF(fs, "%s/fs", base);
	PATHF(jd, "%s/journal", base);
	tmp_mkdir(base, "fs");

	/* The callback can stop the run; a NULL callback is refused. */
	memset(&c, 0, sizeof c);
	c.stop_after = 1;
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, collect, &c), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(c.n, 1);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(&env, NULL, NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_doctor_run_env(NULL, NULL, NULL), NTFSMAC_DMN_E_INVAL);
	tmp_rmrf(base);
}

int main(void)
{
	test_version();
	test_no_macfuse_no_journal();
	test_notify_delivery();
	test_left_mounted();
	test_reconcile_incomplete();
	test_macfuse();
	test_ext_parse();
	test_disk_access();
	test_conflicts();
	test_journal();
	test_journal_read_only();
	test_journal_in_use();
	test_run_control();
	test_libfuse_root_only();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
