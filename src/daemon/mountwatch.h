/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_MOUNTWATCH_H
#define NTFSMAC_DAEMON_MOUNTWATCH_H

/*
 * Mount-table watcher (T-M4-08, answer to T-M4-06 review finding H1, residual risk R-07).
 *
 * A hijacked worker runs as the console user and may ask macFUSE to mount a second file system
 * on any directory that user owns (I-SBX-09 shows it on macOS 27.2). The sandbox cannot stop
 * that. The daemon therefore looks at the mount table (getfsstat(MNT_NOWAIT): the kernel's
 * cached table, no call into any file system) on every mount-table notification and, while there is
 * something to watch (ntfsmac_mw_timer_needed), on a slow poll, and acts on this rule:
 *
 *   A FUSE mount that is owned by the uid of a live worker, that is not the recorded mount of
 *   a volume of the daemon (live, being torn down, or kept because its mount outlived the
 *   teardown), and that was not already there before that uid's first worker was started, is a
 *   stray mount.
 *
 * The daemon's own mount is known by identity, not by path (T-M7-31): once the worker's mount
 * appeared, the volume records its f_fsid (and owner). A FUSE row at a volume's mount point is
 * that volume's only if its f_fsid is the recorded one; every other row at the path is judged
 * like any other mount, so a second mount stacked on /Volumes/<leaf> is stray. While no f_fsid is
 * recorded yet (the attach window), a row at the mount point is the volume's only if it is the
 * only FUSE row at that path. The source name (f_mntfromname) cannot tell the mounts apart: under
 * macFUSE FSKit it is a /dev/diskN node that macFUSE makes, not a word of the worker's arguments,
 * and a mount made by another libfuse program of the same user had the same type, owner and
 * source name (I-SBX-09, macOS 27.2, macFUSE 5.5.0). The attach window itself is closed by the
 * attach (main.c, section 6 of ARCHITECTURE.md): nothing may be mounted at the mount point when
 * the worker is spawned, and the mount wait takes only one new FUSE row of the worker's uid once
 * the worker's own `S` record has been read. `S` is no proof of the worker's own mount: the real
 * worker writes it also when a foreign mount holds the path (I-SBX-09 (b3)), so a mount made after
 * the spawn's last look stays a residual race (ARCHITECTURE.md section 6, rule 5).
 *
 * The decision is a pure function over lists (ntfsmac_mw_decide), tested on every host. What
 * the daemon does about a stray mount is in main.c: kill every live worker of that uid with
 * ntfsmac_child_kill_group(), force-unmount the stray mount with ntfsmac_mw_force_unmount()
 * (a child process, a time bound, no path inside the mount touched), mark each affected
 * session failed in the journal, notify the user, and run ntfsmac_child_device_check() before
 * the volume is reported detached. A worker whose start failed is judged by the same rule
 * (T-M7-78, ntfsmac_mw_stray_action): its stray mounts are unmounted when the mount wait ends.
 *
 * Known limit: a macFUSE mount that the same user makes by hand (sshfs, for example) while an
 * NTFS volume is mounted looks the same and is treated as stray, because the table does not say
 * which process made it. Mounts that exist before a worker of that user is started are never
 * touched (the baseline is taken before the worker is marked live); the daemon logs every action.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "internal.h"
#include "mounts.h"   /* the reader of the table and the macFUSE type names */
#include "unreaped.h" /* the bounded child, and the list of unreaped children that it fills */

#ifdef __cplusplus
extern "C" {
#endif

#define NTFSMAC_MW_PATH_MAX 1024u /* MNAMELEN of f_mntonname on macOS */
#define NTFSMAC_MW_MOUNT_POINT_MAX 128u /* same as ntfsmac_mountpoint.path */

/* One row of the mount table, reduced to what the rule needs. */
typedef struct ntfsmac_mw_mount {
	char path[NTFSMAC_MW_PATH_MAX]; /* f_mntonname */
	uid_t owner;                    /* f_owner: the user that made the mount */
	bool fuse;                      /* f_fstypename is a macFUSE type */
	uint64_t id;                    /* f_fsid: names this mount, not its path */
	char from[NTFSMAC_JOURNAL_MOUNT_FROM_MAX + 1]; /* f_mntfromname; "" if longer or not printable */
} ntfsmac_mw_mount;

/* One volume that the daemon knows a mount point for. */
typedef struct ntfsmac_mw_worker {
	uid_t uid;                                  /* the user the worker runs as */
	char mount_point[NTFSMAC_MW_MOUNT_POINT_MAX]; /* /Volumes/<leaf>, "" if none yet */
	bool live;                                  /* the worker process is running */
	bool has_id;                                /* the worker's mount appeared and `id` is its f_fsid */
	uint64_t id;                                /* T-M7-31: the recorded mount of the volume */
} ntfsmac_mw_worker;

/*
 * Pure decision. For `mounts[0..n_mounts)`, `workers[0..n_workers)` and the ids of mounts that
 * were there before (`baseline[0..n_baseline)`, may be NULL with 0). A FUSE row whose path is a
 * worker's mount point is that volume's own when the worker has a recorded id equal to the row's
 * f_fsid, or, with no id recorded, when it is the only FUSE row of `mounts` at that path; any
 * other row at the path is judged as stray or not like every other row (T-M7-31):
 *   stray[i]  set to true for each mount i that is a stray mount, false for the others
 *   kill[j]   set to true for each live worker j whose uid owns a stray mount, false for the
 *             others (a dead worker is never marked)
 * The two arrays must have n_mounts and n_workers elements. Returns the number of stray mounts.
 * A NULL array that is needed, more than 65536 mounts, or more than 4096 workers or baseline ids, marks nothing and returns 0 (the caller
 * has nothing safe to act on). The strings are compared as given: the function does not touch
 * any path.
 */
size_t ntfsmac_mw_decide(const ntfsmac_mw_mount *mounts, size_t n_mounts,
			 const ntfsmac_mw_worker *workers, size_t n_workers,
			 const uint64_t *baseline, size_t n_baseline,
			 bool *stray, bool *kill);

/*
 * The table is read in full up to NTFSMAC_MW_LIST_ROWS_MAX rows (ntfsmac_mw_list), and then filtered down to the
 * rows the rule can use (ntfsmac_mw_filter): FUSE mounts whose owner is the uid of a worker of the
 * daemon (or of the user whose baseline is being taken), plus the FUSE mounts named in the
 * baseline. The bound NTFSMAC_MW_RELEVANT_MAX is per uid of that list: mounts of other users or of
 * other file system types never count against a user's limit, and a user over it fails closed
 * for that user alone (T-M7-10).
 */
#define NTFSMAC_MW_RELEVANT_MAX 4096u
#define NTFSMAC_MW_BASELINE_MAX 256u

/*
 * Keep, in place and in order, the rows of `m[0..n)` that the rule needs: FUSE mounts whose owner
 * is the uid of one of `workers[0..n_workers)` or is `extra_uid` (-1: none), and FUSE mounts whose
 * id is in `baseline[0..n_baseline)` (so that the baseline can be pruned). Returns the number of
 * rows kept; the rows after it are left in an unspecified state. Pure.
 */
size_t ntfsmac_mw_filter(ntfsmac_mw_mount *m, size_t n, const ntfsmac_mw_worker *workers,
			 size_t n_workers, long extra_uid, const uint64_t *baseline, size_t n_baseline);

/*
 * T-M7-145: take the mounts of earlier sessions out of `m[0..n)`, in place and in order, before the table is
 * judged. Such a row is the recorded mount of one of `e[0..*n_e)` by the test of the restart reconciliation
 * (ntfsmac_reconcile_mount_matches(): name, owner, f_fsid and source), and not the recorded mount of one of
 * `workers` (path and id). It came back after its unmount, no worker serves it, and it says nothing about the
 * workers that run now: it is not stray, and it does not enter the baseline. With `prune`, an entry without
 * such a row leaves the list, which updates `*n_e`. Returns the number of rows left. Pure.
 */
size_t ntfsmac_mw_drop_returned(ntfsmac_mw_mount *m, size_t n, const ntfsmac_mw_worker *workers, size_t n_workers,
				ntfsmac_journal_entry *e, size_t *n_e, bool prune);

/*
 * T-M7-145: a row at the mount point of a volume whose worker cannot have made it. True when it stops the live
 * workers of its owner: a FUSE mount, but not one of an earlier session that came back (`e[0..n_e)`, the same list
 * and the same test as above). Pure.
 */
bool ntfsmac_mw_foreign_stops(const ntfsmac_mw_mount *row, const ntfsmac_journal_entry *e, size_t n_e);

/*
 * T-M7-145: how long that list is kept. A look for the mounts that came back is made NTFSMAC_MW_BACK_S after the
 * first look of the restart. An unmount that did not end well is `open`: macOS can still be busy with it, and the
 * mount can leave the table now and come back in the next minute. Then another look follows, NTFSMAC_MW_BACK_S
 * later, at most NTFSMAC_MW_BACK_LOOKS in all. After the last look an entry leaves the list when its mount is not
 * in the table, but not before NTFSMAC_MW_BACK_S have passed since the last unmount that stayed open. Zero is the
 * initial state. Pure; the times are those of ntfsmac_mono_ms().
 */
#define NTFSMAC_MW_BACK_S 90u
#define NTFSMAC_MW_BACK_LOOKS 3u
typedef struct ntfsmac_mw_back {
	unsigned looks;     /* the looks that are done */
	bool last;          /* no other look follows */
	uint64_t keep_ms;   /* keep every entry until then */
} ntfsmac_mw_back;
/* A forced unmount of such a mount did not answer OK or was not made, or a look could not read the table. */
void ntfsmac_mw_back_open(ntfsmac_mw_back *b, uint64_t now_ms);
/* A look is done: true when another one must follow. */
bool ntfsmac_mw_back_look_done(ntfsmac_mw_back *b, uint64_t now_ms);
/* `prune` of ntfsmac_mw_drop_returned(). */
bool ntfsmac_mw_back_prune(const ntfsmac_mw_back *b, uint64_t now_ms);

/*
 * State of the watcher between checks: the baseline (ids of FUSE mounts that were there before the
 * first worker of their user was started) and the run of failed reads. Zero is the initial state.
 */
#define NTFSMAC_MW_FAIL_CHECKS 3u    /* failed checks in a row before live workers are stopped */
#define NTFSMAC_MW_FAIL_MIN_MS 4000u /* and the first of them at least this long ago (2 polls) */

typedef struct ntfsmac_mw_watch {
	uint64_t base[NTFSMAC_MW_BASELINE_MAX];
	size_t nbase;
	unsigned fail_streak;   /* checks in a row whose table could not be judged */
	uint64_t fail_since_ms; /* monotonic time of the first of them */
} ntfsmac_mw_watch;

/* What ntfsmac_mw_step() is given: the outcome of ntfsmac_mw_list(). */
typedef enum ntfsmac_mw_read {
	NTFSMAC_MW_READ_FAILED = 0,  /* getfsstat() failed (E_IO): tolerated while it is short */
	NTFSMAC_MW_READ_OK = 1,      /* m[0..n_mounts) is the table */
	NTFSMAC_MW_READ_TOO_BIG = 2  /* more than NTFSMAC_MW_LIST_ROWS_MAX rows (E_RANGE): fail closed */
} ntfsmac_mw_read;

typedef struct ntfsmac_mw_step_out {
	bool judged;    /* the table was read and judged: stray[] and kill[] are the rule's */
	bool stop_all;  /* not judged and fail closed for every user: the table was larger than
			 * NTFSMAC_MW_LIST_ROWS_MAX (`too_big`, at once), or it could not be read for
			 * NTFSMAC_MW_FAIL_CHECKS checks over NTFSMAC_MW_FAIL_MIN_MS; kill[] marks every
			 * live worker */
	bool too_big;   /* the table had more than NTFSMAC_MW_LIST_ROWS_MAX rows */
	bool base_full; /* the baseline had no room for a mount of `uid_to_baseline` */
	bool base_overflow;     /* `uid_to_baseline` has more than NTFSMAC_MW_RELEVANT_MAX FUSE mounts */
	unsigned overflow_uids; /* uids over NTFSMAC_MW_RELEVANT_MAX: their live workers are in kill[] */
	size_t kept;    /* rows judged: stray[] covers m[0..kept) */
	size_t nstray;  /* stray mounts plus workers marked for an overflow or a lasting failure */
} ntfsmac_mw_step_out;

/*
 * One check of the table, without any I/O. `rd` NTFSMAC_MW_READ_FAILED: the table could not be
 * read (ntfsmac_mw_list gave E_IO); then `m` is not looked at. A failed read changes nothing but
 * the run of failures: the baseline is not pruned, no stray mount is reported, and a worker is
 * marked in kill[] only once the failure has persisted (`stop_all`); the tolerance is for read
 * failures only. NTFSMAC_MW_READ_TOO_BIG (ntfsmac_mw_list gave E_RANGE), or NTFSMAC_MW_READ_OK
 * with more than NTFSMAC_MW_LIST_ROWS_MAX rows: the table cannot be judged and that fails closed
 * at once: every live worker is marked in kill[] (`stop_all`, `too_big`), `m` is not looked at,
 * the baseline and the run of failures are left as they are, and false is returned (no attach).
 * Otherwise `m[0..n_mounts)` is the table; it is filtered in place (ntfsmac_mw_filter), the
 * baseline is pruned to the ids still in it, and a uid with more than NTFSMAC_MW_RELEVANT_MAX FUSE
 * mounts fails closed at once for itself alone: its live workers are marked in kill[] and its rows
 * are not judged. The rest is decided (ntfsmac_mw_decide), and with `uid_to_baseline` >= 0 every
 * FUSE mount of that user that is neither stray, nor a volume of the daemon, nor known is added to
 * the baseline. A row at a worker's mount point is never added (T-M7-31): it is the volume's own
 * mount by the test of ntfsmac_mw_decide(), or it is judged at every check. `stray` must have `n_mounts` elements (only the first `out->kept` are meaningful)
 * and `kill` `n_workers`. Returns true when the check was judged, `uid_to_baseline` did not
 * overflow and the baseline had room: the caller may start a worker.
 */
bool ntfsmac_mw_step(ntfsmac_mw_watch *s, ntfsmac_mw_read rd, ntfsmac_mw_mount *m, size_t n_mounts,
		     const ntfsmac_mw_worker *workers, size_t n_workers, long uid_to_baseline,
		     uint64_t now_ms, bool *stray, bool *kill, ntfsmac_mw_step_out *out);

/*
 * Is the volume whose teardown asked for this check to be treated as if its worker made a stray
 * mount? Yes when the check was not judged (fail closed: the session is failed and the user told,
 * as for a table that cannot be read) or when its worker was marked in kill[].
 */
bool ntfsmac_mw_self_found(const ntfsmac_mw_step_out *out, bool self_killed);

/*
 * Did a check find a stray mount of `uid` (T-M7-89)? True when one of the rows m[0..n) that are marked in
 * `stray` is owned by it; `n` is `out->kept` of a judged check and 0 of any other. A worker is also stopped
 * when the check could not decide (no table, too many rows, too many mounts of its user, no memory). That is
 * no stray mount, and the log, the reason and the notice must not say so. Pure.
 */
bool ntfsmac_mw_stray_row(const ntfsmac_mw_mount *m, const bool *stray, size_t n, uid_t uid);

/* FUSE rows of `m[0..n)` whose mount point is `path` (T-M7-31). Pure. */
size_t ntfsmac_mw_fuse_rows_at(const ntfsmac_mw_mount *m, size_t n, const char *path);

/*
 * T-M7-31, section 4.1 step 8: the attach's look right before the worker is spawned. `rows` is the
 * number of rows of any type at the new mount point (-1: the table could not be read), `marked`
 * the workers on other volumes that own a FUSE row there and were stopped as for a stray mount.
 * NONE: the worker may be spawned. Otherwise the reason of the failed attach: SPAWN (no table),
 * STRAY_MOUNT (marked > 0), MOUNT_POINT (any other row). Pure.
 */
ntfsmac_vol_reason ntfsmac_mw_prespawn_reason(long rows, size_t marked);

/*
 * T-M7-62 (M7-F02): the last look before a worker is spawned, first start and retry alike. When the
 * daemon is stopping (`stopping`, read before the look) the answer is STOPPING and `check` is not
 * called: no worker is started after SIGTERM, and the session that is already open ends the clean
 * way (settle_unstarted). Otherwise the answer of `check` (the look at the mount point,
 * prespawn_check() in main.c); when that is NONE the stop is read once more after it, so that a stop
 * during the look is caught too. A NULL `stopping` or `check` fails closed (SPAWN). Pure apart from the
 * callbacks.
 */
ntfsmac_vol_reason ntfsmac_mw_spawn_gate(bool (*stopping)(void *ctx), ntfsmac_vol_reason (*check)(void *ctx),
					 void *ctx);

/*
 * T-M7-31: what the attach does with FUSE rows at the mount point when the mount wait ended without
 * the worker's mount (`st` E_IO: the worker ended; E_TIMEOUT: the 30 s ran out). `mount_known`: the
 * wait took a mount (never for these results today); `saw_s`: the worker wrote its S record;
 * `fuse_rows`: FUSE rows at the path now (before the forced unmount of the failed start);
 * `exit21`: the worker ended by itself with status 21 (ntfs-3g's NTFS_VOLUME_FUSE_ERROR: its
 * mount_fuse() failed, possibly after the mount request went through, so a late FSKit completion
 * can leave a dead row of its own; owner decision 2026-12-04: log only).
 */
typedef enum ntfsmac_mw_nos {
	NTFSMAC_MW_NOS_NONE = 0, /* settle as a failed start (nothing there, or the worker said it mounted) */
	NTFSMAC_MW_NOS_FOREIGN,  /* the worker ended without S and a FUSE mount is there: not the worker's,
				  * its owner's workers on other volumes are stopped as for a stray mount */
	NTFSMAC_MW_NOS_LOG,      /* the wait ran out without S and a FUSE mount is there: log it only; the
				  * worker's own mount may just be slow, so no other volume is stopped */
	NTFSMAC_MW_NOS_LOG_EXIT21 /* the worker ended with exit 21 without S and a FUSE mount is there:
				   * log it only; it may be the worker's own dead row */
} ntfsmac_mw_nos;
ntfsmac_mw_nos ntfsmac_mw_failed_start(ntfsmac_dmn_status st, bool mount_known, bool saw_s, size_t fuse_rows,
				       bool exit21);

/*
 * T-M7-78: what the daemon does about the stray mounts of a volume's worker, by the state `s` and the
 * failure reason `reason` of the volume at that moment; `npaths` stray mounts are known by path (0:
 * the look at the table could not be judged, so there is nothing to unmount). Used by stray_run()
 * and by the clean-up of a failed start (main.c).
 *   Mounted, Unmounting: the volume is torn down with the kill first; the teardown unmounts the
 *     paths, sets the reason and tells the user.
 *   Failed: the start failed, or the watcher's request waited until it had failed. The paths are
 *     unmounted, and the reason becomes STRAY_MOUNT with its notice, unless it is that already.
 *   Gone: the disk went before the watcher's request had its turn: the paths are unmounted.
 *   Any other state, or no path in Failed and Gone: nothing (the reason of a failed start stays).
 * Pure.
 */
typedef struct ntfsmac_mw_stray_act {
	bool teardown; /* tear the volume down; the other fields are then false */
	bool unmount;  /* unmount the paths, as the worker's user */
	bool refail;   /* the volume's reason becomes NTFSMAC_VREASON_STRAY_MOUNT */
	bool notice;   /* tell the user (NTFSMAC_NOTIFY_STRAY_MOUNT) */
} ntfsmac_mw_stray_act;
ntfsmac_mw_stray_act ntfsmac_mw_stray_action(ntfsmac_vol_state s, ntfsmac_vol_reason reason, size_t npaths);

/*
 * T-M7-78: may the mount at `path` be unmounted now, for the stray mounts of `uid` that a look found
 * (`paths[i]` with the f_fsid `ids[i]`, 0 <= i < n_known)? Asked right before every such unmount, with
 * a table read just then (`rd` and `m[0..n)`). The unmount goes by path and takes the mount on top, so
 * the path alone is not enough: the user's own mount can be below the stray one, and is at the path
 * when the stray one is gone already.
 *   UNMOUNT     one of the known stray mounts of `path` is listed there, and no other mount of any file system
 *               type is (T-M7-145). Two known ones can be stacked at one path, and each unmount takes the upper
 *               one. `own` is the f_fsid of the own mount of the volume that is being taken down when `path` is
 *               its mount point (else NULL): that mount goes too, so it may be there.
 *   NOT_ALONE   a known one is there and another mount too. The unmount takes the upper one, and nothing says
 *               for certain which one that is: not the order of the table, and not statfs(), because the worker
 *               has ended, and its mount answers every call with ENXIO (docs/spikes/M3-mmap.md, point 6).
 *   GONE        none is: what is at the path now, if anything, is not the daemon's to unmount.
 *   UNREADABLE  the table was not read, so nobody knows what is there: nothing is unmounted.
 * Pure.
 */
typedef enum ntfsmac_mw_stray_um {
	NTFSMAC_MW_SU_UNMOUNT = 0,
	NTFSMAC_MW_SU_GONE,
	NTFSMAC_MW_SU_UNREADABLE,
	NTFSMAC_MW_SU_NOT_ALONE
} ntfsmac_mw_stray_um;
ntfsmac_mw_stray_um ntfsmac_mw_stray_unmount_ok(ntfsmac_mw_read rd, const ntfsmac_mw_mount *m, size_t n, uid_t uid,
						const char *path, const char (*paths)[NTFSMAC_MW_PATH_MAX],
						const uint64_t *ids, size_t n_known, const uint64_t *own);

/*
 * T-M7-145: may the mount of an earlier session (`uid`, `id`) at `path` be unmounted by force now? Asked right
 * before, with a table read just then (`rd` and `m[0..n)`). The unmount goes by path and takes the mount on top, so
 * every row at the path counts, of any file system type: a disk image that the user mounted over it must not go.
 *   UNMOUNT     it is the only mount at the path, and no volume of this daemon has the path (`vol_has_path`).
 *   GONE        it is not there (any more).
 *   NOT_ALONE   another mount is at the path too.
 *   VOLUME      it is alone, but the path is that of a volume of this daemon.
 *   UNREADABLE  the table was not read, so nobody knows what is there.
 * Pure.
 */
typedef enum ntfsmac_mw_old_um {
	NTFSMAC_MW_OLD_UNMOUNT = 0,
	NTFSMAC_MW_OLD_GONE,
	NTFSMAC_MW_OLD_NOT_ALONE,
	NTFSMAC_MW_OLD_VOLUME,
	NTFSMAC_MW_OLD_UNREADABLE
} ntfsmac_mw_old_um;
ntfsmac_mw_old_um ntfsmac_mw_old_unmount_ok(ntfsmac_mw_read rd, const ntfsmac_mw_mount *m, size_t n, const char *path,
					    uid_t uid, uint64_t id, bool vol_has_path);
/* Why it is left alone, for the log. */
const char *ntfsmac_mw_old_um_text(ntfsmac_mw_old_um r);

/*
 * T-M7-31: the mount table right after the mount wait took the worker's mount (`id`, owned by
 * `uid`) at `path`. OK: exactly one FUSE row there and it is that one (`*hit` its index). STRAY:
 * FUSE rows there, but not exactly that one alone (a mount stacked on it, or another in its place).
 * GONE: no FUSE row there (the worker's mount vanished, for example a crash in FUSE init): a failed
 * start, not a stray mount. Pure.
 */
typedef enum ntfsmac_mw_identity {
	NTFSMAC_MW_ID_OK = 0,
	NTFSMAC_MW_ID_STRAY,
	NTFSMAC_MW_ID_GONE
} ntfsmac_mw_identity;
ntfsmac_mw_identity ntfsmac_mw_identity_at(const ntfsmac_mw_mount *m, size_t n, const char *path, uid_t uid,
					   uint64_t id, size_t *hit);

/*
 * T-M7-92: what gives the watcher's timer (the safety net behind the mount events) something to do. Without any
 * of these the timer is off, and the daemon of a Mac without an NTFS disk is not woken 43,200 times a day.
 */
typedef struct ntfsmac_mw_timer_in {
	bool live;     /* a worker is live: only then can a mount be stray */
	bool kept;     /* a mount point outlived its teardown: is its mount still in the table? (T-M7-138) */
	bool unreaped; /* the list of unreaped children is not empty: the check reaps it (T-M7-33) */
	bool recheck;  /* a volume waits to look at its device again: for the end of such a child, or for the time of
			* the next look after one without an answer (T-M7-149) */
} ntfsmac_mw_timer_in;

/* Must the timer run? The rule is the same when the system gives no mount events. NULL: it must. */
bool ntfsmac_mw_timer_needed(const ntfsmac_mw_timer_in *in);

/*
 * Platform lister: the rows of ntfsmac_mounts_read() (mounts.h), reduced, in a new array that the
 * caller frees with free(). Its statuses are those of the reader: E_IO for a table that could not be
 * read, E_RANGE for one with too many rows (the caller fails closed), E_NOTIMPL off macOS. Mounts
 * whose path is longer than the field are skipped.
 */
ntfsmac_dmn_status ntfsmac_mw_list(ntfsmac_mw_mount **out, size_t *n);

/*
 * ntfsmac_mountpoint_remove() of `mp` in a child process with a time bound (T-M7-138). While macOS is
 * still busy with an unmount, the mount is already out of the table, but every call that looks up
 * its directory waits in the kernel until that unmount ends, also after the worker was killed. A
 * thread of the daemon that waits there cannot be stopped, and the daemon cannot exit. Same statuses
 * as ntfsmac_mountpoint_remove(), and E_TIMEOUT: no answer (none in time, or the child could not be
 * started), so the directory may still be there. `mp` is only read; its descriptor is not used. With
 * `stop` the call also ends, with E_TIMEOUT, as soon as that function says true (for a long bound).
 */
ntfsmac_dmn_status ntfsmac_mw_remove_mountpoint(const ntfsmac_mountpoint *mp, unsigned timeout_ms, bool (*stop)(void));

/*
 * The same for the names that ntfsmac_mountpoint_create() would try for this label, before it is called: OK
 * or E_BUSY (all names are taken) mean that the names answer. E_TIMEOUT: no answer, so the create would
 * wait too. Nothing is made. `parent` is NULL for /Volumes (tests give another directory).
 */
ntfsmac_dmn_status ntfsmac_mw_probe_mountpoint(const char *parent, const char *label, size_t label_len,
					       uint64_t serial, unsigned timeout_ms, bool (*stop)(void));

/*
 * T-M7-179: does an unmount that this daemon or an earlier one has started still run for `path`? A forced unmount can stay in the kernel for about a minute after its child got SIGKILL, with the mount
 * out of the table and the name of its directory free again. Until it ends, macOS refuses a new mount at the same
 * path (the worker then ends with status 0 and no mount), and only there. The child carries the path in the name
 * of its thread, so that a daemon that was started again finds the one of the earlier daemon. False when the
 * processes cannot be listed, and off macOS. Upper and lower case of ASCII letters count as the same, as they do in
 * /Volumes. The unmount of a stray mount (ntfsmac_mw_unmount_as_user()) has no such name and is not found.
 */
bool ntfsmac_mw_unmount_runs(const char *path);

/* What the bounded child reported, for the daemon log. */
typedef struct ntfsmac_mw_um_info {
	int child_code; /* exit code of the child, -1 when it did not exit (timeout, error) */
	int err;        /* errno of the failing unmount(2) when it was not EBUSY, else 0 */
	unsigned ms;    /* duration of the unmount call alone, without the search for `*busy_pid` */
} ntfsmac_mw_um_info;

/*
 * unmount(2) of a mount point that the daemon made itself (/Volumes/<leaf>, a root-owned
 * parent), in a child with a time bound, so that a worker that blocks the call cannot stall the
 * daemon. The child runs ntfsmac_unmount_run(): retried on EBUSY `retries` times (at most
 * NTFSMAC_UNMOUNT_RETRIES_MAX), with its statuses OK, E_STATE (not a mount point), E_DENIED,
 * E_BUSY (`*busy_pid` names a holder) and E_IO, and E_TIMEOUT when the call did not return in
 * `timeout_ms` (the child is killed; the unmount may still complete later). The path is only handed
 * to unmount(2); nothing inside the mount is stat-ed, opened or read. A holder is searched for only
 * after E_BUSY and only when `busy_pid` is not NULL: the search goes through every process of the
 * system, so a caller that does not use the pid passes NULL. `info` may be NULL. Every unmount of
 * the daemon goes through this call or one of the next two, so that a stopped or hijacked worker
 * cannot block a volume's queue (T-M4-08 review item 4).
 */
ntfsmac_dmn_status ntfsmac_mw_unmount_bounded_ex(const char *path, bool force, unsigned retries,
						 unsigned timeout_ms, pid_t *busy_pid,
						 ntfsmac_mw_um_info *info);

/* The same with MNT_FORCE and no retry, for a mount that must go: the clean-up and the reconciliation. */
ntfsmac_dmn_status ntfsmac_mw_force_unmount(const char *path, unsigned timeout_ms);

/*
 * MNT_FORCE unmount of a path that the USER controls (a stray mount of a hijacked worker), made
 * by a child that first becomes `uid`/`gid` (never root). The kernel lets a user unmount only a
 * mount that the user owns (f_owner), so a path that the user swaps for a symbolic link between
 * the table and the call cannot make root unmount another file system (T-M4-08 review item 3;
 * XNU has no unmount by fsid: MNT_BYFSID does not exist in its sys/mount.h). E_INVAL for uid 0.
 * E_DENIED also when the drop failed.
 */
ntfsmac_dmn_status ntfsmac_mw_unmount_as_user(const char *path, uid_t uid, gid_t gid, unsigned timeout_ms);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_MOUNTWATCH_H */
