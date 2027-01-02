/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-CTL-SET-01..06 (T-M7-180): the setup conditions (src/cli/setup_check.h), each with its three answers, on
 * stand-ins: a temporary directory, functions in place of the questions to the system, and no daemon but a fake one.
 * Of this Mac only its macOS version and its chip are asked, and no program is started.
 *   01 the look without a daemon: every answer and every cause
 *   02 the findings of the daemon: every code, `ok` and `value`, and the recorded replies
 *   03 both together: who counts, and what a reply that is not in order does
 *   04 `ntfsmac doctor`: what is printed, with and without an answer
 *   05 `ntfsmac setup-check`: the lines and the exit status
 *   06 docs/REASONS.md has each answer that 01 and 02 gave, and no other; the package has the same paths and the same
 *      oldest macOS
 */
#include "../daemon_conflict/tmpdir.h"

#include <sys/socket.h>
#include <sys/un.h>

#include "check.h"
#include "cli.h"
#include "fakes.h"
#include "internal.h"
#include "report.h"
#include "setup_check.h"

/* ---------------- the stand-ins ---------------- */

static char g_base[PATH_MAX], g_fs[PATH_MAX], g_kext[PATH_MAX], g_prog[PATH_MAX], g_plist[PATH_MAX], g_sock[PATH_MAX];
static const char *g_macos;
static int g_macos_err, g_chip_err, g_ext, g_ext_calls;
static bool g_chip;

static int fake_macos(char *buf, size_t cap)
{
	snprintf(buf, cap, "%s", g_macos);
	return g_macos_err;
}

static int fake_chip(bool *yes)
{
	*yes = g_chip;
	return g_chip_err;
}

static int fake_ext(void)
{
	g_ext_calls++;
	return g_ext;
}

/* in every system a regular file of root, with only folders of root above it */
#define GOOD_LIB "/usr/bin/env"

static ntfsmac_setup_env g_env;

static void macfuse(const char *version)
{
	char text[256];

	tmp_mkdir(g_fs, "macfuse.fs");
	tmp_mkdir(g_fs, "macfuse.fs/Contents");
	snprintf(text, sizeof text, "<plist><dict><key>CFBundleShortVersionString</key>\n<string>%s</string></dict></plist>\n",
		 version);
	tmp_write(g_fs, "macfuse.fs/Contents/Info.plist", text);
}

/* A Mac on which every condition that can be seen without the daemon holds. */
static void good_mac(void)
{
	if (g_base[0] != '\0')
		tmp_rmrf(g_base);
	tmp_make(g_base, sizeof g_base);
	PATHF(g_fs, "%s/fs", g_base);
	PATHF(g_kext, "%s/kext", g_base);
	PATHF(g_prog, "%s/ntfsmacd", g_base);
	PATHF(g_plist, "%s/job.plist", g_base);
	PATHF(g_sock, "%s/s", g_base);
	tmp_mkdir(g_base, "fs");
	tmp_mkdir(g_base, "kext");
	tmp_mkdir(g_kext, "HoRNDIS.kext"); /* not an NTFS driver */
	tmp_write(g_base, "ntfsmacd", "x");
	tmp_write(g_base, "job.plist", "x");
	macfuse("5.5.0");
	g_macos = "27.3.1";
	g_macos_err = g_chip_err = 0;
	g_chip = true;
	g_ext = NTFSMAC_EXT_ENABLED;
	g_env = (ntfsmac_setup_env){fake_macos, fake_chip, fake_ext, g_fs, g_kext, GOOD_LIB, 0, g_prog, g_plist, g_sock};
}

/* stat() of the path then fails with ELOOP, for root too */
static void loop_at(const char *path)
{
	tmp_rmrf(path);
	(void)unlink(path);
	REQUIRE(symlink(path, path) == 0);
}

/* ---------------- every answer that was given, for 06 ---------------- */

static char g_seen[128][96];
static size_t g_nseen;

static void remember(const char *name, ntfsmac_setup_answer a, const char *cause)
{
	char row[96];
	size_t i;

	if (strcmp(cause, "unknown") == 0)
		return; /* an internal failure, explained in the text */
	if (cause[0] != '\0')
		snprintf(row, sizeof row, "| `%s` | %s | `%s` |", name, ntfsmac_setup_answer_name(a), cause);
	else
		snprintf(row, sizeof row, "| `%s` | %s | - |", name, ntfsmac_setup_answer_name(a));
	for (i = 0; i < g_nseen; i++)
		if (strcmp(g_seen[i], row) == 0)
			return;
	REQUIRE(g_nseen < sizeof g_seen / sizeof g_seen[0]);
	memcpy(g_seen[g_nseen++], row, sizeof row);
}

static ntfsmac_setup_result g_out[NTFSMAC_SETUP_COUNT];

static void run(const char *reply)
{
	size_t i;

	memset(g_out, 0xff, sizeof g_out); /* nothing may stay as it was */
	g_ext_calls = 0;
	ntfsmac_setup_check(&g_env, reply, g_out);
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++) {
		REQUIRE(memchr(g_out[i].cause, '\0', sizeof g_out[i].cause) != NULL);
		/* an answer that is unknown always says why */
		CHECK(g_out[i].answer != NTFSMAC_SETUP_UNKNOWN || g_out[i].cause[0] != '\0');
		CHECK(g_out[i].answer != NTFSMAC_SETUP_YES || g_out[i].cause[0] == '\0');
		remember(ntfsmac_setup_name((ntfsmac_setup_cond)i), g_out[i].answer, g_out[i].cause);
	}
}

#define WANT(cond, ans, why)                                                                            \
	do {                                                                                            \
		const ntfsmac_setup_result *r_ = &g_out[NTFSMAC_SETUP_##cond];                          \
		if (r_->answer != NTFSMAC_SETUP_##ans || strcmp(r_->cause, (why)) != 0)                 \
			fprintf(stderr, "%s is %s (%s)\n", #cond, ntfsmac_setup_answer_name(r_->answer), \
				r_->cause);                                                             \
		CHECK(r_->answer == NTFSMAC_SETUP_##ans && strcmp(r_->cause, (why)) == 0);              \
	} while (0)

/* ---------------- 01 ---------------- */

static void test_mac(void)
{
	good_mac();
	run(NULL);
	WANT(MACOS_VERSION, YES, "");
	WANT(APPLE_SILICON, YES, "");
	WANT(CONFLICT_NONE, YES, "");
	WANT(MACFUSE_INSTALLED, YES, "");
	WANT(MACFUSE_VERSION, YES, "");
	WANT(LIBFUSE_ROOT_ONLY, YES, "");
	WANT(SERVICE_INSTALLED, YES, "");
	WANT(SERVICE_RUNNING, NO, "");
	WANT(MACFUSE_EXTENSION, YES, "");
	WANT(DISK_ACCESS, UNKNOWN, "no_service"); /* only the daemon can tell */

	g_macos = "27";
	run(NULL);
	WANT(MACOS_VERSION, YES, "");
	g_macos = "28.0";
	run(NULL);
	WANT(MACOS_VERSION, YES, "");
	g_macos = "26.9.9";
	g_chip = false;
	run(NULL);
	WANT(MACOS_VERSION, NO, "too_old");
	WANT(APPLE_SILICON, NO, "");
	g_macos = "";
	run(NULL);
	WANT(MACOS_VERSION, UNKNOWN, "unreadable");
	g_macos = "27.3.1";
	g_macos_err = g_chip_err = EIO;
	g_chip = true;
	run(NULL);
	WANT(MACOS_VERSION, UNKNOWN, "unreadable"); /* a text that comes with an error does not count */
	WANT(APPLE_SILICON, UNKNOWN, "unreadable");
}

static void test_drivers(void)
{
	static const struct {
		const char *bundle, *cause;
	} t[] = {{"ufsd_NTFS.fs", "conflict_paragon"}, {"tuxera_ntfs.fs", "conflict_tuxera"}, {"my-ntfs.fs", "conflict_other"}};
	static const char *const kext[] = {"ufsd_NTFS.kext", "Tuxera NTFS.KEXT", "ntfs.kext"};
	static const char *const no_kext[] = {"ntfs.kext.old", ".kext", "._ufsd_NTFS.kext", "ntf.kext", "ntfs", "n.tfs.kext"};
	size_t i;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		good_mac();
		tmp_mkdir(g_fs, t[i].bundle);
		tmp_mkdir(g_kext, "ufsd_NTFS.kext"); /* the bundle says more */
		run(NULL);
		CHECK_EQ_INT(g_out[NTFSMAC_SETUP_CONFLICT_NONE].answer, NTFSMAC_SETUP_NO);
		CHECK(strcmp(g_out[NTFSMAC_SETUP_CONFLICT_NONE].cause, t[i].cause) == 0);
	}
	for (i = 0; i < sizeof kext / sizeof kext[0]; i++) {
		good_mac();
		tmp_mkdir(g_kext, kext[i]);
		run(NULL);
		WANT(CONFLICT_NONE, NO, "conflict_kext");
	}
	good_mac();
	for (i = 0; i < sizeof no_kext / sizeof no_kext[0]; i++)
		tmp_mkdir(g_kext, no_kext[i]);
	run(NULL);
	WANT(CONFLICT_NONE, YES, "");
	/* no folder is no driver; one that cannot be read is not known */
	g_env.kext_dir = "/no/such/folder";
	run(NULL);
	WANT(CONFLICT_NONE, YES, "");
	g_env.kext_dir = g_prog; /* a file */
	run(NULL);
	WANT(CONFLICT_NONE, UNKNOWN, "conflict_unreadable");
	g_env.kext_dir = g_kext;
	g_env.fs_dir = g_prog;
	run(NULL);
	WANT(CONFLICT_NONE, UNKNOWN, "conflict_unreadable");
	tmp_mkdir(g_kext, "ufsd_NTFS.kext");
	run(NULL);
	WANT(CONFLICT_NONE, NO, "conflict_kext"); /* a driver that was found counts more */
}

static void test_macfuse(void)
{
	static char longname[400];
	char p[PATH_MAX], real[PATH_MAX];

	good_mac();
	macfuse("5.4.9");
	g_ext = NTFSMAC_EXT_NOT_APPROVED;
	run(NULL);
	WANT(MACFUSE_INSTALLED, YES, "");
	WANT(MACFUSE_VERSION, NO, "too_old");
	WANT(MACFUSE_EXTENSION, NO, "turned_off");
	macfuse("five");
	g_ext = NTFSMAC_EXT_NOT_FOUND;
	run(NULL);
	WANT(MACFUSE_VERSION, UNKNOWN, "unreadable");
	WANT(MACFUSE_EXTENSION, NO, "not_found");
	g_ext = NTFSMAC_EXT_UNKNOWN;
	run(NULL);
	WANT(MACFUSE_EXTENSION, UNKNOWN, "not_determined");

	/* the library: what test_doctor.c has for the walk is not repeated, only the three answers */
	g_env.lib_path = "/usr/bin/no-such-library";
	run(NULL);
	WANT(LIBFUSE_ROOT_ONLY, NO, "no_file");
	REQUIRE(realpath(g_base, real) != NULL);
	PATHF(p, "%s/libfuse.2.dylib", real); /* below a folder that others than root can write to */
	g_env.lib_path = p;
	run(NULL);
	WANT(LIBFUSE_ROOT_ONLY, NO, "folder_not_protected");
	memset(longname, 'x', sizeof longname - 1);
	memcpy(longname, "/usr/", 5);
	g_env.lib_path = longname; /* lstat() fails: a name that is too long */
	longname[300] = '/';
	run(NULL);
	WANT(LIBFUSE_ROOT_ONLY, UNKNOWN, "unreadable");

	/* no macFUSE: nothing is known about its parts, and the question for the extension is not asked */
	good_mac();
	g_env.lib_path = "/usr/bin/no-such-library";
	PATHF(p, "%s/macfuse.fs", g_fs);
	tmp_rmrf(p);
	run(NULL);
	WANT(MACFUSE_INSTALLED, NO, "");
	WANT(MACFUSE_VERSION, UNKNOWN, "not_installed");
	WANT(MACFUSE_EXTENSION, UNKNOWN, "not_installed");
	WANT(LIBFUSE_ROOT_ONLY, UNKNOWN, "not_installed");
	CHECK_EQ_INT(g_ext_calls, 0);
	/* but the folder of the library can be set right before */
	PATHF(p, "%s/libfuse.2.dylib", real);
	g_env.lib_path = p;
	run(NULL);
	WANT(LIBFUSE_ROOT_ONLY, NO, "folder_not_protected");
	tmp_write(g_fs, "macfuse.fs", "a file");
	run(NULL);
	WANT(MACFUSE_INSTALLED, NO, "");

	PATHF(p, "%s/macfuse.fs", g_fs);
	loop_at(p);
	g_env.lib_path = "/usr/bin/no-such-library";
	run(NULL);
	WANT(MACFUSE_INSTALLED, UNKNOWN, "unreadable");
	WANT(MACFUSE_VERSION, UNKNOWN, "unreadable");
	WANT(MACFUSE_EXTENSION, UNKNOWN, "not_determined");
	WANT(LIBFUSE_ROOT_ONLY, NO, "no_file");
}

/* The socket of a daemon that has ended. */
static void dead_socket(void)
{
	struct sockaddr_un sa;
	int fd = socket(AF_UNIX, SOCK_STREAM, 0);

	memset(&sa, 0, sizeof sa);
	sa.sun_family = AF_UNIX;
	REQUIRE(snprintf(sa.sun_path, sizeof sa.sun_path, "%s", g_sock) < (int)sizeof sa.sun_path);
	REQUIRE(fd >= 0 && bind(fd, (struct sockaddr *)&sa, sizeof sa) == 0);
	close(fd);
}

/* Who may ask for the extension, and that the questions to the system have an answer on a Mac. */
static void test_system(void)
{
	CHECK(ntfsmac_setup_may_ask_ext(true, 501, 501, 501, true));
	CHECK(!ntfsmac_setup_may_ask_ext(false, 501, 501, 501, true)); /* nobody at the console */
	CHECK(!ntfsmac_setup_may_ask_ext(true, 501, 502, 502, true));  /* another user */
	CHECK(!ntfsmac_setup_may_ask_ext(true, 501, 0, 0, true));      /* sudo */
	CHECK(!ntfsmac_setup_may_ask_ext(true, 501, 501, 0, true));
	CHECK(!ntfsmac_setup_may_ask_ext(true, 0, 0, 0, true));
	CHECK(!ntfsmac_setup_may_ask_ext(true, 501, 501, 501, false)); /* ssh */
#if defined(__APPLE__)
	good_mac();
	g_env.macos_version = NULL; /* these two are asked of this Mac: a wrong name of a value must not go unseen */
	g_env.apple_silicon = NULL;
	ntfsmac_setup_check(&g_env, NULL, g_out);
	CHECK(g_out[NTFSMAC_SETUP_MACOS_VERSION].answer != NTFSMAC_SETUP_UNKNOWN);
#if defined(__arm64__)
	WANT(APPLE_SILICON, YES, "");
#endif
#endif
}

static void test_service(void)
{
	good_mac();
	REQUIRE(unlink(g_prog) == 0);
	run(NULL);
	WANT(SERVICE_INSTALLED, NO, "incomplete");
	REQUIRE(unlink(g_plist) == 0);
	run(NULL);
	WANT(SERVICE_INSTALLED, NO, "");
	tmp_mkdir(g_base, "ntfsmacd"); /* not a file */
	tmp_write(g_base, "job.plist", "x");
	run(NULL);
	WANT(SERVICE_INSTALLED, NO, "incomplete");
	loop_at(g_plist);
	run(NULL);
	WANT(SERVICE_INSTALLED, UNKNOWN, "unreadable");

	/* a socket without an answer: the daemon can be busy, or have ended without removing it */
	dead_socket();
	run(NULL);
	WANT(SERVICE_RUNNING, UNKNOWN, "no_answer");
	WANT(DISK_ACCESS, UNKNOWN, "no_service");
	run("no JSON"); /* an answer that is none */
	WANT(SERVICE_RUNNING, UNKNOWN, "no_answer");
	run("[]");
	WANT(SERVICE_RUNNING, UNKNOWN, "no_answer");
	run("{\"ok\":\"true\"}");
	WANT(SERVICE_RUNNING, UNKNOWN, "no_answer");
	run("{\"ok\":false,\"error\":\"internal\"}"); /* it runs, and says nothing about the setup */
	WANT(SERVICE_RUNNING, YES, "");
	WANT(DISK_ACCESS, UNKNOWN, "not_determined");
	WANT(MACFUSE_EXTENSION, YES, "");
	CHECK_EQ_INT(g_ext_calls, 1);
}

/* ---------------- 02 ---------------- */

static const char *one_finding(int code, bool ok, long value)
{
	static char buf[512];
	ntfsmac_doctor_finding f = {code, ok, value};

	REQUIRE(ntfsmac_report_doctor(&f, 1, buf, sizeof buf) > 0);
	return buf;
}

static void test_findings(void)
{
	static const struct {
		int code;
		ntfsmac_setup_cond cond;
	} t[] = {{NTFSMAC_DOCTOR_MACFUSE_INSTALLED, NTFSMAC_SETUP_MACFUSE_INSTALLED},
		 {NTFSMAC_DOCTOR_MACFUSE_VERSION, NTFSMAC_SETUP_MACFUSE_VERSION},
		 {NTFSMAC_DOCTOR_MACFUSE_EXTENSION, NTFSMAC_SETUP_MACFUSE_EXTENSION},
		 {NTFSMAC_DOCTOR_CONFLICT_PARAGON, NTFSMAC_SETUP_CONFLICT_NONE},
		 {NTFSMAC_DOCTOR_CONFLICT_TUXERA, NTFSMAC_SETUP_CONFLICT_NONE},
		 {NTFSMAC_DOCTOR_CONFLICT_OTHER, NTFSMAC_SETUP_CONFLICT_NONE},
		 {NTFSMAC_DOCTOR_CONFLICT_UNREADABLE, NTFSMAC_SETUP_CONFLICT_NONE},
		 {NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY},
		 {NTFSMAC_DOCTOR_DISK_ACCESS, NTFSMAC_SETUP_DISK_ACCESS}};
	size_t i;
	long v;

	good_mac();
	for (i = 0; i < sizeof t / sizeof t[0]; i++)
		for (v = 0; v < 12; v++) { /* each `value` with a word of its own, and some without */
			const ntfsmac_setup_result *r = &g_out[t[i].cond];

			run(one_finding(t[i].code, false, v));
			CHECK(r->from_daemon && r->answer != NTFSMAC_SETUP_YES); /* the look on this Mac says yes */
			CHECK_EQ_INT(r->code, 0);
		}
	run(one_finding(NTFSMAC_DOCTOR_DISK_ACCESS, true, NTFSMAC_ACCESS_OK));
	WANT(DISK_ACCESS, YES, "");
	run(one_finding(NTFSMAC_DOCTOR_DISK_ACCESS, true, NTFSMAC_ACCESS_UNKNOWN)); /* `ok`, and still not a yes */
	WANT(DISK_ACCESS, UNKNOWN, "not_determined");
	run(one_finding(NTFSMAC_DOCTOR_DISK_ACCESS, false, NTFSMAC_ACCESS_MISSING));
	WANT(DISK_ACCESS, NO, "no_access");
	run(one_finding(NTFSMAC_DOCTOR_DISK_ACCESS, false, 1000)); /* a value without a word */
	WANT(DISK_ACCESS, UNKNOWN, "unknown");
	run(one_finding(NTFSMAC_DOCTOR_MACFUSE_EXTENSION, false, NTFSMAC_EXT_UNKNOWN));
	WANT(MACFUSE_EXTENSION, UNKNOWN, "not_determined");
	CHECK_EQ_INT(g_ext_calls, 0); /* the daemon has asked */
	run(one_finding(NTFSMAC_DOCTOR_JOURNAL_ENTRIES, false, 2)); /* not about the setup */
	WANT(SERVICE_RUNNING, YES, "");
}

static char *read_source(const char *rel)
{
	static char buf[131072];
	char p[PATH_MAX];
	FILE *f;
	size_t n;

	PATHF(p, "%s/%s", NTFSMAC_SOURCE_DIR, rel);
	f = fopen(p, "r");
	if (f == NULL)
		fprintf(stderr, "cannot read %s\n", p);
	REQUIRE(f != NULL);
	n = fread(buf, 1, sizeof buf - 1, f);
	fclose(f);
	REQUIRE(n > 0 && n < sizeof buf - 1);
	buf[n] = '\0';
	return buf;
}

/* The files that the daemon, `ntfsmac` and the app share (T-M7-172). */
static void test_recorded(void)
{
	size_t i;

	good_mac();
	g_ext = NTFSMAC_EXT_UNKNOWN; /* the daemon knows more here */
	run(read_source("tests/replies/daemon/doctor-ok.json"));
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++)
		CHECK_EQ_INT(g_out[i].answer, NTFSMAC_SETUP_YES);
	run(read_source("tests/replies/daemon/doctor-problems.json"));
	WANT(CONFLICT_NONE, NO, "conflict_paragon"); /* the first of the problems; `unreadable` is less */
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++)
		CHECK(!g_out[i].from_daemon || g_out[i].answer != NTFSMAC_SETUP_YES);
	/* its words are invented, so it does not go through run(): the table in REASONS.md does not have them */
	ntfsmac_setup_check(&g_env, read_source("tests/replies/newer/doctor-findings.json"), g_out);
	WANT(SERVICE_RUNNING, YES, "");
	WANT(MACFUSE_EXTENSION, NO, "too_cold");
}

/* ---------------- 03 ---------------- */

#define FINDINGS(list) "{\"ok\":true,\"findings\":[" list "]}"

static void test_both(void)
{
	char p[PATH_MAX];

	/* the daemon's finding counts, and what it does not say is looked at here */
	good_mac();
	macfuse("5.4.0");
	g_macos = "26.0";
	run(FINDINGS("{\"code\":2,\"ok\":true,\"value\":50500,\"name\":\"macfuse_version\"}"));
	WANT(MACFUSE_VERSION, YES, "");
	CHECK(g_out[NTFSMAC_SETUP_MACFUSE_VERSION].from_daemon);
	WANT(MACOS_VERSION, NO, "too_old");
	WANT(MACFUSE_INSTALLED, YES, "");
	CHECK(!g_out[NTFSMAC_SETUP_MACFUSE_INSTALLED].from_daemon);

	/* but not for a kernel extension, which the daemon does not look for */
	tmp_mkdir(g_kext, "ufsd_NTFS.kext");
	run(FINDINGS("{\"code\":4,\"ok\":true,\"value\":0,\"name\":\"conflict_none\"}"));
	WANT(CONFLICT_NONE, NO, "conflict_kext");
	CHECK(!g_out[NTFSMAC_SETUP_CONFLICT_NONE].from_daemon);
	run(FINDINGS("{\"code\":6,\"ok\":false,\"value\":0,\"name\":\"conflict_tuxera\"}"));
	WANT(CONFLICT_NONE, NO, "conflict_tuxera");

	/* a daemon without macFUSE sends one finding: the rest is filled in */
	good_mac();
	PATHF(p, "%s/macfuse.fs", g_fs);
	tmp_rmrf(p);
	run(FINDINGS("{\"code\":1,\"ok\":false,\"value\":0,\"name\":\"macfuse_installed\"}"));
	WANT(MACFUSE_INSTALLED, NO, "");
	WANT(MACFUSE_VERSION, UNKNOWN, "not_installed");

	/* an older daemon: no names, or no causes */
	good_mac();
	run(FINDINGS("{\"code\":18,\"ok\":true,\"value\":0},{\"code\":1,\"ok\":false,\"value\":0}"));
	WANT(SERVICE_RUNNING, YES, "");
	WANT(DISK_ACCESS, YES, "");
	WANT(MACFUSE_INSTALLED, NO, "");
	run(FINDINGS("{\"code\":18,\"ok\":false,\"value\":1},{\"code\":3,\"ok\":false,\"value\":2}"));
	WANT(DISK_ACCESS, NO, "no_access");
	WANT(MACFUSE_EXTENSION, NO, "turned_off"); /* the look on this Mac says yes */
	run(FINDINGS("{\"code\":18,\"ok\":true,\"value\":3,\"name\":\"disk_access\"},"
		     "{\"code\":2,\"ok\":false,\"value\":0,\"name\":\"macfuse_version\"},"
		     "{\"code\":16,\"ok\":false,\"value\":2,\"name\":\"libfuse_root_only\"},"
		     "{\"code\":3,\"ok\":false,\"value\":0,\"name\":\"macfuse_extension\"}"));
	WANT(DISK_ACCESS, UNKNOWN, "not_determined"); /* `ok`, and still not a yes */
	WANT(MACFUSE_VERSION, UNKNOWN, "unreadable");
	WANT(LIBFUSE_ROOT_ONLY, UNKNOWN, "unreadable");
	WANT(MACFUSE_EXTENSION, UNKNOWN, "not_determined");
	/* numbers that are none say nothing, and a name counts more than a code that does not fit it */
	run(FINDINGS("{\"code\":1.5,\"ok\":false,\"value\":0},{\"code\":99999999999999999999,\"ok\":false,\"value\":0},"
		     "{\"code\":-1,\"ok\":false,\"value\":0},{\"code\":\"1\",\"ok\":false,\"value\":0},"
		     "{\"code\":18,\"ok\":false,\"value\":1,\"name\":\"macfuse_version\",\"cause\":\"too_old\"}"));
	WANT(MACFUSE_INSTALLED, YES, "");
	WANT(MACFUSE_VERSION, NO, "too_old");
	WANT(DISK_ACCESS, UNKNOWN, "not_determined");

	/* a newer one: a cause that is not known here is kept; with `ok` it is no yes */
	ntfsmac_setup_check(&g_env, FINDINGS("{\"code\":18,\"ok\":false,\"value\":9,\"name\":\"disk_access\",\"cause\":\"new_word\"},"
					     "{\"code\":1,\"ok\":true,\"value\":9,\"name\":\"macfuse_installed\",\"cause\":\"new_word\"},"
					     "{\"code\":90,\"ok\":false,\"value\":0,\"name\":\"conflict_new\"},"
					     "{\"code\":91,\"ok\":true,\"value\":0,\"name\":\"conflict_good\"}"), g_out);
	WANT(DISK_ACCESS, NO, "new_word");
	WANT(MACFUSE_INSTALLED, UNKNOWN, "new_word");
	WANT(CONFLICT_NONE, NO, "conflict_new");

	/* the same finding twice: the worse one, in either order */
#define GOOD "{\"code\":18,\"ok\":true,\"value\":0,\"name\":\"disk_access\"}"
#define BAD "{\"code\":18,\"ok\":false,\"value\":1,\"name\":\"disk_access\",\"cause\":\"no_access\"}"
	run(FINDINGS(GOOD "," BAD));
	WANT(DISK_ACCESS, NO, "no_access");
	run(FINDINGS(BAD "," GOOD));
	WANT(DISK_ACCESS, NO, "no_access");

	/* text that is no word never gets out, and a finding cannot answer a condition that the daemon has none for */
	ntfsmac_setup_check(&g_env, FINDINGS("{\"ok\":false,\"name\":\"disk_access\",\"cause\":\"a b\\u001b\"},"
					     "{\"ok\":false,\"name\":\"macfuse_installed\",\"cause\":\"a_word_that_is_longer_than_it_may_be\"},"
					     "{\"ok\":true,\"name\":\"service_installed\"},{\"ok\":false,\"name\":\"macos_version\"},"
					     "{\"ok\":false,\"name\":\"conflict_x y\"},"
					     "7,{},{\"ok\":1,\"name\":\"macfuse_version\"},{\"name\":\"macfuse_version\"}"), g_out);
	WANT(DISK_ACCESS, NO, "unknown");
	WANT(MACFUSE_INSTALLED, NO, "unknown");
	WANT(MACOS_VERSION, YES, "");
	CHECK(!g_out[NTFSMAC_SETUP_SERVICE_INSTALLED].from_daemon);
	WANT(CONFLICT_NONE, NO, "unknown");
	WANT(MACFUSE_VERSION, YES, "");
	CHECK(strcmp(ntfsmac_setup_name(NTFSMAC_SETUP_COUNT), "unknown") == 0);
}

/* ---------------- 04, 05 ---------------- */

static char *g_txt, *g_err;
static size_t g_txtlen, g_errlen;

static bool starts(const char *text, const char *with)
{
	return strncmp(text, with, strlen(with)) == 0;
}

static int cli(const char *cmd, const char *more)
{
	ntfsmac_cli_priv_hooks hk;
	ntfsmac_setup_env e;
	char *argv[] = {(char *)"ntfsmac", (char *)"--socket", g_sock, (char *)cmd, (char *)more};
	FILE *out, *err;
	int rc;

	free(g_txt);
	free(g_err);
	out = open_memstream(&g_txt, &g_txtlen);
	err = open_memstream(&g_err, &g_errlen);
	REQUIRE(out != NULL && err != NULL);
	memset(&hk, 0, sizeof hk);
	e = g_env;
	e.socket_path = NULL; /* the command has to give the one that it asks */
	hk.setup_env = &e;
	rc = ntfsmac_cli_main_hooks(more != NULL ? 5 : 4, argv, out, err, &hk);
	fclose(out);
	fclose(err);
	return rc;
}

static void test_commands(void)
{
	static const char all_yes[] = "macos_version yes\napple_silicon yes\nconflict_none yes\nmacfuse_installed yes\n"
				      "macfuse_version yes\nlibfuse_root_only yes\nservice_installed yes\n"
				      "service_running yes\nmacfuse_extension yes\ndisk_access yes\n";
	fake_sys_state s;
	ntfsmac_ctl_sys sys;
	ntfsmac_ctl_replay replay;
	ntfsmac_ctl_env env;
	fake_ops_state o;
	ntfsmac_ctl_ops ops = fake_ops();
	ntfsmac_ctl *ctl = NULL;
	char p[PATH_MAX];

	/* nothing installed, no daemon */
	good_mac();
	PATHF(p, "%s/macfuse.fs", g_fs);
	tmp_rmrf(p);
	g_env.lib_path = "/usr/bin/no-such-library";
	REQUIRE(unlink(g_prog) == 0 && unlink(g_plist) == 0);
	CHECK_EQ_INT(cli("setup-check", NULL), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strcmp(g_txt, "macos_version yes\napple_silicon yes\nconflict_none yes\nmacfuse_installed no\n"
			    "macfuse_version unknown not_installed\nlibfuse_root_only unknown not_installed\n"
			    "service_installed no\nservice_running no\nmacfuse_extension unknown not_installed\n"
			    "disk_access unknown no_service\n") == 0);
	CHECK_EQ_INT(g_errlen, 0);
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(g_err, "ntfsmac: the ntfsmac daemon is not running") != NULL);
	CHECK(strcmp(g_txt, "ok: This version of macOS is supported.\n"
			    "ok: This Mac has an Apple chip.\n"
			    "ok: No other NTFS driver is installed.\n"
			    "problem: macFUSE is not installed. Install macFUSE 5.5 or newer.\n"
			    "problem: The ntfs-macos service is not installed.\n"
			    "problem: The ntfs-macos service is not running, or is still starting.\n"
			    "unknown: It could not be determined if the NTFS daemon has Full Disk Access: only the running "
			    "daemon can tell.\n") == 0);
	/* every other answer has a sentence, and no "ok" but for a yes */
	{
		ntfsmac_setup_result r;
		char buf[256];
		size_t i, a;

		for (i = 0; i < NTFSMAC_SETUP_COUNT; i++)
			for (a = 0; a < 3; a++) {
				bool part = i == NTFSMAC_SETUP_MACFUSE_VERSION || i == NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY ||
					    i == NTFSMAC_SETUP_MACFUSE_EXTENSION;
				const char *t;

				memset(&r, 0, sizeof r);
				r.answer = (ntfsmac_setup_answer)a;
				t = ntfsmac_cli_setup_text((ntfsmac_setup_cond)i, &r, buf, sizeof buf);
				CHECK((t == NULL) == part);
				CHECK(t == NULL || a != NTFSMAC_SETUP_UNKNOWN || strstr(t, "could not be") != NULL);
			}
	}
	/* a finding of the look here has the daemon's sentence, with its number */
	good_mac();
	macfuse("5.3.0");
	g_ext = NTFSMAC_EXT_UNKNOWN;
	tmp_mkdir(g_kext, "ufsd_NTFS.kext");
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_UNAVAILABLE);
	CHECK(strstr(g_txt, "problem: macFUSE version 5.3.0 is not supported; install 5.5 or newer.\n") != NULL);
	CHECK(strstr(g_txt, "unknown: It could not be determined if the macFUSE file system extension is on.") != NULL);
	CHECK(strstr(g_txt, "problem: A kernel extension with ntfs in its name") != NULL);
	CHECK(strstr(g_txt, "No other NTFS driver") == NULL);

	/* the socket that was asked is the one that is looked at */
	good_mac();
	dead_socket();
	CHECK_EQ_INT(cli("setup-check", NULL), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(g_txt, "service_running unknown no_answer\n") != NULL);

	/* with a daemon */
	good_mac();
	fake_sys_init(&s, &sys);
	ntfsmac_ctl_replay_init(&replay);
	memset(&env, 0, sizeof env);
	env.sys = &sys;
	env.replay = &replay;
	memset(&o, 0, sizeof o);
	o.status = NTFSMAC_DMN_OK;
	o.reply = FINDINGS("{\"code\":4,\"ok\":true,\"value\":0,\"name\":\"conflict_none\"},"
			   "{\"code\":18,\"ok\":true,\"value\":0,\"name\":\"disk_access\"}");
	REQUIRE(ntfsmac_ctl_start_env(g_sock, &ops, &o, &env, &ctl) == NTFSMAC_DMN_OK);
	CHECK_EQ_INT(cli("setup-check", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK(strcmp(g_txt, all_yes) == 0);
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK_EQ_INT(o.calls[NTFSMAC_CTL_CMD_DOCTOR], 2);
	CHECK_EQ_INT(g_errlen, 0);
	/* the findings first and as before; then only what they do not say */
	CHECK(starts(g_txt, "ok: No other NTFS driver is installed.\nok: The NTFS daemon has Full Disk Access.\n"
			    "ok: This version of macOS is supported.\n"));
	CHECK(strstr(g_txt, "ok: The ntfs-macos service is running.\n") != NULL);
	CHECK(strstr(g_txt + 40, "No other NTFS driver") == NULL);
	/* a kernel extension takes the place of the daemon's "no other driver" */
	tmp_mkdir(g_kext, "ufsd_NTFS.kext");
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK(strstr(g_txt, "No other NTFS driver") == NULL);
	CHECK(strstr(g_txt, "problem: A kernel extension with ntfs in its name") != NULL);
	/* what the daemon could not find out is not "ok" */
	fake_sync();
	o.reply = FINDINGS("{\"code\":18,\"ok\":true,\"value\":3,\"name\":\"disk_access\",\"cause\":\"not_determined\"}");
	fake_sync();
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK(starts(g_txt, "unknown: It could not be determined if the NTFS daemon has Full Disk Access.\n"));
	/* one answer that is unknown, and all others yes, is not a success */
	PATHF(p, "%s/ufsd_NTFS.kext", g_kext);
	tmp_rmrf(p);
	CHECK_EQ_INT(cli("setup-check", NULL), NTFSMAC_CLI_EXIT_FAILED);
	CHECK(strstr(g_txt, " no ") == NULL && strstr(g_txt, " no\n") == NULL && strstr(g_txt, "disk_access unknown not_determined\n") != NULL);
	/* the same from a daemon that sends no causes */
	fake_sync();
	o.reply = FINDINGS("{\"code\":18,\"ok\":true,\"value\":3,\"name\":\"disk_access\"}");
	fake_sync();
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK(starts(g_txt, "unknown: It could not be determined if the NTFS daemon has Full Disk Access.\n"));
	/* and from a newer one, with a number that is not known here: the word counts */
	fake_sync();
	o.reply = FINDINGS("{\"code\":18,\"ok\":true,\"value\":4,\"name\":\"disk_access\",\"cause\":\"not_determined\"}");
	fake_sync();
	CHECK_EQ_INT(cli("doctor", NULL), NTFSMAC_CLI_EXIT_OK);
	CHECK(starts(g_txt, "unknown: It could not be determined if the NTFS daemon has Full Disk Access.\n"));
	ntfsmac_ctl_stop(ctl);

	CHECK_EQ_INT(cli("setup-check", "extra"), NTFSMAC_CLI_EXIT_USAGE);
	CHECK_EQ_INT(cli("doctor", "extra"), NTFSMAC_CLI_EXIT_USAGE);
	CHECK_EQ_INT(cli("setup", NULL), NTFSMAC_CLI_EXIT_USAGE);
}

/* ---------------- 06 ---------------- */

static void test_document(void)
{
	static const char head[] = "\n## Setup conditions\n";
	const char *doc = read_source("docs/REASONS.md"), *at, *end;
	int rows = 0;
	size_t i, k;

	at = strstr(doc, head);
	REQUIRE(at != NULL);
	end = strstr(at + 1, "\n## ");
	if (end == NULL)
		end = doc + strlen(doc);
	for (i = 0; i < g_nseen; i++) {
		const char *row = strstr(at, g_seen[i]);

		if (row == NULL || row > end)
			fprintf(stderr, "docs/REASONS.md: no row %s\n", g_seen[i]);
		CHECK(row != NULL && row < end && row[-1] == '\n');
	}
	while ((at = strstr(at, "\n| `")) != NULL && at < end) {
		rows++;
		at++;
		for (i = 0; i < g_nseen && strncmp(at, g_seen[i], strlen(g_seen[i])) != 0; i++)
			;
		if (i == g_nseen)
			fprintf(stderr, "docs/REASONS.md: a row that the code does not give: %.60s\n", at);
		CHECK(i < g_nseen);
	}
	CHECK_EQ_INT(rows, (int)g_nseen);
	/* each condition has all three answers in the tests above */
	for (k = 0; k < NTFSMAC_SETUP_COUNT; k++)
		for (i = 0; i < 3; i++) {
			char want[64];
			size_t j;

			snprintf(want, sizeof want, "| `%s` | %s |", ntfsmac_setup_name((ntfsmac_setup_cond)k),
				 ntfsmac_setup_answer_name((ntfsmac_setup_answer)i));
			for (j = 0; j < g_nseen && strncmp(g_seen[j], want, strlen(want)) != 0; j++)
				;
			if (j == g_nseen)
				fprintf(stderr, "no test gave %s\n", want);
			CHECK(j < g_nseen);
		}
}

static void test_package(void)
{
	char want[128];
	const char *t = read_source("src/cli/setup_check.c");

	/* the paths in the code are those of the manifest */
	CHECK(strstr(t, "\"/usr/local/libexec/ntfs-macos/ntfsmacd\"") != NULL);
	CHECK(strstr(t, "\"/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist\"") != NULL);
	t = read_source("packaging/manifest.txt");
	CHECK(strstr(t, " /usr/local/libexec/ntfs-macos/ntfsmacd\n") != NULL);
	CHECK(strstr(t, " /Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist\n") != NULL);
	t = read_source("packaging/scripts/preinstall");
	snprintf(want, sizeof want, "[ \"${osv%%%%.*}\" -ge %d ] ||", NTFSMAC_SETUP_MACOS_MIN_MAJOR);
	CHECK(strstr(t, want) != NULL);
	t = read_source("packaging/distribution.xml");
	snprintf(want, sizeof want, "<os-version min=\"%d.0\"/>", NTFSMAC_SETUP_MACOS_MIN_MAJOR);
	CHECK(strstr(t, want) != NULL);
}

int main(void)
{
	test_mac();
	test_drivers();
	test_macfuse();
	test_service();
	test_system();
	test_findings();
	test_recorded();
	test_both();
	test_commands();
	test_document();
	test_package();
	tmp_rmrf(g_base);
	free(g_txt);
	free(g_err);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
