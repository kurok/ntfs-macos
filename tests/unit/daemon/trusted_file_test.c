/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-TRF-01..03 (T-M7-99): how the daemon reads the small files that it trusts (src/daemon/trusted_file.c), on
 * files in a temporary directory that belong to the user of the test.
 *
 *   01 ntfsmac_trusted_read(): each answer, each rule switched off by its flag, and the limit to the byte
 *   02 ntfsmac_trusted_read_exact(): the file ends after exactly the length that was asked for
 *   03 each reader of the daemon (the automount mode, the user map, the code requirement of the CLI, the Info.plist
 *      of macFUSE): a FIFO, a directory, a link, an empty file, a file that is too long, a file whose length changes
 *      between fstat() and read(), and a read that a signal interrupts or that gives one byte at a time. The
 *      reader of a sandbox profile is inside the spawn module: U-SBX-04 and U-SBX-11.
 *
 * No case may wait: each has a time limit, so a reader that blocks on a FIFO fails the test.
 *
 * read() below takes the place of the system's function, also in the product code that this program links.
 */
#if defined(__APPLE__)
#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#elif !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1 /* RTLD_NEXT */
#endif
#undef _FORTIFY_SOURCE /* its read() is an inline function */

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "ctl_priv.h"
#include "internal.h"
#include "trusted_file.h"
#include "usermap_file.h"

#define LIMIT_S 20u
#define BIG (300u * 1024u) /* more than every limit but that of the user map */

static char g_dir[256];

/* ---- the time limit ---- */

static const char *volatile g_what = "";

static void on_alarm(int sig)
{
	static const char msg[] = "FAIL: no answer within the time limit: ";

	(void)sig;
	if (write(STDERR_FILENO, msg, sizeof msg - 1) < 0 || write(STDERR_FILENO, g_what, strlen(g_what)) < 0 ||
	    write(STDERR_FILENO, "\n", 1) < 0)
		_exit(2);
	_exit(1);
}

static void begin(const char *what)
{
	g_what = what;
	(void)alarm(LIMIT_S);
}

/* ---- the hook of read() ---- */

static const char *g_resize; /* at the next read, this file gets the length g_resize_to */
static off_t g_resize_to;
static int g_eintr;     /* so many reads fail with EINTR first */
static size_t g_at_most; /* a read gives no more bytes than this; 0: no limit */

ssize_t read(int fd, void *buf, size_t n)
{
	static ssize_t (*real)(int, void *, size_t);

	if (real == NULL) {
		void *p = dlsym(RTLD_NEXT, "read");

		REQUIRE(p != NULL);
		memcpy(&real, &p, sizeof p);
	}
	if (g_resize != NULL) {
		CHECK(truncate(g_resize, g_resize_to) == 0);
		g_resize = NULL;
	}
	if (g_eintr > 0) {
		g_eintr--;
		errno = EINTR;
		return -1;
	}
	return real(fd, buf, g_at_most != 0 && n > g_at_most ? g_at_most : n);
}

/* ---- files ---- */

static void put(const char *path, const char *text, size_t len, mode_t mode)
{
	int fd;

	(void)unlink(path);
	fd = open(path, O_WRONLY | O_CREAT | O_EXCL, 0600);
	REQUIRE(fd >= 0);
	REQUIRE(write(fd, text, len) == (ssize_t)len);
	REQUIRE(fchmod(fd, mode) == 0);
	REQUIRE(close(fd) == 0);
}

/* ---- 01 ---- */

static ntfsmac_trusted rd(const char *path, uid_t owner, unsigned flags, size_t cap)
{
	char buf[32];
	size_t len = 99;
	ntfsmac_trusted r;

	REQUIRE(cap < sizeof buf);
	memset(buf, '#', sizeof buf);
	r = ntfsmac_trusted_read(path, owner, flags, buf, cap, &len);
	if (r == NTFSMAC_TRUSTED_OK)
		CHECK(len == 5 && memcmp(buf, "hello", 5) == 0);
	else
		CHECK_EQ_INT(len, 0);
	CHECK(buf[cap] == '#'); /* nothing behind the buffer */
	return r;
}

static void test_read(void)
{
	static const mode_t wr[] = {0664, 0646, 0620, 0602};
	uid_t me = geteuid();
	char p[300], q[300];
	size_t i;

	begin("U-DMN-TRF-01");
	snprintf(p, sizeof p, "%s/f", g_dir);
	snprintf(q, sizeof q, "%s/other", g_dir);
	CHECK_EQ_INT(rd(p, me, 0, 16), NTFSMAC_TRUSTED_ABSENT);
	put(p, "hello", 5, 0644);
	CHECK_EQ_INT(rd(p, me, 0, 16), NTFSMAC_TRUSTED_OK);
	CHECK_EQ_INT(rd(p, me, 0, 5), NTFSMAC_TRUSTED_OK); /* exactly the limit */
	CHECK_EQ_INT(rd(p, me, 0, 4), NTFSMAC_TRUSTED_TOO_LONG);
	CHECK_EQ_INT(rd(p, me, 0, 0), NTFSMAC_TRUSTED_TOO_LONG);
	CHECK_EQ_INT(rd(p, me + 1, 0, 16), NTFSMAC_TRUSTED_NOT_OWNER);
	CHECK_EQ_INT(rd(p, me + 1, NTFSMAC_TRUSTED_ANY_MODE, 16), NTFSMAC_TRUSTED_NOT_OWNER);
	CHECK_EQ_INT(rd(p, me + 1, NTFSMAC_TRUSTED_ANY_OWNER, 16), NTFSMAC_TRUSTED_OK);
	for (i = 0; i < sizeof wr / sizeof wr[0]; i++) {
		put(p, "hello", 5, wr[i]);
		CHECK_EQ_INT(rd(p, me, 0, 16), NTFSMAC_TRUSTED_WRITABLE);
		CHECK_EQ_INT(rd(p, me, NTFSMAC_TRUSTED_ANY_OWNER, 16), NTFSMAC_TRUSTED_WRITABLE);
		CHECK_EQ_INT(rd(p, me, NTFSMAC_TRUSTED_ANY_MODE, 16),
			     (wr[i] & S_IRUSR) != 0 ? NTFSMAC_TRUSTED_OK : NTFSMAC_TRUSTED_UNOPENED);
	}
	if (me != 0) { /* root opens it all the same */
		put(p, "hello", 5, 0);
		CHECK_EQ_INT(rd(p, me, 0, 16), NTFSMAC_TRUSTED_UNOPENED);
	}
	put(p, "", 0, 0644);
	CHECK_EQ_INT(rd(p, me, 0, 16), NTFSMAC_TRUSTED_EMPTY);

	/* a link to a good file, a directory and a FIFO, with no rule for the owner and the mode */
	put(q, "hello", 5, 0644);
	CHECK(unlink(p) == 0 && symlink(q, p) == 0);
	CHECK_EQ_INT(rd(p, me, NTFSMAC_TRUSTED_ANY_OWNER | NTFSMAC_TRUSTED_ANY_MODE, 16), NTFSMAC_TRUSTED_LINK);
	CHECK(unlink(p) == 0 && mkdir(p, 0755) == 0);
	CHECK_EQ_INT(rd(p, me, NTFSMAC_TRUSTED_ANY_OWNER | NTFSMAC_TRUSTED_ANY_MODE, 16),
		     NTFSMAC_TRUSTED_NOT_REGULAR);
	CHECK(rmdir(p) == 0 && mkfifo(p, 0644) == 0);
	CHECK_EQ_INT(rd(p, me, NTFSMAC_TRUSTED_ANY_OWNER | NTFSMAC_TRUSTED_ANY_MODE, 16),
		     NTFSMAC_TRUSTED_NOT_REGULAR);
	CHECK(unlink(p) == 0 && unlink(q) == 0);
}

/* ---- 02 ---- */

static void test_read_exact(void)
{
	char p[300], buf[8];
	size_t n;

	begin("U-DMN-TRF-02");
	snprintf(p, sizeof p, "%s/f", g_dir);
	put(p, "hello", 5, 0644);
	for (n = 0; n < sizeof buf; n++) {
		int fd = ntfsmac_trusted_open(p);

		REQUIRE(fd >= 0);
		CHECK((fcntl(fd, F_GETFD) & FD_CLOEXEC) != 0);
		CHECK_EQ_INT(ntfsmac_trusted_read_exact(fd, buf, n), n == 5);
		close(fd);
	}
	CHECK(unlink(p) == 0);
}

/* ---- 03: the readers of the daemon ---- */

static bool config_ok(const char *path)
{
	bool ro = false;

	return ntfsmac_cfg_automount_read(path, geteuid(), &ro, NULL) == NTFSMAC_CFG_OK && ro;
}

static bool usermap_ok(const char *path)
{
	ntfsmac_usermap_file f;
	unsigned line;
	bool ok = ntfsmac_usermap_file_open(path, geteuid(), &f, &line, NULL) == NTFSMAC_USERMAP_V_ENABLE;

	CHECK_EQ_INT(f.fd >= 0, ok);
	ntfsmac_usermap_file_close(&f);
	return ok;
}

static bool plist_ok(const char *path)
{
	ntfsmac_version v = {0, 0, 0};

	(void)path; /* always g_dir/macfuse.fs/Contents/Info.plist */
	return ntfsmac_macfuse_version(g_dir, &v) && v.major == 5 && v.minor == 6 && v.patch == 7;
}

#if defined(__APPLE__)
#define REQ_CAP 64u

static bool requirement_ok(const char *path)
{
	ntfsmac_ctl_sys_real r;
	char buf[REQ_CAP];

	ntfsmac_ctl_sys_real_init(&r, path, NTFSMAC_CTL_RIGHT_NAME);
	if (geteuid() != 0)
		CHECK(!r.sys.requirement(r.sys.ctx, buf, sizeof buf)); /* the file is not root's */
	r.allow_any_owner = true;
	return r.sys.requirement(r.sys.ctx, buf, sizeof buf) && strncmp(buf, "anchor apple", 12) == 0;
}
#endif

static const struct reader {
	const char *name, *file, *text;
	size_t max;          /* the longest file, padded with spaces; 0: the content allows no padding */
	bool writable_is_ok; /* no rule for the mode */
	bool (*ok)(const char *path);
} readers[] = {
	{"the automount mode", "automount-mode", "ro\n", 0, false, config_ok},
	{"the user map", "UserMapping",
	 "501:20:S-1-5-21-1111111111-2222222222-3333333333-1001\n::S-1-5-21-1111111111-2222222222-3333333333-1000\n",
	 0, false, usermap_ok},
	{"the Info.plist of macFUSE", "macfuse.fs/Contents/Info.plist",
	 "<dict><key>CFBundleShortVersionString</key><string>5.6.7</string></dict>\n", 256u * 1024u, true, plist_ok},
#if defined(__APPLE__)
	{"the code requirement", "cli-requirement", "anchor apple\n", REQ_CAP - 1u, false, requirement_ok},
#endif
};

static void test_reader(const struct reader *r)
{
	char p[300], q[300];
	size_t len = strlen(r->text);
	char *big = malloc(BIG);

	REQUIRE(big != NULL);
	begin(r->name);
	snprintf(p, sizeof p, "%s/%s", g_dir, r->file);
	snprintf(q, sizeof q, "%s/other", g_dir);
	CHECK(!r->ok(p)); /* no file */
	put(p, r->text, len, 0644);
	CHECK(r->ok(p));

	/* a signal during the read, and one byte at a time */
	g_eintr = 2;
	CHECK(r->ok(p));
	g_eintr = 0;
	g_at_most = 1;
	CHECK(r->ok(p));
	g_at_most = 0;

	/* shorter by one byte, then longer by one byte, than fstat() said: only a final newline, or a NUL */
	put(p, r->text, len, 0644);
	g_resize = p;
	g_resize_to = (off_t)len - 1;
	CHECK(!r->ok(p));
	CHECK(g_resize == NULL);
	put(p, r->text, len, 0644);
	g_resize = p;
	g_resize_to = (off_t)len + 1;
	CHECK(!r->ok(p));
	CHECK(g_resize == NULL);

	put(p, r->text, len, 0664);
	CHECK_EQ_INT(r->ok(p), r->writable_is_ok);
	put(p, "", 0, 0644);
	CHECK(!r->ok(p));
	if (r->max != 0) {
		REQUIRE(r->max < BIG);
		memset(big, ' ', BIG);
		memcpy(big, r->text, len - 1); /* without the newline */
		put(p, big, r->max, 0644);
		CHECK(r->ok(p));
		put(p, big, r->max + 1, 0644);
		CHECK(!r->ok(p));
	}
	free(big);

	put(q, r->text, len, 0644);
	CHECK(unlink(p) == 0 && symlink(q, p) == 0);
	CHECK(!r->ok(p));
	CHECK(unlink(p) == 0 && mkdir(p, 0755) == 0);
	CHECK(!r->ok(p));
	CHECK(rmdir(p) == 0 && mkfifo(p, 0644) == 0);
	CHECK(!r->ok(p));
	CHECK(unlink(p) == 0 && unlink(q) == 0);
}

int main(void)
{
	const char *t = getenv("TMPDIR");
	char p[300];
	size_t i;

	(void)signal(SIGALRM, on_alarm);
	snprintf(g_dir, sizeof g_dir, "%s/ntfsmac-trf-XXXXXX", t != NULL && t[0] != '\0' ? t : "/tmp");
	REQUIRE(mkdtemp(g_dir) != NULL);
	snprintf(p, sizeof p, "%s/macfuse.fs", g_dir);
	REQUIRE(mkdir(p, 0755) == 0);
	snprintf(p, sizeof p, "%s/macfuse.fs/Contents", g_dir);
	REQUIRE(mkdir(p, 0755) == 0);

	test_read();
	test_read_exact();
	for (i = 0; i < sizeof readers / sizeof readers[0]; i++)
		test_reader(&readers[i]);
	(void)alarm(0);

	/* every case removed its files */
	CHECK(rmdir(p) == 0);
	snprintf(p, sizeof p, "%s/macfuse.fs", g_dir);
	CHECK(rmdir(p) == 0);
	CHECK(rmdir(g_dir) == 0);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
