/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `doctor` checks (docs/ARCHITECTURE.md section 3.4 `doctor` row, section 8.4
 * and the macFUSE row of the failure table in section 5): the facts of setup_facts.c (macFUSE and other
 * NTFS drivers), then what only the daemon knows: journal entries, the last notification, the last
 * restart and Full Disk Access.
 *
 * Each check reports one or more findings with a fixed code. The CLI maps
 * codes to text. No finding carries a disk-derived string.
 *
 * File system access is limited to the two directories and the library path in
 * ntfsmac_doctor_env, so tests use temporary directories. All checks only read.
 */
#include "internal.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <sys/stat.h>
#include <unistd.h>

static int emit(ntfsmac_doctor_cb cb, void *ctx, ntfsmac_doctor_code code, bool ok, long value)
{
	ntfsmac_doctor_finding f;

	f.code = (int)code;
	f.ok = ok;
	f.value = value;
	return cb != NULL ? cb(&f, ctx) : 0;
}

typedef struct entry_count {
	const ntfsmac_doctor_env *env;
	unsigned long n;
} entry_count;

/* The entry of a session that is mounted read/write now was not left open (T-M7-150). */
static int count_entry(const ntfsmac_journal_entry *e, void *ctx)
{
	entry_count *c = ctx;

	if (e->state != NTFSMAC_JOURNAL_STATE_OPEN || c->env->in_use == NULL ||
	    !c->env->in_use(c->env->in_use_ctx, e))
		c->n++;
	return 0;
}

static int count_tomb(uint64_t serial, int64_t when, void *ctx)
{
	(void)serial;
	(void)when;
	(*(unsigned long *)ctx)++;
	return 0;
}

static int check_journal(const ntfsmac_doctor_env *env, const char *dir, ntfsmac_doctor_cb cb,
			 void *ctx)
{
	struct stat st;
	ntfsmac_journal *j = NULL;
	entry_count entries = {env, 0};
	unsigned long tombs = 0;
	unsigned skipped = 0;
	ntfsmac_journal_list_info info;
	size_t soft = env->journal_soft_max != 0 ? env->journal_soft_max : NTFSMAC_JOURNAL_SOFT_MAX;

	/* A missing directory is an empty journal, not an unreadable one. */
	if (lstat(dir, &st) != 0) {
		if (errno != ENOENT)
			return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, true, 0) ||
		       emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, true, 0) ||
		       emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, 0);
	}
	/*
	 * Doctor runs on the control thread, not on the journal queue: it must not
	 * remove the temporary file of a write in progress or create cleared/ (T-M7-42).
	 */
	if (ntfsmac_journal_open_ro(dir, &j) != NTFSMAC_JOURNAL_OK)
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
	/* A journal with more entries than one listing holds is not "unreadable" (T-M7-15). */
	if (ntfsmac_journal_list_ex(j, env->journal_list_max, count_entry, &entries, &info) !=
		    NTFSMAC_JOURNAL_OK ||
	    ntfsmac_journal_list_tombstones(j, count_tomb, &tombs) != NTFSMAC_JOURNAL_OK) {
		ntfsmac_journal_close(j);
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
	}
	skipped = info.skipped;
	ntfsmac_journal_close(j);
	if (emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, entries.n == 0, (long)entries.n) ||
	    emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, skipped == 0, (long)skipped) ||
	    emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, (long)tombs))
		return 1;
	if (info.unlisted != 0 || info.found >= soft)
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_LARGE, false,
			    info.found > (size_t)LONG_MAX ? LONG_MAX : (long)info.found);
	return 0;
}

/* The last banner (T-M7-06): never sent is "unknown" (ok), not a failure. */
static int check_notify(ntfsmac_doctor_cb cb, void *ctx)
{
	ntfsmac_banner_outcome o = ntfsmac_banner_last();
	ntfsmac_doctor_finding f = ntfsmac_banner_finding(&o);

	return emit(cb, ctx, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, f.ok, f.value);
}

/*
 * #9, owner decision 2026-11-26: writable mounts that the last restart left mounted because they
 * have a journal entry's name and are no entry's recorded mount. A count only: no path.
 */
static int check_left_mounted(ntfsmac_doctor_cb cb, void *ctx)
{
	size_t n = ntfsmac_reconcile_left_mounted();

	return emit(cb, ctx, NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, n == 0, (long)n);
}

/*
 * T-M7-43: the last restart could not check every journal entry against the live mounts (the
 * journal or the mount table could not be read, or entries were skipped), so a mount it should
 * have counted may be missing from RECONCILE_LEFT_MOUNTED.
 */
static int check_reconcile_incomplete(ntfsmac_doctor_cb cb, void *ctx)
{
	size_t skipped = 0;
	bool inc = ntfsmac_reconcile_incomplete(&skipped);

	return emit(cb, ctx, NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, !inc,
		    !inc ? 0 : skipped > (size_t)LONG_MAX ? LONG_MAX : (long)skipped);
}

/* ---- T-M7-162: may the daemon read the devices of external disks? ---- */

static atomic_bool g_disk_refused;

void ntfsmac_disk_access_note(bool refused)
{
	atomic_store(&g_disk_refused, refused);
}

/*
 * 0, or the errno of an open of a file that macOS gives only to a program with Full Disk Access, whoever
 * runs it. Nothing is read from it.
 */
static int access_probe(void)
{
	int fd = open("/Library/Application Support/com.apple.TCC/TCC.db", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

static int check_disk_access(const ntfsmac_doctor_env *env, ntfsmac_doctor_cb cb, void *ctx)
{
	int e = env->access_fn != NULL ? env->access_fn() : access_probe();
	ntfsmac_disk_access a = e == 0 ? NTFSMAC_ACCESS_OK : e == EPERM ? NTFSMAC_ACCESS_MISSING
									 : NTFSMAC_ACCESS_UNKNOWN;

	if (atomic_load(&g_disk_refused)) /* a fact about a disk counts more than the sign */
		a = NTFSMAC_ACCESS_REFUSED;
	return emit(cb, ctx, NTFSMAC_DOCTOR_DISK_ACCESS, a == NTFSMAC_ACCESS_OK || a == NTFSMAC_ACCESS_UNKNOWN,
		    (long)a);
}

ntfsmac_dmn_status ntfsmac_doctor_run_env(const ntfsmac_doctor_env *env, ntfsmac_doctor_cb cb,
					  void *ctx)
{
	static const ntfsmac_doctor_env defaults = {NULL, NULL, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	const char *journal_dir;

	if (cb == NULL)
		return NTFSMAC_DMN_E_INVAL;
	if (env == NULL)
		env = &defaults;
	journal_dir = env->journal_dir != NULL ? env->journal_dir : NTFSMAC_JOURNAL_DEFAULT_DIR;

	if (ntfsmac_doctor_run_setup(env, cb, ctx) ||
	    check_journal(env, journal_dir, cb, ctx) || check_notify(cb, ctx) ||
	    check_left_mounted(cb, ctx) || check_reconcile_incomplete(cb, ctx) ||
	    check_disk_access(env, cb, ctx))
		return NTFSMAC_DMN_OK; /* the callback stopped the run */
	return NTFSMAC_DMN_OK;
}
