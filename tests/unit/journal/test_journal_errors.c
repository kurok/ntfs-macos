/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-JRN-ERR-01..05 (T-M7-117): a call that fails inside a create, an update or a removal. The
 * crash test (test_journal_crash.c) stops the process at each step; here the step returns an error
 * and the library goes on: which status comes back, which state is stored, and that no temporary
 * file is left. Every test also checks that the operation works once the error is gone.
 *
 * How the errors are made: a limit on the size of a file (a failed write), a directory that nobody
 * can write (a failed rename; not as root, who can), names that are in the way, a descriptor closed
 * behind the library's back (a failed close), and for the syncs the hook of the test build
 * (journal_internal.h), which makes the sync before a kill point fail.
 */

#include "jtest.h"

#include "ntfsmac/log.h"

#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <sys/resource.h>

extern void (*ntfsmac_journal_testhook)(const char *point);
extern int (*ntfsmac_journal_synchook)(const char *point);

#define SERIAL 0x5E55101ull
#define T_OLD 1700000000ll
#define T_REMOVE 1800000000ll

/* ---- the journal of one case ---- */

static char g_base[PATH_MAX_T], g_jdir[PATH_MAX_T], g_cleared[PATH_MAX_T];
static ntfsmac_journal *g_j;

static void begin(void)
{
	jt_jdir(g_base, sizeof(g_base), g_jdir, sizeof(g_jdir));
	jt_path(g_cleared, sizeof(g_cleared), g_jdir, "cleared", NULL);
	REQUIRE_ST(ntfsmac_journal_open(g_jdir, &g_j), NTFSMAC_JOURNAL_OK);
}

static void end(void)
{
	ntfsmac_journal_testhook = NULL;
	ntfsmac_journal_synchook = NULL;
	ntfsmac_journal_close(g_j);
	jt_rmrf(g_base);
}

static int temporaries(void)
{
	return jt_count_names(g_jdir, jt_is_tmp);
}

static int is_tombstone(const char *name)
{
	return strlen(name) == NTFSMAC_JOURNAL_TOMBNAME_SIZE - 1u;
}

/* The entry of SERIAL: the one a create stores, and the one an update makes of it. */
static ntfsmac_journal_entry entry_old(void)
{
	return jt_entry(SERIAL);
}

static ntfsmac_journal_entry entry_new(void)
{
	ntfsmac_journal_entry e = jt_entry(SERIAL);

	e.marker = NTFSMAC_JOURNAL_MARKER_SET;
	e.updated = 1700000100;
	return e;
}

static bool stored_is(ntfsmac_journal_entry want)
{
	ntfsmac_journal_entry g;

	return ntfsmac_journal_get(g_j, SERIAL, JT_TS, &g) == NTFSMAC_JOURNAL_OK && jt_entry_eq(&want, &g);
}

static bool stored_none(void)
{
	ntfsmac_journal_entry g;

	return ntfsmac_journal_get(g_j, SERIAL, JT_TS, &g) == NTFSMAC_JOURNAL_ERR_NOT_FOUND;
}

/* The two writes under test: 0 creates the entry of SERIAL, 1 updates it. */
static void write_begin(int update)
{
	ntfsmac_journal_entry e = entry_old();

	begin();
	if (update)
		REQUIRE_ST(ntfsmac_journal_create(g_j, &e), NTFSMAC_JOURNAL_OK);
}

static ntfsmac_journal_status write_run(int update)
{
	ntfsmac_journal_entry o = entry_old(), n = entry_new();

	return update ? ntfsmac_journal_update(g_j, &n) : ntfsmac_journal_create(g_j, &o);
}

static bool write_is_old(int update)
{
	return update ? stored_is(entry_old()) : stored_none();
}

static bool write_is_new(int update)
{
	return stored_is(update ? entry_new() : entry_old());
}

static ntfsmac_journal_status remove_run(void)
{
	return ntfsmac_journal_remove(g_j, SERIAL, JT_TS, NTFSMAC_JOURNAL_REMOVE_CLEAN_SESSION, T_REMOVE);
}

/* An entry that a clean session may remove. */
static void remove_begin(void)
{
	write_begin(1);
	REQUIRE_ST(write_run(1), NTFSMAC_JOURNAL_OK);
}

/* ---- hooks ---- */

static const char *g_point; /* where the hook acts */
static int g_fired;
static int g_fd;

static int fail_sync(const char *point)
{
	if (strcmp(point, g_point) != 0)
		return 0;
	g_fired++;
	return EIO;
}

static void close_fd_hook(const char *point)
{
	if (strcmp(point, g_point) == 0) {
		g_fired++;
		REQUIRE(close(g_fd) == 0);
	}
}

static void lock_dir_hook(const char *point)
{
	if (strcmp(point, g_point) == 0) {
		g_fired++;
		REQUIRE(chmod(g_jdir, 0500) == 0);
	}
}

/* No more descriptors: the listing of cleared/ needs one. */
static void no_fd_hook(const char *point)
{
	struct rlimit rl;

	if (strcmp(point, g_point) == 0) {
		g_fired++;
		REQUIRE(getrlimit(RLIMIT_NOFILE, &rl) == 0);
		rl.rlim_cur = (rlim_t)g_fd;
		REQUIRE(setrlimit(RLIMIT_NOFILE, &rl) == 0);
	}
}

/* The number that the next descriptor gets. */
static int next_fd(void)
{
	int fd = open("/dev/null", O_RDONLY | O_CLOEXEC);

	REQUIRE(fd >= 0 && close(fd) == 0);
	return fd;
}

static int g_warnings;
static char g_warning[256];

static void log_sink(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)ctx;
	if (level == NTFSMAC_LOG_WARN) {
		g_warnings++;
		snprintf(g_warning, sizeof(g_warning), "%s", msg);
	}
}

static bool is_root(const char *what)
{
	if (geteuid() != 0)
		return false;
	printf("SKIP: journal.errors: %s: root can write every directory\n", what);
	return true;
}

/* ---- the cases ---- */

/*
 * U-JRN-ERR-01: the write of the temporary file fails, at the first byte or after ten (a full
 * disk), or it cannot be made: ERR_IO, the old state, no temporary file.
 */
static void test_failed_write(int update)
{
	static const rlim_t limits[] = { 0, 10 };
	char tmp[NTFSMAC_JOURNAL_IDTMPNAME_SIZE], dir[PATH_MAX_T], inner[PATH_MAX_T];
	struct rlimit old, small;
	ntfsmac_journal_status st;
	void (*was)(int);

	for (size_t i = 0; i < sizeof(limits) / sizeof(limits[0]); i++) {
		write_begin(update);
		REQUIRE(getrlimit(RLIMIT_FSIZE, &old) == 0);
		small = old;
		small.rlim_cur = limits[i];
		was = signal(SIGXFSZ, SIG_IGN);
		REQUIRE(was != SIG_ERR && setrlimit(RLIMIT_FSIZE, &small) == 0);
		st = write_run(update);
		REQUIRE(setrlimit(RLIMIT_FSIZE, &old) == 0 && signal(SIGXFSZ, was) != SIG_ERR);
		REQUIRE_ST(st, NTFSMAC_JOURNAL_ERR_IO);
		REQUIRE(write_is_old(update) && temporaries() == 0);
		REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_OK);
		REQUIRE(write_is_new(update));
		end();
	}

	/* a directory with something in it has the temporary name: it cannot be removed */
	write_begin(update);
	REQUIRE(ntfsmac_journal_format_idtmpname(tmp, sizeof(tmp), SERIAL, JT_TS) == 0);
	jt_path(dir, sizeof(dir), g_jdir, tmp, NULL);
	jt_path(inner, sizeof(inner), dir, "x", NULL);
	REQUIRE(mkdir(dir, 0700) == 0 && mkdir(inner, 0700) == 0);
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_ERR_IO);
	REQUIRE(write_is_old(update));
	REQUIRE(rmdir(inner) == 0 && rmdir(dir) == 0);
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_OK);
	REQUIRE(write_is_new(update) && temporaries() == 0);
	end();
}

/*
 * U-JRN-ERR-02: a sync of a write fails. Of the temporary file: the old state. Of the directory,
 * after the rename: the new state, and still ERR_IO, because a power cut may bring back the old one.
 * For a create this is an entry that no session owns: the next create gives EXISTS.
 */
static void test_failed_write_sync(int update)
{
	static const char *const points[] = { "write.tmp_synced", "write.dir_synced" };

	for (int renamed = 0; renamed < 2; renamed++) {
		write_begin(update);
		g_point = points[renamed];
		g_fired = 0;
		ntfsmac_journal_synchook = fail_sync;
		REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_ERR_IO);
		ntfsmac_journal_synchook = NULL;
		REQUIRE(g_fired == 1);
		REQUIRE(renamed ? write_is_new(update) : write_is_old(update));
		REQUIRE(temporaries() == 0);
		REQUIRE_ST(write_run(update), renamed && !update ? NTFSMAC_JOURNAL_ERR_EXISTS : NTFSMAC_JOURNAL_OK);
		REQUIRE(write_is_new(update));
		end();
	}
}

/*
 * U-JRN-ERR-03: the close of the temporary file, or its rename, fails: ERR_IO and the old state. In
 * a directory that cannot be written the temporary file stays, and the next write removes it.
 */
static void test_failed_close_and_rename(int update)
{
	write_begin(update);
	g_point = "write.tmp_synced";
	g_fired = 0;
	g_fd = next_fd(); /* the temporary file gets this number: nothing else is open during the write */
	ntfsmac_journal_testhook = close_fd_hook;
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_ERR_IO);
	ntfsmac_journal_testhook = NULL;
	REQUIRE(g_fired == 1 && write_is_old(update) && temporaries() == 0);
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_OK);
	REQUIRE(write_is_new(update));
	end();

	if (is_root("a rename of a write that fails"))
		return;
	write_begin(update);
	g_fired = 0;
	ntfsmac_journal_testhook = lock_dir_hook;
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_ERR_IO);
	ntfsmac_journal_testhook = NULL;
	REQUIRE(g_fired == 1 && write_is_old(update) && temporaries() == 1);
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_ERR_IO); /* now the temporary file cannot be made */
	REQUIRE(chmod(g_jdir, 0700) == 0);
	REQUIRE(write_is_old(update));
	REQUIRE_ST(write_run(update), NTFSMAC_JOURNAL_OK);
	REQUIRE(write_is_new(update) && temporaries() == 0);
	end();
}

/*
 * U-JRN-ERR-04: a removal that fails. Before the rename: ERR_IO, the entry stays, nothing in
 * cleared/. A sync after it: ERR_IO too, but the entry is in cleared/ and a second removal finds
 * none. The caller hears of a failure although the next attach sees no entry (journal.h).
 */
static void test_failed_remove(void)
{
	static const char *const points[] = { "remove.cleared_synced", "remove.dir_synced" };

	for (int i = 0; i < 2; i++) {
		remove_begin();
		g_point = points[i];
		g_fired = 0;
		ntfsmac_journal_synchook = fail_sync;
		REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_ERR_IO);
		ntfsmac_journal_synchook = NULL;
		REQUIRE(g_fired == 1 && stored_none() && jt_count_names(g_cleared, is_tombstone) == 1);
		REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_ERR_NOT_FOUND);
		end();
	}

	if (is_root("a removal that fails before or at its rename"))
		return;
	remove_begin();
	g_point = "remove.checked";
	g_fired = 0;
	ntfsmac_journal_testhook = lock_dir_hook;
	REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_ERR_IO);
	ntfsmac_journal_testhook = NULL;
	REQUIRE(chmod(g_jdir, 0700) == 0);
	REQUIRE(g_fired == 1 && stored_is(entry_new()) && jt_count_names(g_cleared, is_tombstone) == 0);
	/* the look at the name in cleared/ */
	REQUIRE(chmod(g_cleared, 0) == 0);
	REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_ERR_IO);
	REQUIRE(chmod(g_cleared, 0700) == 0);
	REQUIRE(stored_is(entry_new()) && jt_count_names(g_cleared, is_tombstone) == 0);
	REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_OK);
	REQUIRE(stored_none() && jt_count_names(g_cleared, is_tombstone) == 1);
	end();
}

/* 32 old names in cleared/, the oldest one a directory (it cannot be unlinked) or a file. */
static void prune_begin(bool oldest_is_dir)
{
	char name[NTFSMAC_JOURNAL_TOMBNAME_SIZE], p[PATH_MAX_T];

	remove_begin();
	for (int i = 0; i < NTFSMAC_JOURNAL_MAX_TOMBSTONES; i++) {
		REQUIRE(ntfsmac_journal_format_tombstone(name, sizeof(name), 1000u + (uint64_t)i, T_OLD + i) == 0);
		jt_path(p, sizeof(p), g_cleared, name, NULL);
		if (i == 0 && oldest_is_dir)
			REQUIRE(mkdir(p, 0700) == 0);
		else
			jt_write_file(p, "old", 3, 0600);
	}
	g_warnings = 0;
	g_fired = 0;
	g_warning[0] = '\0';
}

/*
 * U-JRN-ERR-05: the retention rule fails after the removal: OK, because the entry is in cleared/
 * and synced, and one warning. Too many names may stay; the next removal takes them.
 */
static void test_failed_prune(void)
{
	struct rlimit old;
	ntfsmac_journal_status st;

	prune_begin(true);
	REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_OK);
	REQUIRE(g_warnings == 1 && strstr(g_warning, "cannot prune tombstone 00000000000003E8-") != NULL);
	REQUIRE(stored_none() && jt_count_names(g_cleared, is_tombstone) == NTFSMAC_JOURNAL_MAX_TOMBSTONES + 1);
	end();

	prune_begin(false);
	g_point = "remove.prune_synced";
	ntfsmac_journal_synchook = fail_sync;
	REQUIRE_ST(remove_run(), NTFSMAC_JOURNAL_OK);
	REQUIRE(g_fired == 1 && g_warnings == 1 && strstr(g_warning, "after pruning failed") != NULL);
	REQUIRE(stored_none() && jt_count_names(g_cleared, is_tombstone) == NTFSMAC_JOURNAL_MAX_TOMBSTONES);
	end();

	prune_begin(false);
	g_point = "remove.dir_synced";
	g_fd = next_fd();
	REQUIRE(getrlimit(RLIMIT_NOFILE, &old) == 0);
	ntfsmac_journal_testhook = no_fd_hook;
	st = remove_run();
	ntfsmac_journal_testhook = NULL;
	REQUIRE(setrlimit(RLIMIT_NOFILE, &old) == 0);
	REQUIRE_ST(st, NTFSMAC_JOURNAL_OK);
	REQUIRE(g_fired == 1 && g_warnings == 1 && strstr(g_warning, "cannot list cleared/") != NULL);
	REQUIRE(stored_none() && jt_count_names(g_cleared, is_tombstone) == NTFSMAC_JOURNAL_MAX_TOMBSTONES + 1);
	end();
}

int main(void)
{
	ntfsmac_log_set_sink(log_sink, NULL);
	for (int update = 0; update < 2; update++) {
		test_failed_write(update);
		test_failed_write_sync(update);
		test_failed_close_and_rename(update);
	}
	test_failed_remove();
	test_failed_prune();
	printf("journal.errors: all passed\n");
	return 0;
}
