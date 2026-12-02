/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-CFG-01..04: the automount mode file (src/daemon/config.c, T-M7-22; ARCHITECTURE.md
 * section 3.6, owner decision 2026-12-02). Host test: the files are made in a temporary directory
 * and are owned by the user who runs the test, whose uid is passed as the owner.
 *
 *   01 a missing file is ABSENT
 *   02 `ro`, `ro\n`, `auto`, `auto\n` are OK with the right value
 *   03 `rw`, an empty file, `ro ` (trailing space), `ro\nx`, `RO`, `ro\n\n`, a NUL after `ro`,
 *      `ro\r\n` and others, 16-byte and 17-byte files are INVALID
 *   04 a symbolic link to a valid file, a file with mode 0664 or 0646, a file of another owner
 *      (through the owner parameter), a directory and a FIFO are INVALID
 *
 * And the precedence of section 3.6 (ntfsmac_cfg_automount_pick), as a table: the argument given
 * or not, times the three results of the file.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "internal.h"

static char g_dir[256];

static void path_of(char *out, size_t n, const char *name)
{
	snprintf(out, n, "%s/%s", g_dir, name);
}

/* a file NAME with LEN bytes of DATA and MODE (set with chmod, so the umask does not matter) */
static void make_file(const char *name, const char *data, size_t len, mode_t mode)
{
	char p[300];
	int fd;

	path_of(p, sizeof p, name);
	(void)unlink(p);
	fd = open(p, O_WRONLY | O_CREAT | O_EXCL, 0600);
	CHECK(fd >= 0);
	if (fd < 0)
		return;
	CHECK(write(fd, data, len) == (ssize_t)len);
	close(fd);
	CHECK(chmod(p, mode) == 0);
}

/* the status of reading NAME for OWNER; *ro starts as `start` and *why is checked for a reason */
static ntfsmac_cfg_status rd(const char *name, uid_t owner, bool start, bool *ro)
{
	char p[300];
	const char *why = "unset";
	ntfsmac_cfg_status st;

	path_of(p, sizeof p, name);
	*ro = start;
	st = ntfsmac_cfg_automount_read(p, owner, ro, &why);
	if (st == NTFSMAC_CFG_INVALID)
		CHECK(why != NULL && why[0] != '\0');
	else
		CHECK(why == NULL);
	if (st != NTFSMAC_CFG_OK)
		CHECK(*ro == start); /* not changed unless OK */
	return st;
}

static void test_absent(void)
{
	bool ro;

	/* U-DMN-CFG-01 */
	CHECK_EQ_INT(rd("missing", getuid(), true, &ro), NTFSMAC_CFG_ABSENT);
	CHECK_EQ_INT(rd("missing", getuid(), false, &ro), NTFSMAC_CFG_ABSENT);
	/* a missing directory on the way counts as no file too */
	CHECK_EQ_INT(rd("nodir/automount-mode", getuid(), false, &ro), NTFSMAC_CFG_ABSENT);
	/* no path or no result: not valid, never a crash */
	CHECK_EQ_INT(ntfsmac_cfg_automount_read(NULL, getuid(), &ro, NULL), NTFSMAC_CFG_INVALID);
	CHECK_EQ_INT(ntfsmac_cfg_automount_read(g_dir, getuid(), NULL, NULL), NTFSMAC_CFG_INVALID);
}

static void test_ok(void)
{
	static const struct {
		const char *data;
		bool ro;
	} ok[] = {{"ro", true}, {"ro\n", true}, {"auto", false}, {"auto\n", false}};
	size_t i;
	bool ro;

	/* U-DMN-CFG-02: each value read over the opposite start value; modes 0644, 0600 and 0444 */
	for (i = 0; i < sizeof ok / sizeof ok[0]; i++) {
		make_file("m", ok[i].data, strlen(ok[i].data), 0644);
		CHECK_EQ_INT(rd("m", getuid(), !ok[i].ro, &ro), NTFSMAC_CFG_OK);
		CHECK_EQ_INT(ro, ok[i].ro);
		make_file("m", ok[i].data, strlen(ok[i].data), 0600);
		CHECK_EQ_INT(rd("m", getuid(), !ok[i].ro, &ro), NTFSMAC_CFG_OK);
		CHECK_EQ_INT(ro, ok[i].ro);
		make_file("m", ok[i].data, strlen(ok[i].data), 0444);
		CHECK_EQ_INT(rd("m", getuid(), !ok[i].ro, &ro), NTFSMAC_CFG_OK);
		CHECK_EQ_INT(ro, ok[i].ro);
	}
	/* the reason pointer may be NULL */
	make_file("m", "ro", 2, 0644);
	{
		char p[300];

		path_of(p, sizeof p, "m");
		ro = false;
		CHECK_EQ_INT(ntfsmac_cfg_automount_read(p, getuid(), &ro, NULL), NTFSMAC_CFG_OK);
		CHECK(ro);
	}
}

static void test_content(void)
{
	static const struct {
		const char *data;
		size_t len;
	} bad[] = {
#define L(s) {s, sizeof s - 1} /* the bytes of the literal, without its final NUL */
		L("rw"),       L(""),         L("ro "),      L("ro\nx"),  L("RO"),
		L("ro\n\n"),   L("ro\0"),     L("r"),        L("\nro"),   L("auto "),
		L("aut"),      L("ro\r\n"),   L(" ro"),      L("auto\n\n"),
		L("0123456789abcdef"),   /* 16 bytes */
		L("ro\n456789abcdefg"),  /* 16 bytes */
		L("ro\n45678901234567"), /* 17 bytes */
		L("auto\n678901234567"), /* 17 bytes */
#undef L
	};
	size_t i;
	bool ro;

	/* the long cases are what they say: 16 bytes twice, then 17 bytes twice */
	CHECK(bad[14].len == 16 && bad[15].len == 16 && bad[16].len == 17 && bad[17].len == 17);
	/* U-DMN-CFG-03: each content over both start values, so a change of *ro would show */
	for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
		make_file("c", bad[i].data, bad[i].len, 0644);
		if (rd("c", getuid(), false, &ro) != NTFSMAC_CFG_INVALID ||
		    rd("c", getuid(), true, &ro) != NTFSMAC_CFG_INVALID) {
			fprintf(stderr, "FAIL: content case %zu (%zu bytes) is not INVALID\n", i, bad[i].len);
			g_failures++;
		}
	}
}

static void test_trust(void)
{
	char p[300], q[300];
	bool ro;

	/* U-DMN-CFG-04: a symbolic link to a valid file is not followed */
	make_file("target", "ro\n", 3, 0644);
	CHECK_EQ_INT(rd("target", getuid(), false, &ro), NTFSMAC_CFG_OK);
	path_of(p, sizeof p, "link");
	path_of(q, sizeof q, "target");
	(void)unlink(p);
	CHECK(symlink(q, p) == 0);
	CHECK_EQ_INT(rd("link", getuid(), false, &ro), NTFSMAC_CFG_INVALID);
	CHECK(!ro);

	/* writable by group or by others */
	make_file("w", "ro", 2, 0664);
	CHECK_EQ_INT(rd("w", getuid(), false, &ro), NTFSMAC_CFG_INVALID);
	make_file("w", "auto", 4, 0646);
	CHECK_EQ_INT(rd("w", getuid(), true, &ro), NTFSMAC_CFG_INVALID);
	make_file("w", "ro", 2, 0620);
	CHECK_EQ_INT(rd("w", getuid(), false, &ro), NTFSMAC_CFG_INVALID);

	/* another owner: the same valid file, read for another uid (root's 0 when the test is not root) */
	make_file("o", "auto", 4, 0644);
	CHECK_EQ_INT(rd("o", getuid(), true, &ro), NTFSMAC_CFG_OK);
	CHECK_EQ_INT(rd("o", getuid() + 1, true, &ro), NTFSMAC_CFG_INVALID);
	CHECK(ro);
	if (getuid() != 0)
		CHECK_EQ_INT(rd("o", 0, true, &ro), NTFSMAC_CFG_INVALID);

	/* not a regular file: a directory, and a FIFO (which must not block the open) */
	path_of(p, sizeof p, "d");
	CHECK(mkdir(p, 0755) == 0);
	CHECK_EQ_INT(rd("d", getuid(), false, &ro), NTFSMAC_CFG_INVALID);
	path_of(p, sizeof p, "fifo");
	CHECK(mkfifo(p, 0644) == 0);
	CHECK_EQ_INT(rd("fifo", getuid(), false, &ro), NTFSMAC_CFG_INVALID);
}

static void test_pick(void)
{
	static const struct {
		bool arg_given, arg_ro;
		ntfsmac_cfg_status st;
		bool file_ro;
		bool want_ro;
		ntfsmac_cfg_source want_src;
	} t[] = {
		/* the argument wins, whatever the file says */
		{true, true, NTFSMAC_CFG_ABSENT, false, true, NTFSMAC_CFG_FROM_ARGUMENT},
		{true, true, NTFSMAC_CFG_OK, false, true, NTFSMAC_CFG_FROM_ARGUMENT},
		{true, true, NTFSMAC_CFG_INVALID, false, true, NTFSMAC_CFG_FROM_ARGUMENT},
		{true, false, NTFSMAC_CFG_ABSENT, true, false, NTFSMAC_CFG_FROM_ARGUMENT},
		{true, false, NTFSMAC_CFG_OK, true, false, NTFSMAC_CFG_FROM_ARGUMENT},
		{true, false, NTFSMAC_CFG_INVALID, true, false, NTFSMAC_CFG_FROM_ARGUMENT},
		/* no argument: the file when OK */
		{false, false, NTFSMAC_CFG_OK, true, true, NTFSMAC_CFG_FROM_FILE},
		{false, true, NTFSMAC_CFG_OK, false, false, NTFSMAC_CFG_FROM_FILE},
		/* no file: auto */
		{false, false, NTFSMAC_CFG_ABSENT, false, false, NTFSMAC_CFG_FROM_DEFAULT},
		{false, true, NTFSMAC_CFG_ABSENT, true, false, NTFSMAC_CFG_FROM_DEFAULT},
		/* a file that is not valid: ro, the mode that writes less */
		{false, false, NTFSMAC_CFG_INVALID, false, true, NTFSMAC_CFG_FROM_INVALID_FILE},
		{false, false, NTFSMAC_CFG_INVALID, true, true, NTFSMAC_CFG_FROM_INVALID_FILE},
	};
	ntfsmac_cfg_source src;
	size_t i;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		src = (ntfsmac_cfg_source)99;
		if (ntfsmac_cfg_automount_pick(t[i].arg_given, t[i].arg_ro, t[i].st, t[i].file_ro, &src) !=
			    t[i].want_ro ||
		    src != t[i].want_src) {
			fprintf(stderr, "FAIL: precedence row %zu: source %d\n", i, (int)src);
			g_failures++;
		}
	}
	/* the source may be NULL; every source has a name for the log */
	CHECK(ntfsmac_cfg_automount_pick(false, false, NTFSMAC_CFG_INVALID, false, NULL));
	CHECK(strcmp(ntfsmac_cfg_source_name(NTFSMAC_CFG_FROM_ARGUMENT), "argument") == 0);
	CHECK(strcmp(ntfsmac_cfg_source_name(NTFSMAC_CFG_FROM_FILE), "file") == 0);
	CHECK(strcmp(ntfsmac_cfg_source_name(NTFSMAC_CFG_FROM_DEFAULT), "default") == 0);
	CHECK(strcmp(ntfsmac_cfg_source_name(NTFSMAC_CFG_FROM_INVALID_FILE), "invalid_file") == 0);
	/* the daemon reads this file */
	CHECK(strcmp(NTFSMAC_CFG_AUTOMOUNT_FILE, "/var/db/ntfs-macos/automount-mode") == 0);
}

int main(void)
{
	const char *t = getenv("TMPDIR");
	char cmd[300];

	snprintf(g_dir, sizeof g_dir, "%s%sntfsmac-cfg-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[0] != '\0' && t[strlen(t) - 1] == '/') ? "" : "/");
	if (mkdtemp(g_dir) == NULL) {
		fprintf(stderr, "mkdtemp %s: %s\n", g_dir, strerror(errno));
		return 1;
	}
	test_absent();
	test_ok();
	test_content();
	test_trust();
	test_pick();
	snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); /* our own temporary directory */
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup of %s failed\n", g_dir);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
