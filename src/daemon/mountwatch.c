/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Mount-table watcher: the decision, the platform lister and the bounded forced unmount
 * (T-M4-08, T-M4-06 review H1). See mountwatch.h for the rule. Plain POSIX plus the mount
 * table (mounts.c) on macOS; no Disk Arbitration, no CoreFoundation.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "mountpoint_impl.h"
#include "mountwatch.h"
#include "unmount_impl.h"

#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif

#define MW_COUNT_MAX 4096u /* workers and baseline ids the decision takes */
/*
 * The largest mount table that is read. Each row costs one struct statfs (about 2 KiB) while it is
 * read, so this keeps the buffer near 140 MiB at most. A larger table cannot be judged: it is not
 * a read failure but fails closed at once (every live worker is stopped, no attach, the teardown's
 * last look counts it as found). The trade-off: a user able to push the whole table over 65536
 * rows stops every session; the alternative, a window in which no stray mount is seen, is worse.
 * The decision takes as many rows as this.
 */
#define MW_LIST_ROWS_MAX ((size_t)NTFSMAC_MW_LIST_ROWS_MAX)

#if defined(__APPLE__)
_Static_assert(sizeof(fsid_t) == sizeof(uint64_t), "f_fsid is one 64-bit identifier");
#endif

/* ------------------------------------------------------------------ */
/* The decision                                                        */
/* ------------------------------------------------------------------ */

static bool in_baseline(const uint64_t *baseline, size_t n, uint64_t id)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (baseline[i] == id)
			return true;
	return false;
}

/* FUSE rows of m[0..n) whose path is `path`. */
static size_t fuse_rows_at(const ntfsmac_mw_mount *m, size_t n, const char *path)
{
	size_t i, c = 0;

	for (i = 0; i < n; i++)
		c += m[i].fuse && strcmp(m[i].path, path) == 0;
	return c;
}

/*
 * T-M7-31: is the FUSE row m[i] the recorded mount of a volume of the daemon? `*at_mp` is set when
 * its path is the mount point of some worker, own or not. By identity: the recorded f_fsid; with
 * none recorded yet (the attach window), only the one FUSE row at the path. Both strings end in a
 * NUL: the mount point is shorter than its field.
 */
static bool own_row(const ntfsmac_mw_mount *m, size_t n, size_t i, const ntfsmac_mw_worker *workers,
		    size_t n_workers, bool *at_mp)
{
	size_t j;
	bool own = false;

	*at_mp = false;
	for (j = 0; j < n_workers; j++) {
		if (workers[j].mount_point[0] == '\0' ||
		    strncmp(workers[j].mount_point, m[i].path, NTFSMAC_MW_MOUNT_POINT_MAX) != 0)
			continue;
		*at_mp = true;
		if (workers[j].has_id ? workers[j].id == m[i].id : fuse_rows_at(m, n, m[i].path) == 1)
			own = true;
	}
	return own;
}

static bool uid_wanted(uid_t uid, const ntfsmac_mw_worker *workers, size_t n_workers, long extra_uid)
{
	size_t j;

	if (extra_uid >= 0 && (long)uid == extra_uid)
		return true;
	for (j = 0; j < n_workers; j++)
		if (workers[j].uid == uid)
			return true;
	return false;
}

size_t ntfsmac_mw_filter(ntfsmac_mw_mount *m, size_t n, const ntfsmac_mw_worker *workers,
			 size_t n_workers, long extra_uid, const uint64_t *baseline, size_t n_baseline)
{
	size_t i, kept = 0;

	if (m == NULL || (n_workers > 0 && workers == NULL) || (n_baseline > 0 && baseline == NULL))
		return 0;
	for (i = 0; i < n; i++) {
		if (!m[i].fuse)
			continue;
		if (!uid_wanted(m[i].owner, workers, n_workers, extra_uid) &&
		    !in_baseline(baseline, n_baseline, m[i].id))
			continue;
		if (kept != i)
			m[kept] = m[i];
		kept++;
	}
	return kept;
}

/* Is `m` the recorded mount of the session of `e`, and not the recorded mount of a volume of this daemon? */
static bool returned_row(const ntfsmac_mw_mount *m, const ntfsmac_mw_worker *workers, size_t n_workers,
			 const ntfsmac_journal_entry *e)
{
	ntfsmac_live_mount lm;
	size_t j, len = strnlen(m->path, sizeof m->path);

	if (!m->fuse || m->id != e->mount_fsid || len >= sizeof lm.mount_point)
		return false;
	for (j = 0; j < n_workers; j++)
		if (workers[j].has_id && workers[j].id == m->id && strcmp(workers[j].mount_point, m->path) == 0)
			return false;
	memset(&lm, 0, sizeof lm);
	memcpy(lm.mount_point, m->path, len);
	lm.owner = m->owner;
	lm.fsid = m->id;
	memcpy(lm.from, m->from, sizeof lm.from);
	return ntfsmac_reconcile_mount_matches(e, &lm);
}

size_t ntfsmac_mw_drop_returned(ntfsmac_mw_mount *m, size_t n, const ntfsmac_mw_worker *workers, size_t n_workers,
				ntfsmac_journal_entry *e, size_t *n_e, bool prune)
{
	size_t i, k, kept = 0;

	if ((n > 0 && m == NULL) || e == NULL || n_e == NULL || (n_workers > 0 && workers == NULL))
		return n;
	if (prune) { /* before the rows go */
		size_t left = 0;

		for (k = 0; k < *n_e; k++) {
			for (i = 0; i < n && !returned_row(&m[i], workers, n_workers, &e[k]); i++)
				;
			if (i < n)
				e[left++] = e[k];
		}
		*n_e = left;
	}
	for (i = 0; i < n; i++) {
		for (k = 0; k < *n_e && !returned_row(&m[i], workers, n_workers, &e[k]); k++)
			;
		if (k < *n_e)
			continue;
		if (kept != i)
			m[kept] = m[i];
		kept++;
	}
	return kept;
}

bool ntfsmac_mw_foreign_stops(const ntfsmac_mw_mount *row, const ntfsmac_journal_entry *e, size_t n_e)
{
	size_t k;

	for (k = 0; k < n_e; k++)
		if (returned_row(row, NULL, 0, &e[k]))
			return false;
	return row->fuse;
}

void ntfsmac_mw_back_open(ntfsmac_mw_back *b, uint64_t now_ms)
{
	b->keep_ms = now_ms + (uint64_t)NTFSMAC_MW_BACK_S * 1000u;
}

bool ntfsmac_mw_back_look_done(ntfsmac_mw_back *b, uint64_t now_ms)
{
	b->looks++;
	b->last = now_ms >= b->keep_ms || b->looks >= NTFSMAC_MW_BACK_LOOKS;
	return !b->last;
}

bool ntfsmac_mw_back_prune(const ntfsmac_mw_back *b, uint64_t now_ms)
{
	return b->last && now_ms >= b->keep_ms;
}

size_t ntfsmac_mw_fuse_rows_at(const ntfsmac_mw_mount *m, size_t n, const char *path)
{
	return m == NULL || path == NULL ? 0 : fuse_rows_at(m, n, path);
}

ntfsmac_vol_reason ntfsmac_mw_prespawn_reason(long rows, size_t marked)
{
	if (rows == 0)
		return NTFSMAC_VREASON_NONE;
	if (rows < 0)
		return NTFSMAC_VREASON_SPAWN;
	return marked > 0 ? NTFSMAC_VREASON_STRAY_MOUNT : NTFSMAC_VREASON_MOUNT_POINT;
}

ntfsmac_vol_reason ntfsmac_mw_spawn_gate(bool (*stopping)(void *ctx), ntfsmac_vol_reason (*check)(void *ctx),
					 void *ctx)
{
	ntfsmac_vol_reason r;

	if (stopping == NULL || check == NULL)
		return NTFSMAC_VREASON_SPAWN; /* an internal fault: no spawn, and not reported as a stop */
	if (stopping(ctx))
		return NTFSMAC_VREASON_STOPPING;
	r = check(ctx);
	if (r == NTFSMAC_VREASON_NONE && stopping(ctx))
		return NTFSMAC_VREASON_STOPPING; /* the stop began during the look */
	return r;
}

ntfsmac_mw_nos ntfsmac_mw_failed_start(ntfsmac_dmn_status st, bool mount_known, bool saw_s, size_t fuse_rows,
				       bool exit21)
{
	if (mount_known || saw_s || fuse_rows == 0)
		return NTFSMAC_MW_NOS_NONE;
	if (st == NTFSMAC_DMN_E_IO)
		return exit21 ? NTFSMAC_MW_NOS_LOG_EXIT21 : NTFSMAC_MW_NOS_FOREIGN;
	if (st == NTFSMAC_DMN_E_TIMEOUT)
		return NTFSMAC_MW_NOS_LOG;
	return NTFSMAC_MW_NOS_NONE;
}

ntfsmac_mw_stray_act ntfsmac_mw_stray_action(ntfsmac_vol_state s, ntfsmac_vol_reason reason, size_t npaths)
{
	ntfsmac_mw_stray_act a = { false, false, false, false };

	switch (s) {
	case NTFSMAC_VOL_MOUNTED:
	case NTFSMAC_VOL_UNMOUNTING:
		a.teardown = true;
		break;
	case NTFSMAC_VOL_FAILED:
		a.unmount = npaths > 0;
		/* STRAY_MOUNT already: the look before this one told the user */
		a.refail = a.notice = npaths > 0 && reason != NTFSMAC_VREASON_STRAY_MOUNT;
		break;
	case NTFSMAC_VOL_GONE:
		a.unmount = npaths > 0; /* no disk: no reason to change, and the record has no label any more */
		break;
	default:
		break;
	}
	return a;
}

ntfsmac_mw_stray_um ntfsmac_mw_stray_unmount_ok(ntfsmac_mw_read rd, const ntfsmac_mw_mount *m, size_t n, uid_t uid,
						const char *path, const char (*paths)[NTFSMAC_MW_PATH_MAX],
						const uint64_t *ids, size_t n_known, const uint64_t *own)
{
	size_t i, k;
	bool known = false, other = false;

	if (rd != NTFSMAC_MW_READ_OK)
		return NTFSMAC_MW_SU_UNREADABLE;
	for (i = 0; i < n; i++) {
		bool fuse = m[i].fuse && m[i].owner == uid, stray = false;

		if (strcmp(m[i].path, path) != 0)
			continue;
		for (k = 0; k < n_known && !stray; k++)
			stray = fuse && m[i].id == ids[k] && strcmp(paths[k], path) == 0;
		known = known || stray;
		other = other || !(stray || (fuse && own != NULL && m[i].id == *own));
	}
	if (known)
		return other ? NTFSMAC_MW_SU_NOT_ALONE : NTFSMAC_MW_SU_UNMOUNT;
	return NTFSMAC_MW_SU_GONE;
}

ntfsmac_mw_old_um ntfsmac_mw_old_unmount_ok(ntfsmac_mw_read rd, const ntfsmac_mw_mount *m, size_t n, const char *path,
					    uid_t uid, uint64_t id, bool vol_has_path)
{
	size_t i, rows = 0;
	bool there = false;

	if (rd != NTFSMAC_MW_READ_OK)
		return NTFSMAC_MW_OLD_UNREADABLE;
	for (i = 0; i < n; i++) {
		if (strcmp(m[i].path, path) != 0)
			continue;
		rows++;
		there = there || (m[i].fuse && m[i].owner == uid && m[i].id == id);
	}
	if (!there)
		return NTFSMAC_MW_OLD_GONE;
	if (rows != 1)
		return NTFSMAC_MW_OLD_NOT_ALONE;
	return vol_has_path ? NTFSMAC_MW_OLD_VOLUME : NTFSMAC_MW_OLD_UNMOUNT;
}

const char *ntfsmac_mw_old_um_text(ntfsmac_mw_old_um r)
{
	switch (r) {
	case NTFSMAC_MW_OLD_UNMOUNT:
		return "it can be unmounted";
	case NTFSMAC_MW_OLD_GONE:
		return "it is not in the mount table any more";
	case NTFSMAC_MW_OLD_NOT_ALONE:
		return "another mount is at its path too";
	case NTFSMAC_MW_OLD_VOLUME:
		return "its path is the mount point of a volume of this daemon";
	case NTFSMAC_MW_OLD_UNREADABLE:
	default:
		return "the mount table cannot be read";
	}
}

ntfsmac_mw_identity ntfsmac_mw_identity_at(const ntfsmac_mw_mount *m, size_t n, const char *path, uid_t uid,
					   uint64_t id, size_t *hit)
{
	size_t i, found = 0, mine = 0;

	if (m == NULL || path == NULL)
		return NTFSMAC_MW_ID_GONE;
	for (i = 0; i < n; i++)
		if (m[i].fuse && strcmp(m[i].path, path) == 0) {
			found++;
			if (m[i].owner == uid && m[i].id == id) {
				mine++;
				if (hit != NULL)
					*hit = i;
			}
		}
	if (found == 0)
		return NTFSMAC_MW_ID_GONE;
	return found == 1 && mine == 1 ? NTFSMAC_MW_ID_OK : NTFSMAC_MW_ID_STRAY;
}

uint64_t ntfsmac_mw_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

bool ntfsmac_mw_timer_needed(const ntfsmac_mw_timer_in *in)
{
	return in == NULL || in->live || in->kept || in->unreaped || in->recheck;
}

static void prune_baseline(ntfsmac_mw_watch *s, const ntfsmac_mw_mount *m, size_t n)
{
	size_t i, j, keep = 0;

	for (i = 0; i < s->nbase; i++) {
		for (j = 0; j < n; j++)
			if (m[j].id == s->base[i])
				break;
		if (j < n)
			s->base[keep++] = s->base[i];
	}
	s->nbase = keep;
}

/* Rows of FUSE mounts owned by `uid` among m[0..n). */
static size_t rows_of(const ntfsmac_mw_mount *m, size_t n, uid_t uid)
{
	size_t i, c = 0;

	for (i = 0; i < n; i++)
		c += m[i].fuse && m[i].owner == uid;
	return c;
}

/*
 * A uid with more than NTFSMAC_MW_RELEVANT_MAX FUSE mounts cannot be judged, and that is fail closed
 * at once and for that uid alone (T-M7-10 review): every live worker of the uid is marked in kill[],
 * its rows leave the list (they are not judged), and an attach of that uid is refused. Workers of
 * other users are judged as usual, so one user's flood never stops another user's session. Returns
 * the number of rows left.
 */
static size_t drop_overflow(ntfsmac_mw_mount *m, size_t n, const ntfsmac_mw_worker *workers,
			    size_t n_workers, long uid_to_baseline, bool *kill,
			    ntfsmac_mw_step_out *out)
{
	size_t j, k, i, kept;

	for (j = 0; j <= n_workers; j++) {
		uid_t u;
		bool seen = false;

		if (j == n_workers) {
			if (uid_to_baseline < 0)
				break;
			u = (uid_t)uid_to_baseline;
		} else {
			u = workers[j].uid;
		}
		for (k = 0; k < j && k < n_workers; k++)
			if (workers[k].uid == u)
				seen = true;
		if (seen || rows_of(m, n, u) <= NTFSMAC_MW_RELEVANT_MAX)
			continue;
		out->overflow_uids++;
		if (uid_to_baseline >= 0 && (long)u == uid_to_baseline)
			out->base_overflow = true;
		for (k = 0; k < n_workers; k++)
			if (workers[k].uid == u && workers[k].live && !kill[k]) {
				kill[k] = true;
				out->nstray++;
			}
		for (i = 0, kept = 0; i < n; i++) {
			if (m[i].fuse && m[i].owner == u)
				continue;
			if (kept != i)
				m[kept] = m[i];
			kept++;
		}
		n = kept;
	}
	return n;
}

bool ntfsmac_mw_step(ntfsmac_mw_watch *s, ntfsmac_mw_read rd, ntfsmac_mw_mount *m, size_t n_mounts,
		     const ntfsmac_mw_worker *workers, size_t n_workers, long uid_to_baseline,
		     uint64_t now_ms, bool *stray, bool *kill, ntfsmac_mw_step_out *out)
{
	size_t i, j, kept = 0;
	bool *kd;

	memset(out, 0, sizeof *out);
	if (rd == NTFSMAC_MW_READ_OK && n_mounts > MW_LIST_ROWS_MAX)
		rd = NTFSMAC_MW_READ_TOO_BIG; /* also judged by size here: every check judges or counts */
	if (s == NULL || n_workers > MW_COUNT_MAX || (n_workers > 0 && (workers == NULL || kill == NULL)) ||
	    (rd == NTFSMAC_MW_READ_OK && n_mounts > 0 && (m == NULL || stray == NULL)))
		return false;
	for (j = 0; j < n_workers; j++)
		kill[j] = false;
	if (rd == NTFSMAC_MW_READ_TOO_BIG) {
		/* Larger than the table that is read: nothing can be judged, and that is no transient
		 * read failure. Fail closed at once for every user; baseline and failure run unchanged. */
		out->too_big = true;
		out->stop_all = true;
		for (j = 0; j < n_workers; j++)
			if (workers[j].live) {
				kill[j] = true;
				out->nstray++;
			}
		return false;
	}
	if (rd != NTFSMAC_MW_READ_OK) {
		/* The table could not be read. One failure stops no worker; a failure that lasts does. The
		 * tolerance is for read failures only: a table that was read is judged at once. */
		if (s->fail_streak == 0)
			s->fail_since_ms = now_ms;
		if (s->fail_streak < UINT_MAX)
			s->fail_streak++;
		out->stop_all = s->fail_streak >= NTFSMAC_MW_FAIL_CHECKS &&
				now_ms - s->fail_since_ms >= NTFSMAC_MW_FAIL_MIN_MS;
		for (j = 0; out->stop_all && j < n_workers; j++)
			if (workers[j].live) {
				kill[j] = true;
				out->nstray++;
			}
		return false;
	}
	s->fail_streak = 0;
	s->fail_since_ms = 0;
	out->judged = true;
	kept = ntfsmac_mw_filter(m, n_mounts, workers, n_workers, uid_to_baseline, s->base, s->nbase);
	/* the baseline keeps every id still in the table, also those of a uid that overflows below */
	prune_baseline(s, m, kept);
	kept = drop_overflow(m, kept, workers, n_workers, uid_to_baseline, kill, out);
	out->kept = kept;
	kd = calloc(n_workers > 0 ? n_workers : 1, sizeof *kd);
	if (kd == NULL) {
		/* no memory to judge with: every live worker is stopped, as for a lasting failure */
		out->judged = false;
		out->stop_all = true;
		for (j = 0; j < n_workers; j++)
			if (workers[j].live && !kill[j]) {
				kill[j] = true;
				out->nstray++;
			}
		return false;
	}
	out->nstray += ntfsmac_mw_decide(m, kept, workers, n_workers, s->base, s->nbase, stray, kd);
	for (j = 0; j < n_workers; j++)
		kill[j] = kill[j] || kd[j];
	free(kd);
	if (out->base_overflow)
		return false;
	if (uid_to_baseline < 0)
		return true;
	for (i = 0; i < kept; i++) {
		bool at_mp = false;

		if (!m[i].fuse || stray[i] || (long)m[i].owner != uid_to_baseline)
			continue;
		/* T-M7-31: a row at a volume's mount point is own (by identity) or judged, never known */
		(void)own_row(m, kept, i, workers, n_workers, &at_mp);
		if (at_mp || in_baseline(s->base, s->nbase, m[i].id))
			continue;
		if (s->nbase >= NTFSMAC_MW_BASELINE_MAX) {
			out->base_full = true;
			return false;
		}
		s->base[s->nbase++] = m[i].id;
	}
	return true;
}

bool ntfsmac_mw_self_found(const ntfsmac_mw_step_out *out, bool self_killed)
{
	return out == NULL || !out->judged || self_killed;
}

bool ntfsmac_mw_stray_row(const ntfsmac_mw_mount *m, const bool *stray, size_t n, uid_t uid)
{
	size_t i;

	for (i = 0; i < n; i++)
		if (stray[i] && m[i].owner == uid)
			return true;
	return false;
}

size_t ntfsmac_mw_decide(const ntfsmac_mw_mount *mounts, size_t n_mounts,
			 const ntfsmac_mw_worker *workers, size_t n_workers,
			 const uint64_t *baseline, size_t n_baseline,
			 bool *stray, bool *kill)
{
	size_t i, j, count = 0;

	if (n_mounts > MW_LIST_ROWS_MAX || n_workers > MW_COUNT_MAX || n_baseline > MW_COUNT_MAX)
		return 0;
	if ((n_mounts > 0 && (mounts == NULL || stray == NULL)) ||
	    (n_workers > 0 && (workers == NULL || kill == NULL)) ||
	    (n_baseline > 0 && baseline == NULL))
		return 0;
	for (i = 0; i < n_mounts; i++)
		stray[i] = false;
	for (j = 0; j < n_workers; j++)
		kill[j] = false;

	for (i = 0; i < n_mounts; i++) {
		bool owner_live = false, at_mp;

		if (!mounts[i].fuse)
			continue;
		for (j = 0; j < n_workers; j++)
			if (workers[j].live && workers[j].uid == mounts[i].owner)
				owner_live = true;
		if (!owner_live || own_row(mounts, n_mounts, i, workers, n_workers, &at_mp) ||
		    in_baseline(baseline, n_baseline, mounts[i].id))
			continue;
		stray[i] = true;
		count++;
		for (j = 0; j < n_workers; j++)
			if (workers[j].live && workers[j].uid == mounts[i].owner)
				kill[j] = true;
	}
	return count;
}

/* ------------------------------------------------------------------ */
/* Platform lister                                                     */
/* ------------------------------------------------------------------ */

#if defined(__APPLE__)

ntfsmac_dmn_status ntfsmac_mw_list(ntfsmac_mw_mount **out, size_t *n)
{
	struct statfs *fs = NULL;
	ntfsmac_mw_mount *v;
	int got = 0, i;
	size_t used = 0;
	ntfsmac_dmn_status st;

	if (out == NULL || n == NULL)
		return NTFSMAC_DMN_E_INVAL;
	*out = NULL;
	*n = 0;
	st = ntfsmac_mounts_read(&fs, &got);
	if (st != NTFSMAC_DMN_OK)
		return st;
	v = calloc(got > 0 ? (size_t)got : 1, sizeof *v);
	if (v == NULL) {
		free(fs);
		return NTFSMAC_DMN_E_IO;
	}
	for (i = 0; i < got; i++) {
		size_t len = strnlen(fs[i].f_mntonname, sizeof fs[i].f_mntonname);

		if (len == 0 || len >= sizeof v[used].path)
			continue;
		memcpy(v[used].path, fs[i].f_mntonname, len);
		v[used].path[len] = '\0';
		v[used].owner = fs[i].f_owner;
		v[used].fuse = ntfsmac_mw_fstype_is_fuse(fs[i].f_fstypename);
		memcpy(&v[used].id, &fs[i].f_fsid, sizeof v[used].id);
		ntfsmac_mount_from_copy(v[used].from, sizeof v[used].from, fs[i].f_mntfromname,
					sizeof fs[i].f_mntfromname);
		used++;
	}
	free(fs);
	if (used == 0) {
		free(v);
		return NTFSMAC_DMN_OK;
	}
	*out = v;
	*n = used;
	return NTFSMAC_DMN_OK;
}

#else /* !__APPLE__ */

ntfsmac_dmn_status ntfsmac_mw_list(ntfsmac_mw_mount **out, size_t *n)
{
	if (out != NULL)
		*out = NULL;
	if (n != NULL)
		*n = 0;
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif

/* ------------------------------------------------------------------ */
/* Bounded child                                                       */
/* ------------------------------------------------------------------ */

static void mw_sleep_ms(unsigned ms)
{
	struct timespec ts;

	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

static uint64_t mw_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/*
 * Wait for `pid` until `deadline` (ms, monotonic) or, with `stop`, until that says true. 1: reaped, `*st`
 * set. 0: still running.
 */
static int wait_until(pid_t pid, uint64_t deadline, int *st, bool (*stop)(void))
{
	for (;;) {
		pid_t r = waitpid(pid, st, WNOHANG);

		if (r == pid)
			return 1;
		if (r < 0 && errno != EINTR)
			return 1; /* not our child (any more): nothing to wait for */
		if (mw_now_ms() >= deadline || (stop != NULL && stop()))
			return 0;
		mw_sleep_ms(10);
	}
}

/*
 * In the child, after fork(). The daemon has threads, and the child holds a copy of every
 * descriptor of the daemon (O_CLOEXEC only acts at exec, and the child never execs): a session's
 * block device descriptor in it keeps the disk busy for as long as the child lives, for example
 * in a forced unmount that blocks. Closing is only close(2), which is async-signal-safe; the
 * limit `max` (the descriptor table size) is read by the parent before the fork.
 * Descriptors 0..2 stay.
 */
static void close_inherited_fds(int max)
{
	int fd;

	for (fd = 3; fd < max; fd++)
		(void)close(fd);
}

/* As ntfsmac_mw_run_bounded(), and `*code` is the exit code of the child (fn's value, 0..255). */
static ntfsmac_dmn_status run_bounded_code(int (*fn)(void *), void *arg, unsigned timeout_ms, bool (*stop)(void),
					   int *code)
{
	pid_t pid;
	int st = 0;
	long openmax;

	*code = -1;
	if (fn == NULL)
		return NTFSMAC_DMN_E_INVAL;
	(void)ntfsmac_mw_reap_pending();
	openmax = sysconf(_SC_OPEN_MAX);
	if (openmax < 256 || openmax > 1048576)
		openmax = openmax < 256 ? 256 : 1048576;
	pid = fork();
	if (pid < 0)
		return NTFSMAC_DMN_E_IO;
	if (pid == 0) {
		/* Own group, so that nothing else the daemon does can signal it by mistake. */
		(void)setpgid(0, 0);
		close_inherited_fds((int)openmax);
		_exit(fn(arg) & 0xff);
	}
	if (wait_until(pid, mw_now_ms() + timeout_ms, &st, stop)) {
		if (!WIFEXITED(st))
			return NTFSMAC_DMN_E_IO;
		*code = WEXITSTATUS(st);
		return NTFSMAC_DMN_OK;
	}
	(void)kill(pid, SIGKILL);
	if (!wait_until(pid, mw_now_ms() + 1000u, &st, NULL))
		ntfsmac_mw_track_unreaped(pid);
	return NTFSMAC_DMN_E_TIMEOUT;
}

ntfsmac_dmn_status ntfsmac_mw_run_bounded(int (*fn)(void *), void *arg, unsigned timeout_ms)
{
	int code;
	ntfsmac_dmn_status st = run_bounded_code(fn, arg, timeout_ms, NULL, &code);

	if (st != NTFSMAC_DMN_OK)
		return st;
	return code == 0 ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_IO;
}

/* In the child: only open, fstatat, unlinkat and close. The status is the exit code. */
static int do_remove_mountpoint(void *arg)
{
	ntfsmac_mountpoint mp = *(const ntfsmac_mountpoint *)arg;

	mp.dirfd = -1; /* closed in the child, like every descriptor of the daemon */
	return (int)ntfsmac_mountpoint_remove(&mp);
}

ntfsmac_dmn_status ntfsmac_mw_remove_mountpoint(const ntfsmac_mountpoint *mp, unsigned timeout_ms, bool (*stop)(void))
{
	ntfsmac_mountpoint copy;
	ntfsmac_dmn_status st;
	int code;

	if (mp == NULL)
		return NTFSMAC_DMN_E_INVAL;
	copy = *mp;
	st = run_bounded_code(do_remove_mountpoint, &copy, timeout_ms, stop, &code);
	return st == NTFSMAC_DMN_OK ? (ntfsmac_dmn_status)code : NTFSMAC_DMN_E_TIMEOUT;
}

typedef struct probe_args {
	const char *parent, *label;
	size_t label_len;
	uint64_t serial;
} probe_args;

/* In the child: the sanitiser (no system calls), open, fstatat and close. */
static int do_probe_mountpoint(void *arg)
{
	const probe_args *a = arg;

	return (int)ntfsmac_mountpoint_probe_in(a->parent, a->label, a->label_len, a->serial);
}

ntfsmac_dmn_status ntfsmac_mw_probe_mountpoint(const char *parent, const char *label, size_t label_len,
					       uint64_t serial, unsigned timeout_ms, bool (*stop)(void))
{
	probe_args a = { parent != NULL ? parent : NTFSMAC_VOLUMES_DIR, label, label_len, serial };
	int code;

	if (run_bounded_code(do_probe_mountpoint, &a, timeout_ms, stop, &code) != NTFSMAC_DMN_OK)
		return NTFSMAC_DMN_E_TIMEOUT;
	return (ntfsmac_dmn_status)code;
}

/* ------------------------------------------------------------------ */
/* Unmount with a bound, and the unmount of a path the user controls   */
/* ------------------------------------------------------------------ */

typedef struct um_arg {
	const char *path;
	ntfsmac_unmount_opts opts;
	bool drop;
	uid_t uid;
	gid_t gid;
} um_arg;

/* The exit codes of the child, which the daemon log prints (ntfsmac_mw_um_info). */
enum { UM_OK = 0, UM_BUSY = 12, UM_IO = 13, UM_NODROP = 14,
       UM_ERRNO = 128 /* UM_ERRNO + errno: any other failure of unmount(2); errno is below 128 */ };

/* The unmount(2) of the child, and the search for a holder in the daemon. Tests replace them. */
#if defined(NTFSMAC_TEST_SEAMS)
static const ntfsmac_unmount_hooks *g_um_hooks = &ntfsmac_unmount_system_hooks;

void ntfsmac_mw_set_unmount_hooks(const ntfsmac_unmount_hooks *hooks)
{
	g_um_hooks = hooks != NULL ? hooks : &ntfsmac_unmount_system_hooks;
}
#else
static const ntfsmac_unmount_hooks *const g_um_hooks = &ntfsmac_unmount_system_hooks;
#endif

/* In the child. Only unmount(2), nanosleep and the credential calls: no allocation, no search for a holder. */
static int do_unmount(void *p)
{
#if defined(__APPLE__)
	const um_arg *a = p;
	ntfsmac_unmount_hooks h = *g_um_hooks;

	if (a->drop && ntfsmac_spawn_drop_privileges(a->uid, a->gid) != 0)
		return UM_NODROP;
	h.find_busy = NULL; /* the daemon searches, after the child has ended */
	switch (ntfsmac_unmount_run(a->path, &a->opts, NULL, &h)) {
	case NTFSMAC_DMN_OK:
		return UM_OK;
	case NTFSMAC_DMN_E_BUSY:
		return UM_BUSY;
	case NTFSMAC_DMN_E_INVAL: /* the path was refused: no call was made, so there is no errno */
		return UM_IO;
	default:
		return UM_ERRNO + (errno & 0x7f); /* the real errno reaches the log; um_map() classifies it */
	}
#else
	(void)p;
	return UM_IO;
#endif
}

static ntfsmac_dmn_status um_map(ntfsmac_dmn_status st, int code)
{
	if (st != NTFSMAC_DMN_OK)
		return st;
	if (code >= UM_ERRNO) {
		switch (code - UM_ERRNO) {
		case EINVAL:
		case ENOENT:
			return NTFSMAC_DMN_E_STATE;
		case EPERM:
		case EACCES:
			return NTFSMAC_DMN_E_DENIED;
		default:
			return NTFSMAC_DMN_E_IO;
		}
	}
	switch (code) {
	case UM_OK:
		return NTFSMAC_DMN_OK;
	case UM_NODROP:
		return NTFSMAC_DMN_E_DENIED;
	case UM_BUSY:
		return NTFSMAC_DMN_E_BUSY;
	default:
		return NTFSMAC_DMN_E_IO;
	}
}

ntfsmac_dmn_status ntfsmac_mw_unmount_bounded_ex(const char *path, bool force, unsigned retries,
						 unsigned timeout_ms, pid_t *busy_pid,
						 ntfsmac_mw_um_info *info)
{
	um_arg a;
	int code = -1;
	ntfsmac_dmn_status st, rs;
	uint64_t t0 = mw_now_ms();

	if (busy_pid != NULL)
		*busy_pid = 0;
	if (info != NULL)
		memset(info, 0, sizeof *info);
	if (path == NULL || path[0] != '/' || strlen(path) >= NTFSMAC_MW_PATH_MAX)
		return NTFSMAC_DMN_E_INVAL;
	memset(&a, 0, sizeof a);
	a.path = path;
	a.opts.force = force;
	a.opts.retries = retries;
	rs = run_bounded_code(do_unmount, &a, timeout_ms, NULL, &code);
	st = um_map(rs, code);
	if (info != NULL) {
		info->child_code = rs == NTFSMAC_DMN_OK ? code : -1;
		info->err = rs == NTFSMAC_DMN_OK && code >= UM_ERRNO ? code - UM_ERRNO : 0;
		info->ms = (unsigned)(mw_now_ms() - t0); /* before the search: the unmount call alone */
	}
	if (st == NTFSMAC_DMN_E_BUSY && busy_pid != NULL && g_um_hooks->find_busy != NULL)
		*busy_pid = g_um_hooks->find_busy(g_um_hooks->ctx, path);
	return st;
}

ntfsmac_dmn_status ntfsmac_mw_force_unmount(const char *path, unsigned timeout_ms)
{
	return ntfsmac_mw_unmount_bounded_ex(path, true, 0, timeout_ms, NULL, NULL);
}

ntfsmac_dmn_status ntfsmac_mw_unmount_as_user(const char *path, uid_t uid, gid_t gid, unsigned timeout_ms)
{
	um_arg a;
	int code;

	if (path == NULL || path[0] != '/' || strlen(path) >= NTFSMAC_MW_PATH_MAX || uid == 0)
		return NTFSMAC_DMN_E_INVAL;
	memset(&a, 0, sizeof a);
	a.path = path;
	a.opts.force = true;
	a.opts.any_path = true;
	a.drop = true;
	a.uid = uid;
	a.gid = gid;
	return um_map(run_bounded_code(do_unmount, &a, timeout_ms, NULL, &code), code);
}
