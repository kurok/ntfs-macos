/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `ntfsmacd`, the root daemon (T-M4-08). It wires the modules of T-M4-00 to T-M4-07, T-M4-13 and
 * T-M4-14 together: Disk Arbitration (da.c), the probe, volmark and worker (spawn.c), the
 * session lifecycle and journal (session.c), the Unix control socket (ctl.c), the privileged XPC
 * service (ctl_xpc.c), notifications (notify.c) and the mount-table watcher (mountwatch.c).
 * docs/ARCHITECTURE.md sections 3 to 5 and 7 are the specification; this file adds no rule of
 * its own except where it says so.
 *
 * Threads and queues:
 *   - the Disk Arbitration queue (da.c) runs the callbacks below. They are short: they record
 *     the fact, dissent where the attach flow needs it inside the callback (section 4.1 step 3),
 *     and hand the work to the volume's queue.
 *   - one serial queue per volume (BSD name) runs the state machine of section 5: attach (steps 4
 *     to 9), supervision of the worker (a 250 ms timer on the same queue), unmount and teardown
 *     (section 4.5).
 *   - one serial journal queue runs ntfsmac_session_decide(), _begin(), _end(),
 *     _note_write_error() and the privileged requests (journal_clear, repair), so that every
 *     creation and removal of a journal entry for one serial is on one queue (T-M4-14
 *     requirement; the entry removals are compare-and-remove besides).
 *   - the control socket and the XPC listener have threads of their own; list and status read the
 *     registry under one short mutex and never wait for a volume queue.
 *   - the mount-table watcher (H1 of the T-M4-06 review) has a queue of its own: a kqueue VFS event
 *     wakes it, and a 2 s timer while there is something to watch (T-M7-92).
 *   - SIGTERM runs on_term() on the main queue: ntfsmac_daemon_stop_order() (stop_order.c,
 *     T-M7-28) sets g_stopping, stops the listeners, settles the volumes and only then stops Disk
 *     Arbitration (da_close) and closes the journal. The Disk Arbitration object is used only
 *     through da_hold(), so no queue uses it once it is freed.
 *
 * The registry mutex g_mu is never held across a slow call, a queue hop or a system call that can
 * block.
 */
#include "../common/posix.h"

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <libproc.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/event.h>
#include <sys/proc_info.h>
#include <sys/stat.h>
#include <sys/sysctl.h>
#include <sys/wait.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>

#include "../common/mono.h"
#include "attach_rules.h"
#include "console.h"
#include "ctl_priv.h"
#include "helper.h"
#include "mountwatch.h"
#include "qbounded.h"
#include "ntfsmac/ctl_proto.h"
#include "ntfsmac/log.h"
#include "ntfsmac/time_limits.h"
#include "report.h"
#include "sanitize.h"
#include "spawn_config.h"
#include "da_guard.h"
#include "eject.h"
#include "stop_order.h"

#define MAX_VOLS 64u
#define MOUNT_WAIT_S 30u
#define TICK_MS 250u
#define REAP_WAIT_MS 5000u
#define FORCE_UNMOUNT_MS 10000u
#define PLAIN_UNMOUNT_MS 6000u /* a plain unmount with its EBUSY retries */
#define INDEXER_WAIT_MS 60000u /* `ntfsmac unmount` refused only because Spotlight or Quick Look holds files: ask again this long (wall clock) */
#define INDEXER_STEP_MS 2000u  /* between two tries; each try is its own job on the volume's queue */
#define UNMOUNT_VERIFY_POLLS 10u   /* after an OK or "not a mount" answer: wait up to 10 x 100 ms for the mount to go */
#define UNMOUNT_VERIFY_STEP_MS 100u
#define KEEP_RETRY_S 10u   /* a mount left after a teardown: another forced unmount this often (T-M7-27) */
#define MP_REMOVE_MS 2000u /* the removal of a mount point directory, or a look at its name, in a child (T-M7-138) */
#define MP_BUSY_WAIT_MS 60000u /* an attach waits this long for such a name while macOS is busy with an unmount */
#define KEEP_RETRY_MAX 6u  /* and at most this many times; then at the next attach or disk-gone */
#define UNMOUNTING_STUCK_MS 30000u /* a volume Unmounting for longer, with its mount present, goes back to Mounted */
#define DA_SEEN_WAIT_MS 5000u  /* after a worker exit: wait for Disk Arbitration's unmount report */
#define SHUTDOWN_WAIT_MS 50000u /* all volumes at SIGTERM; the plist's ExitTimeOut is 60 s */
#define DA_USERS_WAIT_MS 2000u  /* then for the calls into Disk Arbitration in flight (T-M7-28) */
#define EJECT_ANSWER_MS 30000u /* macOS answers the eject of a disk in this time, or the user is told that it did not */
#define JOURNAL_DRAIN_MS 2000u  /* then for the jobs still queued before the journal is closed */
#define REQUEST_WAIT_MS 3000u
#define STATUS_JOURNAL_WAIT_MS 1000u /* `status` waits this long for the journal queue (T-M7-14) */
#define MW_POLL_S 2u
#define MW_STRAY_PATHS_MAX 8u
#define JOURNAL_PARENT "/var/db/ntfs-macos"

/* ------------------------------------------------------------------ */
/* Options                                                             */
/* ------------------------------------------------------------------ */

/*
 * Only what narrows or locates. There is no option and no file that changes check 4 of ADR-019
 * (env.authz comes from ntfsmac_ctl_default_authz() alone), and nothing here turns a refusal of
 * the policy into a mount.
 */
static struct {
	bool automount_ro;       /* --automount-mode=ro: attaches are read-only (section 3.6) */
	bool automount_given;    /* --automount-mode= was given: the file of section 3.6 is not read */
#if defined(NTFSMAC_TEST_SEAMS)
	const char *socket_path; /* --socket PATH */
	const char *journal_dir; /* --journal-dir DIR */
	const char *child_log;   /* --child-log FILE: stderr of the probe, volmark and worker */
	bool marker_disabled;    /* --no-marker */
	bool has_console_uid;    /* --console-uid UID: when no one is logged in at the console */
	uid_t console_uid;
	const char *console_uid_file; /* --console-uid-file PATH: the console uid, read at every look
				       * and watched like /dev/console (T-M7-23); empty, missing or
				       * 0 is "no user" */
	const char *fail_fu_file; /* --fail-forced-unmount-file PATH: read at every forced unmount of a
				   * volume's mount point; when it holds that volume's BSD name, the
				   * forced unmount reports a failure and unmounts nothing (T-M7-27,
				   * I-DMN-30) */
	unsigned worker_delay_s;  /* --worker-mount-delay SECONDS (1..60): each worker's program starts
				   * this late, so its mount appears late (T-M7-43, I-DMN-15 c) */
	const char *stall_pu_file; /* --stall-plain-unmount-file PATH: read at every plain unmount of a
				    * volume's mount point; when it holds that volume's BSD name, a plain
				    * unmount that worked is reported as a time-out, as after heavy writes
				    * on macFUSE 5.5.0 (the mount is gone, the call did not answer in time;
				    * T-M7-60, I-DMN-34) */
	unsigned prespawn_delay_s; /* --prespawn-delay SECONDS (1..60): an attach whose session began
				    * waits this long before its last look and the worker's spawn
				    * (T-M7-62, I-DMN-35) */
	unsigned decided_delay_s; /* --decided-delay SECONDS (1..60): an attach whose session began waits
				   * this long before it applies DECIDED (M7-D03, I-DMN-36) */
	const char *fail_ml_file; /* --fail-mount-look-file PATH: read at every look of mount_look()
				   * and force_unmount_look(); when it holds that volume's BSD name, the
				   * look reports a mount table that cannot be read (-1); the mount-table
				   * watcher still reads the real table (T-M7-67, I-DMN-30b) */
#endif
} g_opt;

#if defined(NTFSMAC_TEST_SEAMS)
#define SOCKET_PATH (g_opt.socket_path != NULL ? g_opt.socket_path : NTFSMAC_CTL_SOCKET_PATH)
#define JOURNAL_DIR (g_opt.journal_dir != NULL ? g_opt.journal_dir : NTFSMAC_JOURNAL_DEFAULT_DIR)
#else
#define SOCKET_PATH NTFSMAC_CTL_SOCKET_PATH
#define JOURNAL_DIR NTFSMAC_JOURNAL_DEFAULT_DIR
#endif

/* ------------------------------------------------------------------ */
/* Globals                                                             */
/* ------------------------------------------------------------------ */

typedef struct vol vol;

struct vol {
	vol *next;
	char bsd[32];
	dispatch_queue_t q;

	/* Fields marked (m) are protected by g_mu; the rest belongs to the volume's queue. */
	ntfsmac_volume sm;                    /* (m) */
	char label[NTFSMAC_LABEL_PART_SIZE];  /* (m) sanitised */
	char mountpoint[128];                 /* (m) while a mount point exists */
	bool mnt_has_id;                      /* (m) the worker's mount appeared: `mnt_id` is its f_fsid */
	uint64_t mnt_id;                      /* (m) T-M7-31: the volume's own mount, for the watcher */
	bool mp_kept;                         /* (m) T-M7-27: the mount point outlived the teardown */
	bool mp_left_table;                   /* (m) T-M7-138: the mount of the kept `mp` was seen gone, but macOS can
					       * still be busy with its unmount: it can come back (own_mount_seen()) */
	uint64_t session_id;                  /* (m) 0 without an entry */
	ntfsmac_vol_mode session_mode;        /* (m) the mode of the begun session, NONE without one; set with
					       * `session_id` in jq_begin(), cleared with it when the
					       * session has ended (M7-D03) */
	char reason_token[32];                /* (m) why ro, or why Failed */
	ntfsmac_volrec rec;                   /* (m) this disk's last verdict (T-M7-16) */
	bool apple_mounted;                   /* (m) some driver has the disk mounted */
	bool dissent;                         /* (m) we hold the dissent for this disk */
	bool device_busy;                     /* (m) not proven free since a clean-up (T-M7-11) */
	bool volmark_held;                    /* (m) a volmark killed and not reaped may hold the device;
					       * cleared only when the disk goes (T-M7-30) */
	ntfsmac_claim_keep keep;              /* (m) the last attach end kept the dissent only because the
					       * device was not proven free, and whether it had removed
					       * another driver's mount (T-M7-33) */
	ntfsmac_unreaped_rec unreaped;        /* (m) the worker, or the worker start, handed to the list of
					       * unreaped children; the device is checked again once it
					       * is reaped (T-M7-33, M7-D02) */
	ntfsmac_relook relook;                /* (m) the last check of the device gave no answer: it is
					       * made again (T-M7-149) */
	unsigned claim_req_gen;               /* (m) +1 when a `mount` request takes the dissent outside
					       * the volume's queue: a `keep` read before is stale */
	unsigned repairs;                     /* (m) repair requests that run: no kept claim is released
					       * meanwhile, the system could mount the disk (M7-D02) */
	bool recheck_queued;                  /* (m) that re-check is queued or runs on the volume's queue */
	unsigned mount_rq_next;               /* (m) the id of the last `mount` request (never 0) */
	unsigned mount_rq_started;            /* (m) the id of the last request whose attach started;
					       * an attach no request asked for leaves it (T-M7-37) */
	unsigned mount_rq_skipped;            /* (m) the id of the last request whose attach ended
					       * without starting (the state refused it) */
	bool wk_live;                         /* (m) a worker process is running */
	uid_t wk_uid;                         /* (m) the user it runs as */
	gid_t wk_gid;                         /* (m) and its group */
	bool stray_pending;                   /* (m) a stray-mount action is queued */
	unsigned holds;                       /* (m) appearances queued, requests holding it (T-M7-15) */
	uint64_t gone_seq;                    /* (m) when it last went Gone (a counter) */
	bool gone_not_ntfs;                   /* (m) the disk that last went was not NTFS (T-M7-15) */
	bool recycled;                        /* (m) taken over by `next_bsd`; appeared_run renames it */
	char next_bsd[32];                    /* (m) the new name while `recycled` */
	bool console_retry;                   /* (m) an attach for a new console user is queued or runs (T-M7-23) */
	ntfsmac_console_ask console_ask;      /* (m) what the attach that ended NO_CONSOLE_USER was asked */
	ntfsmac_unmount_ev uev;               /* (m) this session's evidence of its unmount (rule 3) */
	ntfsmac_eject_ask eject;              /* (m) did the user ask for an eject of this session's volume (T-M7-98) */

	ntfsmac_mountpoint mp;
	bool mp_valid;
	ntfsmac_session *session;
	ntfsmac_child worker;
	int errrd;
	ntfsmac_errwatch ew;
	bool write_error_noted;
	time_t started;
	dispatch_source_t timer;
	bool want_unmount;     /* a device error asked for an unmount: retry (ntfsmac_unmount_error_decide()) */
	unsigned unmount_tries;
	pid_t um_child;        /* queue only: the last unmount call left this child killed, not reaped; -1: one that
				* the full list did not take; 0: none (T-M7-147) */
	uint64_t um_end;       /* queue only: monotonic ms when that call ended */
	unsigned tick_count;
	uint64_t unmounting_since; /* monotonic ms when the tick first saw Unmounting; 0 otherwise */
	ntfsmac_dmn_status um_raw; /* the raw answer of the last unmount_checked() call (for its log) */
	unsigned gone_reads;       /* queue only: looks in a row of the tick that found the mount gone (T-M7-60) */
	ntfsmac_umwait um;         /* an `ntfsmac unmount` waits for Spotlight / Quick Look (ADR-028); queue only */
	unsigned life;             /* queue only: +1 at each takeover by a new name; deferred jobs check it */
	unsigned keep_tries;       /* queue only: forced unmounts of a kept mount so far (T-M7-27) */
	unsigned keep_gen;         /* queue only: +1 when the kept mount's retry is scheduled or ends */
};

static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
static vol *g_vols;
static size_t g_nvols;
static uint64_t g_gone_seq; /* (m) */

static ntfsmac_journal *g_journal;
static dispatch_semaphore_t g_da_ready;
static dispatch_queue_t g_journal_q;
static dispatch_queue_t g_mw_q;
static ntfsmac_session_sys g_real;
static ntfsmac_session_config g_scfg;
static ntfsmac_priv_sys_real g_priv_real;
static ntfsmac_priv g_priv;
static ntfsmac_ctl *g_ctl;
static int g_instance_fd = -1; /* the instance lock, held until exit (T-M7-35) */
static ntfsmac_xpc *g_xpc;
/*
 * Set by step 1 of the stop (on_term() runs on the main queue, from a dispatch source, not in a
 * signal handler) and read on every queue.
 */
static atomic_int g_stopping;

static bool stopping(void)
{
	return atomic_load_explicit(&g_stopping, memory_order_acquire) != 0;
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static int64_t now_s(void)
{
	return (int64_t)time(NULL);
}

static void copy_str(char *dst, size_t cap, const char *src)
{
	snprintf(dst, cap, "%s", src != NULL ? src : "");
}

/* ------------------------------------------------------------------ */
/* The Disk Arbitration object (T-M7-28)                               */
/* ------------------------------------------------------------------ */

/*
 * The object is set once in main(), before the first callback is let through, and never changed.
 * Every call into it holds it through g_da_guard (da_guard.c): the stop (da_close, step 4 of
 * ntfsmac_daemon_stop_order) closes the guard for new holds, waits for the holds in flight
 * (bounded) and frees the object only when none is left and every volume was settled. After the
 * close a hold gets NULL and the call fails the way a call without Disk Arbitration does, so a job
 * that runs late (an attach past the bound of the settle, a device re-check, a repair on the
 * journal queue) never touches a freed object.
 */
static ntfsmac_da_guard g_da_guard = NTFSMAC_DA_GUARD_INIT;

static ntfsmac_da *da_hold(void)
{
	return ntfsmac_da_guard_hold(&g_da_guard);
}

static void da_drop(ntfsmac_da *da)
{
	ntfsmac_da_guard_drop(&g_da_guard, da);
}

static ntfsmac_dmn_status da_dissent(const char *bsd)
{
	ntfsmac_da *da = da_hold();
	ntfsmac_dmn_status st = da != NULL ? ntfsmac_da_dissent(da, bsd) : NTFSMAC_DMN_E_STATE;

	da_drop(da);
	return st;
}

static ntfsmac_dmn_status da_describe(const char *bsd, ntfsmac_disk_info *out)
{
	ntfsmac_da *da = da_hold();
	ntfsmac_dmn_status st = da != NULL ? ntfsmac_da_describe(da, bsd, out) : NTFSMAC_DMN_E_STATE;

	da_drop(da);
	return st;
}

/* The describe() of the session facts (g_real): the binding and a repair's fresh probe. */
static ntfsmac_dmn_status da_describe_sys(void *ctx, const char *bsd, ntfsmac_disk_info *out)
{
	(void)ctx;
	return da_describe(bsd, out);
}

static void da_free_cb(void *ctx, void *obj)
{
	(void)ctx;
	ntfsmac_da_stop(obj);
}

static void da_quiesce_cb(void *ctx, void *obj)
{
	(void)ctx;
	ntfsmac_da_quiesce(obj);
}

/*
 * Step 4 of the stop. `settled` false: a volume may still run past the bound of the settle; the
 * object is then only quiesced and never freed (the process exits next), as it is when a call
 * is still in flight after DA_USERS_WAIT_MS.
 */
static void da_close(bool settled)
{
	static const ntfsmac_da_guard_ops ops = { NULL, da_free_cb, da_quiesce_cb };
	ntfsmac_da_guard_end end = ntfsmac_da_guard_close(&g_da_guard, settled, DA_USERS_WAIT_MS, &ops);

	if (end == NTFSMAC_DAG_KEPT_UNSETTLED || end == NTFSMAC_DAG_KEPT_BUSY)
		NTFSMAC_LOGW("ntfsmacd: Disk Arbitration is stopped but not freed (%s)",
			     end == NTFSMAC_DAG_KEPT_UNSETTLED ? "a volume was not settled"
							       : "a call into it is still in flight");
}

#if defined(NTFSMAC_TEST_SEAMS)
/* The uid in the seam file (decimal, an optional newline); 0 for an empty, missing or bad file. */
static uid_t console_uid_from_file(const char *path)
{
	char buf[32], *end;
	ssize_t n;
	unsigned long u;
	int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);

	if (fd < 0)
		return 0;
	n = read(fd, buf, sizeof buf - 1);
	(void)close(fd);
	if (n <= 0)
		return 0;
	buf[n] = '\0';
	if (buf[0] < '0' || buf[0] > '9')
		return 0;
	errno = 0;
	u = strtoul(buf, &end, 10);
	if (errno != 0 || (*end != '\0' && strcmp(end, "\n") != 0) || u > (unsigned long)INT32_MAX)
		return 0;
	return (uid_t)u;
}
#endif

/*
 * The user at the console and their group. false when no one is logged in (root owns the node).
 * Asked again at every attach and by the console watch (T-M7-23), so it is never cached.
 * The only place that follows the test options for the console user (console.h).
 */
static bool console_ids(uid_t *uid, gid_t *gid)
{
	struct passwd pw, *res = NULL;
	char buf[1024];
	uid_t u = 0;

#if defined(NTFSMAC_TEST_SEAMS)
	if (g_opt.console_uid_file != NULL)
		u = console_uid_from_file(g_opt.console_uid_file);
	else if (g_opt.has_console_uid)
		u = g_opt.console_uid;
	else
#endif
	{
		if (!ntfsmac_console_uid(&u))
			return false;
	}
	if (u == 0)
		return false;
	if (getpwuid_r(u, &pw, buf, sizeof buf, &res) != 0 || res == NULL)
		return false;
	*uid = u;
	*gid = pw.pw_gid;
	return true;
}

/* ------------------------------------------------------------------ */
/* Registry                                                            */
/* ------------------------------------------------------------------ */

/* Caller holds g_mu. */
static vol *vol_find_locked(const char *bsd)
{
	vol *v;

	for (v = g_vols; v != NULL; v = v->next)
		if (v->recycled ? strcmp(v->next_bsd, bsd) == 0 : strcmp(v->bsd, bsd) == 0)
			return v;
	return NULL;
}

static vol *vol_find(const char *bsd)
{
	vol *v;

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	pthread_mutex_unlock(&g_mu);
	return v;
}

/* The record has no session any more: the gates of repair and journal_clear are open. Caller holds g_mu. */
static void session_forget(vol *v)
{
	v->session_id = 0;
	v->session_mode = NTFSMAC_VMODE_NONE;
}

/*
 * The worker handle describes one disk's device: a new disk must not be checked against it. The
 * record no longer describes that worker, so its re-check is dropped (T-M7-33). A pid still in
 * the handle cannot be above 1 here (the teardown and the failed start let go of it first); if it
 * were, it goes to the list of unreaped children, not away. Caller holds g_mu.
 */
static void worker_forget(vol *v)
{
	(void)ntfsmac_child_abandon(&v->worker);
	ntfsmac_unreaped_reset(&v->unreaped);
	memset(&v->worker, 0, sizeof v->worker);
	v->worker.pid = -1;
	v->worker.dev_known = false;
}

/*
 * Forget what the record knows of its disk. This is the one list of these fields: a new field that says something
 * about the disk, and not about the name or a session, goes here. It is called when a disk appears, when it goes,
 * and when the record is taken over for another name; what one of these does besides has its reason there.
 * Caller holds g_mu.
 */
static void disk_facts_forget_locked(vol *v)
{
	v->label[0] = '\0';
	v->reason_token[0] = '\0';
	v->apple_mounted = false;
	v->dissent = false;
	memset(&v->keep, 0, sizeof v->keep);
	ntfsmac_volrec_reset(&v->rec);          /* the last probe was of another disk (T-M7-16) */
	ntfsmac_devbusy_reset(&v->device_busy);
	memset(&v->relook, 0, sizeof v->relook);
	v->volmark_held = false;                /* T-M7-30: the hold of a volmark ends with its disk */
	memset(&v->console_ask, 0, sizeof v->console_ask); /* the next disk gets the automatic attach */
}

/*
 * Take over a Gone record for `bsd` when the table is full (T-M7-15; ntfsmac_vol_reuse_pick()).
 * The memory is reused in place and never freed, so a pointer that a block or a request still
 * holds stays valid. A record is taken only when nothing can act on it any more (no live worker,
 * no appearance or stray action queued, no request holding it); a block queued for the old name
 * before this point runs before the new appearance (same serial queue) and sees state Gone, in which
 * no block does anything with the volume. (stray_run() still unmounts the stray mounts it was given,
 * T-M7-78; it takes them from its own argument.) The record is found by the new name at once; the name
 * itself (`bsd`, read by the queue's blocks without the lock) and the fields the queue owns are
 * changed by appeared_run(), on that queue (vol_recycled_reset). The queue keeps its first label.
 * Caller holds g_mu.
 */
static vol *vol_reuse_locked(const char *bsd)
{
	ntfsmac_vol_slot slots[MAX_VOLS];
	vol *recs[MAX_VOLS];
	size_t n = 0;
	long k;
	vol *v;

	for (v = g_vols; v != NULL && n < MAX_VOLS; v = v->next) {
		memset(&slots[n], 0, sizeof slots[n]);
		slots[n].state = v->sm.state;
		slots[n].worker_live = v->wk_live;
		/* T-M7-27: a record that still has a mount point (a mount left after its teardown) is
		 * pending: the watcher knows that mount as this record's own */
		slots[n].pending = v->holds != 0 || v->stray_pending || v->recycled || v->mountpoint[0] != '\0' ||
				   v->mp_kept || v->recheck_queued; /* T-M7-33: the re-check reads the worker handle */
		slots[n].not_ntfs = v->gone_not_ntfs;
		slots[n].gone_seq = v->gone_seq;
		recs[n++] = v;
	}
	k = ntfsmac_vol_reuse_pick(slots, n);
	if (k < 0)
		return NULL;
	v = recs[k];
	NTFSMAC_LOGI("%s: the volume table is full; the record of %s (gone) is reused", bsd, v->bsd);
	disk_facts_forget_locked(v);
	/* the new name; appeared_run() makes it the record's own */
	copy_str(v->next_bsd, sizeof v->next_bsd, bsd);
	v->recycled = true;
	/* Gone until the first appearance under that name */
	ntfsmac_volume_init(&v->sm);
	v->sm.state = NTFSMAC_VOL_GONE;
	v->gone_not_ntfs = false; /* what the disk that went was: the choice above used it */
	/* the last session of the old name and its worker; a record with a mount point is not taken (above) */
	session_forget(v);
	ntfsmac_uev_reset(&v->uev);
	worker_forget(v);
	v->mountpoint[0] = '\0';
	return v;
}

/* On the volume's queue: the fields the queue owns, after a takeover by a new name. */
static void vol_recycled_reset(vol *v)
{
	bool recycled;

	pthread_mutex_lock(&g_mu);
	recycled = v->recycled;
	if (recycled)
		copy_str(v->bsd, sizeof v->bsd, v->next_bsd);
	v->recycled = false;
	pthread_mutex_unlock(&g_mu);
	if (!recycled)
		return;
	v->life++; /* a deferred job of the old name (um_retry) sees it and does nothing */
	ntfsmac_umwait_cancel(&v->um);
	v->write_error_noted = false;
	v->want_unmount = false;
	v->unmount_tries = 0;
	v->um_child = 0;
	v->um_end = 0;
	v->tick_count = 0;
	v->unmounting_since = 0;
	v->gone_reads = 0;
}

/*
 * The record of a BSD name lives as long as the daemon: a name that comes back (names are reused)
 * gets the same record, so a queued block never points at freed memory. With the table full, a
 * Gone record that nothing holds is taken over (vol_reuse_locked). The record is returned held
 * (`holds`): the caller queues the appearance and appeared_run() lets go of it.
 */
static vol *vol_get_or_create(const char *bsd)
{
	vol *v;
	char qname[64];

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v == NULL && g_nvols < MAX_VOLS) {
		v = calloc(1, sizeof *v);
		if (v != NULL) {
			copy_str(v->bsd, sizeof v->bsd, bsd);
			snprintf(qname, sizeof qname, "org.ntfs-macos.vol.%s", bsd);
			v->q = dispatch_queue_create(qname, DISPATCH_QUEUE_SERIAL);
			if (v->q == NULL) {
				free(v);
				v = NULL;
			} else {
				ntfsmac_volume_init(&v->sm);
				v->sm.state = NTFSMAC_VOL_GONE; /* until the first appearance */
				v->errrd = -1;
				v->worker.pid = -1;
				v->next = g_vols;
				g_vols = v;
				g_nvols++;
			}
		}
	} else if (v == NULL) {
		v = vol_reuse_locked(bsd);
	}
	if (v != NULL)
		v->holds++;
	pthread_mutex_unlock(&g_mu);
	return v;
}

/* A control request's hold on a record, so that it is not taken over while the request runs. */
static vol *vol_hold(const char *bsd)
{
	vol *v;

	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL)
		v->holds++;
	pthread_mutex_unlock(&g_mu);
	return v;
}

static void vol_release(vol *v)
{
	pthread_mutex_lock(&g_mu);
	if (v->holds > 0)
		v->holds--;
	pthread_mutex_unlock(&g_mu);
}

/* The record part of sm_apply(). Caller holds g_mu; `*before` is the state the event found. */
static ntfsmac_vol_result sm_apply_locked(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode,
					  ntfsmac_vol_reason reason, const char *token,
					  ntfsmac_vol_state *before_out)
{
	ntfsmac_vol_event_arg arg;
	ntfsmac_vol_result r;
	ntfsmac_vol_state before;
	ntfsmac_vol_reason before_reason;

	arg.mode = mode;
	arg.reason = reason;
	before = v->sm.state;
	before_reason = v->sm.reason;
	r = ntfsmac_volume_apply(&v->sm, ev, &arg);
	if (r == NTFSMAC_VRES_OK && v->sm.state == NTFSMAC_VOL_GONE && before != NTFSMAC_VOL_GONE) {
		v->gone_seq = ++g_gone_seq; /* the order of reuse (T-M7-15) */
		/* taken now: the record forgets the verdict of a disk that went (T-M7-16); "not NTFS"
		 * is the reason NOT_NTFS, from the volume kind or from the probe (T-M7-11) */
		v->gone_not_ntfs = before_reason == NTFSMAC_VREASON_NOT_NTFS ||
				   (ntfsmac_volrec_verdict(&v->rec) != NULL &&
				    !ntfsmac_volrec_verdict(&v->rec)->is_ntfs);
	}
	if (r == NTFSMAC_VRES_OK) {
		if (token != NULL)
			copy_str(v->reason_token, sizeof v->reason_token, token);
		else if (v->sm.reason != NTFSMAC_VREASON_NONE)
			copy_str(v->reason_token, sizeof v->reason_token,
				 ntfsmac_report_vreason_token(v->sm.reason));
		else if (ev == NTFSMAC_VEV_START || v->sm.state == NTFSMAC_VOL_APPEARED ||
			 v->sm.state == NTFSMAC_VOL_GONE)
			v->reason_token[0] = '\0';
	}
	*before_out = before;
	return r;
}

/* The log part of sm_apply(), after g_mu is released. */
static ntfsmac_dmn_status sm_applied(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_state before,
				     ntfsmac_vol_result r)
{
	if (r != NTFSMAC_VRES_OK) {
		NTFSMAC_LOGW("%s: event %s refused in state %s: %s", v->bsd, ntfsmac_vol_event_name(ev),
			     ntfsmac_vol_state_name(before), ntfsmac_vol_result_name(r));
		return r == NTFSMAC_VRES_MODE_MISMATCH ? NTFSMAC_DMN_E_DENIED : NTFSMAC_DMN_E_STATE;
	}
	NTFSMAC_LOGI("%s: %s -> %s", v->bsd, ntfsmac_vol_event_name(ev),
		     ntfsmac_vol_state_name(v->sm.state));
	return NTFSMAC_DMN_OK;
}

static ntfsmac_dmn_status sm_apply(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode,
				   ntfsmac_vol_reason reason, const char *token)
{
	ntfsmac_vol_result r;
	ntfsmac_vol_state before;

	pthread_mutex_lock(&g_mu);
	r = sm_apply_locked(v, ev, mode, reason, token, &before);
	pthread_mutex_unlock(&g_mu);
	return sm_applied(v, ev, before, r);
}

/*
 * Failed to Failed with another reason in one critical section (ntfsmac_volume_refail), so
 * `list`, `status` and a `mount` request never see the Probing in between; one log line.
 */
static void sm_refail(vol *v, ntfsmac_vol_reason reason, const char *why)
{
	ntfsmac_vol_result r;

	pthread_mutex_lock(&g_mu);
	r = ntfsmac_volume_refail(&v->sm, reason);
	if (r == NTFSMAC_VRES_OK)
		copy_str(v->reason_token, sizeof v->reason_token, ntfsmac_report_vreason_token(reason));
	pthread_mutex_unlock(&g_mu);
	if (r == NTFSMAC_VRES_OK)
		NTFSMAC_LOGI("%s: -> Failed %s (%s)", v->bsd, ntfsmac_report_vreason_token(reason), why);
	else
		NTFSMAC_LOGW("%s: Failed %s refused: %s", v->bsd, ntfsmac_report_vreason_token(reason),
			     ntfsmac_vol_result_name(r));
}

static ntfsmac_vol_state vol_state(vol *v)
{
	ntfsmac_vol_state s;

	pthread_mutex_lock(&g_mu);
	s = v->sm.state;
	pthread_mutex_unlock(&g_mu);
	return s;
}

/* ------------------------------------------------------------------ */
/* Journal queue                                                       */
/* ------------------------------------------------------------------ */

typedef struct jq_decide_arg {
	const ntfsmac_probe_verdict *verdict;
	bool automatic, request_ro;
	ntfsmac_session_decision out;
	ntfsmac_dmn_status st;
	bool have_entry;
	ntfsmac_journal_entry entry; /* the entry for the verdict's serial, as it was before the decision */
} jq_decide_arg;

static bool session_live_cb(void *ctx, uint64_t session_id);

static void jq_decide(void *p)
{
	jq_decide_arg *a = p;
	ntfsmac_journal_status js;

	js = ntfsmac_journal_get(g_journal, a->verdict->serial, a->verdict->total_sectors, &a->entry);
	a->have_entry = js == NTFSMAC_JOURNAL_OK;
	a->st = ntfsmac_session_decide(&g_scfg, g_journal, a->verdict, a->automatic, a->request_ro,
				       now_s(), session_live_cb, NULL, &a->out);
}

typedef struct jq_begin_arg {
	vol *v;
	const ntfsmac_session_begin_in *in;
	ntfsmac_session *sess;
	ntfsmac_session_start res;
	ntfsmac_dmn_status st;
	/* not NONE: refused by ntfsmac_begin_gate(): no entry, no marker; descriptor A closed */
	ntfsmac_vol_reason gate;
} jq_begin_arg;

static void jq_begin(void *p)
{
	jq_begin_arg *a = p;
	bool vm_held;
	ntfsmac_vol_mode mode;

	/*
	 * T-M7-28: checked again on the journal queue, so that a stop that began after the attach's own
	 * check (just before this job) still creates no entry and no dirty marker. M7-D01: the same for
	 * `volmark_held`: a repair sets it on this queue, before its job ends (priv_volmark_held_cb), so
	 * an attach that waited behind that repair sees it here. The session module owns descriptor A
	 * from here on, so it is closed here as the module closes it on a refusal.
	 */
	pthread_mutex_lock(&g_mu);
	vm_held = a->v->volmark_held;
	pthread_mutex_unlock(&g_mu);
	a->gate = ntfsmac_begin_gate(stopping(), vm_held);
	if (a->gate != NTFSMAC_VREASON_NONE) {
		a->st = NTFSMAC_DMN_E_STATE;
		g_real.close_fd(g_real.ctx, a->in->probe_fd);
		return;
	}
	/*
	 * A repair that ran on this queue after this attach's probe left the verdict old, and that is
	 * safe: a repair writes only to a volume that it probed as dirty or split, so the old verdict
	 * says that too (ro, or refused), and a volume is never made rw by it. Only a `clean` verdict
	 * gives rw, and the rw begin checks the disk again: `volmark set` reads the volume itself and
	 * writes nothing (exit 10 or 11, the session falls back to ro) when the flag is set already, the
	 * mirror differs or the log is not clean. A volmark that may still write was refused above.
	 * A probe made while the repair wrote is safe as well: the decision and this begin both wait
	 * behind the repair; a repair that failed keeps its entry, if there was one (ro); one that gave
	 * -4 is refused above; and `volmark set` reads what the repair left.
	 */
	a->st = ntfsmac_session_begin(&g_real, &g_scfg, g_journal, a->in, &a->sess, &a->res);
	/*
	 * M7-D03: the result is on the record before this job ends, so every later job of this queue
	 * (repair, journal_clear, another attach's decision, the restart's second look) sees it, also
	 * before the attach thread goes on: a begun session (before DECIDED), or, after a refusal, a
	 * `volmark set` that was killed and not reaped and may hold the device (T-M7-30).
	 */
	mode = ntfsmac_begin_publish(a->st, &a->res, &vm_held);
	pthread_mutex_lock(&g_mu);
	if (vm_held)
		a->v->volmark_held = true;
	if (mode != NTFSMAC_VMODE_NONE) {
		a->v->session_id = ntfsmac_session_id(a->sess);
		a->v->session_mode = mode;
	}
	pthread_mutex_unlock(&g_mu);
}

typedef struct jq_end_arg {
	ntfsmac_session *sess;
	const ntfsmac_errwatch *ew;
	bool unmount_first;
	int exit_status;
	bool note_error_first;
	ntfsmac_session_end_result res;
	ntfsmac_dmn_status st;
} jq_end_arg;

static void jq_end(void *p)
{
	jq_end_arg *a = p;

	if (a->note_error_first)
		(void)ntfsmac_session_note_write_error(a->sess);
	a->st = ntfsmac_session_end(a->sess, a->ew, a->unmount_first, a->exit_status,
				   a->note_error_first, &a->res);
}

/* T-M7-21: the end of a session whose worker never started. */
typedef struct jq_abort_arg {
	ntfsmac_session *sess;
	ntfsmac_session_end_result res;
	ntfsmac_dmn_status st;
} jq_abort_arg;

static void jq_abort(void *p)
{
	jq_abort_arg *a = p;

	a->st = ntfsmac_session_abort_unstarted(a->sess, &a->res);
}

static void jq_note_error(void *p)
{
	(void)ntfsmac_session_note_write_error(p);
}

/* T-M7-12: the mount identity of a session, recorded on the journal queue. */
typedef struct jq_mount_arg {
	ntfsmac_session *sess;
	const ntfsmac_mw_mount *m;
	ntfsmac_dmn_status st;
} jq_mount_arg;

static void jq_note_mount(void *p)
{
	jq_mount_arg *a = p;

	a->st = ntfsmac_session_note_mount(a->sess, (uint32_t)a->m->owner, a->m->id, a->m->from);
}

typedef struct jq_peek_arg {
	uint64_t serial;
	uint64_t total_sectors; /* with the serial, the volume's identity (T-M7-13) */
	ntfsmac_entry_found found;
	ntfsmac_journal_entry e;
} jq_peek_arg;

static void jq_peek(void *p)
{
	jq_peek_arg *a = p;

	a->found = ntfsmac_session_entry(g_journal, a->serial, a->total_sectors, &a->e);
}

/* ------------------------------------------------------------------ */
/* Notifications                                                       */
/* ------------------------------------------------------------------ */

static void notify(vol *v, ntfsmac_notify_kind kind, const char *reason)
{
	char label[NTFSMAC_LABEL_PART_SIZE];

	pthread_mutex_lock(&g_mu);
	copy_str(label, sizeof label, v->label);
	pthread_mutex_unlock(&g_mu);
	(void)ntfsmac_notify_post(kind, label, reason);
}

static void notify_token(vol *v, ntfsmac_notify_kind kind, const char *token)
{
	notify(v, kind, token != NULL ? ntfsmac_report_reason_text(token) : NULL);
}

/* ------------------------------------------------------------------ */
/* Mount table                                                         */
/* ------------------------------------------------------------------ */

/* 1 when a FUSE mount is at `path`, 0 when none is, -1 when the mount table cannot be read. */
static int mount_seen(const char *path)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, i;
	int found = 0;

	if (ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK)
		return -1;
	for (i = 0; i < n; i++)
		if (strcmp(m[i].path, path) == 0 && m[i].fuse) {
			found = 1;
			break;
		}
	free(m);
	return found;
}

/*
 * A mount table that cannot be read counts as "gone" here: the verify-after rule then falls back to
 * trusting the answer. Only for the verify-after looks of unmount_checked() and note_unmount_call();
 * every other look (where the answer decides whether the record may forget a mount, whether the
 * volume stays Unmounting, whether a retry or an indexer wait goes on, and what the device-busy note
 * says) uses mount_look() and ntfsmac_volrec_may_be_mounted() (T-M7-67).
 */
static bool mount_present(const char *path)
{
	return mount_seen(path) == 1;
}

#define MOUNT_LOOK_TRIES 3u /* T-M7-67: reads of a table that could not be read, UNMOUNT_VERIFY_STEP_MS apart */

#if defined(NTFSMAC_TEST_SEAMS)
static bool seam_names_vol(const char *path, const vol *v);
#endif

/*
 * mount_seen() of the volume's mount point, but only for a mount that is its own (T-M7-138,
 * ntfsmac_volrec_own_mount()). The other volumes are looked at after the table was read: a volume names its
 * mount point before its mount is there.
 */
static int own_mount_seen(const vol *v)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, i;
	bool left, has_id, other = false;
	uint64_t own;
	const vol *o;
	int found = 0;

	if (ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK)
		return -1;
	pthread_mutex_lock(&g_mu);
	left = v->mp_left_table;
	has_id = v->mnt_has_id;
	own = v->mnt_id;
	for (o = g_vols; o != NULL && !other; o = o->next)
		other = o != v && !o->mp_kept && strcmp(o->mountpoint, v->mp.path) == 0;
	pthread_mutex_unlock(&g_mu);
	for (i = 0; i < n && !found; i++)
		found = m[i].fuse && strcmp(m[i].path, v->mp.path) == 0 &&
			ntfsmac_volrec_own_mount(left, has_id, own, m[i].id, other);
	free(m);
	return found;
}

/* own_mount_seen(); the test seam --fail-mount-look-file makes it -1. */
static int vol_mount_seen(const vol *v)
{
#if defined(NTFSMAC_TEST_SEAMS)
	if (seam_names_vol(g_opt.fail_ml_file, v)) {
		NTFSMAC_LOGW("%s: test seam: the mount table read for %s reports a failure", v->bsd, v->mp.path);
		return -1;
	}
#endif
	return own_mount_seen(v);
}

/*
 * T-M7-67: mount_seen() read again, a bounded number of times, while the table cannot be read
 * (ntfsmac_mw_list() already tries 4 times per read). 1, 0 or -1 as mount_seen(); -1 means
 * "unknown", which the callers count as "may still be mounted" (fail safe: a live mount is never
 * forgotten).
 */
static int mount_look(const vol *v)
{
	int seen = vol_mount_seen(v);
	unsigned i;

	for (i = 1; seen < 0 && i < MOUNT_LOOK_TRIES; i++) {
		ntfsmac_sleep_ms(UNMOUNT_VERIFY_STEP_MS);
		seen = vol_mount_seen(v);
	}
	return seen;
}

/*
 * H1 mount-table watcher (mountwatch.h). `g_mw_mu` serialises the checks; `g_mw` holds the baseline
 * (the FUSE mounts that were there before the first worker of their user was started) and the run
 * of failed reads.
 */
static pthread_mutex_t g_mw_mu = PTHREAD_MUTEX_INITIALIZER;
static ntfsmac_mw_watch g_mw;

/*
 * T-M7-145: the journal entries of the earlier daemon whose recorded mount can come back
 * (ntfsmac_reconcile_mount_may_return()). Filled by the first look of the restart reconciliation, before the
 * watcher runs; from then on under g_mw_mu. mw_check() does not judge the mounts of these entries. After the
 * last look (`life`, ntfsmac_mw_back) an entry stays only while its mount is in the table: no look could remove
 * it, and it must not stop a worker afterwards either.
 */
static struct {
	ntfsmac_journal_entry *e;
	size_t n;
	ntfsmac_mw_back life;
	bool said; /* the log says that such a mount is there; again after the last look */
} g_back;

typedef struct stray_arg {
	vol *v;
	uid_t uid; /* the worker's user and group when the mounts were found: the unmounts are made as them, */
	gid_t gid; /* because the record can belong to a later worker when stray_run() has its turn (T-M7-78) */
	char paths[MW_STRAY_PATHS_MAX][NTFSMAC_MW_PATH_MAX];
	uint64_t ids[MW_STRAY_PATHS_MAX]; /* the f_fsid of the mount found at paths[i]: the path does not name it */
	size_t npaths;
	bool found; /* filled in for the volume that asked in mw_check() (`self`), nothing queued */
	bool row;   /* a stray mount was found (ntfsmac_mw_stray_row()); false: the check could not decide (T-M7-89) */
} stray_arg;

static void stray_run(void *p);

/* Add the stray mounts of `uid` to the request: the rows of m[0..n) that are marked in `stray`. */
static void stray_rows(stray_arg *sa, uid_t uid, const ntfsmac_mw_mount *m, const bool *stray, size_t n)
{
	size_t k;

	sa->row = ntfsmac_mw_stray_row(m, stray, n, uid);
	for (k = 0; k < n && sa->npaths < MW_STRAY_PATHS_MAX; k++)
		if (stray[k] && m[k].owner == uid) {
			copy_str(sa->paths[sa->npaths], sizeof sa->paths[0], m[k].path);
			sa->ids[sa->npaths] = m[k].id;
			sa->npaths++;
		}
}

/*
 * The one place that makes and queues a request for stray_run() (T-M7-85). `uid` and `gid` are those of the
 * worker of `v`; the stray mounts are the rows as for stray_rows(), none when the table could not be judged.
 * `why` is for the log: where the stray mount is, or why the mounts could not be judged. A volume has at most
 * one such request queued (`stray_pending`). The mark is set only once the request exists, so without memory
 * nothing is left behind and the next check of the mount table tries again. True when a request was queued.
 */
static bool stray_queue(vol *v, uid_t uid, gid_t gid, const ntfsmac_mw_mount *m, const bool *stray, size_t n,
			const char *why)
{
	stray_arg *sa = calloc(1, sizeof *sa); /* before the lock: nothing is allocated under g_mu */
	bool pending;

	if (sa == NULL) {
		if (ntfsmac_mw_stray_row(m, stray, n, uid))
			NTFSMAC_LOGE("%s: no memory to act on a stray mount of the worker's user (%s): the worker is "
				     "not stopped now", v->bsd, why);
		else
			NTFSMAC_LOGE("%s: the mounts of the worker's user could not be checked (%s), and there is no "
				     "memory to act on it: the worker is not stopped now", v->bsd, why);
		return false;
	}
	pthread_mutex_lock(&g_mu);
	pending = v->stray_pending;
	v->stray_pending = true;
	pthread_mutex_unlock(&g_mu);
	if (pending) {
		free(sa);
		return false;
	}
	sa->v = v;
	sa->uid = uid;
	sa->gid = gid;
	stray_rows(sa, uid, m, stray, n);
	if (sa->row)
		NTFSMAC_LOGE("%s: a FUSE mount owned by the user of the worker is not a volume of this daemon (%s); "
			     "stopping the worker", v->bsd, why);
	else
		NTFSMAC_LOGE("%s: the mounts of the user of the worker could not be checked (%s); stopping the worker",
			     v->bsd, why);
	dispatch_async_f(v->q, sa, stray_run);
	return true;
}

/* T-M7-33: one re-check of a volume's device after its abandoned worker was reaped. */
typedef struct recheck_job {
	vol *v;
	pid_t pid;    /* the record's `unreaped.pid` when the job was queued */
	unsigned gen; /* and its `unreaped.gen`: the same number may be a later worker */
	bool again;   /* the last check gave no whole answer (`relook`, T-M7-149) */
	pid_t look;   /* its `relook.pid`: another one since then is of a newer check, with a time of its own */
} recheck_job;

static void devbusy_recheck_run(void *p);
static void devbusy_revise(vol *v, const char *why, bool again);
static void kept_claim_release(vol *v);

/*
 * T-M7-33, after ntfsmac_mw_reap_pending(): each volume whose abandoned worker has left the list
 * of unreaped children (ntfsmac_devbusy_recheck_due) gets one re-check of its device, queued on the
 * volume's queue; a volume has at most one queued. The same for a volume whose last check gave no
 * answer, once the child of that look has left the list or is given up (ntfsmac_relook_due, T-M7-149).
 */
static void devbusy_recheck_queue(void)
{
	vol *vs[MAX_VOLS];
	pid_t pids[MAX_VOLS];
	unsigned gens[MAX_VOLS];
	ntfsmac_relook looks[MAX_VOLS];
	size_t n = 0, i;
	vol *v;

	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL && n < MAX_VOLS; v = v->next)
		if ((v->unreaped.pid > 1 || v->relook.wanted) && !v->recheck_queued) {
			vs[n] = v;
			looks[n] = v->relook;
			gens[n] = v->unreaped.gen;
			pids[n++] = v->unreaped.pid;
		}
	pthread_mutex_unlock(&g_mu);
	for (i = 0; i < n; i++) {
		recheck_job *j;
		bool queue = false;

		/* outside g_mu: the list has a mutex of its own */
		const bool reaped = ntfsmac_devbusy_recheck_due(pids[i], ntfsmac_mw_pending_has(pids[i]));
		const bool again = ntfsmac_relook_due(&looks[i], ntfsmac_mw_pending_has(looks[i].pid),
						      ntfsmac_mono_ms());

		if (!reaped && !again)
			continue;
		j = malloc(sizeof *j);
		if (j == NULL)
			continue; /* the next check tries again */
		pthread_mutex_lock(&g_mu);
		if (vs[i]->unreaped.pid == pids[i] && vs[i]->unreaped.gen == gens[i] && !vs[i]->recheck_queued) {
			vs[i]->recheck_queued = true;
			queue = true;
		}
		pthread_mutex_unlock(&g_mu);
		if (!queue) {
			free(j);
			continue;
		}
		j->v = vs[i];
		j->pid = reaped ? pids[i] : 0;
		j->gen = gens[i];
		j->again = again;
		j->look = looks[i].pid;
		dispatch_async_f(vs[i]->q, j, devbusy_recheck_run);
	}
}

/*
 * One look at the table (ntfsmac_mw_step). `uid_to_baseline` != -1: before a worker of that user is
 * started, also record every FUSE mount of that user that is there now (and is not a stray one) as
 * known, so that a mount the user made earlier (sshfs, another macFUSE volume) is never touched.
 * The caller takes this baseline BEFORE the new worker is marked live (review item 2).
 *
 * Returns false when the table could not be read, `uid_to_baseline` has more FUSE mounts than can
 * be judged, or the baseline had no room: the caller must not start a new worker. A user over that
 * limit has its live workers stopped in the same check, and no other user's. After a failed read,
 * live workers are stopped only when the failure lasts (NTFSMAC_MW_FAIL_CHECKS checks over
 * NTFSMAC_MW_FAIL_MIN_MS); a single failed read stops none and leaves the baseline as it was
 * (T-M7-10). A table larger than NTFSMAC_MW_LIST_ROWS_MAX rows is no read failure: every live
 * worker is stopped in the same check. With `self_out`, a check that was not judged sets
 * `self_out->found` (fail closed) and leaves `self_out->row` false.
 */
static bool mw_check(long uid_to_baseline, vol *self, stray_arg *self_out)
{
	ntfsmac_mw_mount *m = NULL;
	size_t nm = 0, nw = 0, kept, i;
	ntfsmac_mw_worker w[MAX_VOLS];
	vol *wv[MAX_VOLS];
	gid_t wg[MAX_VOLS];
	bool *stray = NULL, kill_w[MAX_VOLS];
	char where[32];
	const char *unjudged;
	bool ok;
	ntfsmac_dmn_status lst;
	ntfsmac_mw_read rd;
	ntfsmac_mw_step_out so;
	vol *v;

	/* killed children that were stuck in the kernel: unmount children, a volmark, a worker */
	(void)ntfsmac_mw_reap_pending();
	if (!stopping())
		devbusy_recheck_queue(); /* T-M7-33: a reaped worker's device is checked again */
	pthread_mutex_lock(&g_mw_mu);
	lst = ntfsmac_mw_list(&m, &nm);
	rd = lst == NTFSMAC_DMN_OK      ? NTFSMAC_MW_READ_OK
	     : lst == NTFSMAC_DMN_E_RANGE ? NTFSMAC_MW_READ_TOO_BIG
					  : NTFSMAC_MW_READ_FAILED;
	if (rd != NTFSMAC_MW_READ_OK)
		nm = 0;
	stray = calloc(nm > 0 ? nm : 1, sizeof *stray);
	if (stray == NULL) {
		free(m);
		pthread_mutex_unlock(&g_mw_mu);
		NTFSMAC_LOGE("no memory to judge the mount table: no new worker starts");
		if (self_out != NULL && self != NULL) {
			/* not judged: the teardown's last look fails closed */
			self_out->found = true;
			pthread_mutex_lock(&g_mu);
			self_out->uid = self->wk_uid;
			pthread_mutex_unlock(&g_mu);
		}
		return false;
	}
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL && nw < MAX_VOLS; v = v->next) {
		if (v->mountpoint[0] == '\0' && !v->wk_live)
			continue;
		memset(&w[nw], 0, sizeof w[nw]);
		w[nw].uid = v->wk_uid;
		copy_str(w[nw].mount_point, sizeof w[nw].mount_point, v->mountpoint);
		w[nw].live = v->wk_live;
		w[nw].has_id = v->mnt_has_id; /* T-M7-31: the own mount by identity, not by path */
		w[nw].id = v->mnt_id;
		wg[nw] = v->wk_gid;
		wv[nw++] = v;
	}
	pthread_mutex_unlock(&g_mu);

	if (rd == NTFSMAC_MW_READ_OK && g_back.n > 0) {
		size_t all = nm;

		nm = ntfsmac_mw_drop_returned(m, nm, w, nw, g_back.e, &g_back.n,
					      ntfsmac_mw_back_prune(&g_back.life, ntfsmac_mono_ms()));
		if (nm != all && !g_back.said) {
			g_back.said = true;
			NTFSMAC_LOGW("%zu mount(s) of the earlier daemon in the mount table, %s; no worker is stopped "
				     "for this", all - nm,
				     g_back.life.last ? "which no look has removed: left alone"
						      : "left to the later look of the restart reconciliation");
		}
	}
	ok = ntfsmac_mw_step(&g_mw, rd, m, nm, w, nw, uid_to_baseline, ntfsmac_mono_ms(), stray,
			     kill_w, &so);
	kept = so.kept <= nm ? so.kept : nm; /* the step keeps rows of this listing only */
	/*
	 * A mount kept after its teardown (T-M7-27) that is no longer in the table: macOS can still be busy
	 * with its unmount, and then the mount can come back (T-M7-138). So the record keeps its f_fsid and
	 * the path until the next clean-up, or a mount that comes back would be stray and stop the user's
	 * workers; but from now on only a mount with that f_fsid is its own (own_mount_seen()).
	 */
	for (i = 0; so.judged && so.overflow_uids == 0 && i < nw; i++) {
		size_t k;
		bool there = false, left = false;

		if (w[i].live || !w[i].has_id)
			continue;
		for (k = 0; k < kept && !there; k++)
			there = m[k].fuse && m[k].id == w[i].id &&
				strncmp(m[k].path, w[i].mount_point, NTFSMAC_MW_MOUNT_POINT_MAX) == 0;
		if (there)
			continue;
		pthread_mutex_lock(&g_mu);
		if (wv[i]->mp_kept && !wv[i]->mp_left_table && !wv[i]->wk_live && wv[i]->mnt_has_id &&
		    wv[i]->mnt_id == w[i].id) {
			wv[i]->mp_left_table = true;
			left = true;
		}
		pthread_mutex_unlock(&g_mu);
		if (left)
			NTFSMAC_LOGI("%s: the mount kept after the teardown is gone from the table", wv[i]->bsd);
	}
	if (so.too_big)
		NTFSMAC_LOGE("the mount table has more than %u rows: failing closed, every live worker is "
			     "stopped and no new worker starts", NTFSMAC_MW_LIST_ROWS_MAX);
	else if (!so.judged && so.stop_all && g_mw.fail_streak == 0) /* read, but the step had no memory */
		NTFSMAC_LOGE("no memory to judge the mount table: failing closed, every live worker is stopped");
	else if (!so.judged && so.stop_all)
		NTFSMAC_LOGE("the mount table could not be read %u times in a row: failing closed, "
			     "every live worker is stopped", g_mw.fail_streak);
	else if (!so.judged)
		NTFSMAC_LOGW("the mount table could not be read (%u in a row): no new worker starts",
			     g_mw.fail_streak);
	if (so.overflow_uids != 0)
		NTFSMAC_LOGE("%u user(s) have more FUSE mounts than can be judged: failing closed for "
			     "them, their workers are stopped and their attaches refused", so.overflow_uids);
	if (so.base_full)
		NTFSMAC_LOGE("too many FUSE mounts to remember: failing closed");
	if (self_out != NULL && self != NULL && !so.judged) {
		/* The teardown's last look could not judge: it fails closed, as for a stray mount (T-M7-10). */
		self_out->found = ntfsmac_mw_self_found(&so, false);
		pthread_mutex_lock(&g_mu);
		self_out->uid = self->wk_uid;
		pthread_mutex_unlock(&g_mu);
	}
	snprintf(where, sizeof where, "%zu stray", so.nstray);
	/* why a worker is stopped for which no stray mount was found (T-M7-89) */
	unjudged = so.too_big                ? "the mount table has too many rows"
		   : so.judged               ? "the user has too many FUSE mounts"
		   : g_mw.fail_streak == 0   ? "no memory"
					     : "the mount table cannot be read";
	for (i = 0; so.nstray > 0 && i < nw; i++) {
		if (!kill_w[i])
			continue;
		if (self_out != NULL && wv[i] == self) {
			/* The caller is that volume's teardown: it acts itself, nothing is queued. */
			self_out->found = ntfsmac_mw_self_found(&so, true);
			self_out->uid = w[i].uid;
			stray_rows(self_out, w[i].uid, m, stray, so.judged ? kept : 0);
			continue;
		}
		(void)stray_queue(wv[i], w[i].uid, wg[i], m, stray, so.judged ? kept : 0,
				  so.judged && ntfsmac_mw_stray_row(m, stray, kept, w[i].uid) ? where : unjudged);
	}
	free(stray);
	free(m);
	pthread_mutex_unlock(&g_mw_mu);
	return ok;
}

/*
 * T-M7-92: the 2 s timer is the safety net behind the mount events, and it runs only while it has something to
 * do (ntfsmac_mw_timer_needed()). It is started in the critical section that makes the reason true, so a worker
 * is never live without it, and stopped only by mw_timer_update(), at one of its own turns. The rule is the same
 * when the system gives no mount events ("polling only", mw_start()): without a live worker there is nothing to
 * judge, and every attach reads the table for its baseline before its worker is live. That read must work, so a
 * run of failed reads (g_mw.fail_streak) from before the pause ends there.
 */
static dispatch_source_t g_mw_timer; /* (m) */
static bool g_mw_timer_on;           /* (m) */
static bool g_mw_timer_said;         /* g_mw_q only: the log says that the timer runs */
static unsigned long g_mw_looks;     /* g_mw_q only: the looks that the timer made, for the log */

/* Caller holds g_mu. */
static void mw_timer_set(bool on)
{
	if (g_mw_timer == NULL || on == g_mw_timer_on)
		return;
	g_mw_timer_on = on;
	if (on)
		dispatch_source_set_timer(g_mw_timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)MW_POLL_S * NSEC_PER_SEC),
					  (uint64_t)MW_POLL_S * NSEC_PER_SEC, NSEC_PER_SEC / 4);
	else
		dispatch_source_set_timer(g_mw_timer, DISPATCH_TIME_FOREVER, 0, 0);
}

/* On g_mw_q. A child that joins the list after it is counted here queues another call (mw_unreaped_fn()). */
static void mw_timer_update(void *p)
{
	ntfsmac_mw_timer_in in;
	bool on;
	vol *v;

	(void)p;
	memset(&in, 0, sizeof in);
	in.unreaped = ntfsmac_mw_reap_pending() > 0; /* outside g_mu: the list has a mutex of its own */
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next) {
		in.live = in.live || v->wk_live;
		in.kept = in.kept || v->mp_kept;
		in.recheck = in.recheck || v->unreaped.pid > 1 || v->relook.wanted || v->recheck_queued;
	}
	on = ntfsmac_mw_timer_needed(&in);
	mw_timer_set(on);
	pthread_mutex_unlock(&g_mu);
	if (!on && g_mw_timer_said) {
		g_mw_timer_said = false;
		NTFSMAC_LOGI("the mount table timer stops: nothing to watch (%lu looks by it)", g_mw_looks);
	}
}

static void mw_timer_fn(void *p)
{
	if (stopping())
		return;
	if (!g_mw_timer_said) {
		g_mw_timer_said = true;
		NTFSMAC_LOGI("the mount table timer runs (%lu looks by it before)", g_mw_looks);
	}
	g_mw_looks++;
	(void)mw_check(-1, NULL, NULL);
	mw_timer_update(p);
}

/* The list of unreaped children got one: mw_check() must come to reap it, also when no volume is mounted. */
static void mw_unreaped_fn(void)
{
	dispatch_async_f(g_mw_q, NULL, mw_timer_update);
}

static int g_kq = -1;

static void mw_kq_fn(void *p)
{
	struct kevent ev[4];
	struct timespec zero = {0, 0};

	(void)p;
	while (kevent(g_kq, NULL, 0, ev, 4, &zero) > 0)
		;
	if (!stopping())
		(void)mw_check(-1, NULL, NULL);
}

static void mw_start(void)
{
	dispatch_source_t t, s;
	struct kevent kev;

	g_mw_q = dispatch_queue_create("org.ntfs-macos.mountwatch", DISPATCH_QUEUE_SERIAL);
	t = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, g_mw_q);
	dispatch_source_set_timer(t, DISPATCH_TIME_FOREVER, 0, 0); /* until there is something to watch */
	dispatch_source_set_event_handler_f(t, mw_timer_fn);
	dispatch_resume(t);
	pthread_mutex_lock(&g_mu);
	g_mw_timer = t;
	pthread_mutex_unlock(&g_mu);
	ntfsmac_mw_on_unreaped(mw_unreaped_fn);
	mw_unreaped_fn(); /* the reconciliation can have left a child */

	/* A mount or unmount anywhere wakes the watcher at once; the timer is the safety net. */
	g_kq = kqueue();
	if (g_kq >= 0) {
		(void)fcntl(g_kq, F_SETFD, FD_CLOEXEC);
		EV_SET(&kev, 0, EVFILT_FS, EV_ADD | EV_CLEAR, 0, 0, NULL);
		if (kevent(g_kq, &kev, 1, NULL, 0, NULL) == 0) {
			s = dispatch_source_create(DISPATCH_SOURCE_TYPE_READ, (uintptr_t)g_kq, 0, g_mw_q);
			dispatch_source_set_event_handler_f(s, mw_kq_fn);
			dispatch_resume(s);
		} else {
			NTFSMAC_LOGW("kqueue VFS events are not available; polling only");
		}
	}
}

/*
 * T-M7-31: the FUSE mount `row` sits at the mount point of `except`, where only the worker of `except`
 * may mount. Every live worker of its owner on another volume is treated as the stray rule treats the
 * owner of a stray mount: its volume is torn down with the kill first, the mount is force-unmounted as
 * the user, the session is marked failed and the user is told (stray_run). Returns the number of
 * workers for which that was queued.
 */
static size_t stray_for_uid(vol *except, const ntfsmac_mw_mount *row)
{
	static const bool this_row = true;
	vol *list[MAX_VOLS];
	gid_t gids[MAX_VOLS];
	size_t k = 0, i, queued = 0;
	char where[80];
	vol *o;

	pthread_mutex_lock(&g_mu);
	for (o = g_vols; o != NULL && k < MAX_VOLS; o = o->next)
		if (o != except && o->wk_live && o->wk_uid == row->owner) {
			gids[k] = o->wk_gid;
			list[k++] = o;
		}
	pthread_mutex_unlock(&g_mu);
	snprintf(where, sizeof where, "it is at the mount point of %s", except->bsd);
	for (i = 0; i < k; i++)
		if (stray_queue(list[i], row->owner, gids[i], row, &this_row, 1, where))
			queued++;
	return queued;
}

/*
 * T-M7-31: the rows of the mount table at the mount point of `v` when none of them can be its
 * worker's (before the spawn, or after the mount wait refused them). Each row is logged; a FUSE
 * row marks the live workers of its owner on other volumes (stray_for_uid), unless it is a mount of the
 * earlier daemon that came back (ntfsmac_mw_foreign_stops(), T-M7-145). Returns the number of
 * rows at the path (any type), -1 when the table cannot be read; `*marked` counts the workers
 * marked.
 */
static long foreign_at_mount_point(vol *v, const char *when, size_t *marked, bool mark)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, i;
	long rows = 0;

	*marked = 0;
	if (!v->mp_valid || ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK)
		return -1;
	for (i = 0; i < n; i++) {
		bool stops;

		if (strcmp(m[i].path, v->mp.path) != 0)
			continue;
		rows++;
		pthread_mutex_lock(&g_mw_mu);
		stops = ntfsmac_mw_foreign_stops(&m[i], g_back.e, g_back.n);
		pthread_mutex_unlock(&g_mw_mu);
		NTFSMAC_LOGE("%s: %s, %s is mounted already (%s, owner %u, f_fsid %016llx): not the worker's mount%s",
			     v->bsd, when, v->mp.path, m[i].fuse ? "FUSE" : "not FUSE", (unsigned)m[i].owner,
			     (unsigned long long)m[i].id,
			     !mark                  ? " (log only: no other volume is stopped)"
			     : m[i].fuse && !stops ? " (a mount of the earlier daemon: no other volume is stopped)"
						   : "");
		if (stops && mark)
			*marked += stray_for_uid(v, &m[i]);
	}
	free(m);
	return rows;
}

/*
 * T-M7-31, section 4.1 step 8: right before the worker is spawned nothing may be mounted at its
 * mount point, which the daemon has just made and published. Anything there is not the worker's
 * (it has not started): the attach fails closed and no worker is spawned. NONE when the path is
 * free; otherwise the reason: STRAY_MOUNT when a FUSE mount there belongs to a user with live
 * workers (they are stopped as for a stray mount), MOUNT_POINT for any other row, SPAWN when the
 * table cannot be read. `mark` false (the retry right after a first start that exited 21, whose own
 * dead row may still be there; owner decision 2026-12-04): rows are logged, nobody is stopped, and
 * the reason is MOUNT_POINT.
 */
static ntfsmac_vol_reason prespawn_check(vol *v, bool mark)
{
	size_t marked = 0;
	long rows = foreign_at_mount_point(v, mark ? "before the worker is spawned"
						   : "before the retry after exit 21", &marked, mark);

	if (rows < 0)
		NTFSMAC_LOGE("%s: the mount table could not be read before the worker's start; no worker is "
			     "started", v->bsd);
	return ntfsmac_mw_prespawn_reason(rows, marked);
}

typedef struct prespawn_arg {
	vol *v;
	bool mark;
} prespawn_arg;

static ntfsmac_vol_reason prespawn_cb(void *p)
{
	prespawn_arg *a = p;

	return prespawn_check(a->v, a->mark);
}

static bool stopping_cb(void *p)
{
	(void)p;
	return stopping();
}

/*
 * T-M7-62 (M7-F02): the last look before every spawn of a worker. The stop is read again here, so
 * that an attach that passed the stop checks before its session (refuse_stopping) but met SIGTERM
 * during `volmark set` starts no worker: the reason is then STOPPING and the session is ended the
 * clean way by the caller. Otherwise prespawn_check(), and the stop is read once more after a look
 * that found the path free.
 */
static ntfsmac_vol_reason spawn_gate(vol *v, bool mark)
{
	prespawn_arg a;

	a.v = v;
	a.mark = mark;
	return ntfsmac_mw_spawn_gate(stopping_cb, prespawn_cb, &a);
}

/*
 * T-M7-31: the worker ended (not killed first: by itself, or at the daemon's stop) and its mount
 * point is still listed. If the recorded row is among the rows, say so plainly. Log only (as for exit 21: the row may be the
 * worker's own, left by a crash): no other volume is stopped; the teardown force-unmounts the path.
 */
static void note_row_after_exit(vol *v)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, i;
	bool has_id, listed = false;
	uint64_t id;

	pthread_mutex_lock(&g_mu);
	has_id = v->mnt_has_id;
	id = v->mnt_id;
	pthread_mutex_unlock(&g_mu);
	if (!has_id || ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK)
		return;
	for (i = 0; i < n; i++)
		if (m[i].fuse && m[i].id == id && strcmp(m[i].path, v->mp.path) == 0)
			listed = true;
	free(m);
	if (listed)
		NTFSMAC_LOGW("%s: the worker ended (not killed first) and its recorded mount (f_fsid %016llx) is "
			     "still listed after its exit: logged only, no other volume is stopped; it is "
			     "force-unmounted now", v->bsd, (unsigned long long)id);
}

/* FUSE rows at `path` in the mount table now; 0 when it cannot be read. */
static size_t fuse_rows_now(const char *path)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, r;

	if (ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK)
		return 0;
	r = ntfsmac_mw_fuse_rows_at(m, n, path);
	free(m);
	return r;
}

/* ------------------------------------------------------------------ */
/* Worker teardown (section 4.5)                                       */
/* ------------------------------------------------------------------ */

static void timer_stop(vol *v)
{
	if (v->timer != NULL) {
		dispatch_source_cancel(v->timer);
		dispatch_release(v->timer);
		v->timer = NULL;
	}
}

/* Poll until the child is reaped or `ms` pass. */
static bool reap_within(vol *v, unsigned ms, int *exit_status)
{
	unsigned waited = 0;

	for (;;) {
		bool exited = false;
		ntfsmac_dmn_status st;

		if (v->worker.pid <= 1)
			return true;
		st = ntfsmac_child_poll(&v->worker, &exited, exit_status);
		if (st != NTFSMAC_DMN_OK) {
			*exit_status = -1; /* not our child any more: nothing left to wait for */
			/* the process is gone (ESRCH): no ntfsmac_child_abandon(), the list could reap a reused pid */
			v->worker.pid = -1;
			return true;
		}
		if (exited)
			return true;
		if (waited >= ms)
			return false;
		ntfsmac_sleep_ms(20);
		waited += 20;
	}
}

/*
 * A forced unmount of the volume's own mount point (/Volumes/<leaf>, made by the daemon: root
 * unmounts it, section 6 rule 4), bounded. With the test seam --fail-forced-unmount-file naming
 * this volume, it reports a failure and unmounts nothing (I-DMN-30).
 */
#if defined(NTFSMAC_TEST_SEAMS)
/* True when the seam file `path` holds this volume's BSD name (an optional newline after it). */
static bool seam_names_vol(const char *path, const vol *v)
{
	char buf[40];
	ssize_t n;
	int fd;

	if (path == NULL)
		return false;
	fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
	n = fd >= 0 ? read(fd, buf, sizeof buf - 1) : -1;
	if (fd >= 0)
		(void)close(fd);
	if (n <= 0)
		return false;
	buf[n] = '\0';
	buf[strcspn(buf, "\n")] = '\0';
	return strcmp(buf, v->bsd) == 0;
}
#endif

static ntfsmac_dmn_status force_unmount_vol(vol *v)
{
#if defined(NTFSMAC_TEST_SEAMS)
	if (seam_names_vol(g_opt.fail_fu_file, v)) {
		NTFSMAC_LOGW("%s: test seam: the forced unmount of %s is not made", v->bsd, v->mp.path);
		return NTFSMAC_DMN_E_IO;
	}
#endif
	return ntfsmac_mw_force_unmount(v->mp.path, FORCE_UNMOUNT_MS);
}

/*
 * T-M7-27: a forced unmount of the volume's mount with the verify-after wait of section 4.5 (up to
 * UNMOUNT_VERIFY_POLLS looks, UNMOUNT_VERIFY_STEP_MS apart, while the mount is still listed), so
 * that a mount that FSKit drops a moment late is not taken as left. Returns the last look (1, 0 or
 * -1 as mount_seen()); a table that cannot be read is looked at again too, and -1 at the end counts
 * as still there (T-M7-67, ntfsmac_volrec_keep_after_look()).
 */
static int force_unmount_look(vol *v, const char *why)
{
	ntfsmac_dmn_status st = force_unmount_vol(v);
	int after = vol_mount_seen(v);
	unsigned i;

	for (i = 0; ntfsmac_volrec_may_be_mounted(after) && i < UNMOUNT_VERIFY_POLLS; i++) {
		ntfsmac_sleep_ms(UNMOUNT_VERIFY_STEP_MS);
		after = vol_mount_seen(v);
	}
	NTFSMAC_LOGW("%s: forced unmount of the volume (%s): %s%s", v->bsd, why, ntfsmac_dmn_status_name(st),
		     after > 0   ? " (still mounted)"
		     : after < 0 ? " (the mount table cannot be read: counted as still mounted)"
				 : "");
	return after;
}

/*
 * T-M7-67: the look, then the forced unmount when the look did not say "gone". True when the record
 * must keep the mount point (the mount is still listed, or the table could not be read).
 */
static bool mount_left_after_force(vol *v, const char *why)
{
	int seen = mount_look(v), after = 0;

	if (seen < 0)
		NTFSMAC_LOGW("%s: the mount table cannot be read (%s): %s counts as still mounted", v->bsd, why,
			     v->mp.path);
	if (ntfsmac_volrec_may_be_mounted(seen))
		after = force_unmount_look(v, why);
	return ntfsmac_volrec_keep_after_look(seen, after);
}

/* The record has no mount point any more: the watcher forgets the volume's mount. */
static void mp_clear(vol *v)
{
	v->mp_valid = false;
	pthread_mutex_lock(&g_mu);
	v->mountpoint[0] = '\0';
	v->mnt_has_id = false;
	v->mp_kept = false;
	v->mp_left_table = false;
	pthread_mutex_unlock(&g_mu);
	v->keep_tries = 0;
	v->keep_gen++; /* a retry still queued finds nothing to do */
}

static void keep_schedule(vol *v);

/* The record keeps the mount point, and a bounded retry cleans it up later. */
static void mp_keep(vol *v)
{
	pthread_mutex_lock(&g_mu);
	mw_timer_set(true); /* T-M7-92: the watcher looks whether the mount leaves the table */
	v->mp_kept = true;
	pthread_mutex_unlock(&g_mu);
	v->keep_tries = 0;
	keep_schedule(v);
}

/* What is left of a mount point. */
typedef enum kept_left {
	KEPT_NOTHING,   /* the record has no mount point any more */
	KEPT_MOUNT,     /* the mount may still be there */
	KEPT_DIRECTORY  /* the mount is gone, but its directory gives no answer yet (T-M7-138) */
} kept_left;

/*
 * Remove the directory of a mount that is gone; the record then forgets the mount point. With no answer in time
 * macOS is still busy with the unmount (T-M7-138): the record keeps the mount point, and from now on takes a
 * mount at the path as its own only by its identity (own_mount_seen()). With an answer the unmount has ended,
 * and when that was without success, the mount is listed again.
 */
static kept_left mp_remove(vol *v, unsigned timeout_ms)
{
	ntfsmac_dmn_status st = ntfsmac_mw_remove_mountpoint(&v->mp, timeout_ms,
							     timeout_ms > MP_REMOVE_MS ? stopping : NULL);

	if (st == NTFSMAC_DMN_E_TIMEOUT) {
		NTFSMAC_LOGW("%s: no answer about the directory %s, macOS is still busy with its unmount: it is left "
			     "for now", v->bsd, v->mp.path);
		pthread_mutex_lock(&g_mu);
		v->mp_left_table = true;
		pthread_mutex_unlock(&g_mu);
		return KEPT_DIRECTORY;
	}
	if (st != NTFSMAC_DMN_OK) {
		if (ntfsmac_volrec_may_be_mounted(mount_look(v))) {
			NTFSMAC_LOGW("%s: the unmount of %s ended and the mount is still there", v->bsd, v->mp.path);
			return KEPT_MOUNT;
		}
		NTFSMAC_LOGW("%s: the mount point directory was left: %s", v->bsd, ntfsmac_dmn_status_name(st));
	}
	mp_clear(v);
	return KEPT_NOTHING;
}

/*
 * Section 4.5 step 7 and the end of a failed start: what the record keeps of the mount point
 * (T-M7-27, ntfsmac_volrec_keep_mount()). The descriptor goes in every case (T-M7-32). While the
 * mount is still there the record keeps the path, the directory's identity and the mount's f_fsid:
 * the watcher then takes that mount as this volume's own (not live) and does not stop the user's
 * other workers for it, and a bounded retry unmounts it later. Otherwise the directory is removed
 * (only by device and inode, only when empty) and the record forgets the mount point. A directory that
 * cannot be looked at yet is kept too, for the same retry; a daemon that stops leaves it (T-M7-138).
 */
static void mp_finish(vol *v, bool still_mounted)
{
	if (!v->mp_valid)
		return;
	ntfsmac_mountpoint_release(&v->mp);
	if (ntfsmac_volrec_keep_mount(still_mounted))
		NTFSMAC_LOGW("%s: %s is still mounted: the record keeps it, and the forced unmount is tried "
			     "again every %u s, at most %u times", v->bsd, v->mp.path, KEEP_RETRY_S, KEEP_RETRY_MAX);
	else if (mp_remove(v, MP_REMOVE_MS) == KEPT_NOTHING)
		return;
	mp_keep(v);
}

/* T-M7-27: the clean-up of a kept mount point: a forced unmount while the mount is there, then the directory. */
static kept_left kept_cleanup(vol *v, const char *why)
{
	kept_left left;
	int again = 0;

	if (!v->mp_valid)
		return KEPT_NOTHING;
	do {
		if (mount_left_after_force(v, why)) /* T-M7-67: an unreadable table keeps the record */
			return KEPT_MOUNT;
		left = mp_remove(v, MP_REMOVE_MS);
	} while (left == KEPT_MOUNT && !again++); /* T-M7-138: it came back after the look: once more */
	if (left == KEPT_NOTHING)
		NTFSMAC_LOGI("%s: the mount left after the teardown is gone (%s)", v->bsd, why);
	return left;
}

/*
 * T-M7-138, in an attach: macOS can be busy with the unmount of an earlier session for about a minute, and
 * until then no call that names its mount point returns. Such a name is waited for here, where the daemon
 * can still stop, and not in the kernel: with `pv` the names that the mount point of this volume can get
 * (another disk of the same name, or this disk attached again), without it the directory that the record
 * kept, which kept_cleanup() has just tried; it is removed as soon as it answers, but the mount can be there
 * again, so the caller cleans up once more. One child waits, however long it takes. False: no answer in
 * MP_BUSY_WAIT_MS, or the daemon stops.
 */
static bool mp_name_wait(vol *v, const ntfsmac_probe_verdict *pv)
{
	if (pv != NULL && ntfsmac_mw_probe_mountpoint(NULL, pv->label, pv->label_len, pv->serial, MP_REMOVE_MS, NULL) !=
				  NTFSMAC_DMN_E_TIMEOUT)
		return true;
	NTFSMAC_LOGW("%s: macOS is still busy with an unmount under the name of this volume: the attach waits for it, "
		     "up to %u s", v->bsd, MP_BUSY_WAIT_MS / 1000u);
	if (pv != NULL ? ntfsmac_mw_probe_mountpoint(NULL, pv->label, pv->label_len, pv->serial, MP_BUSY_WAIT_MS,
						     stopping) == NTFSMAC_DMN_E_TIMEOUT
		       : mp_remove(v, MP_BUSY_WAIT_MS) == KEPT_DIRECTORY)
		return false;
	NTFSMAC_LOGI("%s: the name of this volume answers again: the attach goes on", v->bsd);
	return true;
}

typedef struct keep_job {
	vol *v;
	unsigned life; /* v->life when it was scheduled: a record taken over since is not this volume */
	unsigned gen;  /* v->keep_gen when it was scheduled: only the last scheduled job acts */
} keep_job;

static void keep_retry(void *arg)
{
	keep_job *j = arg;
	vol *v = j->v;
	ntfsmac_vol_state s = vol_state(v);
	bool stale = stopping() || j->life != v->life || j->gen != v->keep_gen || !v->mp_valid ||
		     s == NTFSMAC_VOL_MOUNTED || s == NTFSMAC_VOL_UNMOUNTING || s == NTFSMAC_VOL_MOUNTING;

	free(j);
	if (stale)
		return;
	v->keep_tries++;
	if (kept_cleanup(v, "retry") == KEPT_NOTHING) {
		/* M7-D02: the mount may have been all that kept the device busy */
		devbusy_revise(v, "the kept mount is gone", false);
		kept_claim_release(v);
		return;
	}
	if (v->keep_tries < KEEP_RETRY_MAX)
		keep_schedule(v);
	else
		NTFSMAC_LOGE("%s: %s is still mounted, its unmount has not ended, or the mount table cannot be "
			     "read, after %u tries; the next attach of the volume or "
			     "its removal tries again", v->bsd, v->mp.path, v->keep_tries);
}

/* The next retry of a kept mount point, KEEP_RETRY_S from now on the volume's queue. */
static void keep_schedule(vol *v)
{
	keep_job *j;

	if (stopping())
		return;
	j = calloc(1, sizeof *j);
	if (j == NULL) {
		NTFSMAC_LOGE("%s: no memory for the retry of the kept mount point", v->bsd);
		return;
	}
	j->v = v;
	j->life = v->life;
	j->gen = ++v->keep_gen;
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)KEEP_RETRY_S * NSEC_PER_SEC), v->q, j,
			 keep_retry);
}

typedef struct td_args {
	bool worker_reaped;
	int exit_status;
	bool kill_first;
	const stray_arg *stray; /* stray_run(): the stray mounts to unmount after the kill, none when the
				 * check could not decide (`row` false); NULL otherwise */
} td_args;

/*
 * Rule 3 of the clean-session proof (section 7): the unmount was seen before the worker ended.
 * Two things count, nothing else: the daemon's own successful (or still running) unmount call,
 * and the Disk Arbitration report that macFUSE's disk of this volume's mount disappeared. A mount
 * that is merely gone does not count: killing the FSKit module process ends the mount without
 * either, and what the kernel still held for the worker is lost (T-M5-05).
 */
static void note_unmount_call(vol *v, ntfsmac_dmn_status st)
{
	/* Only OK counts, and only when no mount is left: a timeout can also mean that every
	 * unmount(2) got EBUSY, and the mount is then still there. */
	bool still = v->mp_valid && mount_present(v->mp.path);

	pthread_mutex_lock(&g_mu);
	ntfsmac_uev_note_unmount_call(&v->uev, st, still);
	pthread_mutex_unlock(&g_mu);
}

static void note_unmount_failed(vol *v)
{
	pthread_mutex_lock(&g_mu);
	ntfsmac_uev_unmount_failed(&v->uev);
	pthread_mutex_unlock(&g_mu);
}


/*
 * One bounded unmount with the verify-after rule: an OK or "not a mount" answer counts only when
 * the mount table agrees (found with a mount that outlived an EINVAL answer). Logs the request,
 * the child's result with the real errno, the duration and the mount's presence afterwards.
 * `src` says who asked: cli, device-error or shutdown. The caller has checked v->mp_valid.
 * `busy` NULL: no search for a holder after E_BUSY. The search goes through every process of the
 * system, so only a caller that uses the pid passes a pointer.
 */
static ntfsmac_dmn_status unmount_checked(vol *v, const char *src, bool force, unsigned retries,
					  unsigned timeout_ms, pid_t *busy)
{
	ntfsmac_mw_um_info info;
	ntfsmac_dmn_status st, answer;
	bool still;
	unsigned i;

	NTFSMAC_LOGI("%s: unmount requested by %s (%s)", v->bsd, src, force ? "force" : "plain");
	pthread_mutex_lock(&g_mu);
	ntfsmac_eject_own_unmount(&v->eject);
	pthread_mutex_unlock(&g_mu);
	(void)ntfsmac_mw_take_handed_over(); /* forget an older one of this thread */
	st = ntfsmac_mw_unmount_bounded_ex(v->mp.path, force, retries, timeout_ms, busy, &info);
	v->um_child = ntfsmac_mw_take_handed_over();
	v->um_end = ntfsmac_mono_ms();
#if defined(NTFSMAC_TEST_SEAMS)
	if (!force && st == NTFSMAC_DMN_OK && seam_names_vol(g_opt.stall_pu_file, v)) {
		NTFSMAC_LOGW("%s: test seam: the plain unmount worked and is reported as a time-out", v->bsd);
		st = NTFSMAC_DMN_E_TIMEOUT;
	}
#endif
	answer = st;
	v->um_raw = answer;
	still = mount_present(v->mp.path);
	for (i = 0; still && (st == NTFSMAC_DMN_OK || st == NTFSMAC_DMN_E_STATE) && i < UNMOUNT_VERIFY_POLLS; i++) {
		ntfsmac_sleep_ms(UNMOUNT_VERIFY_STEP_MS);
		still = mount_present(v->mp.path);
	}
	st = ntfsmac_unmount_verify(st, still);
	NTFSMAC_LOGI("%s: unmount by %s: status %s, child exit %d, errno %d, %u ms, mount %s afterwards", v->bsd,
		     src, ntfsmac_dmn_status_name(answer), info.child_code, info.err, info.ms,
		     still ? "present" : "gone");
	if (st != answer)
		NTFSMAC_LOGW("%s: unmount answered %s but %s is still mounted", v->bsd,
			     ntfsmac_dmn_status_name(answer), v->mp.path);
	/* Evidence (rule 3) takes the raw answer: "not a mount any more" with the mount gone is a mount
	 * that merely vanished and must not count as our unmount (T-M5-05). Only a real OK does. */
	note_unmount_call(v, answer == NTFSMAC_DMN_OK ? st : answer);
	return st;
}

/*
 * T-M7-60, after an unmount call that did not answer OK: true when the mount is gone all the same
 * (ntfsmac_unmount_outcome_of() gives STILL_RUNNING). The volume must then stay Unmounting: the
 * kernel has removed the mount, and the unmount(2) call can stay in the kernel for minutes while
 * macFUSE's module writes the volume's data. The tick follows the worker and runs the teardown when
 * it ends, as after an unmount that answered OK; the unmount child that timed out was killed and,
 * if it could not be reaped, is on the list of unreaped children (ntfsmac_mw_track_unreaped()).
 * False: the mount is still there, and the caller sends UNMOUNT_BUSY (back to Mounted). The mount
 * table is read again here: a mount that went in between is gone for good.
 */
static bool unmount_still_running(vol *v, ntfsmac_dmn_status st, const char *src)
{
	/* T-M7-67: a table that cannot be read is no proof that the mount is gone: back to Mounted. */
	bool present = v->mp_valid && ntfsmac_volrec_may_be_mounted(mount_look(v));

	if (ntfsmac_unmount_failed_event(st, present) != NTFSMAC_VEV_COUNT_)
		return false;
	if (v->um_raw != st)
		NTFSMAC_LOGW("%s: unmount by %s answered %s (raw answer %s) but the mount is gone: the unmount "
			     "is still running (the file system may still be writing its data)",
			     v->bsd, src, ntfsmac_dmn_status_name(st), ntfsmac_dmn_status_name(v->um_raw));
	else
		NTFSMAC_LOGW("%s: unmount by %s answered %s but the mount is gone: the unmount is still running "
			     "(the file system may still be writing its data)",
			     v->bsd, src, ntfsmac_dmn_status_name(st));
	return true;
}

/*
 * The end of an unmount call that did not answer OK, for a volume in Unmounting: back to Mounted
 * (UNMOUNT_BUSY, the evidence of the call cleared) while the mount is present, else it stays
 * Unmounting (unmount_still_running()). True when it went back to Mounted.
 */
static bool unmount_settle(vol *v, ntfsmac_dmn_status st, const char *src)
{
	if (unmount_still_running(v, st, src))
		return false;
	note_unmount_failed(v);
	(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT_BUSY, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
	return true;
}

/*
 * The worker has ended after a plain unmount that the daemon did not make: the DA report may
 * still be on its way (it can arrive after the worker's exit). Wait for it, bounded; a module
 * death never produces it, so that case ends here after the bound with the session not clean.
 */
static void wait_unmount_evidence(vol *v)
{
	unsigned waited = 0;

	for (;;) {
		ntfsmac_unmount_ev e;

		pthread_mutex_lock(&g_mu);
		e = v->uev;
		pthread_mutex_unlock(&g_mu);
		if (!ntfsmac_uev_wait_more(&e, waited, DA_SEEN_WAIT_MS, stopping()))
			break;
		ntfsmac_sleep_ms(50);
		waited += 50;
	}
}

/*
 * T-M7-30: the end of a session whose `volmark clear` was killed and not reaped. That volmark may
 * still hold the device, and no device check can see it (it runs as `nobody`), so the record keeps
 * the claim until the disk goes (`volmark_held`). True when the result leaves no such volmark.
 */
static bool volmark_end_note(vol *v, const ntfsmac_session_end_result *r)
{
	if (ntfsmac_session_end_device_free(r))
		return true;
	pthread_mutex_lock(&g_mu);
	v->volmark_held = true;
	pthread_mutex_unlock(&g_mu);
	NTFSMAC_LOGE("%s: volmark clear could not be reaped after SIGKILL and may still hold the device: the "
		     "claim stays until the disk goes", v->bsd);
	return false;
}

/* M7-D02: may a killed and unreaped child of this record still hold the device (fail closed)? */
static bool unreaped_holds(vol *v)
{
	ntfsmac_unreaped_rec r;

	pthread_mutex_lock(&g_mu);
	r = v->unreaped;
	pthread_mutex_unlock(&g_mu);
	/* outside g_mu: the list has a mutex of its own */
	return ntfsmac_unreaped_may_hold(&r, r.pid > 1 && ntfsmac_mw_pending_has(r.pid));
}

/*
 * T-M7-33: the end of a teardown or of a failed start lets go of the worker handle, right after its
 * device check. A worker that got SIGKILL and was not reaped in time (its pid is still in the handle)
 * goes to the list of unreaped children (ntfsmac_child_abandon), which mw_check() reaps; a worker
 * start killed and not reaped is there already (`start_unreaped`, M7-D02). The record keeps the pid:
 * once it is reaped, the device is checked once more (devbusy_recheck_run). One that the full list
 * did not take is never followed: the device stays busy until the disk goes. Returns
 * unreaped_holds(): true, the caller must not count the device free. On the volume's queue.
 */
static bool worker_abandon(vol *v, ntfsmac_child *child)
{
	pid_t pid = child->start_unreaped ? child->start_unreaped_pid : child->pid, earlier;
	bool stuck = child->start_unreaped || child->pid > 1;
	bool taken = ntfsmac_child_abandon(child), earlier_pending;

	if (stuck) {
		if (!child->start_unreaped && !taken)
			pid = -1;
		child->start_unreaped = false; /* handed over once */
		child->start_unreaped_pid = -1;
		pthread_mutex_lock(&g_mu);
		earlier = v->unreaped.pid; /* only this queue sets a pid above 1 */
		pthread_mutex_unlock(&g_mu);
		earlier_pending = earlier > 1 && ntfsmac_mw_pending_has(earlier);
		pthread_mutex_lock(&g_mu);
		if (pid > 1)
			mw_timer_set(true); /* T-M7-92: the watcher queues the re-check */
		ntfsmac_unreaped_hand_over(&v->unreaped, pid, earlier_pending);
		pthread_mutex_unlock(&g_mu);
		if (pid > 1)
			NTFSMAC_LOGW("%s: the worker (pid %d) was not reaped in time: it is reaped later, and the "
				     "device is checked again then", v->bsd, (int)pid);
		else
			NTFSMAC_LOGE("%s: the worker was not reaped in time and cannot be followed: the device "
				     "counts as busy until the disk goes", v->bsd);
	}
	return unreaped_holds(v);
}

/*
 * Is `path` the mount point of another volume of the daemon than `v` (being mounted, mounted or kept)? Not
 * that of a kept record whose mount has left the table: it unmounts only its own mount there (T-M7-138).
 */
static bool other_volume_mount_point(const vol *v, const char *path)
{
	bool found = false;
	const vol *o;

	pthread_mutex_lock(&g_mu);
	for (o = g_vols; o != NULL && !found; o = o->next)
		found = o != v && !(o->mp_kept && o->mp_left_table) && o->mountpoint[0] != '\0' &&
			strcmp(o->mountpoint, path) == 0;
	pthread_mutex_unlock(&g_mu);
	return found;
}

/*
 * The stray mounts in `sa` go, each with a time bound. A path is the user's to change, so root never
 * unmounts it: the unmount is made by a child that has become the user (the kernel lets a user
 * unmount only mounts of their own). Review item 3.
 *
 * The table is read right before each unmount: two requests can hold the same mount (the last look
 * and the watcher's, or those of two volumes of one user), and the user's own mount can be below it.
 * Only a mount that the look found is unmounted, and only while no other one is at its path but the own
 * mount of `v` (ntfsmac_mw_stray_unmount_ok).
 *
 * Never at the mount point of another volume: stray_for_uid() gives one of those, and that volume
 * unmounts it itself. This request can have waited for the queue of `v` through a whole mount wait, so
 * the other volume can be attached again by now with a healthy mount there; f_fsid values are reused,
 * so the f_fsid alone does not tell the two apart. The mount point of `v` itself is not left out: `v`
 * is being taken down. The table is read before the registry: a volume's mount point is published
 * before its worker starts, so its mount is never taken for another's.
 *
 * Outside a teardown (`teardown` false: a failed start, and what is left of one) not once the daemon
 * stops, as the last look: each unmount can take FORCE_UNMOUNT_MS, and all of them together more than
 * the stop allows for all volumes.
 */
static void stray_unmount(const vol *v, const stray_arg *sa, bool teardown)
{
	size_t i;

	for (i = 0; i < sa->npaths; i++) {
		ntfsmac_mw_mount *m = NULL;
		size_t n = 0;
		ntfsmac_mw_read rd;
		ntfsmac_mw_stray_um um;
		ntfsmac_dmn_status st;
		uint64_t own;
		bool has_own;

		if (!teardown && stopping()) {
			NTFSMAC_LOGW("%s: the daemon is stopping: up to %zu stray mount(s) are not unmounted", v->bsd,
				     sa->npaths - i);
			return;
		}
		rd = ntfsmac_mw_list(&m, &n) == NTFSMAC_DMN_OK ? NTFSMAC_MW_READ_OK : NTFSMAC_MW_READ_FAILED;
		pthread_mutex_lock(&g_mu);
		own = v->mnt_id;
		has_own = v->mnt_has_id && strcmp(v->mountpoint, sa->paths[i]) == 0;
		pthread_mutex_unlock(&g_mu);
		um = ntfsmac_mw_stray_unmount_ok(rd, m, n, sa->uid, sa->paths[i],
						 (const char (*)[NTFSMAC_MW_PATH_MAX])sa->paths, sa->ids, sa->npaths,
						 has_own ? &own : NULL);
		free(m);
		if (um == NTFSMAC_MW_SU_UNREADABLE)
			NTFSMAC_LOGE("%s: the mount table cannot be read: a stray mount is left, because what is "
				     "at its path now is not known", v->bsd);
		if (um == NTFSMAC_MW_SU_NOT_ALONE)
			NTFSMAC_LOGE("%s: a stray mount is left, because another mount is at its path too", v->bsd);
		if (um != NTFSMAC_MW_SU_UNMOUNT)
			continue;
		if (other_volume_mount_point(v, sa->paths[i])) {
			NTFSMAC_LOGW("%s: a stray mount at the mount point of another volume is left to that volume",
				     v->bsd);
			continue;
		}
		st = ntfsmac_mw_unmount_as_user(sa->paths[i], sa->uid, sa->gid, FORCE_UNMOUNT_MS);
		NTFSMAC_LOGW("%s: forced unmount of a stray mount (as the user): %s", v->bsd,
			     ntfsmac_dmn_status_name(st));
	}
}

/*
 * Section 6 rule 2, one helper for the two ends of a worker: the teardown (`td`) and, with `td` NULL,
 * a failed start (T-M7-78). A worker that mounted something and then ended before the next look at
 * the table would escape: look once more while it still counts as live (review item 5), then
 * unmount the stray mounts. `late` is what the look found; `late->found` without `late->row` is a look
 * that could not be judged. The caller has killed and reaped the worker. On the volume's queue.
 *
 * In a teardown that stray_run() asked for, the list of this look is used and not the one that
 * stray_run() was given: until the kill the worker could mount again, at the same path too, and
 * nobody looks for that worker's mounts any more. What was given and is still there is in the new
 * list also, and a mount that does not answer is tried once. The given list is used when this look
 * has no path: it was not judged, or it was left out because the daemon stops. A known stray mount
 * must go then too: the next start looks only in /Volumes, and the next baseline would take it.
 *
 * The teardown stops counting the worker as live before the unmounts. A failed start does so only
 * at its end (settle_failed_spawn()): what a process that outlived the worker mounts until then is
 * still judged, and stray_run() unmounts it.
 *
 * In a failed start this only looks: the caller stores the reason first and then unmounts, because the
 * unmounts can take FORCE_UNMOUNT_MS each, and `status` would name the wrong reason until then.
 */
static void stray_last_look(vol *v, const td_args *td, stray_arg *late)
{
	bool given = td != NULL && td->stray != NULL; /* logged by the look that found them */

	memset(late, 0, sizeof *late);
	if (!stopping())
		(void)mw_check(-1, v, late);
	late->gid = v->wk_gid; /* mw_check() has set the uid */
	if (late->row && !(given && td->stray->row))
		NTFSMAC_LOGE("%s: the worker ended, and a FUSE mount of its user is not a volume of this daemon", v->bsd);
	else if (!given && late->found && td != NULL)
		NTFSMAC_LOGE("%s: the worker ended, and the mounts of its user could not be checked: the session is "
			     "not clean", v->bsd);
	else if (!given && late->found)
		NTFSMAC_LOGW("%s: the worker ended, and its user's FUSE mounts could not be judged: the reason of "
			     "the failed start stays", v->bsd);
	if (td != NULL) {
		pthread_mutex_lock(&g_mu);
		v->wk_live = false;
		pthread_mutex_unlock(&g_mu);
	}
	if (td != NULL)
		stray_unmount(v, given && late->npaths == 0 ? td->stray : late, true);
}

/*
 * One step for the teardown and both ends of a failed start: nothing of the worker's user may still hold
 * the device. A leftover of the worker is killed, the handle is let go of (T-M7-33: a worker not reaped in
 * time is reaped later, not dropped), and the busy state of the volume is noted. `*check` is what the look
 * said; the result is what counts: E_BUSY also for a child that was killed and not reaped, which the look
 * cannot see (M7-F05 review, M7-D02). On the volume's queue.
 */
static ntfsmac_dmn_status device_settle(vol *v, ntfsmac_child *child, bool mount_left, ntfsmac_dmn_status *check)
{
	unsigned killed = 0;
	ntfsmac_dmn_status dc;

	*check = ntfsmac_child_device_check(child, &killed);
	dc = ntfsmac_devbusy_after_start(worker_abandon(v, child), *check);
	pthread_mutex_lock(&g_mu);
	ntfsmac_devbusy_note(&v->device_busy, dc, mount_left);
	ntfsmac_relook_note(&v->relook, *check, child->look_pid, false, ntfsmac_mono_ms()); /* T-M7-149 */
	if (v->relook.wanted)
		mw_timer_set(true); /* T-M7-92: the watcher queues the next look */
	pthread_mutex_unlock(&g_mu);
	if (killed > 0)
		NTFSMAC_LOGW("%s: %u process(es) that held the device were killed", v->bsd, killed);
	return dc;
}

/* ---- the eject of the whole disk (T-M7-98, section 4.5 step 4): what eject.c and eject_run.c ask ---- */

static bool eject_stopping_cb(void *ctx)
{
	(void)ctx;
	return stopping();
}

static bool eject_gone_cb(void *ctx)
{
	const vol *v = ctx;
	bool gone;

	pthread_mutex_lock(&g_mu);
	gone = v->eject.gone;
	pthread_mutex_unlock(&g_mu);
	return gone;
}

static ntfsmac_dmn_status eject_below_cb(void *ctx, const char *whole, ntfsmac_media_list *out)
{
	(void)ctx;
	return ntfsmac_media_below(whole, out);
}

/* Is a volume with this name mounted or in work here, or may a process still hold its device? */
static bool eject_in_work_cb(void *ctx, const char *bsd)
{
	const vol *v;
	bool busy = false, rw;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL && v->sm.state != NTFSMAC_VOL_GONE) {
		ntfsmac_volume_in_use(&v->sm, v->session_mode, &busy, &rw);
		busy = busy || v->sm.state == NTFSMAC_VOL_PROBING || v->sm.state == NTFSMAC_VOL_DECIDING ||
		       v->repairs != 0 || v->wk_live || v->mp_kept || v->device_busy || v->volmark_held;
	}
	pthread_mutex_unlock(&g_mu);
	return busy;
}

static ntfsmac_dmn_status eject_ask_cb(void *ctx, const char *bsd, ntfsmac_da_eject_fn done, void *dctx)
{
	ntfsmac_da *da = da_hold();
	ntfsmac_dmn_status st = da != NULL ? ntfsmac_da_eject(da, bsd, done, dctx) : NTFSMAC_DMN_E_STATE;

	(void)ctx;
	da_drop(da);
	return st;
}

/* The user asked for an eject and the teardown is over. */
static void eject_disk(vol *v, bool clean, ntfsmac_session_report report)
{
	const ntfsmac_eject_ops ops = {v, eject_stopping_cb, eject_gone_cb, da_describe_sys, eject_below_cb,
				       ntfsmac_eject_mounted, eject_in_work_cb, eject_ask_cb};
	ntfsmac_eject_run_in in;

	memset(&in, 0, sizeof in);
	copy_str(in.bsd, sizeof in.bsd, v->bsd);
	in.clean = clean;
	in.report = report;
	in.limit_ms = EJECT_ANSWER_MS;
	pthread_mutex_lock(&g_mu);
	copy_str(in.media_path, sizeof in.media_path, v->eject.media_path);
	copy_str(in.label, sizeof in.label, v->label);
	pthread_mutex_unlock(&g_mu);
	ntfsmac_eject_run(v->q, &in, &ops);
}

/*
 * After the worker is gone (or is made to go): section 4.5 steps 2 to 4 and the H1 steps. On the
 * volume's queue. The volume must be Mounted or Unmounting.
 */
static void vol_teardown(vol *v, const td_args *a)
{
	int exit_status = a->exit_status;
	bool unmount_first, still_mounted = false;
	bool device_held;
	ntfsmac_dmn_status st;
	ntfsmac_teardown_end end;
	ntfsmac_vol_state state = vol_state(v);
	stray_arg late;
	bool stray, row;
	bool eject = false, eject_clean = false, by_force = false;
	ntfsmac_session_report report = NTFSMAC_SREPORT_UNCLEAN;

	if (state != NTFSMAC_VOL_MOUNTED && state != NTFSMAC_VOL_UNMOUNTING)
		return;
	if (state == NTFSMAC_VOL_MOUNTED)
		(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
	timer_stop(v);

	/* 1. The worker and its whole tree, first: a hijacked one must not mount again. */
	if (!a->worker_reaped && v->worker.pid > 1) {
		if (a->kill_first)
			(void)ntfsmac_child_kill_group(&v->worker);
		if (!reap_within(v, REAP_WAIT_MS, &exit_status)) {
			NTFSMAC_LOGE("%s: the worker was not reaped in time; going on without it (it is handed to "
				     "the list of unreaped children below)", v->bsd);
			exit_status = -1;
		}
	}
	/*
	 * 2. The last look, and the extra mounts of a hijacked worker: those that stray_run() was given,
	 * or those found now. A look that could not be judged counts as found (fail closed); `row` says
	 * which of the two it was, for the reason and the notice.
	 */
	stray_last_look(v, a, &late);
	stray = a->stray != NULL || late.found;
	row = (a->stray != NULL && a->stray->row) || late.row;

	/* 3. The channel, to its end. */
	if (v->errrd >= 0) {
		st = ntfsmac_errwatch_drain(&v->ew, v->errrd, NTFSMAC_ERRWATCH_EOF_WAIT_MS);
		if (st != NTFSMAC_DMN_OK)
			NTFSMAC_LOGW("%s: the session channel did not end: %s", v->bsd,
				     ntfsmac_dmn_status_name(st));
	}

	/*
	 * 4. The mount. "Unmount seen before the exit" is read from the table now: a worker that
	 * ended after FUSE_DESTROY leaves no mount; one that crashed leaves it, and it is then
	 * removed by force (the worker is gone, section 4.5 step 1).
	 */
	if (v->mp_valid) {
		ntfsmac_unmount_ev ev;

		/* T-M7-67: a table that cannot be read is no proof that the mount is gone (-1). */
		int seen = mount_look(v);
		bool gone = !ntfsmac_volrec_may_be_mounted(seen);

		/* Only a worker that ended by itself with exit 0 can still make a clean session. */
		if (gone && exit_status == 0 && !stray && !a->kill_first)
			wait_unmount_evidence(v);
		pthread_mutex_lock(&g_mu);
		ev = v->uev;
		pthread_mutex_unlock(&g_mu);
		unmount_first = ntfsmac_unmount_seen(gone, ev.requested, ev.da_seen);
		if (gone && !unmount_first)
			NTFSMAC_LOGW("%s: the mount ended with no unmount request of ours and no Disk "
				     "Arbitration report of one (the macFUSE module died?): the session is "
				     "not clean", v->bsd);
		if (seen < 0)
			NTFSMAC_LOGW("%s: the mount table cannot be read: %s counts as still mounted, and the "
				     "session is not clean", v->bsd, v->mp.path);
		if (seen > 0 && a->worker_reaped && !a->kill_first && !stray)
			note_row_after_exit(v);
		if (!gone) {
			/*
			 * The session's device descriptor (s->fd) stays open here: the journal step below
			 * still needs it to write the entry and the marker. The unmount child does not
			 * inherit it (ntfsmac_mw_run_child() closes every descriptor >= 3 in the child).
			 */
			by_force = true;
			still_mounted = ntfsmac_volrec_keep_after_look(seen, force_unmount_look(v, "teardown"));
		}
	} else {
		unmount_first = true;
	}

	/* 5. Nothing of the worker's user may still hold the device. */
	(void)device_settle(v, &v->worker, still_mounted, &st);
	device_held = !ntfsmac_settle_device_free(st, false, true); /* the holder alone: the rest has its own line */
	if (device_held)
		NTFSMAC_LOGE("%s: the device is not proven free (%s): the session is not clean", v->bsd,
			     ntfsmac_dmn_status_name(st));

	/* 6. The session: journal, marker, descriptor (section 4.5 step 3). */
	if (v->session != NULL) {
		jq_end_arg ea;
		ntfsmac_teardown_facts tf;
		ntfsmac_teardown_note note;
		bool session_ok;

		memset(&ea, 0, sizeof ea);
		ea.sess = v->session;
		ea.ew = &v->ew;
		ea.unmount_first = unmount_first;
		ea.exit_status = exit_status;
		/* "mark the session failed in the journal": a stray mount, or a holder of the device that
		 * could not be cleared, so the entry and the marker stay and the next attach is ro. */
		ea.note_error_first = stray || device_held;
		dispatch_sync_f(g_journal_q, &ea, jq_end);
		session_ok = ea.st == NTFSMAC_DMN_OK;
		(void)volmark_end_note(v, &ea.res);
		if (!session_ok)
			NTFSMAC_LOGE("%s: the session could not be settled (%s)", v->bsd,
				     ntfsmac_dmn_status_name(ea.st));
		tf.stray = row;
		tf.unchecked = stray && !row;
		tf.settled = session_ok;
		tf.clear_interrupted = ea.res.clear_interrupted;
		tf.device_held = device_held;
		tf.write_error_told = v->write_error_noted;
		tf.entry_gone = ea.res.entry_gone;
		tf.report = ea.res.report;
		note = ntfsmac_teardown_notice(&tf);
		report = tf.report;
		eject_clean = ntfsmac_teardown_eject_clean(&tf, by_force, a->kill_first, exit_status);
		pthread_mutex_lock(&g_mu);
		eject = ntfsmac_eject_wanted(&v->eject, v->uev.requested, ntfsmac_mono_ms());
		pthread_mutex_unlock(&g_mu);
		/* one notice after a clean end: when it is known what became of the disk (step 9) */
		if (note.post && !(eject && eject_clean))
			notify(v, note.kind, note.reason);
		ntfsmac_session_free(v->session);
		v->session = NULL;
		pthread_mutex_lock(&g_mu);
		session_forget(v);
		pthread_mutex_unlock(&g_mu);
	}

	/*
	 * 7. The mount point directory, only if the mount is gone; the descriptors. A mount that is still
	 * there keeps its record (T-M7-27, mp_finish).
	 */
	mp_finish(v, still_mounted);
	if (v->errrd >= 0) {
		close(v->errrd);
		v->errrd = -1;
	}
	v->want_unmount = false;
	pthread_mutex_lock(&g_mu);
	ntfsmac_uev_reset(&v->uev);
	pthread_mutex_unlock(&g_mu);

	/* 8. Report the volume detached. */
	end = ntfsmac_teardown_event(row, stray && !row, still_mounted);
	(void)sm_apply(v, end.ev, NTFSMAC_VMODE_NONE, end.reason, NULL);

	/* 9. The whole disk (section 4.5 step 4), when the user asked for an eject. */
	if (eject)
		eject_disk(v, eject_clean, report);
}

static void stray_run(void *p)
{
	stray_arg *sa = p;
	vol *v = sa->v;
	td_args a;
	ntfsmac_vol_state s;
	ntfsmac_vol_reason reason;
	ntfsmac_mw_stray_act act;

	pthread_mutex_lock(&g_mu);
	v->stray_pending = false;
	s = v->sm.state;
	reason = v->sm.reason;
	pthread_mutex_unlock(&g_mu);
	act = ntfsmac_mw_stray_action(s, reason, sa->npaths);
	if (act.teardown) {
		memset(&a, 0, sizeof a);
		a.kill_first = true;
		a.stray = sa;
		vol_teardown(v, &a);
	}
	/*
	 * The volume is Failed or Gone: the start failed while this request waited for the queue. The
	 * failed start has looked for itself (settle_failed_spawn()), so most of the time nothing is left.
	 */
	if (act.refail) /* before the unmounts, which can take long: `status` shows the reason meanwhile */
		sm_refail(v, NTFSMAC_VREASON_STRAY_MOUNT, "the watcher found a stray mount during the failed start");
	if (act.unmount)
		stray_unmount(v, sa, false);
	if (act.notice)
		notify(v, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL);
	free(sa);
}

/* One plain unmount request after a device error; later a forced one. */
static void unmount_after_error(vol *v)
{
	ntfsmac_dmn_status st;
	ntfsmac_ume_in in;
	bool force = false;

	if (!v->mp_valid)
		return;
	/*
	 * Five plain attempts, one every 2 s (vol_tick), then the volume is failing anyway: 10 to 12 s when
	 * each is refused at once, about 45 s when each runs into PLAIN_UNMOUNT_MS. Then forced ones, with a
	 * pause and a limit (T-M7-147): a worker that is stopped keeps the mount for as long as it is stopped,
	 * and it is not killed for that (T-M7-138).
	 */
	memset(&in, 0, sizeof in);
	in.tries = v->unmount_tries;
	in.mount_seen = v->unmount_tries > NTFSMAC_UME_PLAIN_TRIES ? mount_seen(v->mp.path) : 1;
	in.child_left = v->um_child == -1 || (v->um_child > 1 && ntfsmac_mw_pending_has(v->um_child));
	in.since_ms = ntfsmac_mono_ms() - v->um_end;
	switch (ntfsmac_unmount_error_decide(&in)) {
	case NTFSMAC_UME_WAIT:
		return;
	case NTFSMAC_UME_STOP:
		NTFSMAC_LOGE("%s: still mounted after the last forced unmount for the write error: no more tries. They "
			     "begin again with an `ntfsmac unmount` request; the end of the worker or of the disk also "
			     "removes the mount", v->bsd);
		v->want_unmount = false;
		return;
	case NTFSMAC_UME_PLAIN:
		break;
	case NTFSMAC_UME_FORCE:
		force = true;
		break;
	}
	v->unmount_tries++;
	/* Every unmount has a time bound: a stopped worker can hold unmount(2) for minutes. Nobody is told
	 * who holds the volume, so no holder is searched for (NULL). */
	st = unmount_checked(v, "device-error", force, force ? 0u : 1u,
			     force ? FORCE_UNMOUNT_MS : PLAIN_UNMOUNT_MS, NULL);
	/* Only a mount that is really gone ends the retries. It is gone also when the call did not
	 * answer in time (T-M7-60): the volume is Unmounting then, as after an answer of OK, and the
	 * worker's end runs the teardown. */
	if (st == NTFSMAC_DMN_OK || unmount_still_running(v, st, "device-error")) {
		v->want_unmount = false;
		if (vol_state(v) == NTFSMAC_VOL_MOUNTED)
			(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
	} else if (force && v->um_child != 0) {
		/* -1: nobody can see its end, so the tries only begin again with a request */
		NTFSMAC_LOGW("%s: this unmount call was killed and is still in the kernel: no other is made after the "
			     "write error before %s", v->bsd,
			     v->um_child == -1 ? "an `ntfsmac unmount` request" : "it has ended");
	}
}

/*
 * T-M7-147: somebody asks for the unmount that the daemon wants too since the write error. If this request does
 * not work either, the forced tries go on, also when their limit was reached. Their pause and their look at the
 * child of the last call stay. Before the first forced one nothing changes: those tries still run.
 */
static void unmount_error_again(vol *v)
{
	if (!v->write_error_noted || v->unmount_tries <= NTFSMAC_UME_PLAIN_TRIES)
		return;
	v->want_unmount = true;
	v->unmount_tries = NTFSMAC_UME_PLAIN_TRIES + 1u;
}

/* The 250 ms supervision of a mounted volume's worker. */
static void vol_tick(void *p)
{
	vol *v = p;
	bool exited = false;
	int es = -1;
	ntfsmac_dmn_status st;
	ntfsmac_vol_state s = vol_state(v);

	if (v->timer == NULL || (s != NTFSMAC_VOL_MOUNTED && s != NTFSMAC_VOL_UNMOUNTING))
		return;
	v->tick_count++;
	if (v->errrd >= 0)
		(void)ntfsmac_errwatch_pump(&v->ew, v->errrd);
	/* First `E` record or a broken channel (section 7). */
	if (!v->write_error_noted && v->session != NULL &&
	    (v->ew.flags & (NTFSMAC_EW_SAW_E | NTFSMAC_EW_PROTOCOL_ERROR)) != 0u) {
		char when[16];
		struct tm tm;

		v->write_error_noted = true;
		dispatch_sync_f(g_journal_q, v->session, jq_note_error);
		if (localtime_r(&v->started, &tm) == NULL || strftime(when, sizeof when, "%H:%M", &tm) == 0)
			when[0] = '\0';
		notify(v, NTFSMAC_NOTIFY_WRITE_ERROR, when[0] != '\0' ? when : NULL);
		v->want_unmount = true;
		v->unmount_tries = 0;
	}
	if (v->worker.pid > 1) {
		st = ntfsmac_child_poll(&v->worker, &exited, &es);
		if (st != NTFSMAC_DMN_OK) {
			exited = true;
			es = -1;
			v->worker.pid = -1; /* gone (ESRCH), as in reap_within(): nothing to hand over */
		}
		if (exited) {
			td_args a;

			memset(&a, 0, sizeof a);
			a.worker_reaped = true;
			a.exit_status = es;
			vol_teardown(v, &a);
			return;
		}
	}
	/*
	 * T-M7-60: a Mounted volume whose mount left the mount table while the worker runs (a Finder or
	 * `umount` eject that the daemon did not make, or a mount that went after a refused unmount, also
	 * after the safety net below): after heavy writes the module can still write for minutes, so the
	 * volume goes to Unmounting and the status says so. Looked at once a second (every 4th tick), and
	 * only two looks in a row that find the mount gone count; the worker's exit is handled above
	 * first. A pending device-error unmount stays pending: in Unmounting it finds "not a mount" or
	 * makes no call, which is harmless. The evidence of section 7 is not touched: the Disk Arbitration report still
	 * decides whether the session is clean.
	 */
	if ((v->tick_count % 4u) == 0u) {
		bool alive = v->worker.pid > 1;
		int seen = s == NTFSMAC_VOL_MOUNTED && v->mp_valid && alive ? mount_seen(v->mp.path) : -1;

		if (ntfsmac_mount_gone_while_mounted(&v->gone_reads, s, v->mp_valid, alive, seen)) {
			NTFSMAC_LOGW("%s: mount gone while the worker runs: the unmount is still running", v->bsd);
			pthread_mutex_lock(&g_mu);
			ntfsmac_eject_mount_gone(&v->eject, ntfsmac_mono_ms());
			pthread_mutex_unlock(&g_mu);
			(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
			return;
		}
	}
	/* Safety net: Unmounting only ends when the worker does. A mount that stays after an answer we
	 * trusted must not hold the volume there for ever. */
	if (s == NTFSMAC_VOL_UNMOUNTING && v->unmounting_since == 0u) {
		v->unmounting_since = ntfsmac_mono_ms();
	} else if (s != NTFSMAC_VOL_UNMOUNTING) {
		v->unmounting_since = 0u;
	} else if (v->um.waiting) {
		/* An indexer wait is running (ADR-028, up to INDEXER_WAIT_MS, longer than the 30 s bound): it ends
		 * itself with UNMOUNT_BUSY, so the stuck net is suspended meanwhile and starts over after it. */
		v->unmounting_since = ntfsmac_mono_ms();
	} else if (ntfsmac_unmount_stuck(v->unmounting_since, ntfsmac_mono_ms(), UNMOUNTING_STUCK_MS)) {
		/* T-M7-67: an unreadable table is no proof that the mount is gone */
		bool present = v->mp_valid && ntfsmac_volrec_may_be_mounted(mount_look(v));

		NTFSMAC_LOGW("%s: Unmounting for over %u s with the worker alive and the mount %s", v->bsd,
			     UNMOUNTING_STUCK_MS / 1000u,
			     present ? "present: back to Mounted"
				     : "gone: the unmount is still running, waiting for the worker to end");
		v->unmounting_since = ntfsmac_mono_ms(); /* the next look is one bound later */
		if (present) {
			note_unmount_failed(v);
			(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT_BUSY, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
			return;
		}
	}
	/* T-M7-148: none once the stop began: shutdown_vol() is behind this job, with its own calls */
	if (v->want_unmount && (v->tick_count % 8u) == 0u && !stopping())
		unmount_after_error(v);
}

static void timer_start(vol *v)
{
	v->tick_count = 0;
	v->unmounting_since = 0u;
	v->gone_reads = 0;
	v->timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, v->q);
	if (v->timer == NULL)
		return;
	dispatch_source_set_timer(v->timer, dispatch_time(DISPATCH_TIME_NOW, (int64_t)TICK_MS * NSEC_PER_MSEC),
				  (uint64_t)TICK_MS * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
	dispatch_set_context(v->timer, v);
	dispatch_source_set_event_handler_f(v->timer, vol_tick);
	dispatch_resume(v->timer);
}

/* ------------------------------------------------------------------ */
/* Attach (section 4.1)                                                */
/* ------------------------------------------------------------------ */

typedef struct attach_req {
	vol *v;
	bool automatic;
	bool request_ro;
	bool console_retry;        /* the attach at login (console_retry_run, T-M7-23); only it sets this */
	unsigned mount_rq;         /* the `mount` request it serves (vol.mount_rq_next), or 0 */
	dispatch_semaphore_t done; /* signalled at the end; may be NULL. Retained by the sender. */
} attach_req;

/*
 * The one place that makes a request for attach_run() (T-M7-85). NULL without memory, which is logged here. So
 * that this leaves nothing behind, a caller asks for it before it takes the disk from the system. Only an
 * appearance cannot, its claim is made in the Disk Arbitration callback: appeared_run() gives the disk back.
 */
static attach_req *attach_req_new(vol *v, bool automatic, bool request_ro, dispatch_semaphore_t done)
{
	attach_req *rq = calloc(1, sizeof *rq);

	if (rq == NULL) {
		NTFSMAC_LOGE("%s: no memory for the attach: it is not started", v->bsd);
		return NULL;
	}
	rq->v = v;
	rq->automatic = automatic;
	rq->request_ro = request_ro;
	rq->done = done;
	if (done != NULL)
		dispatch_retain(done);
	return rq;
}

static void attach_done(attach_req *rq)
{
	if (rq->done != NULL) {
		dispatch_semaphore_signal(rq->done);
		dispatch_release(rq->done);
	}
	free(rq);
}

/*
 * Worker failed to start or to mount: settle what exists, in the order of section 4.5. True when
 * the device is proven free afterwards: no mount at the mount point and no process holding the
 * device (T-M7-11 review: only then may another driver have the disk).
 *
 * T-M7-78: a worker that ran can have made a stray mount before it failed. It is looked for and
 * unmounted as in the teardown; `*stray` then says so, the reason becomes STRAY_MOUNT and the
 * caller sends that notice (attach_fail()). The caller has applied MOUNT_FAILED before this
 * call (T-M7-37), so the reason is changed here and not chosen by the caller.
 */
static bool settle_failed_spawn(vol *v, int rd, int wr, bool *stray)
{
	bool mount_left, vm_free, refail;
	stray_arg late;
	ntfsmac_dmn_status dc, check;
	jq_end_arg ea;
	ntfsmac_errwatch ew;

	/* v->worker holds the handle; its pid is above 1 only if the process was not reaped yet. */
	if (v->worker.pid > 1) {
		int es;

		(void)ntfsmac_child_kill_group(&v->worker);
		(void)reap_within(v, REAP_WAIT_MS, &es);
	}
	/*
	 * Only a mount with a path counts here. A look that could not be judged has nothing to unmount,
	 * and the entry and the marker stay in any case, so the reason of the failed start is kept.
	 */
	stray_last_look(v, NULL, &late);
	*stray = late.npaths > 0;
	pthread_mutex_lock(&g_mu);
	refail = ntfsmac_mw_stray_action(v->sm.state, v->sm.reason, late.npaths).refail;
	pthread_mutex_unlock(&g_mu);
	if (refail)
		sm_refail(v, NTFSMAC_VREASON_STRAY_MOUNT, "the worker of the failed start had made a stray mount");
	stray_unmount(v, &late, false);
	mount_left = v->mp_valid && mount_left_after_force(v, "failed start"); /* T-M7-67 */
	/* A holder that remains changes nothing below: this session never gets a proof of a clean end. */
	dc = device_settle(v, &v->worker, mount_left, &check);
	if (wr >= 0)
		close(wr);
	if (rd >= 0)
		close(rd);
	/* No proof of a clean session exists: the entry and the marker stay (section 7). */
	ntfsmac_errwatch_init(&ew);
	memset(&ea, 0, sizeof ea);
	ea.sess = v->session;
	ea.ew = &ew;
	ea.exit_status = -1;
	dispatch_sync_f(g_journal_q, &ea, jq_end);
	vm_free = volmark_end_note(v, &ea.res);
	ntfsmac_session_free(v->session);
	v->session = NULL;
	pthread_mutex_lock(&g_mu);
	session_forget(v);
	v->wk_live = false;
	pthread_mutex_unlock(&g_mu);
	mp_finish(v, mount_left); /* T-M7-27: one rule with the teardown */
	return ntfsmac_settle_device_free(dc, mount_left, vm_free);
}

/*
 * The worker never started (T-M7-21): ntfsmac_spawn_worker() returned before any program of its
 * start chain ran (`child.ran` false), so nothing but volmark wrote to the volume. The session
 * ends the clean way (device sync, volmark clear, entry removal: ntfsmac_session_abort_unstarted);
 * a step that fails ends it as "not clean", as for a worker that ran (section 7). True
 * when the device is proven free afterwards, as for settle_failed_spawn().
 */
static bool settle_unstarted(vol *v, ntfsmac_child *child, int rd, int wr)
{
	bool mount_left, vm_free;
	ntfsmac_dmn_status dc, check;
	jq_abort_arg aa;

	if (wr >= 0)
		close(wr);
	if (rd >= 0)
		close(rd);
	memset(&aa, 0, sizeof aa);
	aa.sess = v->session;
	dispatch_sync_f(g_journal_q, &aa, jq_abort);
	vm_free = volmark_end_note(v, &aa.res);
	NTFSMAC_LOGI("%s: the worker did not start; the session was ended (%s)", v->bsd,
		     aa.res.entry_removed ? "marker cleared, entry removed"
		     : aa.res.entry_gone  ? "marker cleared, entry removed, but a power cut may bring it back"
					  : "its journal entry, if it has one, stays");
	ntfsmac_session_free(v->session);
	v->session = NULL;
	/*
	 * T-M7-31: a mount that another program put on the mount point before the worker's start
	 * (prespawn_check) is removed by force: the path is /Volumes/<leaf>, which the daemon made for
	 * this attach in a root-owned parent, so root unmounts nothing but what covers that directory
	 * (the rule of section 4.5 for the daemon's own mount points). One that stays is kept (T-M7-27).
	 */
	mount_left = v->mp_valid && mount_left_after_force(v, "unstarted"); /* T-M7-67 */
	/* a forked copy of the daemon that could not report its exec failure held the device too */
	dc = device_settle(v, child, mount_left, &check);
	pthread_mutex_lock(&g_mu);
	session_forget(v);
	v->wk_live = false;
	if (child->dev_known)
		v->worker = *child; /* M7-D02: the device that a later re-check looks at */
	pthread_mutex_unlock(&g_mu);
	mp_finish(v, mount_left);
	return ntfsmac_settle_device_free(dc, mount_left, vm_free);
}

/* The notice of an attach that ended without a mount (ntfsmac_attach_end_of()). */
static void attach_tell(vol *v, ntfsmac_attach_notice n, ntfsmac_vol_reason why)
{
	if (n == NTFSMAC_ATTACH_NOTICE_STRAY)
		notify(v, NTFSMAC_NOTIFY_STRAY_MOUNT, NULL);
	else if (n == NTFSMAC_ATTACH_NOTICE_REASON)
		notify_token(v, NTFSMAC_NOTIFY_REFUSED, ntfsmac_report_vreason_token(why));
}

/* What the failed start of a worker left, for attach_fail(). */
typedef enum attach_failed {
	FAILED_UNSTARTED,   /* no program of the start chain ran in this session: it ends the clean way */
	FAILED_RAN,         /* a worker ran; it may still run, and its mount may be there */
	FAILED_SECOND_MOUNT /* the same, and a second FUSE mount is at the volume's mount point */
} attach_failed;

/*
 * Every end of an attach after its session began (T-M7-87): Failed with reason `why`, then the clean-up,
 * then the notice. Both pipe ends are closed (-1: not open). True when the device is proven free.
 */
static bool attach_fail(vol *v, ntfsmac_child *child, int rd, int wr, ntfsmac_vol_reason why, attach_failed how)
{
	ntfsmac_attach_end end;
	bool free_now, stray = false;

	/* first: a `mount` request that waits sees the end now, not after the slow clean-up (T-M7-37) */
	(void)sm_apply(v, NTFSMAC_VEV_MOUNT_FAILED, NTFSMAC_VMODE_NONE, why, NULL);
	if (how == FAILED_UNSTARTED) {
		free_now = settle_unstarted(v, child, rd, wr);
	} else {
		/*
		 * The owner of a stacked mount, on another volume, is found first: the worker is still live
		 * and its f_fsid recorded, so the watcher judges the other row stray before the forced
		 * unmount can take it away (which row a forced unmount removes depends on the order of the
		 * stacked mounts).
		 */
		if (how == FAILED_SECOND_MOUNT)
			(void)mw_check(-1, NULL, NULL);
		if (child != &v->worker)
			v->worker = *child; /* of a dropped retry too: the first start's device is checked */
		free_now = settle_failed_spawn(v, rd, wr, &stray); /* kills the worker, removes the mount */
	}
	v->errrd = -1;
	end = ntfsmac_attach_end_of(why, !free_now, stray || how == FAILED_SECOND_MOUNT);
	attach_tell(v, end.notice, why);
	return end.device_free;
}

#define WORKER_RETRY_DELAY_MS 1500u

static void log_worker_exit(const vol *v, const ntfsmac_child *child)
{
	char how[48];

	ntfsmac_child_exit_text(child, how, sizeof how);
	NTFSMAC_LOGW("%s: the worker %s before the mount appeared", v->bsd, how);
}

/*
 * The one retry of the worker start (section 4.1 step 8). Every fact must hold, or the failure is
 * settled as it always was (ntfsmac_attach_retry_ok()): the start chain exited on its own with the
 * worker's exit status 21 (never a timeout, never a refused vector), the session channel carried no
 * S record, nothing is mounted at the mount point, no process of the user holds the device and none
 * had to be killed for that, and the mount table shows no stray mount of this worker's user. The
 * looks end at the first "no": the later ones change something (a leftover is killed) or take time.
 */
static bool worker_retry_ok(vol *v, ntfsmac_dmn_status st, ntfsmac_child *child, int rd)
{
	ntfsmac_retry_facts f;
	stray_arg sa;
	size_t i;

	memset(&f, 0, sizeof f);
	memset(&sa, 0, sizeof sa);
	f.exit_refused = ntfsmac_spawn_retry_wanted(st, child);
	if (!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_EXIT))
		return false;
	f.stopping = stopping();
	if (!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_STOP))
		return false;
	f.channel_read = ntfsmac_errwatch_pump(&v->ew, rd) == NTFSMAC_DMN_OK;
	f.channel_flags = v->ew.flags;
	if (!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_CHANNEL))
		return false;
	f.mount_seen = v->mp_valid ? mount_look(v) : 0;
	if (!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_MOUNT))
		return false;
	f.device_ok = ntfsmac_spawn_retry_device_ok(child);
	if (!ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_DEVICE))
		return false;
	f.table_judged = mw_check(-1, v, &sa);
	f.stray = sa.found;
	for (i = 0; i < sa.npaths; i++)
		NTFSMAC_LOGW("%s: no retry: stray mount %s", v->bsd, sa.paths[i]);
	return ntfsmac_attach_retry_ok(&f, NTFSMAC_RETRY_LOOK_TABLE);
}

/* The text of the note; of `policy_refused` for a decision that failed and has none. */
static const char *refuse_reason_for(ntfsmac_policy_note note)
{
	return ntfsmac_report_reason_text(note != NTFSMAC_POLICY_NOTE_NONE
						  ? ntfsmac_report_policy_note_token(note)
						  : ntfsmac_report_vreason_token(NTFSMAC_VREASON_POLICY_REFUSED));
}

/* The notification of a refused volume: the interrupted-marker text when the journal explains it. */
static void notify_refused(vol *v, const ntfsmac_probe_verdict *pv, ntfsmac_policy_note note,
			   bool have_entry, const ntfsmac_journal_entry *e)
{
	const char *remedy;
	ntfsmac_notify_kind k;

	if (!pv->is_ntfs)
		return; /* a disk that is not NTFS is none of our business: no noise */
	k = ntfsmac_notify_refused_kind(pv, note, have_entry, e, &remedy);
	notify(v, k, k == NTFSMAC_NOTIFY_REFUSED ? refuse_reason_for(note) : remedy);
}

/*
 * T-M7-31: once the worker's mount is there, exactly one FUSE mount is at the mount point, owned by
 * the worker's user, and it is the mount that the mount wait took (`id`, recorded for the volume
 * before this call, for every session). Anything else fails closed: false, and the caller tears the
 * volume down as for a stray mount. A table that cannot be read fails nothing here (the watcher
 * judges the next one). T-M7-12: the journal entry of a session that has one records the mount
 * (owner, f_fsid, f_mntfromname), so that a restart can tell it from another mount at the path.
 */
static ntfsmac_mw_identity mount_identity_check(vol *v, uid_t uid, uint64_t id)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0, hit = 0;
	ntfsmac_mw_identity r;
	jq_mount_arg a;

	if (!v->mp_valid)
		return NTFSMAC_MW_ID_OK;
	if (ntfsmac_mw_list(&m, &n) != NTFSMAC_DMN_OK) {
		NTFSMAC_LOGW("%s: the mount table could not be read; the mount is not recorded", v->bsd);
		return NTFSMAC_MW_ID_OK;
	}
	r = ntfsmac_mw_identity_at(m, n, v->mp.path, uid, id, &hit);
	if (r != NTFSMAC_MW_ID_OK) {
		NTFSMAC_LOGE("%s: %zu FUSE mount(s) at the mount point, the worker's (f_fsid %016llx) %s: %s", v->bsd,
			     ntfsmac_mw_fuse_rows_at(m, n, v->mp.path), (unsigned long long)id,
			     r == NTFSMAC_MW_ID_GONE ? "is gone" : "is not alone there",
			     r == NTFSMAC_MW_ID_GONE ? "a failed start" : "failing closed as a stray mount");
		free(m);
		return r;
	}
	if (ntfsmac_session_owns_entry(v->session)) {
		memset(&a, 0, sizeof a);
		a.sess = v->session;
		a.m = &m[hit];
		dispatch_sync_f(g_journal_q, &a, jq_note_mount);
		if (a.st != NTFSMAC_DMN_OK)
			NTFSMAC_LOGW("%s: it is not certain that the mount was recorded in the journal (%s)", v->bsd,
				     ntfsmac_dmn_status_name(a.st));
	}
	free(m);
	return NTFSMAC_MW_ID_OK;
}

/* The claim of section 4.1 step 3 (claim.c) on the real Disk Arbitration session. */
static ntfsmac_dmn_status claim_unmount(void *ctx, const char *bsd)
{
	ntfsmac_da *da = da_hold();
	ntfsmac_dmn_status st = da != NULL ? ntfsmac_da_unmount(da, bsd) : NTFSMAC_DMN_E_STATE;

	(void)ctx;
	da_drop(da);
	return st;
}

static ntfsmac_dmn_status claim_release(void *ctx, const char *bsd, bool mount_again)
{
	ntfsmac_da *da = da_hold();
	ntfsmac_dmn_status st = da != NULL ? ntfsmac_da_release(da, bsd, mount_again) : NTFSMAC_DMN_E_STATE;

	(void)ctx;
	da_drop(da);
	return st;
}

static const ntfsmac_claim_ops g_claim_ops = { NULL, claim_unmount, claim_release };

/*
 * Every end of the attach flow (T-M7-11): unless the volume is ours now (Mounting, Mounted), the
 * dissent goes and, when this daemon removed another driver's mount, the system is asked to
 * mount the disk again. Nothing of the claim outlives the attach.
 */
static void attach_finish(vol *v, bool device_free)
{
	bool we_unmounted, released;
	ntfsmac_vol_state end;
	ntfsmac_claim_keep keep;
	unsigned req_gen;

	pthread_mutex_lock(&g_mu);
	we_unmounted = v->rec.we_unmounted;
	v->rec.we_unmounted = false;
	/*
	 * a device an earlier clean-up could not prove free stays held, on every path (sticky); so does
	 * one that a volmark killed and not reaped may hold (T-M7-30)
	 */
	device_free = ntfsmac_claim_device_free(v->device_busy, v->volmark_held, device_free);
	keep = v->keep;
	req_gen = v->claim_req_gen;
	pthread_mutex_unlock(&g_mu);
	if (!device_free)
		NTFSMAC_LOGW("%s: the device is not proven free: the claim stays, nothing is mounted", v->bsd);
	we_unmounted = we_unmounted || keep.we_unmounted;
	end = vol_state(v);
	/* T-M7-33: `keep` says what a later re-check of the device may release (devbusy_recheck_run) */
	released = ntfsmac_claim_end(&g_claim_ops, v->bsd, end, we_unmounted, device_free, &keep);
	pthread_mutex_lock(&g_mu);
	/* a `mount` request since the read (op_mount_held) cleared `keep.busy`: not written back over it */
	v->keep = ntfsmac_claim_keep_merge(v->keep, keep, v->claim_req_gen == req_gen, released);
	if (released)
		v->dissent = false;
	pthread_mutex_unlock(&g_mu);
	if (released && we_unmounted)
		NTFSMAC_LOGI("%s: not mounted here; the system was asked to mount it again", v->bsd);
}

/*
 * The re-check of a volume's busy device when what made it busy may have ended: the unreaped child
 * was reaped (T-M7-33), the kept mount went, or a repair is asked for (M7-D02). On the volume's
 * queue. Only while the disk is there (state Gone: an old device identity, nothing is checked or
 * killed) and no session runs on the device (a session's end makes its own check): the device check
 * and the presence of the volume's mount revise the busy state (ntfsmac_devbusy_note). It stays busy
 * while a killed and unreaped child may hold the device (unreaped_holds), while the mount is there or
 * the table cannot be read (T-M7-67), and when no worker's device is known (E_STATE: nothing to
 * check). It says nothing about `volmark_held`. `again`: the last check gave no answer, and this is
 * the next one (T-M7-149).
 */
static void devbusy_revise(vol *v, const char *why, bool again)
{
	ntfsmac_dmn_status dc;
	bool busy, mount_left, last;
	unsigned killed = 0;

	pthread_mutex_lock(&g_mu);
	busy = v->device_busy;
	pthread_mutex_unlock(&g_mu);
	/* T-M7-28: no new work while the daemon stops */
	if (!busy || vol_state(v) == NTFSMAC_VOL_GONE || v->session != NULL || stopping())
		return;
	if (unreaped_holds(v)) {
		NTFSMAC_LOGW("%s: %s; a killed process that was not reaped may still hold the device: not proven "
			     "free", v->bsd, why);
		return;
	}
	dc = ntfsmac_child_device_check(&v->worker, &killed);
	mount_left = v->mp_valid && ntfsmac_volrec_may_be_mounted(mount_look(v)); /* T-M7-67 */
	pthread_mutex_lock(&g_mu);
	ntfsmac_devbusy_note(&v->device_busy, dc, mount_left);
	ntfsmac_relook_note(&v->relook, dc, v->worker.look_pid, again, ntfsmac_mono_ms());
	if (v->relook.wanted)
		mw_timer_set(true);
	last = ntfsmac_relook_undecided(dc) && !v->relook.wanted;
	busy = v->device_busy;
	pthread_mutex_unlock(&g_mu);
	NTFSMAC_LOGI("%s: %s; the device check says %s%s%s", v->bsd, why, ntfsmac_dmn_status_name(dc),
		     mount_left ? ", the mount may still be there" : "", busy ? ": not proven free" : ": free");
	if (last)
		NTFSMAC_LOGE("%s: no check of the device had a whole answer for more than 2 minutes: it counts as busy until "
			     "the disk goes, a repair is asked for or a later session ends", v->bsd);
	if (killed > 0)
		NTFSMAC_LOGW("%s: %u process(es) that held the device were killed", v->bsd, killed);
}

/*
 * After devbusy_revise(), on the volume's queue: when the last attach end kept the dissent only
 * because the device was not proven free (`keep.busy`) and it is free now, the claim is released as
 * that end would have released it, and a mount of another driver that the attach had removed is
 * asked for again (`keep.we_unmounted`). A volmark that may hold the device still keeps it (T-M7-30).
 * Not while a repair runs: the system could mount the disk under it, so the repair's end does it.
 */
static void kept_claim_release(vol *v)
{
	ntfsmac_vol_state s = vol_state(v);
	bool kept, dev_free, released, asked;
	unsigned req_gen;
	ntfsmac_claim_look look;
	ntfsmac_claim_keep keep;

	if (s == NTFSMAC_VOL_GONE || s == NTFSMAC_VOL_MOUNTING || s == NTFSMAC_VOL_MOUNTED ||
	    s == NTFSMAC_VOL_UNMOUNTING || v->session != NULL || stopping())
		return;
	/*
	 * The kept claim is taken here, under g_mu: a `mount` request that took the dissent for its
	 * attach clears `keep.busy` first (op_mount_held), so it is not released under that attach.
	 */
	pthread_mutex_lock(&g_mu);
	kept = v->keep.busy;
	keep = v->keep;
	req_gen = v->claim_req_gen;
	dev_free = ntfsmac_claim_device_free(v->device_busy, v->volmark_held, true);
	if (v->repairs != 0)
		kept = false;
	if (kept && dev_free)
		v->keep.busy = false;
	pthread_mutex_unlock(&g_mu);
	if (!kept || !dev_free)
		return;
	/*
	 * Last look before the release: a `mount` request that took the dissent since the read above
	 * (op_mount_held bumps `claim_req_gen` first) keeps it; its attach decides about the claim. g_mu
	 * is not held across the Disk Arbitration call (no slow call under g_mu), so a request that
	 * comes between this look and the release can still lose its dissent; its attach then takes it
	 * again (claim_again) and removes a mount the system made meanwhile: a needless mount and
	 * unmount, nothing worse. A repair that started since then also keeps it, and its end releases
	 * it (repair_end_run(), behind this job on this queue). One that starts after this look can meet
	 * the system's mount, as after any attach that released its claim.
	 */
	pthread_mutex_lock(&g_mu);
	look = ntfsmac_claim_last_look(v->claim_req_gen != req_gen, v->repairs);
	if (look == NTFSMAC_CLAIM_LOOK_LATER)
		v->keep.busy = true;
	pthread_mutex_unlock(&g_mu);
	if (look != NTFSMAC_CLAIM_LOOK_RELEASE)
		return;
	asked = keep.we_unmounted;
	released = ntfsmac_claim_end(&g_claim_ops, v->bsd, s, false, true, &keep);
	pthread_mutex_lock(&g_mu);
	if (released) {
		v->dissent = false;
		v->keep.we_unmounted = false;
	}
	pthread_mutex_unlock(&g_mu);
	if (released)
		NTFSMAC_LOGI("%s: the device is free now: the claim is released%s", v->bsd,
			     asked ? "; the system was asked to mount it again" : "");
}

/*
 * T-M7-33: the job of devbusy_recheck_queue(): the unreaped child has been reaped. Only while the
 * record still names that child (pid and hand-over count). Or the last check of the device gave no answer
 * and its child has ended or is given up (T-M7-149). `recheck_queued` stays set until the end, so the record is not taken
 * over meanwhile.
 */
static void devbusy_recheck_run(void *p)
{
	recheck_job *j = p;
	vol *v = j->v;
	bool mine, again;

	pthread_mutex_lock(&g_mu);
	mine = j->pid > 1 && v->unreaped.pid == j->pid && v->unreaped.gen == j->gen;
	if (mine)
		v->unreaped.pid = 0; /* reaped: it holds nothing any more */
	/* not when a check since then has decided it, or its own look still waits (T-M7-153) */
	again = j->again && v->relook.wanted && v->relook.pid == j->look;
	if (again)
		v->relook.wanted = false; /* the check that follows says whether there is one more */
	pthread_mutex_unlock(&g_mu);
	if (mine || again) {
		devbusy_revise(v, mine ? "the worker that was not reaped in time is gone"
				       : "the last check of the device had no whole answer", again);
		kept_claim_release(v);
	}
	pthread_mutex_lock(&g_mu);
	v->recheck_queued = false;
	pthread_mutex_unlock(&g_mu);
	free(j);
}

/*
 * Does passive mode (section 8.4) allow it? `manual` false: a dissent, and with it the automatic attach.
 * `manual` true: a `mount` request, which is refused only while another driver has the volume mounted
 * (`mounted`). Each call looks for other drivers again: one can be installed while the daemon runs. A
 * directory that cannot be read counts as passive mode.
 */
static bool passive_mode_allows(bool manual, bool mounted)
{
	ntfsmac_conflict_report r;

	(void)ntfsmac_conflict_detect(&r); /* `r` is filled in every case */
	return manual ? ntfsmac_passive_check_manual_mount(&r, mounted) == NTFSMAC_DMN_OK
		      : ntfsmac_passive_allows_claim(&r);
}

/*
 * The dissent is one per disk, not counted: an earlier attach that failed released it. Every
 * attach takes it again when it starts, when passive mode allows a dissent at all, so that an
 * attach queued after a failed one still holds Apple's driver off (T-M7-11 review).
 */
static void claim_again(vol *v)
{
	bool held;

	pthread_mutex_lock(&g_mu);
	held = v->dissent;
	pthread_mutex_unlock(&g_mu);
	if (held)
		return;
	if (passive_mode_allows(false, false) && da_dissent(v->bsd) == NTFSMAC_DMN_OK) {
		pthread_mutex_lock(&g_mu);
		v->dissent = true;
		pthread_mutex_unlock(&g_mu);
	}
}

static ntfsmac_doctor_ext_state ext_state_cb(void *ctx);

/*
 * The pre-flight of the attach (T-M7-21, section 7 macFUSE row): what is known to stop every
 * worker, checked after the policy decision and before the mount point, the journal entry and
 * volmark exist, so that a refusal here leaves nothing behind. NONE: go. Another reason: no
 * session; the caller closes descriptor A and leaves the disk to the system. The checks: macFUSE
 * (reason `macfuse`), then the libfuse root-only walk (reason `spawn`, T-M7-50).
 */
static ntfsmac_vol_reason attach_preflight(const vol *v, uid_t cuid)
{
	ntfsmac_preflight_result r;

	/* the helper asks for `cuid`, the user the worker would run as, and the answer is kept for it */
	r = ntfsmac_preflight_macfuse(NULL, ext_state_cb, &cuid, (long)cuid, ntfsmac_mono_ms());
	if (r != NTFSMAC_PREFLIGHT_GO) {
		NTFSMAC_LOGW("%s: %s: no session, the disk is left to the system", v->bsd,
			     ntfsmac_preflight_result_name(r));
		return NTFSMAC_VREASON_MACFUSE;
	}
	/*
	 * T-M7-50: only root can replace the libfuse that the worker loads (the directory can change
	 * after the install). Owner, mode and links only; access control lists are not read here.
	 */
	{
		ntfsmac_lib_check lc;
		size_t i;

		if (!ntfsmac_lib_root_only(NTFSMAC_LIBFUSE_PATH, 0, &lc)) {
			for (i = 0; lc.bad[i] != '\0'; i++) /* a link target is a user's text: log it plainly */
				if ((unsigned char)lc.bad[i] < 0x20 || (unsigned char)lc.bad[i] > 0x7e)
					lc.bad[i] = '?';
			NTFSMAC_LOGW("%s: %s %s, so a user other than root could replace %s: no session, the "
				     "disk is left to the system",
				     v->bsd, lc.bad, ntfsmac_lib_fail_name(lc.fail), NTFSMAC_LIBFUSE_PATH);
			return NTFSMAC_VREASON_SPAWN;
		}
	}
	return NTFSMAC_VREASON_NONE;
}

static void console_kick(void);

static void log_volmark_held(const vol *v)
{
	NTFSMAC_LOGE("%s: a volmark that could not be reaped may still hold the device: no new session "
		     "until the disk goes", v->bsd);
}

/*
 * An attach ends because nobody (or, `ev` REFUSED, somebody else than at its start) is at the console.
 * T-M7-23, in one critical section with the reason: what was asked, kept for the attach at login; and, only
 * when this is that attach, its queued mark (console_retry) goes, so that the watch counts the volume as
 * waiting again. An attach of an appearance or a request leaves the mark of a retry queued meanwhile alone.
 * Both before the kick: the watch's check runs on its own queue.
 */
static void no_console_end(vol *v, const attach_req *rq, ntfsmac_vol_event ev)
{
	ntfsmac_vol_result r;
	ntfsmac_vol_state before;

	pthread_mutex_lock(&g_mu);
	r = sm_apply_locked(v, ev, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NO_CONSOLE_USER, NULL, &before);
	if (r == NTFSMAC_VRES_OK) {
		v->console_ask.manual = !rq->automatic;
		v->console_ask.request_ro = rq->request_ro;
		if (rq->console_retry)
			v->console_retry = false;
	}
	pthread_mutex_unlock(&g_mu);
	(void)sm_applied(v, ev, before, r);
	console_kick();
}

/*
 * Every end of an attach before its session (T-M7-87). What was made so far goes: descriptor A, the two ends
 * of the session channel (-1: not open) and the mount point directory (no path: not made). Then the volume
 * is Failed with reason `why` (`word`: another word for `list` than the reason's own, or NULL), and the user
 * is told where ntfsmac_attach_end_of() says so. `held`: the mount of the last session or a volmark that
 * could not be reaped may still have the device. Returns whether the claim may end (attach_finish()).
 */
static bool attach_refuse(const attach_req *rq, int fd, ntfsmac_mountpoint *mp, int rd, int wr,
			  ntfsmac_vol_reason why, const char *word, bool held)
{
	vol *v = rq->v;
	/* nothing but this attach changes the state now: it runs on the volume's queue */
	ntfsmac_vol_event ev = vol_state(v) == NTFSMAC_VOL_PROBING ? NTFSMAC_VEV_PROBE_FAILED : NTFSMAC_VEV_REFUSED;
	ntfsmac_attach_end end = ntfsmac_attach_end_of(why, held, false);

	if (wr >= 0)
		close(wr);
	if (rd >= 0)
		close(rd);
	if (mp->path[0] != '\0') {
		ntfsmac_dmn_status st = ntfsmac_mountpoint_remove(mp);

		if (st != NTFSMAC_DMN_OK)
			NTFSMAC_LOGW("%s: the mount point directory was left: %s", v->bsd, ntfsmac_dmn_status_name(st));
		ntfsmac_mountpoint_release(mp); /* T-M7-32: also when the directory was left */
	}
	if (fd >= 0)
		g_real.close_fd(g_real.ctx, fd);
	if (why == NTFSMAC_VREASON_NO_CONSOLE_USER)
		no_console_end(v, rq, ev);
	else
		(void)sm_apply(v, ev, NTFSMAC_VMODE_NONE, why, word);
	attach_tell(v, end.notice, why);
	return end.device_free;
}

static void attach_run(void *arg)
{
	attach_req *rq = arg;
	vol *v = rq->v;
	ntfsmac_probe_verdict *pv = NULL;
	ntfsmac_session_begin_in *in = NULL;
	ntfsmac_disk_info info;
	ntfsmac_probe_run pr;
	ntfsmac_dmn_status st;
	jq_decide_arg da;
	jq_begin_arg ba;
	ntfsmac_worker_run wrun;
	ntfsmac_child child;
	ntfsmac_mountpoint mp;
	uid_t cuid = 0, uid_now = 0;
	gid_t cgid = 0, gid_now = 0;
	int fd = -1, rd = -1, wr = -1;
	bool mounted_ro = false, ro_final;
	ntfsmac_vol_mode mode;
	const char *ro_token;
	ntfsmac_policy_decision dec;
	ntfsmac_vol_reason why;
	bool accepted, device_free = true, vm_held, kept;
	kept_left left;
	char label[NTFSMAC_LABEL_PART_SIZE];

	memset(&ba, 0, sizeof ba);
	memset(&mp, 0, sizeof mp);
	mp.dirfd = -1;
	pthread_mutex_lock(&g_mu);
	accepted = ntfsmac_volume_accepts_mount(&v->sm);
	pthread_mutex_unlock(&g_mu);
	if (!accepted) {
		NTFSMAC_LOGW("%s: attach ignored in state %s", v->bsd, ntfsmac_vol_state_name(vol_state(v)));
		goto skipped;
	}
	if (sm_apply(v, NTFSMAC_VEV_START, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL) != NTFSMAC_DMN_OK)
		goto skipped;
	/*
	 * T-M7-37: every state this attach reaches from now on, Failed included, is its request's.
	 * Only an attach that a `mount` request asked for records its id: an attach of the system
	 * starts only after the request's attach has ended, so it must not hide that attach's result.
	 */
	if (rq->mount_rq != 0) {
		pthread_mutex_lock(&g_mu);
		v->mount_rq_started = rq->mount_rq;
		pthread_mutex_unlock(&g_mu);
	}
	/* T-M7-28: no attach starts while the daemon stops; the dissent is released as at a refusal */
	if (stopping()) {
		NTFSMAC_LOGW("%s: the daemon is stopping: no attach", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_STOPPING, NULL, false);
		goto out;
	}
	claim_again(v);
	/*
	 * T-M7-27: a mount of this volume that outlived its last teardown goes first. While it is still
	 * there, no worker is started (reason `unmount`): the record keeps it and its retry goes on. When only
	 * its directory is left, the attach waits for it (T-M7-138).
	 */
	kept = v->mp_valid;
	left = kept ? kept_cleanup(v, "attach") : KEPT_NOTHING;
	if (left == KEPT_DIRECTORY && mp_name_wait(v, NULL))
		left = kept_cleanup(v, "attach");
	if (left != KEPT_NOTHING) {
		NTFSMAC_LOGW("%s: the %s of the last session is still at %s: no new session", v->bsd,
			     left == KEPT_MOUNT ? "mount" : "unmount", v->mp.path);
		if (v->keep_tries >= KEEP_RETRY_MAX) {
			v->keep_tries = 0;
			keep_schedule(v);
		}
		device_free = attach_refuse(rq, fd, &mp, rd, wr,
					    stopping() ? NTFSMAC_VREASON_STOPPING : NTFSMAC_VREASON_UNMOUNT, NULL, true);
		goto out;
	}
	if (kept) /* M7-D02; the claim is decided by the end of this attach */
		devbusy_revise(v, "the kept mount is gone", false);
	/*
	 * T-M7-30: a volmark of an earlier session of this disk was killed and not reaped, and may still
	 * hold the device: no new session on it until the disk goes (reason `spawn`). Looked at again in
	 * jq_begin(): a repair can set it while this attach runs (M7-D01).
	 */
	pthread_mutex_lock(&g_mu);
	vm_held = v->volmark_held;
	pthread_mutex_unlock(&g_mu);
	if (vm_held) {
		log_volmark_held(v);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_SPAWN, NULL, true);
		goto out;
	}
	pv = calloc(1, sizeof *pv);
	in = calloc(1, sizeof *in);
	if (pv == NULL || in == NULL) {
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_PROBE_FAILED, NULL, false);
		goto out;
	}
	if (!console_ids(&cuid, &cgid)) {
		NTFSMAC_LOGW("%s: no user at the console: the worker cannot run, leaving the disk to the "
			     "system until a user logs in", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_NO_CONSOLE_USER, NULL, false);
		goto out;
	}

	/*
	 * Step 3: another driver may have the disk mounted. Only Apple's NTFS mount (or one of unknown
	 * kind) is removed; a disk that Disk Arbitration knows as another file system is left alone
	 * and not probed (T-M7-11).
	 */
	{
		bool mounted, took = false;
		char kind[sizeof v->rec.kind];
		ntfsmac_claim_result cr;

		pthread_mutex_lock(&g_mu);
		mounted = v->apple_mounted;
		copy_str(kind, sizeof kind, v->rec.kind);
		pthread_mutex_unlock(&g_mu);
		cr = ntfsmac_claim_take(&g_claim_ops, v->bsd, mounted, kind, &took);
		pthread_mutex_lock(&g_mu);
		if (cr == NTFSMAC_CLAIM_FREE)
			v->apple_mounted = false;
		v->rec.we_unmounted = took;
		pthread_mutex_unlock(&g_mu);
		if (cr == NTFSMAC_CLAIM_NOT_NTFS) {
			NTFSMAC_LOGI("%s: volume kind %s: not NTFS, left to the system", v->bsd, kind);
			device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_NOT_NTFS, NULL, false);
			goto out;
		}
		if (cr != NTFSMAC_CLAIM_FREE) {
			NTFSMAC_LOGW("%s: another driver's mount (kind %s) %s", v->bsd, kind[0] != '\0' ? kind : "unknown",
				     cr == NTFSMAC_CLAIM_OTHER_DRIVER ? "is left alone" : "could not be removed");
			device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_PROBE_FAILED, "other_driver", false);
			goto out;
		}
	}

	/* Step 4: descriptor A, the first 4096 bytes, the disk's identity, the probe. */
	fd = g_real.open_device(g_real.ctx, v->bsd, false);
	if (fd < 0 || g_real.read_block0(g_real.ctx, fd, in->block0) != 0) {
		NTFSMAC_LOGW("%s: the device could not be opened or read (errno %d)", v->bsd, errno);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_PROBE_FAILED, NULL, false);
		goto out;
	}
	st = da_describe(v->bsd, &info);
	if (st != NTFSMAC_DMN_OK) {
		/* a Disk Arbitration status, not an errno (E_STATE: Disk Arbitration was stopped) */
		NTFSMAC_LOGW("%s: the device could not be described (%s)", v->bsd, ntfsmac_dmn_status_name(st));
		why = st == NTFSMAC_DMN_E_STATE && stopping() ? NTFSMAC_VREASON_STOPPING : NTFSMAC_VREASON_PROBE_FAILED;
		device_free = attach_refuse(rq, fd, &mp, rd, wr, why, NULL, false);
		goto out;
	}
	copy_str(in->media_path, sizeof in->media_path, info.media_path);
	pr.device_fd = fd;
	pr.timeout_s = NTFSMAC_PROBE_LIMIT_S;
	st = ntfsmac_spawn_probe(&pr, pv); /* any failure leaves the fail-closed `unknown` verdict */
	if (st != NTFSMAC_DMN_OK)
		NTFSMAC_LOGW("%s: the probe did not give a verdict (%s); treating it as unknown", v->bsd,
			     ntfsmac_dmn_status_name(st));

	if (pv->is_ntfs)
		(void)ntfsmac_label_sanitize(pv->label, pv->label_len, pv->serial, label, sizeof label);
	else
		label[0] = '\0';
	pthread_mutex_lock(&g_mu);
	(void)ntfsmac_volrec_set_verdict(&v->rec, pv); /* the one place a verdict is stored */
	copy_str(v->label, sizeof v->label, label);
	pthread_mutex_unlock(&g_mu);
	/* After the verdict: a repair that finds the disk not Probing knows its codes (T-M7-81). */
	(void)sm_apply(v, NTFSMAC_VEV_PROBE_DONE, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);

	/* Step 5: the policy, with the journal (on the journal queue). */
	memset(&da, 0, sizeof da);
	da.verdict = pv;
	da.automatic = rq->automatic;
	da.request_ro = rq->request_ro;
	dispatch_sync_f(g_journal_q, &da, jq_decide);
	if (da.st != NTFSMAC_DMN_OK) {
		NTFSMAC_LOGE("%s: the policy decision failed (%s)", v->bsd, ntfsmac_dmn_status_name(da.st));
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_POLICY_REFUSED, NULL, false);
		notify_refused(v, pv, NTFSMAC_POLICY_NOTE_NONE, da.have_entry, &da.entry);
		goto out;
	}
	dec = da.out.policy.decision;
	NTFSMAC_LOGI("%s: probe state %s, decision %s", v->bsd, ntfsmac_probe_state_name(pv->state),
		     ntfsmac_policy_decision_name(dec));
	if (dec == NTFSMAC_POLICY_REFUSE) {
		/* the system handles the disk (step 5): attach_finish() releases it */
		if (ntfsmac_verdict_not_ntfs(pv))
			device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_NOT_NTFS, NULL, false);
		else
			device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_POLICY_REFUSED,
						    ntfsmac_report_policy_note_token(da.out.policy.note), false);
		notify_refused(v, pv, da.out.policy.note, da.have_entry, &da.entry);
		goto out;
	}

	/* T-M7-138: this can take a minute, so the checks that must not be old when the worker starts come after it. */
	if (!mp_name_wait(v, pv)) {
		bool stop = stopping();

		NTFSMAC_LOGW("%s: no mount point: %s", v->bsd,
			     stop ? "the daemon is stopping" : "macOS is still busy with an unmount of the same name");
		device_free = attach_refuse(rq, fd, &mp, rd, wr,
					    stop ? NTFSMAC_VREASON_STOPPING : NTFSMAC_VREASON_MOUNT_POINT, NULL, false);
		goto out;
	}
	if (!console_ids(&uid_now, &gid_now) || uid_now != cuid) {
		NTFSMAC_LOGW("%s: the user at the console has changed since the attach began: it ends", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_NO_CONSOLE_USER, NULL, false);
		goto out;
	}

	/* Pre-flight (T-M7-21): before the mount point, the journal entry and volmark exist. */
	why = attach_preflight(v, cuid);
	if (why != NTFSMAC_VREASON_NONE) {
		device_free = attach_refuse(rq, fd, &mp, rd, wr, why, NULL, false);
		goto out;
	}

	/*
	 * H1 baseline: the FUSE mounts that this user has now are known and never touched. It is taken
	 * before the worker is marked live (below), or every mount of the user would look new. A table
	 * that cannot be read in full refuses the mount (fail closed).
	 */
	if (!mw_check((long)cuid, NULL, NULL)) {
		NTFSMAC_LOGE("%s: the mount table could not be checked; the volume is not mounted", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_SPAWN, NULL, false);
		goto out;
	}

	/*
	 * The mount point (step 7) is made before the session starts, so that a failure here cannot
	 * leave a dirty marker behind. Nothing names the path before the mount.
	 */
	st = ntfsmac_mountpoint_create(pv->label, pv->label_len, pv->serial, cuid, cgid, &mp);
	if (st != NTFSMAC_DMN_OK) {
		NTFSMAC_LOGW("%s: no mount point (%s)", v->bsd, ntfsmac_dmn_status_name(st));
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_MOUNT_POINT, NULL, false);
		goto out;
	}

	/*
	 * What can be known before the session (T-M7-21): the session channel, and the text of the
	 * worker vector (argv_check_text(); descriptor A is read-only also for rw, so its access mode
	 * is checked only by the spawn, on the session's descriptor). A failure here is no session,
	 * as for the mount point.
	 */
	memset(&wrun, 0, sizeof wrun);
	wrun.device_fd = fd;
	wrun.mount_point = mp.path;
	wrun.read_only = dec != NTFSMAC_POLICY_RW;
	wrun.console_uid = cuid;
	wrun.console_gid = cgid;
	wrun.mount_wait_s = MOUNT_WAIT_S;
	st = ntfsmac_errwatch_pipe_open(&rd, &wr);
	if (st == NTFSMAC_DMN_OK) {
		wrun.errfd_write = wr;
		st = ntfsmac_spawn_worker_check(&wrun);
	} else {
		NTFSMAC_LOGE("%s: no session channel", v->bsd);
		rd = wr = -1;
	}
	if (st != NTFSMAC_DMN_OK) {
		why = ntfsmac_attach_fail_reason(st, false);
		NTFSMAC_LOGE("%s: the worker cannot be started (%s); no session", v->bsd,
			     ntfsmac_dmn_status_name(st));
		device_free = attach_refuse(rq, fd, &mp, rd, wr, why, NULL, false);
		goto out;
	}

	/*
	 * T-M7-28: the stop began during the probe, the policy or the mount point: no session, no
	 * journal entry, no volmark; what was made so far goes as on the other early ends.
	 */
	if (stopping()) {
		NTFSMAC_LOGW("%s: the daemon is stopping: no session", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, NTFSMAC_VREASON_STOPPING, NULL, false);
		goto out;
	}

	/* Step 6: binding, journal entry, volmark (the session module). It owns the descriptor now. */
	in->bsd = v->bsd;
	in->verdict = pv;
	in->decision = dec;
	in->probe_fd = fd;
	ba.v = v;
	ba.in = in;
	dispatch_sync_f(g_journal_q, &ba, jq_begin);
	fd = -1; /* the session module owns it now; on a refusal it or jq_begin() has closed it */
	if (ba.gate != NTFSMAC_VREASON_NONE) {
		if (ba.gate == NTFSMAC_VREASON_STOPPING)
			NTFSMAC_LOGW("%s: the daemon is stopping: no session", v->bsd);
		else
			log_volmark_held(v);
		/* SPAWN: the claim stays until the disk goes (T-M7-30) */
		device_free = attach_refuse(rq, fd, &mp, rd, wr, ba.gate, NULL, ba.gate == NTFSMAC_VREASON_SPAWN);
		goto out;
	}
	if (ba.st != NTFSMAC_DMN_OK) {
		NTFSMAC_LOGW("%s: the session was refused (%s, %s)", v->bsd, ntfsmac_dmn_status_name(ba.st),
			     ntfsmac_report_vreason_token(ba.res.failed));
		why = ba.res.failed != NTFSMAC_VREASON_NONE ? ba.res.failed : NTFSMAC_VREASON_BINDING;
		vm_held = !ntfsmac_session_device_free(&ba.res);
		if (vm_held) /* T-M7-30: volmark set was killed and not reaped (`volmark_held`, set in jq_begin()) */
			NTFSMAC_LOGE("%s: volmark set could not be reaped after SIGKILL and may still hold the "
				     "device: the claim stays until the disk goes", v->bsd);
		device_free = attach_refuse(rq, fd, &mp, rd, wr, why, NULL, vm_held);
		goto out;
	}
	v->session = ba.sess;
	v->mp = mp;
	v->mp_valid = true;
	/*
	 * T-M7-32: nothing reads the directory's descriptor after this point (the removal proves the
	 * directory by device and inode through the parent), so it is not held for the session.
	 */
	ntfsmac_mountpoint_release(&v->mp);
	mode = ba.res.mode == NTFSMAC_VMODE_RW ? NTFSMAC_VMODE_RW : NTFSMAC_VMODE_RO;
#if defined(NTFSMAC_TEST_SEAMS)
	if (g_opt.decided_delay_s != 0) {
		/* M7-D03 test seam: the window between the session's begin and DECIDED */
		NTFSMAC_LOGI("%s: test seam: DECIDED waits %u s", v->bsd, g_opt.decided_delay_s);
		ntfsmac_sleep_ms(g_opt.decided_delay_s * 1000u);
	}
#endif
	pthread_mutex_lock(&g_mu); /* `session_id` is there since jq_begin() (M7-D03) */
	copy_str(v->mountpoint, sizeof v->mountpoint, mp.path);
	v->wk_uid = cuid;
	v->wk_gid = cgid;
	mw_timer_set(true); /* T-M7-92: before the worker counts as live */
	v->wk_live = true;
	ntfsmac_uev_begin(&v->uev, v->session_id);
	ntfsmac_eject_begin(&v->eject, info.media_path);
	pthread_mutex_unlock(&g_mu);
	(void)sm_apply(v, NTFSMAC_VEV_DECIDED, mode, NTFSMAC_VREASON_NONE, NULL);

	/*
	 * Step 8: the worker. The write end of the session channel (opened above) goes to it and is
	 * closed here.
	 */
	ntfsmac_errwatch_init(&v->ew);
	wrun.device_fd = ntfsmac_session_device_fd(v->session);
	wrun.read_only = mode == NTFSMAC_VMODE_RO;
	/* T-M7-31: the mount counts only with the worker's own S record on this channel */
	wrun.ew = &v->ew;
	wrun.errfd_read = rd;
	memset(&child, 0, sizeof child);
	child.pid = -1;
#if defined(NTFSMAC_TEST_SEAMS)
	if (g_opt.prespawn_delay_s != 0) {
		/* T-M7-62 test seam: a slow `volmark set`, so that a stop can come before the spawn */
		NTFSMAC_LOGI("%s: test seam: the worker's start waits %u s", v->bsd, g_opt.prespawn_delay_s);
		ntfsmac_sleep_ms(g_opt.prespawn_delay_s * 1000u);
	}
#endif
	why = spawn_gate(v, true);
	if (why != NTFSMAC_VREASON_NONE) {
		/*
		 * Nothing was started: the session ends the clean way (sync, volmark clear, entry
		 * removed), a foreign mount is removed. T-M7-62: also when the stop began after the
		 * checks before the session, so that no worker runs after SIGTERM.
		 */
		if (why == NTFSMAC_VREASON_STOPPING)
			NTFSMAC_LOGW("%s: the daemon is stopping: no worker; the session is ended (reason %s)", v->bsd,
				     ntfsmac_report_vreason_token(why));
		device_free = attach_fail(v, &child, rd, wr, why, FAILED_UNSTARTED);
		goto out;
	}
	st = ntfsmac_spawn_worker(&wrun, &child, &mounted_ro);
	if (st != NTFSMAC_DMN_OK && !child.ran) {
		/* T-M7-21: no worker process existed, so the session ends the clean way */
		why = ntfsmac_attach_fail_reason(st, false);
		NTFSMAC_LOGE("%s: the worker did not start (%s)", v->bsd, ntfsmac_dmn_status_name(st));
		device_free = attach_fail(v, &child, rd, wr, why, FAILED_UNSTARTED);
		goto out;
	}
	if (st == NTFSMAC_DMN_E_IO)
		log_worker_exit(v, &child);
	if (worker_retry_ok(v, st, &child, rd)) {
		/*
		 * macFUSE refused the first start (exit 21) while the module instance of a session that
		 * was killed is still going away. One more start, after a short wait, with the same
		 * session, device, mount point and decision: nothing of the first start is left (no
		 * process, no mount, no S record, the device free), so it cannot double-mount. A second
		 * refusal, or any other result, is settled exactly as a failure of the first.
		 */
		NTFSMAC_LOGW("%s: worker start refused by macFUSE (exit %d); retrying once", v->bsd,
			     NTFSMAC_WORKER_EXIT_FUSE_REFUSED);
		close(wr);
		close(rd);
		ntfsmac_sleep_ms(WORKER_RETRY_DELAY_MS);
		why = spawn_gate(v, false);
		if (why != NTFSMAC_VREASON_NONE) {
			/* T-M7-31: a mount found before the second start ends as stray_mount or mount_point */
			NTFSMAC_LOGW("%s: the retry is dropped (daemon stopping or a mount appeared)", v->bsd);
			device_free = attach_fail(v, &child, -1, -1, why, FAILED_RAN);
			goto out;
		}
		if (ntfsmac_errwatch_pipe_open(&rd, &wr) != NTFSMAC_DMN_OK) {
			NTFSMAC_LOGE("%s: no session channel", v->bsd);
			device_free = attach_fail(v, &child, -1, -1, NTFSMAC_VREASON_SPAWN, FAILED_RAN);
			goto out;
		}
		ntfsmac_errwatch_init(&v->ew);
		wrun.errfd_write = wr;
		wrun.errfd_read = rd;
		st = ntfsmac_spawn_worker(&wrun, &child, &mounted_ro);
		if (st == NTFSMAC_DMN_OK)
			NTFSMAC_LOGI("%s: the worker mounted on the retry", v->bsd);
		else {
			NTFSMAC_LOGW("%s: the retry did not mount either (%s)", v->bsd, ntfsmac_dmn_status_name(st));
			if (st == NTFSMAC_DMN_E_IO)
				log_worker_exit(v, &child);
		}
	}
	if (st == NTFSMAC_DMN_E_BUSY) {
		/*
		 * T-M7-31: the mount wait found a mount at the mount point that is not the worker's (the
		 * worker group is killed). The owners of FUSE rows there that have live workers are
		 * stopped as for a stray mount; the attach fails closed.
		 */
		size_t marked = 0;

		(void)foreign_at_mount_point(v, "in the mount wait", &marked, true);
		NTFSMAC_LOGE("%s: the worker did not mount: another mount is at the mount point", v->bsd);
		why = marked > 0 ? NTFSMAC_VREASON_STRAY_MOUNT : NTFSMAC_VREASON_MOUNT_POINT;
		device_free = attach_fail(v, &child, rd, wr, why, FAILED_RAN);
		goto out;
	}
	if (st != NTFSMAC_DMN_OK) {
		ntfsmac_mw_nos nos = NTFSMAC_MW_NOS_NONE;
		size_t marked = 0;

		/*
		 * T-M7-31: the worker ended (also with exit 21 and its retry refused) or ran out of time
		 * without its S record, and a FUSE mount sits at the mount point. Looked at before the
		 * forced unmount of the failed start removes it.
		 */
		if (v->mp_valid && (st == NTFSMAC_DMN_E_IO || st == NTFSMAC_DMN_E_TIMEOUT)) {
			if (rd >= 0)
				(void)ntfsmac_errwatch_pump(&v->ew, rd);
			nos = ntfsmac_mw_failed_start(st, child.mount_known,
						      (v->ew.flags & (NTFSMAC_EW_SAW_S_RW | NTFSMAC_EW_SAW_S_RO)) != 0u,
						      fuse_rows_now(v->mp.path),
						      child.exit_kind == NTFSMAC_CHILD_EXIT_CODE &&
							      child.exit_code == NTFSMAC_WORKER_EXIT_FUSE_REFUSED);
		}
		if (nos == NTFSMAC_MW_NOS_FOREIGN) {
			(void)foreign_at_mount_point(v, "after the worker ended without S", &marked, true);
		} else if (nos == NTFSMAC_MW_NOS_LOG_EXIT21) {
			NTFSMAC_LOGW("%s: the worker ended with exit %d (its mount_fuse() failed) and no S record, and "
				     "a FUSE mount is at %s: it may be the worker's own dead row (a late completion of "
				     "its mount request), so it is logged only and no other volume is stopped; it is "
				     "force-unmounted with the failed start", v->bsd, NTFSMAC_WORKER_EXIT_FUSE_REFUSED,
				     v->mp.path);
		} else if (nos == NTFSMAC_MW_NOS_LOG) {
			NTFSMAC_LOGW("%s: the mount wait ran out with a FUSE mount at %s that the worker never "
				     "confirmed (no S record); it may be the worker's own slow mount, so no other "
				     "volume is stopped; it is force-unmounted with the failed start", v->bsd, v->mp.path);
		}
		why = ntfsmac_attach_fail_reason(st, marked > 0);
		NTFSMAC_LOGE("%s: the worker did not mount (%s)", v->bsd, ntfsmac_dmn_status_name(st));
		device_free = attach_fail(v, &child, rd, wr, why, FAILED_RAN);
		goto out;
	}
	close(wr);
	wr = -1;
	v->worker = child;
	v->errrd = rd;
	/* T-M7-31: the volume's own mount, by identity, for the watcher (every session, ro included) */
	pthread_mutex_lock(&g_mu);
	v->mnt_has_id = child.mount_known;
	v->mnt_id = child.mount_id;
	pthread_mutex_unlock(&g_mu);
	v->started = time(NULL);
	v->write_error_noted = false;

	/*
	 * T-M7-31: exactly one FUSE mount at the mount point and it is the recorded one, checked before
	 * the volume is reported Mounted, so no client sees Mounted for a volume torn down as stray.
	 */
	{
		ntfsmac_mw_identity idr = mount_identity_check(v, cuid, child.mount_id);

		if (idr == NTFSMAC_MW_ID_STRAY) {
			device_free = attach_fail(v, &v->worker, v->errrd, -1, NTFSMAC_VREASON_STRAY_MOUNT,
						  FAILED_SECOND_MOUNT);
			goto out;
		}
		if (idr == NTFSMAC_MW_ID_GONE) {
			/* the worker's mount vanished between the wait and this look: a failed start, with no
			 * stray-mount notice (section 6) */
			device_free = attach_fail(v, &v->worker, v->errrd, -1, NTFSMAC_VREASON_SPAWN, FAILED_RAN);
			goto out;
		}
	}

	/*
	 * The mode the mount really has. An rw decision with a read-only mount is recorded as ro (section 4.1
	 * step 8); a ro decision with a writable mount is refused here, and the volume is still Mounting.
	 */
	ro_final = mounted_ro; /* what the mount really is, from its MNT_RDONLY flag */
	ro_token = ntfsmac_attach_ro_token(&da.out, ba.res.reason, ro_final && mode == NTFSMAC_VMODE_RW);
	st = sm_apply(v, NTFSMAC_VEV_MOUNTED, ro_final ? NTFSMAC_VMODE_RO : NTFSMAC_VMODE_RW,
		      NTFSMAC_VREASON_NONE, ro_final ? ro_token : "");
	if (st != NTFSMAC_DMN_OK) {
		/*
		 * E_DENIED is that mode mismatch. No other answer is expected, because only this attach changes a
		 * volume that is Mounting; but a mount that the record does not show must not stay either.
		 */
		why = st == NTFSMAC_DMN_E_DENIED ? NTFSMAC_VREASON_MODE_MISMATCH : NTFSMAC_VREASON_SPAWN;
		NTFSMAC_LOGE("%s: %s: stopping it", v->bsd,
			     st == NTFSMAC_DMN_E_DENIED ? "a read-only decision gave a writable mount"
							: "the mount could not be recorded");
		device_free = attach_fail(v, &v->worker, v->errrd, -1, why, FAILED_RAN);
		goto out;
	}
	timer_start(v);

	/* Step 9: say it. */
	if (!ro_final) {
		notify(v, NTFSMAC_NOTIFY_MOUNTED_RW, NULL);
	} else {
		if (ba.res.reason == NTFSMAC_SREASON_MARKER_INTERRUPTED) {
			notify(v, NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED,
			       "The volume is mounted read-only. If it does not mount again, run "
			       "ntfsmac repair --sync-mirror or Windows chkdsk.");
			notify(v, NTFSMAC_NOTIFY_MOUNTED_RO, NULL); /* the reason was just said */
		} else {
			notify_token(v, NTFSMAC_NOTIFY_MOUNTED_RO, ro_token);
		}
	}
	(void)mw_check(-1, NULL, NULL); /* a hijack during the mount wait is seen before the first tick */
	goto out;
skipped:
	/* T-M7-37: the request that asked for this attach is told that nothing was started */
	if (rq->mount_rq != 0) {
		pthread_mutex_lock(&g_mu);
		v->mount_rq_skipped = rq->mount_rq;
		pthread_mutex_unlock(&g_mu);
	}
out:
	attach_finish(v, device_free);
	free(pv);
	free(in);
	attach_done(rq);
}

/* ------------------------------------------------------------------ */
/* Other events on the volume's queue                                  */
/* ------------------------------------------------------------------ */

static void disk_gone_run(void *arg)
{
	vol *v = arg;
	ntfsmac_vol_state s = vol_state(v);

	if (s == NTFSMAC_VOL_GONE)
		return;
	if (sm_apply(v, NTFSMAC_VEV_DISK_GONE, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL) != NTFSMAC_DMN_OK)
		return;
	s = vol_state(v);
	if (s == NTFSMAC_VOL_UNMOUNTING) {
		td_args a;

		memset(&a, 0, sizeof a);
		a.kill_first = true; /* the device is gone: the worker will not end by itself */
		vol_teardown(v, &a);
	}
	/* T-M7-27: a mount of the disk that outlived a teardown: one more clean-up now */
	if (v->mp_valid && !stopping() && kept_cleanup(v, "disk gone") != KEPT_NOTHING &&
	    v->keep_tries >= KEEP_RETRY_MAX) {
		v->keep_tries = 0;
		keep_schedule(v);
	}
	pthread_mutex_lock(&g_mu);
	if (v->sm.state == NTFSMAC_VOL_GONE) {
		disk_facts_forget_locked(v);
		/*
		 * Its device is never checked again (T-M7-33). The worker handle itself stays until the next disk: no
		 * check reads it in state Gone. A session that ran was ended, and forgotten, by the teardown above.
		 */
		ntfsmac_unreaped_reset(&v->unreaped);
	}
	pthread_mutex_unlock(&g_mu);
	if (vol_state(v) == NTFSMAC_VOL_GONE)
		ntfsmac_umwait_cancel(&v->um); /* no unmount wait outlives the disk (on this queue) */
}

typedef struct unmount_req {
	vol *v;
	bool force;
	ntfsmac_dmn_status st;
	pid_t busy;
	bool waiting; /* the volume waits for Spotlight / Quick Look: answer "started" */
	bool running; /* E_STATE because the volume is already Unmounting: answer "unmount_running" */
	bool stopping; /* E_STATE because the daemon stops: answer "stopping" */
} unmount_req;

/* The real operations of the indexer wait (ADR-028). */
typedef struct um_job {
	vol *v;
	unsigned gen;
	unsigned life; /* v->life when it was scheduled: a record taken over since is not this volume */
} um_job;

static void um_retry(void *arg);

static size_t um_holders(void *ctx, pid_t *pids, size_t cap, size_t *unknown)
{
	vol *v = ctx;

	return v->mp_valid ? ntfsmac_unmount_holders(v->mp.path, pids, cap, unknown) : 0;
}

static bool um_is_indexer(void *ctx, pid_t pid)
{
	(void)ctx;
	return ntfsmac_unmount_pid_is_indexer(pid);
}

static uint64_t um_now(void *ctx)
{
	(void)ctx;
	return ntfsmac_mono_ms();
}

static bool um_stopping(void *ctx)
{
	(void)ctx;
	return stopping();
}

static void um_schedule(void *ctx, unsigned gen)
{
	um_job *j = malloc(sizeof *j);

	if (j == NULL) {
		((vol *)ctx)->um.waiting = false; /* no retry can be queued: the wait is over */
		return;
	}
	j->v = ctx;
	j->gen = gen;
	j->life = j->v->life; /* on the volume's queue, like every write of `life` */
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)INDEXER_STEP_MS * NSEC_PER_MSEC), j->v->q, j,
			 um_retry);
}

static const ntfsmac_umwait_ops um_ops_tmpl = { um_holders, um_is_indexer, um_now, um_stopping, um_schedule, INDEXER_WAIT_MS, NULL };

static ntfsmac_umwait_ops um_ops(vol *v)
{
	ntfsmac_umwait_ops o = um_ops_tmpl;

	o.ctx = v;
	return o;
}

/* The end of an indexer wait that did not unmount: the volume goes back to Mounted. Queue of the volume. */
static void um_wait_end(vol *v, ntfsmac_umw_after how, ntfsmac_dmn_status st, pid_t report)
{
	if (how == NTFSMAC_UMA_BUSY) {
		char name[64] = "unknown";

#if defined(__APPLE__)
		if (report > 0)
			(void)proc_name(report, name, sizeof name);
#endif
		NTFSMAC_LOGW("%s: unmount refused: busy, held by pid %d (%s)", v->bsd, (int)report, name);
	} else if (how == NTFSMAC_UMA_STOPPING) {
		NTFSMAC_LOGI("%s: the wait for Spotlight or Quick Look ends: the daemon is stopping and unmounts the "
			     "volume on its own", v->bsd);
	} else {
		NTFSMAC_LOGW("%s: unmount did not finish: %s", v->bsd, ntfsmac_dmn_status_name(st));
	}
	(void)unmount_settle(v, st, "cli"); /* T-M7-60: stays Unmounting if the mount went meanwhile */
}

static void um_retry(void *arg)
{
	um_job *j = arg;
	vol *v = j->v;
	unsigned gen = j->gen;
	ntfsmac_umwait_ops o = um_ops(v);
	pid_t report = 0;
	ntfsmac_dmn_status st;
	ntfsmac_umw_after how;
	bool mounted;

	if (j->life != v->life) {
		/* a dispatch_after job runs outside the FIFO order of the queue: the record was taken over
		 * by another name since it was scheduled (T-M7-15) */
		free(j);
		return;
	}

	free(j);
	mounted = vol_state(v) == NTFSMAC_VOL_UNMOUNTING && v->mp_valid &&
		  ntfsmac_volrec_may_be_mounted(mount_look(v)); /* T-M7-67 */
	/* T-M7-148: the stop has begun: the wait stays as it is, and shutdown_vol() ends it with its own unmount.
	 * Ended here, the volume would be Unmounting without an unmount that runs, and its worker be killed.
	 * Asked after the look at the mount, which can take a moment. */
	if (stopping())
		return;
	/* the worker's teardown or a gone disk go on from here when the wait stops */
	if (ntfsmac_umwait_retry(&v->um, &o, gen, mounted) != NTFSMAC_UMR_TRY)
		return;
	/* NULL: ntfsmac_umwait_after() makes the one search of this step, for every holder */
	st = unmount_checked(v, "cli", false, 4u, PLAIN_UNMOUNT_MS, NULL);
	if (gen != v->um.gen)
		return; /* cancelled or restarted while the call ran */
	how = ntfsmac_umwait_after(&v->um, &o, st, &report);
	if (how == NTFSMAC_UMA_BUSY || how == NTFSMAC_UMA_STOPPING || how == NTFSMAC_UMA_FAILED)
		um_wait_end(v, how, st, report);
}

/* A request of the control socket, on the volume's queue. `arg` is the queue's own copy (qbounded.h). */
static void unmount_run(void *arg)
{
	unmount_req *u = arg;
	vol *v = u->v;

	switch (ntfsmac_unmount_request_decide(stopping(), vol_state(v), v->um.waiting, u->force, v->mp_valid)) {
	case NTFSMAC_UMRQ_CALL:
		unmount_error_again(v);
		break;
	case NTFSMAC_UMRQ_FORCE_WAITING:
		/* Force wins over an indexer wait: the wait ends, the forced unmount runs on the volume. */
		ntfsmac_umwait_cancel(&v->um);
		unmount_error_again(v);
		u->st = unmount_checked(v, "cli", true, 0u, FORCE_UNMOUNT_MS, &u->busy);
		/* T-M7-60: with the mount gone it stays Unmounting, and the request answers "unmounting" */
		if (u->st != NTFSMAC_DMN_OK && !unmount_settle(v, u->st, "cli"))
			u->st = NTFSMAC_DMN_OK;
		return;
	case NTFSMAC_UMRQ_WAITING:
		/* A second plain unmount while the wait runs: it is already under way. */
		u->st = NTFSMAC_DMN_OK;
		u->waiting = true;
		return;
	case NTFSMAC_UMRQ_RUNNING:
		/* An unmount is already running: its own end decides (T-M7-60). Plain or forced, a second
		 * request has nothing to add: the mount is gone or being removed, and the worker that may
		 * still be writing the volume's data is never killed for it. */
		u->st = NTFSMAC_DMN_E_STATE;
		u->running = true;
		return;
	case NTFSMAC_UMRQ_WRONG_STATE:
		u->st = NTFSMAC_DMN_E_STATE;
		return;
	case NTFSMAC_UMRQ_STOPPING:
		/* T-M7-148: shutdown_vol() is behind this job, or it was here already */
		NTFSMAC_LOGI("%s: unmount request not carried out: the daemon is stopping and settles the volume",
			     v->bsd);
		u->st = NTFSMAC_DMN_E_STATE;
		u->stopping = true;
		return;
	}
	(void)sm_apply(v, NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_NONE, NULL);
	/* 4 retries: the transient EBUSY of T-M2-04 (section 4.5 step 1); a bound on the whole call. After a
	 * refused plain unmount ntfsmac_umwait_start() below makes the one search for the holders. */
	u->st = unmount_checked(v, "cli", u->force, u->force ? 0u : 4u,
				u->force ? FORCE_UNMOUNT_MS : PLAIN_UNMOUNT_MS, u->force ? &u->busy : NULL);
	/* T-M7-60: no answer in time (or another failure), but the mount is gone: the unmount is still
	 * running, so the volume stays Unmounting and the request answers "unmounting". No indexer wait
	 * either: there is no mount left to ask again. */
	if (u->st != NTFSMAC_DMN_OK && unmount_still_running(v, u->st, "cli")) {
		u->st = NTFSMAC_DMN_OK;
		return;
	}
	/* Spotlight / Quick Look are allowed on the volume (ADR-028): when every holder is one of them, the
	 * unmount is asked again by short jobs on this queue (um_retry), so the queue is free in between.
	 * A holder that is not an indexer is reported at once, from the same search. */
	if (!u->force && u->st == NTFSMAC_DMN_E_BUSY) {
		ntfsmac_umwait_ops o = um_ops(v);

		if (ntfsmac_umwait_start(&v->um, &o, &u->busy)) {
			NTFSMAC_LOGI("%s: unmount held only by Spotlight or Quick Look, asking again for up to %u s",
				     v->bsd, INDEXER_WAIT_MS / 1000u);
			u->waiting = true;
			u->st = NTFSMAC_DMN_OK; /* the volume stays Unmounting; the request answers "started" */
			return;
		}
	}
	/* OK also covers "not a mount any more" with the mount really gone: the worker is ending. A mount
	 * that went since the look above also keeps the volume Unmounting (T-M7-60). */
	if (u->st != NTFSMAC_DMN_OK && !unmount_settle(v, u->st, "cli"))
		u->st = NTFSMAC_DMN_OK;
	/* On success the worker ends and the tick runs the teardown. */
}

/* ------------------------------------------------------------------ */
/* Disk Arbitration callbacks                                          */
/* ------------------------------------------------------------------ */

static void wait_da_ready(void)
{
	dispatch_semaphore_wait(g_da_ready, DISPATCH_TIME_FOREVER);
	dispatch_semaphore_signal(g_da_ready);
}

/* ------------------------------------------------------------------ */
/* A user at the console (T-M7-23)                                     */
/* ------------------------------------------------------------------ */

/*
 * An attach that finds nobody logged in ends Failed with reason NO_CONSOLE_USER (no worker can
 * run). When a user is at the console again, every such volume gets that attach again, as it was
 * asked (console_retry_run), queued on its own queue, where the state is checked again: a volume
 * that went, was mounted by a `mount` request or is attaching already is left alone, and while
 * one attach at login is queued or runs for a volume no second one is queued (`console_retry`,
 * cleared only by that attach). Two sources wake the check:
 * a vnode source on /dev/console (its owner changes at login), opened again when the node is
 * deleted, renamed or revoked, and a slow poll that runs while at least one volume waits, in case
 * the source cannot be made or an event is missed. Both exist only while a volume waits, so the
 * daemon holds nothing of the console otherwise. Everything here runs on g_console_q.
 */
#define CONSOLE_POLL_S 5u
#define CONSOLE_VNODE_MASK                                                                         \
	(DISPATCH_VNODE_ATTRIB | DISPATCH_VNODE_WRITE | DISPATCH_VNODE_EXTEND | DISPATCH_VNODE_DELETE | \
	 DISPATCH_VNODE_RENAME | DISPATCH_VNODE_REVOKE)
#define CONSOLE_VNODE_GONE (DISPATCH_VNODE_DELETE | DISPATCH_VNODE_RENAME | DISPATCH_VNODE_REVOKE)

static dispatch_queue_t g_console_q;
static dispatch_source_t g_console_src;   /* the vnode source; NULL while there is none */
static dispatch_source_t g_console_timer; /* the poll; armed while a volume waits */
static bool g_console_polling;
static bool g_console_src_warned;

static const char *console_path(void)
{
#if defined(NTFSMAC_TEST_SEAMS)
	if (g_opt.console_uid_file != NULL)
		return g_opt.console_uid_file;
#endif
	return "/dev/console";
}

/*
 * On the volume's queue: the attach of a volume that waited for a user, if it still waits. It
 * repeats what was asked (ntfsmac_console_retry_plan): a `mount --ro` made while nobody was logged
 * in is mounted ro, the automatic attach stays automatic. An automatic attach needs our dissent,
 * as at an appearance; a request keeps the rules of op_mount_held (ntfsmac_console_retry_end).
 * When nothing is attached the volume goes from Failed to Failed with a reason that promises
 * nothing, in one step (sm_refail).
 *
 * `console_retry` is the mark of this queued attach. It stays set while this runs, so no check
 * queues a second one: attach_run() clears it, in the same critical section as the reason, when
 * this attach (rq->console_retry) ends NO_CONSOLE_USER again, before it kicks the watch; on every
 * other path it is cleared here. The hold is released on every path.
 */
static void console_check_fn(void *p);

/* The watch sees the volume again after CONSOLE_POLL_S, not at once (no spin without memory). */
static void console_kick_later(void)
{
	if (g_console_q != NULL && !stopping())
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)CONSOLE_POLL_S * NSEC_PER_SEC),
				 g_console_q, NULL, console_check_fn);
}

static void console_retry_run(void *arg)
{
	vol *v = arg;
	attach_req *rq = NULL;
	ntfsmac_volume sm;
	ntfsmac_console_ask ask;
	ntfsmac_console_plan plan;
	ntfsmac_vol_reason end;
	bool apple, passive_ok, held, waits, automatic = true, request_ro = false, ran = false;

	pthread_mutex_lock(&g_mu);
	sm = v->sm;
	ask = v->console_ask;
	apple = v->apple_mounted;
	pthread_mutex_unlock(&g_mu);
	/* passive mode, as for the kind of attach that was asked (cb_disk_appeared, op_mount_held) */
	passive_ok = passive_mode_allows(ask.manual, apple);
	plan = stopping() ? NTFSMAC_CPLAN_NONE
			  : ntfsmac_console_retry_plan(&sm, &ask, passive_ok, &automatic, &request_ro);
	held = false;
	/* the request first: without memory nothing is claimed and the dissent is not taken */
	if (plan == NTFSMAC_CPLAN_ATTACH && (rq = attach_req_new(v, automatic, request_ro, NULL)) == NULL)
		plan = NTFSMAC_CPLAN_NONE;
	if (plan == NTFSMAC_CPLAN_ATTACH && !automatic) {
		/* a request takes our dissent unconditionally, as op_mount_held does */
		(void)da_dissent(v->bsd);
	} else if (plan == NTFSMAC_CPLAN_ATTACH) {
		claim_again(v); /* the dissent, as cb_disk_appeared takes it */
		pthread_mutex_lock(&g_mu);
		held = v->dissent;
		pthread_mutex_unlock(&g_mu);
	}
	end = ntfsmac_console_retry_end(plan, automatic, held);
	if (end == NTFSMAC_VREASON_PASSIVE_MODE) {
		sm_refail(v, end, "a user is at the console, but passive mode allows no attach now");
	} else if (end != NTFSMAC_VREASON_NONE) {
		sm_refail(v, end, "a user is at the console, but the dissent could not be taken: no "
				  "automatic attach, as at an appearance; `ntfsmac mount` still works");
	} else if (plan == NTFSMAC_CPLAN_ATTACH) {
		NTFSMAC_LOGI("%s: a user is at the console now: attaching (%s%s)", v->bsd,
			     automatic ? "automatic" : "the earlier mount request",
			     request_ro ? ", read-only" : "");
		rq->console_retry = true;
		attach_run(rq); /* already on the volume's queue; attach_run frees rq */
		rq = NULL;
		ran = true;
	}
	free(rq); /* not used: a refail end */
	/*
	 * An attach that ended NO_CONSOLE_USER again cleared the mark before its kick, and a newer
	 * check may have set it for a retry queued since: that one is not touched.
	 */
	pthread_mutex_lock(&g_mu);
	waits = ntfsmac_volume_retry_on_console(&v->sm);
	if (!(ran && waits))
		v->console_retry = false;
	pthread_mutex_unlock(&g_mu);
	/* no memory for the request: the volume still waits; the watch sees it again a poll later */
	if (!ran && waits)
		console_kick_later();
	vol_release(v); /* the hold of console_check() */
}

static void console_poll_set(bool on)
{
	if (g_console_timer == NULL || on == g_console_polling)
		return;
	g_console_polling = on;
	if (on)
		dispatch_source_set_timer(g_console_timer,
					  dispatch_time(DISPATCH_TIME_NOW, (int64_t)CONSOLE_POLL_S * NSEC_PER_SEC),
					  (uint64_t)CONSOLE_POLL_S * NSEC_PER_SEC, NSEC_PER_SEC / 2);
	else
		dispatch_source_set_timer(g_console_timer, DISPATCH_TIME_FOREVER, 0, 0);
}

static void console_src_cancel_fn(void *ctx)
{
	(void)close((int)(intptr_t)ctx);
}

static void console_check(void);

static void console_src_disarm(void)
{
	if (g_console_src != NULL) {
		dispatch_source_cancel(g_console_src); /* the cancel handler closes the descriptor */
		dispatch_release(g_console_src);
		g_console_src = NULL;
	}
}

static void console_src_fn(void *ctx)
{
	(void)ctx;
	if (g_console_src == NULL)
		return;
	if ((dispatch_source_get_data(g_console_src) & CONSOLE_VNODE_GONE) != 0) {
		/* another node has the name now, or none: console_check() opens the path again */
		console_src_disarm();
	}
	console_check();
}

/* The vnode source on the console node, made again when it is gone. O_EVTONLY: no read access. */
static void console_src_arm(void)
{
	dispatch_source_t s;
	int fd;

	if (g_console_src != NULL)
		return;
	fd = open(console_path(), O_EVTONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	s = fd >= 0 ? dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, CONSOLE_VNODE_MASK,
					      g_console_q)
		    : NULL;
	if (s == NULL) {
		if (fd >= 0)
			(void)close(fd);
		if (!g_console_src_warned)
			NTFSMAC_LOGW("%s cannot be watched (%s): a volume that waits for a user is polled every %u s",
				     console_path(), fd < 0 ? strerror(errno) : "no source", CONSOLE_POLL_S);
		g_console_src_warned = true;
		return;
	}
	dispatch_set_context(s, (void *)(intptr_t)fd);
	dispatch_source_set_event_handler_f(s, console_src_fn);
	dispatch_source_set_cancel_handler_f(s, console_src_cancel_fn);
	dispatch_resume(s);
	g_console_src = s;
}

/* True if a volume waits for a user and no attach is queued for it yet. */
static bool console_waiting(void)
{
	bool any = false;
	vol *v;

	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL && !any; v = v->next)
		any = ntfsmac_volume_retry_on_console(&v->sm) && !v->console_retry;
	pthread_mutex_unlock(&g_mu);
	return any;
}

/*
 * Queue the attach of every volume that waits, when a user is at the console. The source and the
 * poll exist only while a volume waits, and the source is armed before the console is read, so a
 * login between the two is not missed. A volume whose attach at login is queued or running
 * (`console_retry`) is skipped, so two changes in a row queue one attach. Each queued volume is
 * held, so that its record is not taken over by another name meanwhile.
 */
static void console_check(void)
{
	uid_t cuid;
	gid_t cgid;
	vol *v;

	if (stopping() || !console_waiting()) {
		console_src_disarm();
		console_poll_set(false);
		return;
	}
	console_src_arm();
	if (!console_ids(&cuid, &cgid)) {
		console_poll_set(true);
		return;
	}
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next) {
		if (!ntfsmac_volume_retry_on_console(&v->sm) || v->console_retry)
			continue;
		v->console_retry = true;
		v->holds++;
		dispatch_async_f(v->q, v, console_retry_run);
	}
	pthread_mutex_unlock(&g_mu);
	/* an attach that finds no user again kicks the watch once more (attach_run) */
	console_src_disarm();
	console_poll_set(false);
}

static void console_check_fn(void *p)
{
	(void)p;
	console_check();
}

/* A volume began to wait (or the daemon started): look now, and keep polling while one waits. */
static void console_kick(void)
{
	if (g_console_q != NULL && !stopping())
		dispatch_async_f(g_console_q, NULL, console_check_fn);
}

static void console_watch_start(void)
{
	g_console_q = dispatch_queue_create("org.ntfs-macos.console", DISPATCH_QUEUE_SERIAL);
	if (g_console_q == NULL) {
		NTFSMAC_LOGE("the console watch did not start: a disk attached before login is attached by "
			     "`ntfsmac mount` or when it is attached again");
		return;
	}
	g_console_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, g_console_q);
	if (g_console_timer != NULL) {
		dispatch_source_set_timer(g_console_timer, DISPATCH_TIME_FOREVER, 0, 0);
		dispatch_source_set_event_handler_f(g_console_timer, console_check_fn);
		dispatch_resume(g_console_timer);
	}
	console_kick();
}

typedef struct appeared_arg {
	vol *v;
	char volume_kind[NTFSMAC_DISK_KIND_SIZE]; /* DAVolumeKind (T-M7-11), as ntfsmac_disk_info */
	bool has_volume_path;
	bool dissent;
	uint64_t size_bytes;
} appeared_arg;

/*
 * A disk appeared under the name of this record: it is a new disk, whatever the name had before
 * (T-M7-16), so everything that describes a disk is forgotten first. Caller holds g_mu.
 */
static void vol_reset_for_appearance(vol *v, const appeared_arg *ap)
{
	disk_facts_forget_locked(v);
	/* what Disk Arbitration says of the new disk */
	v->apple_mounted = ap->has_volume_path;
	v->dissent = ap->dissent;
	ntfsmac_volrec_set_kind(&v->rec, ap->volume_kind);
	ntfsmac_volume_init(&v->sm); /* Appeared */
	/* T-M7-27: a mount point kept because its mount outlived the teardown stays, with its identity */
	if (!v->mp_valid) {
		v->mountpoint[0] = '\0';
		v->mnt_has_id = false;
	}
	session_forget(v); /* none runs on a new disk: the gates of repair and journal_clear are open */
	worker_forget(v);  /* its device was that of the old disk */
}

/* On the volume's queue, so that it runs after the handling of an earlier disappearance. */
static void appeared_run(void *p)
{
	appeared_arg *ap = p;
	vol *v = ap->v;
	attach_req *rq;

	vol_recycled_reset(v);
	pthread_mutex_lock(&g_mu);
	if (v->sm.state != NTFSMAC_VOL_GONE) {
		pthread_mutex_unlock(&g_mu);
		free(ap);
		vol_release(v); /* the hold of cb_disk_appeared() */
		return; /* already known: nothing to restart */
	}
	vol_reset_for_appearance(v, ap);
	pthread_mutex_unlock(&g_mu);
	NTFSMAC_LOGI("%s: appeared (%llu bytes%s%s)", v->bsd, (unsigned long long)ap->size_bytes,
		     ap->has_volume_path ? ", mounted by another driver" : "",
		     ap->dissent ? "" : ", not handled");
	if (ap->dissent) {
		rq = attach_req_new(v, true, false, NULL);
		if (rq != NULL)
			attach_run(rq); /* already on the volume's queue */
		else
			attach_finish(v, true); /* the volume stays Appeared, and the system may mount the disk */
	}
	free(ap);
	vol_release(v); /* the hold of cb_disk_appeared() */
}

static void cb_disk_appeared(const ntfsmac_disk_info *d, void *ctx)
{
	vol *v;
	appeared_arg *ap;

	(void)ctx;
	wait_da_ready();
	/* T-M7-28: while the daemon stops, no dissent and no attach: the disk is left to the system */
	if (!d->is_ntfs_candidate || stopping())
		return;
	v = vol_get_or_create(d->bsd_name); /* held until appeared_run() */
	if (v == NULL) {
		NTFSMAC_LOGE("%s: too many volumes in use; the disk is not handled", d->bsd_name);
		return;
	}
	ap = calloc(1, sizeof *ap);
	if (ap == NULL) {
		vol_release(v);
		return;
	}

	/* Step 3: the dissent must be given from inside this callback. */
	ap->v = v;
	copy_str(ap->volume_kind, sizeof ap->volume_kind, d->volume_kind);
	ap->has_volume_path = d->has_volume_path;
	ap->size_bytes = d->size_bytes;
	ap->dissent = passive_mode_allows(false, false) && da_dissent(d->bsd_name) == NTFSMAC_DMN_OK;
	dispatch_async_f(v->q, ap, appeared_run);
}

static void cb_disk_disappeared(const char *bsd, void *ctx)
{
	vol *v;

	(void)ctx;
	wait_da_ready();
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL)
		ntfsmac_eject_disk_gone(&v->eject); /* at once: the queue can be in the teardown before an eject */
	pthread_mutex_unlock(&g_mu);
	if (v != NULL)
		dispatch_async_f(v->q, v, disk_gone_run);
}

static void cb_disk_mounted(const ntfsmac_disk_info *d, void *ctx)
{
	vol *v;

	(void)ctx;
	wait_da_ready();
	v = vol_find(d->bsd_name);
	if (v == NULL)
		return;
	pthread_mutex_lock(&g_mu);
	/* Our own mount of the volume is not Apple's. */
	if (v->sm.state != NTFSMAC_VOL_MOUNTING && v->sm.state != NTFSMAC_VOL_MOUNTED &&
	    v->sm.state != NTFSMAC_VOL_UNMOUNTING) {
		v->apple_mounted = true;
		ntfsmac_volrec_set_kind(&v->rec, d->volume_kind); /* the driver that mounted it (T-M7-11) */
	}
	pthread_mutex_unlock(&g_mu);
}

static void cb_disk_unmounted(const char *bsd, void *ctx)
{
	vol *v;

	(void)ctx;
	wait_da_ready();
	v = vol_find(bsd);
	if (v == NULL)
		return;
	pthread_mutex_lock(&g_mu);
	v->apple_mounted = false;
	pthread_mutex_unlock(&g_mu);
}

/* The walk of ntfsmac_fuse_bind_target() over g_vols (the caller holds g_mu). */
static const void *fuse_bind_next(const void *p)
{
	return ((const vol *)p)->next;
}

static const char *fuse_bind_live_mountpoint(const void *p)
{
	const vol *v = p;

	if (v->mountpoint[0] == '\0' || (v->sm.state != NTFSMAC_VOL_MOUNTING && v->sm.state != NTFSMAC_VOL_MOUNTED))
		return NULL;
	return v->mountpoint;
}

/*
 * A macFUSE disk got a volume path. The one that has the mount point of a volume that is Mounting
 * or Mounted is that session's disk: its BSD name is bound to the session (the path is compared
 * with the normalisation rule of the worker's lookups, ntfsmac_da_same_path(); nothing later depends
 * on the path). A path that matches more than one such volume binds none of them (T-M7-59): a
 * missing bind only removes evidence (fail closed): none of those sessions can be proven clean by
 * that disk's disappearance. A session that has its disk already keeps it.
 */
static void cb_fuse_volume_mounted(const char *bsd, const char *mount_path, void *ctx)
{
	static const ntfsmac_fuse_bind_ops ops = {fuse_bind_next, fuse_bind_live_mountpoint};
	char names[256] = "", kept[32] = "";
	const vol *t;
	vol *v;
	unsigned matches;
	size_t len;
	bool refused = false;

	(void)ctx;
	wait_da_ready();
	pthread_mutex_lock(&g_mu);
	t = ntfsmac_fuse_bind_target(g_vols, &ops, mount_path, &matches);
	if (t != NULL) {
		v = (vol *)t;
		ntfsmac_eject_bind(&v->eject, bsd);
		if (!ntfsmac_uev_bind(&v->uev, v->session_id, bsd) && v->uev.session_id != 0 &&
		    v->uev.session_id == v->session_id && v->uev.fuse_bsd[0] != '\0' &&
		    strcmp(v->uev.fuse_bsd, bsd) != 0) {
			refused = true;
			copy_str(names, sizeof names, v->bsd);
			copy_str(kept, sizeof kept, v->uev.fuse_bsd);
		}
	} else if (matches > 1) {
		for (v = g_vols; v != NULL; v = v->next) {
			const char *mp = fuse_bind_live_mountpoint(v);

			if (mp == NULL || !ntfsmac_da_same_path(mp, mount_path))
				continue;
			len = strlen(names);
			if (len + strlen(v->bsd) + 2 < sizeof names)
				snprintf(names + len, sizeof names - len, "%s%s", len != 0 ? " " : "", v->bsd);
		}
	}
	pthread_mutex_unlock(&g_mu);
	if (refused)
		NTFSMAC_LOGW("%s: macFUSE disk %s has the volume's mount point, but the session keeps its disk %s",
			     names, bsd, kept);
	else if (matches > 1)
		NTFSMAC_LOGW("macFUSE disk %s has the mount point of %u volumes (%s): bound to none, their sessions "
			     "cannot be proven clean by its disappearance",
			     bsd, matches, names);
}

/*
 * macFUSE's disk of a mount disappeared: the mount was taken down through the file system layer
 * (`umount`, Finder eject, our own unmount). Killing the module process does not produce this.
 * Only the disk bound to the volume's current session counts.
 */
static void cb_fuse_volume_gone(const char *bsd, void *ctx)
{
	vol *v;

	(void)ctx;
	wait_da_ready();
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next) {
		(void)ntfsmac_uev_da_gone(&v->uev, v->session_id, bsd);
		if (strcmp(v->eject.fuse_bsd, bsd) == 0)
			ntfsmac_eject_mount_gone(&v->eject, ntfsmac_mono_ms());
	}
	pthread_mutex_unlock(&g_mu);
}

/*
 * Somebody asks Disk Arbitration to unmount a macFUSE disk (T-M7-98). macOS waits for the return, so nothing here
 * waits: not for the start of the daemon either, which has no volume yet.
 */
static void cb_fuse_unmount_asked(const char *bsd, void *ctx)
{
	bool listed = ntfsmac_eject_mounted(NULL, bsd) == 1;
	char name[32] = "";
	vol *v;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		if (ntfsmac_eject_note(&v->eject, bsd, listed, ntfsmac_mono_ms()))
			copy_str(name, sizeof name, v->bsd);
	pthread_mutex_unlock(&g_mu);
	if (name[0] != '\0')
		NTFSMAC_LOGI("%s: an unmount was asked through Disk Arbitration: it counts as an eject", name);
}

/* ------------------------------------------------------------------ */
/* Registry callbacks for the session and the privileged requests      */
/* ------------------------------------------------------------------ */

/* Has a volume, on any BSD name and in any state, a session with this journal session id (M7-D03)? */
static bool session_live_cb(void *ctx, uint64_t session_id)
{
	vol *v;
	bool live = false;

	(void)ctx;
	if (session_id == 0)
		return false;
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		if (ntfsmac_volume_session_live(v->session_id, session_id))
			live = true;
	pthread_mutex_unlock(&g_mu);
	return live;
}

/*
 * For `doctor` (T-M7-150): is the entry that of a session whose volume is mounted read/write now, and without a write
 * error? The entry says that too, but not when the error could not be stored.
 */
static bool entry_in_use_cb(void *ctx, const ntfsmac_journal_entry *e)
{
	vol *v;
	bool in_use = false;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		if (ntfsmac_volume_session_live(v->session_id, e->session_id) &&
		    v->sm.state == NTFSMAC_VOL_MOUNTED && v->sm.mode == NTFSMAC_VMODE_RW && !v->write_error_noted)
			in_use = true;
	pthread_mutex_unlock(&g_mu);
	return in_use;
}

static bool priv_volume_cb(void *ctx, const char *bsd, ntfsmac_priv_volume *out)
{
	vol *v;
	bool found = false;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL && v->sm.state != NTFSMAC_VOL_GONE) {
		bool ours;

		found = true;
		ntfsmac_volume_in_use(&v->sm, v->session_mode, &ours, &out->mounted_rw); /* M7-D03 */
		/* A mount by another driver counts: the repair gate wants the volume unmounted. */
		out->mounted = ours || v->apple_mounted;
		out->probing = v->sm.state == NTFSMAC_VOL_PROBING; /* T-M7-81 */
		/* M7-F06: a process may still hold the device; the repair refuses (device_busy). */
		out->held = v->volmark_held || v->device_busy;
	}
	pthread_mutex_unlock(&g_mu);
	return found;
}

/*
 * T-M7-81: a probe of a privileged request gave `fresh`; what do all probes of this disk say? False: an
 * attach is still probing it. Its codes are in the record before it leaves Probing (attach_run()).
 */
static bool priv_known_codes_cb(void *ctx, const char *bsd, uint32_t fresh, uint32_t *known)
{
	bool settled = true;
	vol *v;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL && v->sm.state != NTFSMAC_VOL_GONE) {
		*known = ntfsmac_volrec_add_codes(&v->rec, fresh);
		settled = v->sm.state != NTFSMAC_VOL_PROBING;
	}
	pthread_mutex_unlock(&g_mu);
	return settled;
}

/*
 * M7-F06: the repair's own volmark was killed and not reaped (E_BUSY, -4). As after a session's
 * volmark (T-M7-30), the record keeps `volmark_held` until the disk goes: no attach and no repair
 * of the disk until then.
 */
static void priv_volmark_held_cb(void *ctx, const char *bsd)
{
	vol *v;

	(void)ctx;
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v != NULL && v->sm.state != NTFSMAC_VOL_GONE)
		v->volmark_held = true;
	pthread_mutex_unlock(&g_mu);
	NTFSMAC_LOGE("%s: the repair's volmark could not be reaped after SIGKILL and may still hold the "
		     "device: no attach or repair until the disk goes", bsd);
}

/* ------------------------------------------------------------------ */
/* Control operations                                                  */
/* ------------------------------------------------------------------ */

typedef struct vol_view {
	char bsd[32];
	char label[NTFSMAC_LABEL_PART_SIZE];
	char mountpoint[128];
	char reason[32];
	const char *state;
	const char *mount;
} vol_view;

/* Caller holds g_mu. */
static void view_locked(const vol *v, vol_view *o)
{
	copy_str(o->bsd, sizeof o->bsd, v->bsd);
	copy_str(o->label, sizeof o->label, v->label);
	copy_str(o->mountpoint, sizeof o->mountpoint, v->mountpoint);
	copy_str(o->reason, sizeof o->reason, v->reason_token);
	o->state = ntfsmac_vol_state_name(v->sm.state);
	o->mount = "none";
	if (v->sm.state == NTFSMAC_VOL_MOUNTED || v->sm.state == NTFSMAC_VOL_UNMOUNTING)
		o->mount = v->sm.mode == NTFSMAC_VMODE_RW ? "rw" : "ro";
	if (v->sm.state == NTFSMAC_VOL_FAILED && o->reason[0] == '\0')
		copy_str(o->reason, sizeof o->reason, ntfsmac_report_vreason_token(v->sm.reason));
	/* Unmounting: the unmount is still running, do not unplug the disk (T-M7-60) */
	if (ntfsmac_volume_shown_reason(&v->sm) != NULL)
		copy_str(o->reason, sizeof o->reason, ntfsmac_volume_shown_reason(&v->sm));
}

static void rv_of(const vol_view *o, ntfsmac_report_vol *r)
{
	r->bsd = o->bsd;
	r->label = o->label;
	r->state = o->state;
	r->mount = o->mount;
	r->mountpoint = o->mountpoint;
	r->reason = o->reason;
}

static ntfsmac_dmn_status op_list(void *ctx, char *reply, size_t cap)
{
	static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER; /* the views are static: one at a time */
	static vol_view views[MAX_VOLS];
	static ntfsmac_report_vol rv[MAX_VOLS];
	size_t n = 0, i;
	vol *v;

	(void)ctx;
	pthread_mutex_lock(&mu);
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL && n < MAX_VOLS; v = v->next) {
		if (v->sm.state == NTFSMAC_VOL_GONE)
			continue;
		/*
		 * A disk that the probe or Disk Arbitration found not to be NTFS at all is none of our
		 * business (the macFUSE FSKit backend makes small disk-image devices of its own, for
		 * one): not listed, as no notification is made for it. BitLocker stays visible. The
		 * reason belongs to this appearance of the disk, never to an earlier one (T-M7-16).
		 */
		if (!ntfsmac_volume_listed(&v->sm))
			continue;
		view_locked(v, &views[n]);
		n++;
	}
	pthread_mutex_unlock(&g_mu);
	for (i = 0; i < n; i++)
		rv_of(&views[i], &rv[i]);
	i = ntfsmac_report_list(rv, n, reply, cap);
	pthread_mutex_unlock(&mu);
	return i > 0 ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_IO;
}

static ntfsmac_dmn_status no_volume(char *reply, size_t cap)
{
	snprintf(reply, cap, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"" NTFSMAC_CTL_REASON_NO_VOLUME "\"}");
	return NTFSMAC_DMN_E_INVAL;
}

static ntfsmac_dmn_status op_status(void *ctx, const char *bsd, char *reply, size_t cap)
{
	static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
	static ntfsmac_probe_verdict pv;
	vol_view view;
	ntfsmac_report_vol rv;
	vol *v;
	bool have_pv = false, have_entry = false, session;
	uint64_t serial = 0;
	jq_peek_arg pk;
	size_t n;

	(void)ctx;
	pthread_mutex_lock(&mu); /* the verdict copy is static: one status at a time (before g_mu) */
	pthread_mutex_lock(&g_mu);
	v = vol_find_locked(bsd);
	if (v == NULL || v->sm.state == NTFSMAC_VOL_GONE) {
		pthread_mutex_unlock(&g_mu);
		pthread_mutex_unlock(&mu);
		return no_volume(reply, cap);
	}
	view_locked(v, &view);
	if (ntfsmac_volrec_verdict(&v->rec) != NULL) { /* none: the disk has no verdict yet (T-M7-16) */
		memcpy(&pv, ntfsmac_volrec_verdict(&v->rec), sizeof pv);
		have_pv = true;
		serial = pv.serial;
	}
	session = v->session_id != 0;
	pthread_mutex_unlock(&g_mu);
	memset(&pk, 0, sizeof pk);
	if (have_pv && serial != 0) {
		pk.serial = serial;
		pk.total_sectors = pv.total_sectors;
		/*
		 * Bounded: a repair or a mount can hold the journal queue (control socket bound, 3.4). A look that
		 * was not queued, for want of memory, gets the same answer: nothing was read, try again.
		 */
		if (ntfsmac_queue_call_bounded(g_journal_q, &pk, sizeof pk, jq_peek, STATUS_JOURNAL_WAIT_MS) !=
		    NTFSMAC_QCALL_DONE) {
			pthread_mutex_unlock(&mu);
			snprintf(reply, cap, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"%s\"}",
				 NTFSMAC_CTL_REASON_JOURNAL_BUSY);
			return NTFSMAC_DMN_E_BUSY;
		}
		have_entry = pk.found != NTFSMAC_ENTRY_NONE;
		/*
		 * The entry of a session that is running now is not a "left open" one: its marker and
		 * its lost-flush warning describe what a crash would leave, so the member is left out
		 * while the session is live (it shows again when the session has ended). An entry that
		 * cannot be read does not name its session: it is this volume's own while it has one.
		 */
		if (pk.found == NTFSMAC_ENTRY_UNREADABLE)
			have_entry = !session;
		else if (have_entry && session_live_cb(NULL, pk.e.session_id))
			have_entry = false;
	}
	rv_of(&view, &rv);
	n = ntfsmac_report_status_ex(&rv, have_pv ? &pv : NULL, have_entry ? &pk.e : NULL,
				     pk.found == NTFSMAC_ENTRY_UNREADABLE, ntfsmac_reconcile_left_mounted(),
				     ntfsmac_reconcile_incomplete(NULL), reply, cap);
	pthread_mutex_unlock(&mu);
	return n > 0 ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_IO;
}

/*
 * `mount`: the attach flow takes 20 s and more, the socket answers in 5, so the request starts the
 * flow and waits a short time. A reply with result "started" means: look at `list`; a volume that
 * is Failed by then gives a failed reply with its reason (ntfsmac_report_mount_reply()).
 */
static ntfsmac_dmn_status op_mount_held(vol *v, const char *bsd, bool read_only, char *reply,
					size_t cap);

/* The answer to a request that comes, or whose turn comes, once the daemon stops. */
static ntfsmac_dmn_status stopping_reply(char *reply, size_t cap)
{
	snprintf(reply, cap, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"" NTFSMAC_CTL_REASON_STOPPING "\"}");
	return NTFSMAC_DMN_E_STATE;
}

static ntfsmac_dmn_status op_mount(void *ctx, const char *bsd, bool read_only, char *reply, size_t cap)
{
	vol *v = vol_hold(bsd); /* not taken over by another name while the request runs (T-M7-15) */
	ntfsmac_dmn_status st;

	(void)ctx;
	if (v == NULL)
		return no_volume(reply, cap);
	st = op_mount_held(v, bsd, read_only, reply, cap);
	vol_release(v);
	return st;
}

static ntfsmac_dmn_status op_mount_held(vol *v, const char *bsd, bool read_only, char *reply,
					size_t cap)
{
	dispatch_semaphore_t done;
	attach_req *rq;
	unsigned rq_id;
	bool apple;
	const char *refusal;

	if (stopping()) /* T-M7-28: no new attach while the daemon stops */
		return stopping_reply(reply, cap);
	pthread_mutex_lock(&g_mu);
	refusal = ntfsmac_volume_mount_refusal(&v->sm); /* a fixed string */
	apple = v->apple_mounted;
	pthread_mutex_unlock(&g_mu);
	if (refusal != NULL) { /* not_ntfs (T-M7-11) or wrong_state: no unmount, no dissent */
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"%s\"}", refusal);
		return NTFSMAC_DMN_E_STATE;
	}
	if (!passive_mode_allows(true, apple)) {
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"denied\",\"reason\":\"" NTFSMAC_CTL_REASON_PASSIVE_MODE "\"}");
		return NTFSMAC_DMN_E_DENIED;
	}
	done = dispatch_semaphore_create(0);
	rq = done != NULL ? attach_req_new(v, false, read_only, done) : NULL;
	if (rq == NULL) { /* nothing was claimed yet; the client gets an error */
		if (done != NULL)
			dispatch_release(done);
		return NTFSMAC_DMN_E_IO;
	}
	/*
	 * T-M7-33: a re-check of the device queued before this attach must not release the dissent
	 * taken for it; the attach's own end decides about the claim again.
	 */
	pthread_mutex_lock(&g_mu);
	v->keep.busy = false;
	v->claim_req_gen++; /* a `keep` read before this, by attach_finish() or the re-check, is stale */
	if (++v->mount_rq_next == 0)
		v->mount_rq_next = 1;
	rq_id = v->mount_rq_next;
	pthread_mutex_unlock(&g_mu);
	rq->mount_rq = rq_id;
	/* A request is not an automatic attach (section 3.2, `automatic` false). Our dissent stays. */
	(void)da_dissent(bsd);
	dispatch_async_f(v->q, rq, attach_run); /* which frees `rq` */
	/* ended in time or not: the reply comes from the record */
	(void)dispatch_semaphore_wait(done, dispatch_time(DISPATCH_TIME_NOW, (int64_t)REQUEST_WAIT_MS * NSEC_PER_MSEC));
	dispatch_release(done);
	{
		vol_view view;
		ntfsmac_report_vol rv;
		ntfsmac_vol_state s;
		ntfsmac_mount_rq_state rs = NTFSMAC_MOUNT_RQ_WAITING;

		pthread_mutex_lock(&g_mu);
		view_locked(v, &view);
		s = v->sm.state; /* the state and the record of the reply are read together */
		refusal = ntfsmac_volume_mount_refusal(&v->sm); /* a fixed string or NULL */
		/*
		 * What became of this request's attach. Its Failed is set before the slow clean-up of
		 * the attach, so it can come before the end of the wait or after; a Failed seen before
		 * the start is the one from before (the attach is still queued behind another job of
		 * the volume). An attach that found the state refusing it (an earlier attach ended
		 * not_ntfs, the disk went) ends at once without starting. An attach of the system
		 * leaves the started id alone, so a Failed seen after the start is this request's own.
		 */
		if (v->mount_rq_started == rq_id)
			rs = NTFSMAC_MOUNT_RQ_BEGUN;
		else if (v->mount_rq_skipped == rq_id)
			rs = NTFSMAC_MOUNT_RQ_NOT_STARTED;
		pthread_mutex_unlock(&g_mu);
		rv_of(&view, &rv);
		/* T-M7-37: an attach that ended Failed is a failed request (exit status 1 of the CLI) */
		return ntfsmac_report_mount_reply(s, rs, refusal, &rv, reply, cap);
	}
}

static ntfsmac_dmn_status op_unmount_held(vol *v, bool force, char *reply, size_t cap);

static ntfsmac_dmn_status op_unmount(void *ctx, const char *bsd, bool force, char *reply, size_t cap)
{
	vol *v = vol_hold(bsd); /* not taken over by another name while the request runs (T-M7-15) */
	ntfsmac_dmn_status st;

	(void)ctx;
	if (v == NULL)
		return no_volume(reply, cap);
	st = op_unmount_held(v, force, reply, cap);
	vol_release(v);
	return st;
}

static ntfsmac_dmn_status op_unmount_held(vol *v, bool force, char *reply, size_t cap)
{
	unmount_req u;
	ntfsmac_dmn_status st;

	if (stopping()) /* T-M7-148: at once; the stop waits for the request that the socket serves */
		return stopping_reply(reply, cap);
	memset(&u, 0, sizeof u);
	u.v = v;
	u.force = force;
	/* The control socket answers within 5 s: wait less than that, the rest shows in `list`. */
	switch (ntfsmac_queue_call_bounded(v->q, &u, sizeof u, unmount_run, REQUEST_WAIT_MS + 1000u)) {
	case NTFSMAC_QCALL_DONE:
		break;
	case NTFSMAC_QCALL_LATE:
		/* The queue is busy; the request still runs. The result is looked up in `list`. */
		snprintf(reply, cap, "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_STARTED "\"}");
		return NTFSMAC_DMN_OK;
	case NTFSMAC_QCALL_NOT_QUEUED:
		return NTFSMAC_DMN_E_IO;
	}
	st = u.st;
	if (st == NTFSMAC_DMN_OK) {
		snprintf(reply, cap, u.waiting ? "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_STARTED "\"}"
					       : "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_UNMOUNTING "\"}");
	} else if (st == NTFSMAC_DMN_E_BUSY) {
		snprintf(reply, cap,
			 "{\"ok\":false,\"error\":\"failed\",\"status\":\"" NTFSMAC_CTL_STATUS_BUSY
			 "\",\"busy_pid\":%d}",
			 (int)u.busy);
	} else if (st == NTFSMAC_DMN_E_STATE && u.stopping) {
		return stopping_reply(reply, cap);
	} else if (st == NTFSMAC_DMN_E_STATE && u.running) {
		snprintf(reply, cap,
			 "{\"ok\":false,\"error\":\"failed\",\"reason\":\"" NTFSMAC_CTL_REASON_UNMOUNT_RUNNING "\"}");
	} else if (st == NTFSMAC_DMN_E_STATE) {
		snprintf(reply, cap, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"" NTFSMAC_CTL_REASON_WRONG_STATE "\"}");
	} else {
		reply[0] = '\0';
	}
	return st;
}

typedef struct doctor_acc {
	ntfsmac_doctor_finding f[64];
	size_t n;
} doctor_acc;

static int doctor_cb(const ntfsmac_doctor_finding *f, void *ctx)
{
	doctor_acc *a = ctx;

	if (a->n < sizeof a->f / sizeof a->f[0])
		a->f[a->n++] = *f;
	return 0;
}

#define EXT_QUERY_WAIT_MS 3000u /* under the 5 s of the control socket */

/*
 * The macFUSE extension state (doctor.c asks for a hook; ARCHITECTURE.md section 8.4). The election
 * of an FSKit module is per user, so the query runs as the user at the console, in their session
 * (`pluginkit -m -v -i <id>`, helper.h). The end of its output must come within EXT_QUERY_WAIT_MS.
 * Nobody at the console, a failed start, a timeout, a non-zero exit, a lost status or more than
 * NTFSMAC_EXT_OUT_MAX bytes of output: unknown. `ctx` NULL asks for the user at the console now;
 * otherwise it points to the uid_t to ask for (the attach pre-flight passes the user its worker would
 * run as).
 */
static ntfsmac_doctor_ext_state ext_state_cb(void *ctx)
{
	char *tool[] = {(char *)"/usr/bin/pluginkit", (char *)"-m", (char *)"-v", (char *)"-i",
			(char *)NTFSMAC_EXT_MODULE_ID, NULL};
	char out[NTFSMAC_EXT_OUT_MAX];
	ntfsmac_helper_end end;
	uid_t uid;
	gid_t gid;

	if (ctx != NULL)
		uid = *(const uid_t *)ctx;
	else if (!console_ids(&uid, &gid))
		return NTFSMAC_EXT_UNKNOWN;
	ntfsmac_helper_run_as(uid, tool, EXT_QUERY_WAIT_MS, out, sizeof out, &end); /* never as root */
	if (!end.output_ok || !end.reaped || !WIFEXITED(end.wst) || WEXITSTATUS(end.wst) != 0)
		return NTFSMAC_EXT_UNKNOWN;
	return ntfsmac_doctor_ext_parse(out, end.len);
}

static ntfsmac_dmn_status op_doctor(void *ctx, char *reply, size_t cap)
{
	doctor_acc *a = calloc(1, sizeof *a);
	ntfsmac_doctor_env env;
	ntfsmac_dmn_status st;
	size_t n;

	(void)ctx;
	if (a == NULL)
		return NTFSMAC_DMN_E_IO;
	memset(&env, 0, sizeof env);
	env.journal_dir = JOURNAL_DIR;
	env.ext_fn = ext_state_cb;
	env.in_use = entry_in_use_cb;
	st = ntfsmac_doctor_run_env(&env, doctor_cb, a);
	n = st == NTFSMAC_DMN_OK ? ntfsmac_report_doctor(a->f, a->n, reply, cap) : 0;
	free(a);
	return n > 0 ? NTFSMAC_DMN_OK : (st != NTFSMAC_DMN_OK ? st : NTFSMAC_DMN_E_IO);
}

/* ---- the privileged requests: on the journal queue ---- */

typedef struct priv_call {
	const ntfsmac_ctl_peer *peer;
	const char *bsd, *label, *serial;
	ntfsmac_ctl_repair_action action; /* NONE: journal_clear */
	char *reply;
	size_t cap;
	bool is_repair;
	ntfsmac_dmn_status st;
} priv_call;

static void jq_priv(void *p)
{
	priv_call *c = p;

	if (c->is_repair)
		c->st = ntfsmac_priv_repair(&g_priv, c->peer, c->bsd, c->action, c->label, c->serial,
					    c->reply, c->cap);
	else
		c->st = ntfsmac_priv_journal_clear(&g_priv, c->peer, c->bsd, c->label, c->serial,
						   c->reply, c->cap);
}

static ntfsmac_dmn_status op_journal_clear(void *ctx, const ntfsmac_ctl_peer *peer, const char *bsd,
					   const char *label, const char *serial, char *reply, size_t cap)
{
	priv_call c;

	(void)ctx;
	memset(&c, 0, sizeof c);
	c.peer = peer;
	c.bsd = bsd;
	c.label = label;
	c.serial = serial;
	c.reply = reply;
	c.cap = cap;
	dispatch_sync_f(g_journal_q, &c, jq_priv);
	return c.st;
}

/* M7-D02: how long a repair waits for the volume's queue to check a busy device again. */
#define REPAIR_RECHECK_MS 5000u

static void repair_recheck_run(void *p)
{
	vol **v = p;

	devbusy_revise(*v, "a repair was asked for", false);
}

/* After the repair: a claim that only the busy device kept, and the request's hold on the record. */
static void repair_end_run(void *p)
{
	vol *v = p;

	pthread_mutex_lock(&g_mu);
	v->repairs--;
	pthread_mutex_unlock(&g_mu);
	kept_claim_release(v);
	vol_release(v);
}

static ntfsmac_dmn_status op_repair(void *ctx, const ntfsmac_ctl_peer *peer, const char *bsd,
				    ntfsmac_ctl_repair_action action, const char *label, const char *serial,
				    char *reply, size_t cap)
{
	priv_call c;
	bool recheck;
	vol *v;

	(void)ctx;
	memset(&c, 0, sizeof c);
	c.peer = peer;
	c.bsd = bsd;
	c.action = action;
	c.label = label;
	c.serial = serial;
	c.reply = reply;
	c.cap = cap;
	c.is_repair = true;
	/*
	 * M7-D02: what made the device busy may have ended since (a program closed it, a mount went), so
	 * it is checked once more before the repair is judged. On the volume's queue, as every device
	 * check, and before this request enters the journal queue: an attach on the volume's queue waits
	 * for the journal queue. A check that does not end in time changes nothing for this request: the
	 * device stays busy and the repair is refused. The kept claim is released only after the repair
	 * (`repairs`), because the system may then mount the disk.
	 */
	v = vol_hold(bsd);
	if (v != NULL) {
		pthread_mutex_lock(&g_mu);
		v->repairs++;
		recheck = ntfsmac_repair_recheck_wanted(v->device_busy, v->volmark_held);
		pthread_mutex_unlock(&g_mu);
		/* without a new look the device stays busy, and the repair is refused for it (device_busy) */
		switch (recheck ? ntfsmac_queue_call_bounded(v->q, &v, sizeof v, repair_recheck_run, REPAIR_RECHECK_MS)
				: NTFSMAC_QCALL_DONE) {
		case NTFSMAC_QCALL_DONE:
			break;
		case NTFSMAC_QCALL_LATE:
			NTFSMAC_LOGW("%s: the device was not checked again within %u ms", bsd,
				     REPAIR_RECHECK_MS);
			break;
		case NTFSMAC_QCALL_NOT_QUEUED:
			NTFSMAC_LOGW("%s: no memory to check the device again", bsd);
			break;
		}
	}
	dispatch_sync_f(g_journal_q, &c, jq_priv);
	if (v != NULL)
		dispatch_async_f(v->q, v, repair_end_run); /* behind a check that came late */
	return c.st;
}

/* Parent process id of `pid`, or -1. */
static pid_t parent_of(pid_t pid)
{
	struct proc_bsdinfo bi;

	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, sizeof bi) != (int)sizeof bi)
		return -1;
	return (pid_t)bi.pbi_ppid;
}

/*
 * Check 2 of ADR-019: is `pid` a live probe, volmark or worker of this daemon? Every child the
 * daemon starts is in its own process group and has the daemon as its parent, so a process whose
 * parent is this daemon is one of them (or a helper of the daemon: no client is ever one). The
 * workers are also known by pid. The checker walks the parent chain and the process groups of
 * the peer through this function.
 */
static bool op_is_spawned(void *ctx, pid_t pid)
{
	vol *v;
	bool hit = false;

	(void)ctx;
	if (pid <= 1)
		return false;
	if (parent_of(pid) == getpid())
		return true;
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		if (v->wk_live && v->worker.pid == pid)
			hit = true;
	pthread_mutex_unlock(&g_mu);
	return hit;
}

static const ntfsmac_ctl_ops g_ops = {
	.list = op_list,
	.status = op_status,
	.mount = op_mount,
	.unmount = op_unmount,
	.doctor = op_doctor,
	.journal_clear = op_journal_clear,
	.repair = op_repair,
	.is_spawned = op_is_spawned,
};

/* ------------------------------------------------------------------ */
/* Start and stop                                                      */
/* ------------------------------------------------------------------ */

static int64_t g_boot; /* when the Mac started, for ntfsmac_reconcile_mount_may_return(); set before the first look */

/* In seconds since the epoch. INT64_MAX when it is not known: then no record counts, and nothing is removed later. */
static int64_t boot_time(void)
{
	int mib[2] = { CTL_KERN, KERN_BOOTTIME };
	struct timeval tv;
	size_t len = sizeof tv;

	if (sysctl(mib, 2, &tv, &len, NULL, 0) != 0 || len != sizeof tv) {
		NTFSMAC_LOGW("the time when the Mac started is not known: no look for mounts that come back");
		return INT64_MAX;
	}
	return tv.tv_sec;
}

/* The first look, before the watcher runs: remember an entry whose recorded mount can come back (T-M7-145). */
static void back_add(const ntfsmac_journal_entry *e)
{
	ntfsmac_journal_entry *p;

	if (!ntfsmac_reconcile_mount_may_return(e, g_boot))
		return;
	p = realloc(g_back.e, (g_back.n + 1) * sizeof *p);
	if (p == NULL) {
		NTFSMAC_LOGW("no memory to remember a mount of the earlier daemon: if it comes back, it is stray");
		return;
	}
	g_back.e = p;
	g_back.e[g_back.n++] = *e;
}

/*
 * Right before a forced unmount of the reconciliation: may this mount go now (ntfsmac_mw_old_unmount_ok())? The
 * volumes are looked at after the table: a volume names its mount point before its mount is there.
 */
static ntfsmac_mw_old_um old_mount_look(const ntfsmac_live_mount *lm)
{
	ntfsmac_mw_mount *m = NULL;
	size_t n = 0;
	ntfsmac_mw_read rd = ntfsmac_mw_list(&m, &n) == NTFSMAC_DMN_OK ? NTFSMAC_MW_READ_OK : NTFSMAC_MW_READ_FAILED;
	ntfsmac_mw_old_um r;
	bool vol_has_path = false;
	const vol *v;

	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL && !vol_has_path; v = v->next)
		vol_has_path = strcmp(v->mountpoint, lm->mount_point) == 0;
	pthread_mutex_unlock(&g_mu);
	r = ntfsmac_mw_old_unmount_ok(rd, m, n, lm->mount_point, lm->owner, lm->fsid, vol_has_path);
	free(m);
	return r;
}

/* Not every mount of the earlier daemon is gone for good (ntfsmac_mw_back_open()). */
static void back_open(void)
{
	pthread_mutex_lock(&g_mw_mu);
	ntfsmac_mw_back_open(&g_back.life, ntfsmac_mono_ms());
	pthread_mutex_unlock(&g_mw_mu);
}

/* `ctx` is non-NULL for the later looks (T-M7-43, T-M7-145), which stop at once when the daemon stops. */
static int reconcile_cb(const ntfsmac_journal_entry *e, ntfsmac_reconcile_action action,
			const ntfsmac_live_mount *m, void *ctx)
{
	ntfsmac_dmn_status st;
	ntfsmac_mw_old_um um;

	if (ctx != NULL && stopping())
		return 1;
	if (ctx == NULL)
		back_add(e);
	if (action == NTFSMAC_RECONCILE_KEEP_ENTRY) {
		NTFSMAC_LOGI("restart: a journal entry without a live mount stays (the next mount is read-only)");
		return 0;
	}
	um = old_mount_look(m);
	if (um != NTFSMAC_MW_OLD_UNMOUNT) {
		NTFSMAC_LOGW("restart: a mount of the earlier daemon is left alone: %s", ntfsmac_mw_old_um_text(um));
		back_open();
		return 0;
	}
	/* A worker of the earlier daemon is not looked up: its mount is removed (section 7). */
	st = ntfsmac_mw_force_unmount(m->mount_point, FORCE_UNMOUNT_MS);
	NTFSMAC_LOGW("restart: forced unmount of a mount of the earlier daemon: %s", ntfsmac_dmn_status_name(st));
	if (st != NTFSMAC_DMN_OK)
		back_open(); /* a time-out: macOS is still busy, and the mount can go now and come back */
	return 0;
}

/* #9: the banner may wait for its helper, so it is not shown on the start path. */
static void notify_left_mounted(void *arg)
{
	(void)arg;
	(void)ntfsmac_notify_post(NTFSMAC_NOTIFY_LEFT_MOUNTED, NULL, NULL);
}

/*
 * T-M7-43: the second look of the restart reconciliation. A worker that the earlier daemon started
 * may mount after the first look (the earlier daemon waited up to MOUNT_WAIT_S for it), so when the
 * first look kept an entry that may still get a mount (marker `set` or `pending`, no mount record),
 * the run is made once more, on the journal queue, RECONCILE_AGAIN_S after the first.
 *
 * T-M7-145: the same function, NTFSMAC_MW_BACK_S after the first look, looks for the recorded mounts that came
 * back (`back` of ntfsmac_reconcile_opts). In the VM such a mount was back up to 60 s after its unmount began, and
 * the unmount began before this daemon started. When it could not remove every such mount for good, it looks
 * again, at most NTFSMAC_MW_BACK_LOOKS times in all (ntfsmac_mw_back_look_done()).
 */
#define RECONCILE_AGAIN_S (MOUNT_WAIT_S + 5u)
#define RECONCILE_LIVE_MAX MAX_VOLS

/*
 * Under g_mu: add the sessions of this daemon: every volume with a journal session id (whatever its
 * state, so that an attach between the session's begin and its DECIDED step counts too), and every
 * volume in a live state or with a mount point kept after a teardown.
 */
static size_t live_sessions_locked(ntfsmac_reconcile_live *live, size_t n, size_t cap)
{
	vol *v;

	for (v = g_vols; v != NULL && n < cap; v = v->next) {
		bool live_state = v->sm.state == NTFSMAC_VOL_MOUNTING || v->sm.state == NTFSMAC_VOL_MOUNTED ||
				  v->sm.state == NTFSMAC_VOL_UNMOUNTING;

		if (!live_state && !v->mp_kept && v->session_id == 0)
			continue;
		if (v->session_id == 0 && v->mountpoint[0] == '\0')
			continue;
		live[n].session_id = v->session_id;
		copy_str(live[n].mount_point, sizeof live[n].mount_point, v->mountpoint);
		n++;
	}
	return n;
}

/*
 * On g_journal_q: every journal job runs there, so no entry is made or removed while this runs. A
 * forced unmount of the plan (reconcile_cb, bounded by FORCE_UNMOUNT_MS each) also runs here and so
 * holds the journal queue meanwhile, as the first look holds the start; that is accepted: it
 * happens only for a mount whose owner, f_fsid and source match an entry's record.
 */
static void reconcile_again(void *arg);

static void back_look_plan(void)
{
	dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)NTFSMAC_MW_BACK_S * NSEC_PER_SEC), g_journal_q,
			 &g_back, reconcile_again);
}

static void reconcile_again(void *arg) /* NULL: the second look; &g_back: the look for mounts that came back */
{
	/* the sessions are taken twice, before and after the mount table is read, so that a session
	 * that starts or ends in between is still left alone */
	ntfsmac_reconcile_live live[2u * RECONCILE_LIVE_MAX];
	ntfsmac_live_mount *mounts = NULL;
	ntfsmac_reconcile_opts o;
	ntfsmac_reconcile_out out;
	ntfsmac_dmn_status st;
	size_t n_live, n = 0, before;
	static int later_look = 1;
	bool back = arg != NULL;
	const char *what = back ? "look for mounts that came back" : "second look";

	if (stopping())
		return; /* the stop closes the journal once this queue ran dry; nothing is looked at */
	memset(live, 0, sizeof live);
	pthread_mutex_lock(&g_mu);
	n_live = live_sessions_locked(live, 0, RECONCILE_LIVE_MAX);
	pthread_mutex_unlock(&g_mu);
	st = ntfsmac_reconcile_list_mounts(&mounts, &n);
	pthread_mutex_lock(&g_mu);
	n_live = live_sessions_locked(live, n_live, 2u * RECONCILE_LIVE_MAX);
	pthread_mutex_unlock(&g_mu);
	before = ntfsmac_reconcile_left_mounted();
	memset(&o, 0, sizeof o);
	o.live = live;
	o.n_live = n_live;
	o.second = true;
	o.back = back;
	o.boot = g_boot;
	if (st == NTFSMAC_DMN_OK) {
		st = ntfsmac_reconcile_run_opts(g_journal, mounts, n, &o, reconcile_cb, &later_look, &out);
	} else {
		/* the table could not be read: the run failed, which doctor and status show */
		size_t sk = 0;

		(void)ntfsmac_reconcile_incomplete(&sk); /* the first look's skipped count, if any */
		ntfsmac_reconcile_set_incomplete(true, sk);
	}
	free(mounts);
	if (st != NTFSMAC_DMN_OK)
		NTFSMAC_LOGW("restart reconciliation, %s: %s", what, ntfsmac_dmn_status_name(st));
	else if (back)
		NTFSMAC_LOGI("restart reconciliation, %s: done", what);
	else
		NTFSMAC_LOGI("restart reconciliation, %s: %zu writable mount(s) left mounted", what,
			     out.left_mounted);
	if (back) {
		bool again;

		if (st != NTFSMAC_DMN_OK)
			back_open(); /* nobody knows whether one is there */
		pthread_mutex_lock(&g_mw_mu);
		again = ntfsmac_mw_back_look_done(&g_back.life, ntfsmac_mono_ms());
		if (!again)
			g_back.said = false;
		pthread_mutex_unlock(&g_mw_mu);
		if (again) {
			NTFSMAC_LOGI("restart reconciliation, %s: again in %u s", what, NTFSMAC_MW_BACK_S);
			back_look_plan();
		}
	}
	/* One notification: only when the first look had none to tell. */
	if (before == 0 && ntfsmac_reconcile_left_mounted() > 0 && !stopping())
		dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL, notify_left_mounted);
}

static void shutdown_vol(void *arg)
{
	vol *v = arg;
	ntfsmac_vol_state s = vol_state(v);
	td_args a;
	unsigned waited = 0;
	/* OK when there is no plain unmount to make here: one was made before the stop, or no mount point. */
	ntfsmac_dmn_status plain = NTFSMAC_DMN_OK, forced = NTFSMAC_DMN_OK;
	bool forced_tried = false;

	if (s != NTFSMAC_VOL_MOUNTED && s != NTFSMAC_VOL_UNMOUNTING)
		return;
	/* A plain unmount first, so that the worker ends the way section 4.5 describes. An indexer wait
	 * (ADR-028) ends here: the plain unmount runs as for Mounted, so a session that can end cleanly does. */
	if (s == NTFSMAC_VOL_UNMOUNTING && v->um.waiting)
		ntfsmac_umwait_cancel(&v->um);
	else if (s == NTFSMAC_VOL_UNMOUNTING)
		goto settle;
	if (v->mp_valid)
		plain = unmount_checked(v, "shutdown", false, 3u, PLAIN_UNMOUNT_MS, NULL); /* no search */
	/*
	 * T-M7-60: a plain unmount that did not answer in time with the mount gone is logged, and the stop
	 * goes on in its own bounded order: launchd's ExitTimeOut (60 s) leaves no room to wait minutes
	 * for macFUSE's module. The forced unmount that follows finds no mount ("not a mount", at once),
	 * the worker then gets NTFSMAC_SHUTDOWN_WORKER_WAIT_MS and is killed after it; a killed worker
	 * leaves the session not clean (journal entry and marker stay, the next mount is read-only).
	 */
	if (plain != NTFSMAC_DMN_OK)
		(void)unmount_still_running(v, plain, "shutdown");
settle:
	memset(&a, 0, sizeof a);
	if (v->worker.pid <= 1) {
		/* No worker is known: the teardown runs as after a kill, which then kills nothing. */
		a.kill_first = true;
		vol_teardown(v, &a);
		return;
	}
	/*
	 * Every further step comes from ntfsmac_shutdown_next() (T-M7-20, section 4.5 step 1): a refused
	 * plain unmount is followed by a forced one with the worker alive, so the worker gets FUSE_DESTROY
	 * and closes the volume itself; the worker is killed only when no unmount succeeded or it does
	 * not end within NTFSMAC_SHUTDOWN_WORKER_WAIT_MS.
	 */
	for (;;) {
		bool exited = false;
		int es = -1;
		ntfsmac_shutdown_step step;

		if (ntfsmac_child_poll(&v->worker, &exited, &es) != NTFSMAC_DMN_OK) {
			/* gone (ESRCH), as in reap_within(): the pid is never handed to the list */
			v->worker.pid = -1;
			exited = true;
		}
		if (exited) {
			a.worker_reaped = true;
			a.exit_status = es;
		}
		step = ntfsmac_shutdown_next(plain, forced_tried, forced, !a.worker_reaped, waited);
		if (step == NTFSMAC_SD_TEARDOWN) {
			/* 128 + n: ended by signal n (I-DMN-32 reads this line) */
			NTFSMAC_LOGI("%s: shutdown: the worker ended (status %d)", v->bsd, a.exit_status);
			break;
		}
		if (step == NTFSMAC_SD_KILL) {
			NTFSMAC_LOGW("%s: shutdown: the worker is still running after %s; it is killed", v->bsd,
				     waited >= NTFSMAC_SHUTDOWN_WORKER_WAIT_MS ? "the wait" : "a failed forced unmount");
			a.kill_first = true;
			break;
		}
		if (step == NTFSMAC_SD_FORCE_UNMOUNT) {
			forced = v->mp_valid ? unmount_checked(v, "shutdown", true, 0u, FORCE_UNMOUNT_MS, NULL)
					     : NTFSMAC_DMN_E_STATE;
			forced_tried = true;
			continue;
		}
		ntfsmac_sleep_ms(50);
		waited += 50;
	}
	vol_teardown(v, &a);
}

/*
 * The volumes are settled in parallel (each on its own queue) and the wait is bounded, so that
 * several volumes cannot add up past the plist's ExitTimeOut of 60 s: a volume that is not
 * settled in SHUTDOWN_WAIT_MS is left to its journal entry (the next start finds it, and a rw
 * session without a clean end is never taken as clean). One volume needs at most 6 s for the plain
 * unmount (PLAIN_UNMOUNT_MS), 10 s for the forced unmount that follows a refused plain one
 * (FORCE_UNMOUNT_MS, T-M7-20), 8 s for the worker (NTFSMAC_SHUTDOWN_WORKER_WAIT_MS) and 5 s for the
 * reap after a kill (REAP_WAIT_MS): 29 s before the settlement, under SHUTDOWN_WAIT_MS. No search for
 * the process that holds the volume adds to this: both unmounts are made without one (T-M7-80). An
 * unmount call that runs into its bound can add 1 s, the wait for its killed child, and the looks at the
 * device up to NTFSMAC_DEVICE_CHECK_WAIT_MS (2 s): the one when the worker has ended and those of the device
 * check together, also when macOS is busy and a look gets no answer (T-M7-149). The removal of the mount point directory after the
 * session has a bound too (MP_REMOVE_MS, 2 s, and 1 s for its child): with a worker that is stopped, macOS
 * can be busy with the unmount for longer than the whole stop, also after the worker was killed (T-M7-138).
 * The teardown reads the session channel to its end (NTFSMAC_ERRWATCH_EOF_WAIT_MS, 2 s). When no unmount worked
 * there is no wait of 8 s and no directory to remove, but the teardown makes a forced unmount of its own after
 * the kill (10 s, 1 s for its child, 1 s for the look after it). With every bound reached the settlement takes
 * 38 s when an unmount worked and 39 s when none did.
 *
 * T-M7-148: an unmount call that runs when the stop begins is not cut off, and shutdown_vol starts after it. It
 * is one of `ntfsmac unmount`, of its wait for an indexer (um_retry) or of the retries after a write error
 * (unmount_after_error): 10 s when it is forced (FORCE_UNMOUNT_MS), 6 s when it is plain (PLAIN_UNMOUNT_MS),
 * and 1 s more, for its killed child or for the look whether the mount went. A refused call of a request makes
 * one search for the holders after that, which the stop ends (ntfsmac_unmount_search_stop(), 0.1 s for its
 * child; T-M7-149). No other call follows: each of
 * the three reads the stop first, and a request that is still queued answers `stopping`. So the settlement of one
 * volume ends 50 s after the start of the stop at the latest (11 + 39 s). That is all of SHUTDOWN_WAIT_MS, and
 * the end of its session, below, comes on top: a volume that needs every bound is reported as not settled. A
 * teardown that was queued or runs already, because the worker ended or the disk went, has its own forced
 * unmount; it is the settlement of its volume, and shutdown_vol then finds nothing to do.
 *
 * T-M7-62 (M7-F02): shutdown_vol runs on the volume's serial queue, so it starts only after an
 * attach in progress there. An attach reads the stop before its session, on the journal queue at
 * the start of the session, and again right before every spawn of its worker (spawn_gate), so no
 * worker is started after the stop began. What the attach still runs first: the probe (at most
 * NTFSMAC_PROBE_LIMIT_S, 20 s; then no session); or the wait for a busy mount point name, which looks at the
 * stop itself (mp_name_wait(), about 3 s; then no session); or `volmark set` (20 s, NTFSMAC_VOLMARK_WRITE_WAIT_S
 * after its `w`) followed by the clean end of the session without a worker (settle_unstarted:
 * device sync, `volmark clear` with the same bounds, entry removal), after which shutdown_vol finds
 * no worker; or, when the worker was spawned before the stop, its mount wait (MOUNT_WAIT_S, 30 s;
 * a wait that runs out goes through settle_failed_spawn: kill, reap, forced unmount, device check,
 * session end; the look for a stray mount is left out once the stop began, and an unmount of one that
 * runs then ends within FORCE_UNMOUNT_MS and is the last, T-M7-78)
 * and then the 39 s above before vol_teardown ends the session (jq_end). Every path ends with the
 * session end: a device sync and `volmark clear`, 20 s (NTFSMAC_VOLMARK_WRITE_WAIT_S, 120 s, after
 * a `w`). On that one basis, the end of the session included, the worst case of one volume is
 * about 89 s for a worker spawned just before the stop (30 + 39 + 20 s) and about 40 s for an
 * attach in `volmark set` (20 + 20 s), more after a `w`: either can be more than
 * SHUTDOWN_WAIT_MS. The bound of the stop is still kept: a volume not
 * settled by then is reported ("not every volume was settled") and left to its journal entry
 * (a rw session without a clean end is never taken as clean; its next mount is read-only).
 *
 * The bound counts from the start of the stop (g_stop_deadline, set by step 1), so the time the
 * listeners take to stop (step 2) is inside it. The whole stop then stays under the ExitTimeOut:
 * 50 s for steps 1 to 3, DA_USERS_WAIT_MS (2 s) for step 4 and JOURNAL_DRAIN_MS (2 s) for step 5.
 * Step 2 waits for a request in flight to end: a `repair` that runs then can use up much of the
 * 50 s or all of it, and the volumes are then reported unsettled (Disk Arbitration only quiesced,
 * the journal left open).
 */
static dispatch_time_t g_stop_deadline; /* main queue only */

static bool stop_all(void)
{
	vol *v;
	dispatch_group_t grp = dispatch_group_create();

	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		dispatch_group_async_f(grp, v->q, v, shutdown_vol);
	pthread_mutex_unlock(&g_mu);
	if (dispatch_group_wait(grp, g_stop_deadline) != 0) {
		NTFSMAC_LOGE("ntfsmacd: not every volume was settled in %u s; stopping anyway", SHUTDOWN_WAIT_MS / 1000u);
		return false;
	}
	return true;
}

/*
 * The steps of the stop (T-M7-28), in the order of ntfsmac_daemon_stop_order(): no new work, no
 * new request, the volumes settled while Disk Arbitration still works (an attach in progress
 * still describes its disk and releases its dissent, and a disk that goes is still reported),
 * Disk Arbitration, the journal.
 */
static void stop_set_flag(void *ctx)
{
	(void)ctx;
	g_stop_deadline = dispatch_time(DISPATCH_TIME_NOW, (int64_t)SHUTDOWN_WAIT_MS * NSEC_PER_MSEC);
	NTFSMAC_LOGI("ntfsmacd: stopping");
	atomic_store_explicit(&g_stopping, 1, memory_order_release);
}

static void stop_listeners(void *ctx)
{
	(void)ctx;
	if (g_xpc != NULL)
		ntfsmac_xpc_stop(g_xpc);
	if (g_ctl != NULL)
		ntfsmac_ctl_stop(g_ctl);
	g_ctl = NULL;
}

static bool stop_settle(void *ctx)
{
	(void)ctx;
	return stop_all();
}

static void stop_da(void *ctx, bool settled)
{
	(void)ctx;
	da_close(settled);
}

static void noop_fn(void *p)
{
	(void)p;
}

/*
 * The jobs still queued once Disk Arbitration is quiet (a disk_gone_run() of a disk that went
 * during the settle, a jq_end() behind it) run first, bounded: true when every volume queue and
 * then the journal queue ran dry within JOURNAL_DRAIN_MS.
 */
static bool drain_for_journal(void *ctx)
{
	dispatch_time_t until = dispatch_time(DISPATCH_TIME_NOW, (int64_t)JOURNAL_DRAIN_MS * NSEC_PER_MSEC);
	dispatch_group_t grp = dispatch_group_create();
	dispatch_group_t jgrp = dispatch_group_create();
	vol *v;
	bool ok;

	(void)ctx;
	if (grp == NULL || jgrp == NULL)
		return false;
	pthread_mutex_lock(&g_mu);
	for (v = g_vols; v != NULL; v = v->next)
		dispatch_group_async_f(grp, v->q, NULL, noop_fn);
	pthread_mutex_unlock(&g_mu);
	ok = dispatch_group_wait(grp, until) == 0;
	if (ok) {
		dispatch_group_async_f(jgrp, g_journal_q, NULL, noop_fn);
		ok = dispatch_group_wait(jgrp, until) == 0;
	}
	return ok;
}

/*
 * Step 5. Only when every volume was settled and the queues ran dry is the journal closed: a
 * volume past the bound still has a session whose end (jq_end) or disk-gone job would use it, so
 * it is then left open (the process exits next, and the next start finds the entries).
 */
static void close_journal_fn(void *ctx)
{
	(void)ctx;
	ntfsmac_journal_close(g_journal);
}

static void stop_journal(void *ctx, bool settled)
{
	static const ntfsmac_stop_journal_ops ops = { NULL, drain_for_journal, close_journal_fn };
	ntfsmac_stop_journal_end end;

	(void)ctx;
	if (g_journal != NULL) {
		end = ntfsmac_stop_journal(settled, &ops);
		if (end != NTFSMAC_STOP_JOURNAL_CLOSED)
			NTFSMAC_LOGW("ntfsmacd: the journal is left open (%s)",
				     end == NTFSMAC_STOP_JOURNAL_KEPT_DRAIN ? "a queued job did not end in time"
									  : "a volume was not settled");
	}
	NTFSMAC_LOGI("ntfsmacd: stopped"); /* every step ran; exit(0) follows (I-DMN-31 reads this line) */
}

static const ntfsmac_stop_ops g_stop_ops = { NULL, stop_set_flag, stop_listeners, stop_settle, stop_da,
					     stop_journal };

/* The helper and exit, nothing else: U-TSAN-04 checks the order through the same helper. */
static void on_term(void *arg)
{
	(void)arg;
	ntfsmac_daemon_stop_order(&g_stop_ops);
	exit(0);
}

static void usage(void)
{
	fputs("usage: ntfsmacd [--automount-mode=ro|auto]"
#if defined(NTFSMAC_TEST_SEAMS)
	      " [--socket PATH] [--journal-dir DIR] [--child-log FILE] [--no-marker] [--console-uid UID]"
	      " [--console-uid-file PATH] [--fail-forced-unmount-file PATH] [--worker-mount-delay SECONDS]"
	      " [--stall-plain-unmount-file PATH] [--prespawn-delay SECONDS] [--fail-mount-look-file PATH]"
	      " [--decided-delay SECONDS]"
#endif
	      "\n",
	      stderr);
}

static bool parse_args(int argc, char **argv)
{
	int i;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (strcmp(a, "--automount-mode=ro") == 0) {
			g_opt.automount_ro = true;
			g_opt.automount_given = true;
		} else if (strcmp(a, "--automount-mode=auto") == 0) {
			g_opt.automount_ro = false;
			g_opt.automount_given = true;
		}
#if defined(NTFSMAC_TEST_SEAMS)
		else if (strcmp(a, "--socket") == 0 && i + 1 < argc)
			g_opt.socket_path = argv[++i];
		else if (strcmp(a, "--journal-dir") == 0 && i + 1 < argc)
			g_opt.journal_dir = argv[++i];
		else if (strcmp(a, "--child-log") == 0 && i + 1 < argc)
			g_opt.child_log = argv[++i];
		else if (strcmp(a, "--no-marker") == 0)
			g_opt.marker_disabled = true;
		else if (strcmp(a, "--console-uid") == 0 && i + 1 < argc) {
			g_opt.console_uid = (uid_t)strtoul(argv[++i], NULL, 10);
			g_opt.has_console_uid = true;
		} else if (strcmp(a, "--console-uid-file") == 0 && i + 1 < argc)
			g_opt.console_uid_file = argv[++i];
		else if (strcmp(a, "--fail-forced-unmount-file") == 0 && i + 1 < argc)
			g_opt.fail_fu_file = argv[++i];
		else if (strcmp(a, "--stall-plain-unmount-file") == 0 && i + 1 < argc)
			g_opt.stall_pu_file = argv[++i];
		else if (strcmp(a, "--fail-mount-look-file") == 0 && i + 1 < argc)
			g_opt.fail_ml_file = argv[++i];
		else if (strcmp(a, "--worker-mount-delay") == 0 && i + 1 < argc) {
			char *end;
			unsigned long ds = strtoul(argv[++i], &end, 10);

			if (*end != '\0' || ds == 0 || ds > NTFSMAC_TEST_WORKER_DELAY_MAX)
				return false;
			g_opt.worker_delay_s = (unsigned)ds;
		} else if (strcmp(a, "--prespawn-delay") == 0 && i + 1 < argc) {
			char *end;
			unsigned long ds = strtoul(argv[++i], &end, 10);

			if (*end != '\0' || ds == 0 || ds > NTFSMAC_TEST_WORKER_DELAY_MAX)
				return false;
			g_opt.prespawn_delay_s = (unsigned)ds;
		} else if (strcmp(a, "--decided-delay") == 0 && i + 1 < argc) {
			char *end;
			unsigned long ds = strtoul(argv[++i], &end, 10);

			if (*end != '\0' || ds == 0 || ds > NTFSMAC_TEST_WORKER_DELAY_MAX)
				return false;
			g_opt.decided_delay_s = (unsigned)ds;
		}
#endif
		else
			return false;
	}
	return true;
}

int main(int argc, char **argv)
{
	ntfsmac_spawn_config cfg;
	ntfsmac_da_callbacks cb;
	ntfsmac_ctl_env xenv, senv;
	ntfsmac_dmn_status st;
	ntfsmac_journal_status js;
	dispatch_source_t sig_term, sig_int;

	/* The worker's start goes through here once, inside the console user's session (spawn.c). */
	if (argc >= 2 && strcmp(argv[1], NTFSMAC_EXEC_AS_FLAG) == 0)
		return ntfsmac_spawn_exec_as(argc, argv);
	if (!parse_args(argc, argv)) {
		usage();
		return 2;
	}
	if (geteuid() != 0) {
		fputs("ntfsmacd: must run as root\n", stderr);
		return 1;
	}
	signal(SIGPIPE, SIG_IGN);
	umask(077);
	/* Before any thread: the daemon's own disk I/O and every child it starts are passive, so a disk
	 * image's diskimages-helper is not throttled by them (docs/spikes/M5-perf.md). */
	if (ntfsmac_spawn_io_passive() != 0)
		fprintf(stderr, "ntfsmacd: passive disk I/O not set: %s\n", strerror(errno));

	/* The spawn module: manifest paths, the sandbox on, the user `nobody` for probe and volmark. */
	ntfsmac_spawn_config_default(&cfg);
#if defined(NTFSMAC_TEST_SEAMS)
	if (g_opt.child_log != NULL) {
		int fd = open(g_opt.child_log, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0644);

		if (fd >= 0)
			cfg.child_stderr_fd = fd;
	}
	cfg.worker_delay_s = g_opt.worker_delay_s;
#endif
	ntfsmac_spawn_config_set(&cfg);
	ntfsmac_unmount_search_stop(stopping);

	/* The journal; its parent directory is ours to create (root, 0755). */
	if (strcmp(JOURNAL_DIR, NTFSMAC_JOURNAL_DEFAULT_DIR) == 0 && mkdir(JOURNAL_PARENT, 0755) != 0 &&
	    errno != EEXIST) {
		fprintf(stderr, "ntfsmacd: cannot create %s: %s\n", JOURNAL_PARENT, strerror(errno));
		return 1;
	}
	/*
	 * One daemon per machine (T-M7-35), decided by a lock and before the journal is opened: a
	 * second daemon must not touch the journal, the reconciliation, the socket or Disk
	 * Arbitration of the first. Any failure to take the lock stops the start (fail closed).
	 */
	{
		char lock_path[1024];
		ntfsmac_dmn_status ls = NTFSMAC_DMN_E_INVAL;

		if (ntfsmac_instance_lock_path(JOURNAL_DIR, lock_path, sizeof lock_path))
			ls = ntfsmac_instance_lock(lock_path, &g_instance_fd);
		if (ls == NTFSMAC_DMN_E_BUSY) {
			fputs("ntfsmacd: another ntfsmacd is running\n", stderr);
			return 1;
		}
		if (ls != NTFSMAC_DMN_OK) {
			fprintf(stderr, "ntfsmacd: another ntfsmacd is running or cannot be ruled out: the "
					"lock next to %s cannot be taken (%s, %s)\n",
				JOURNAL_DIR, ntfsmac_dmn_status_name(ls),
				ls == NTFSMAC_DMN_E_IO ? strerror(errno)
				: ls == NTFSMAC_DMN_E_DENIED ? "not a regular file of root with one link"
							     : "bad path");
			return 1;
		}
	}
	js = ntfsmac_journal_open(JOURNAL_DIR, &g_journal);
	if (js != NTFSMAC_JOURNAL_OK) {
		fprintf(stderr, "ntfsmacd: cannot open the journal %s (status %d)\n", JOURNAL_DIR, (int)js);
		return 1;
	}

	/*
	 * The automount mode (section 3.6, owner decision 2026-12-02): the argument wins; else the
	 * root-only file, which no upgrade replaces; no file is `auto`; a file that is not valid is
	 * `ro` with a warning.
	 */
	{
		ntfsmac_cfg_status cst = NTFSMAC_CFG_ABSENT;
		ntfsmac_cfg_source src;
		const char *why = NULL;
		bool file_ro = false;

		if (!g_opt.automount_given) {
			cst = ntfsmac_cfg_automount_read(NTFSMAC_CFG_AUTOMOUNT_FILE, 0, &file_ro, &why);
			if (cst == NTFSMAC_CFG_INVALID)
				NTFSMAC_LOGW("the automount mode file %s is not valid (%s; it must be a "
					     "regular file owned by root, not writable by group or others, "
					     "that holds ro or auto): automount mode ro",
					     NTFSMAC_CFG_AUTOMOUNT_FILE, why != NULL ? why : "unknown");
		}
		g_opt.automount_ro = ntfsmac_cfg_automount_pick(g_opt.automount_given, g_opt.automount_ro,
								cst, file_ro, &src);
		NTFSMAC_LOGI("automount mode %s (source %s, %s)", g_opt.automount_ro ? "ro" : "auto",
			     ntfsmac_cfg_source_name(src),
			     src == NTFSMAC_CFG_FROM_ARGUMENT ? "--automount-mode= on the command line"
							      : NTFSMAC_CFG_AUTOMOUNT_FILE);
	}

	memset(&g_scfg, 0, sizeof g_scfg);
	g_scfg.automount_ro = g_opt.automount_ro;
	g_scfg.evidence_rule_enabled = false; /* section 3.5 rule 2: off until U12 is resolved */
#if defined(NTFSMAC_TEST_SEAMS)
	g_scfg.marker_disabled = g_opt.marker_disabled;
#endif

	g_journal_q = dispatch_queue_create("org.ntfs-macos.journal", DISPATCH_QUEUE_SERIAL);
	g_da_ready = dispatch_semaphore_create(0);
	if (g_journal_q == NULL || g_da_ready == NULL)
		return 1;

	/* Restart reconciliation, before anything new can attach (section 7). */
	{
		ntfsmac_reconcile_out rout;
		ntfsmac_reconcile_opts ropts;

		memset(&ropts, 0, sizeof ropts);
		ropts.boot = g_boot = boot_time();
		st = ntfsmac_reconcile_run_live(g_journal, &ropts, reconcile_cb, NULL, &rout);
		if (st != NTFSMAC_DMN_OK)
			NTFSMAC_LOGW("restart reconciliation: %s", ntfsmac_dmn_status_name(st));
		/* T-M7-43: a worker of the earlier daemon may still mount: one more look later. */
		if (st == NTFSMAC_DMN_OK && rout.late > 0) {
			NTFSMAC_LOGI("restart reconciliation: %zu entr%s may still get a mount; second look in %u s",
				     rout.late, rout.late == 1 ? "y" : "ies", RECONCILE_AGAIN_S);
			dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)RECONCILE_AGAIN_S * NSEC_PER_SEC),
					 g_journal_q, NULL, reconcile_again);
		}
		/* T-M7-145: and a mount that is out of the table now can come back, without a worker. */
		if (st == NTFSMAC_DMN_OK && rout.back > 0) {
			NTFSMAC_LOGI("restart reconciliation: %zu entr%s with a mount that can come back; a look for it in %u s",
				     rout.back, rout.back == 1 ? "y" : "ies", NTFSMAC_MW_BACK_S);
			back_look_plan();
		}
	}
	/* Owner decision 2026-11-26 (#9): such a mount stays; doctor and status show it, and the
	 * user is told once. */
	if (ntfsmac_reconcile_left_mounted() > 0)
		dispatch_async_f(dispatch_get_global_queue(QOS_CLASS_UTILITY, 0), NULL,
				 notify_left_mounted);

	/*
	 * The session facts. Their describe() goes through da_hold() (T-M7-28); the object is set in
	 * g_da_guard below, before the first callback.
	 */
	ntfsmac_session_sys_real_init(&g_real);
	g_real.describe = da_describe_sys;
	ntfsmac_priv_sys_real_init(&g_priv_real, &g_real, priv_volume_cb, session_live_cb, NULL);
	g_priv_real.volmark_held = priv_volmark_held_cb;
	g_priv_real.known_codes = priv_known_codes_cb;
	g_priv.sys = &g_priv_real.sys;
	g_priv.journal = g_journal;
	if (!passive_mode_allows(false, false))
		NTFSMAC_LOGW("another NTFS driver is installed: passive mode");

	senv = ntfsmac_ctl_default_env_socket();
	senv.instance_lock_held = true; /* taken above, before the journal */
	st = ntfsmac_ctl_start_env(SOCKET_PATH, &g_ops, NULL, &senv, &g_ctl);
	if (st != NTFSMAC_DMN_OK) {
		fprintf(stderr, "ntfsmacd: cannot start the control socket %s: %s\n", SOCKET_PATH,
			ntfsmac_dmn_status_name(st));
		return 1;
	}

	/* The privileged door. env.authz comes from the build's default only (ADR-019, check 4). */
	xenv = ntfsmac_ctl_default_env_xpc();
	xenv.authz = ntfsmac_ctl_default_authz();
	NTFSMAC_LOGI("check 4 of ADR-019: %s", ntfsmac_ctl_authz_name(xenv.authz));
	st = ntfsmac_xpc_start(NTFSMAC_CTL_XPC_SERVICE, &g_ops, NULL, &xenv, &g_xpc);
	if (st != NTFSMAC_DMN_OK)
		NTFSMAC_LOGE("the privileged XPC service %s did not start (%s): journal-clear and repair "
			     "are unavailable (is %s installed?)",
			     NTFSMAC_CTL_XPC_SERVICE, ntfsmac_dmn_status_name(st), NTFSMAC_CTL_REQUIREMENT_FILE);

	mw_start();
	console_watch_start();

	/* Disk Arbitration last: from here on disks are handled. */
	memset(&cb, 0, sizeof cb);
	cb.disk_appeared = cb_disk_appeared;
	cb.disk_disappeared = cb_disk_disappeared;
	cb.disk_mounted = cb_disk_mounted;
	cb.disk_unmounted = cb_disk_unmounted;
	cb.fuse_volume_gone = cb_fuse_volume_gone;
	cb.fuse_volume_mounted = cb_fuse_volume_mounted;
	cb.fuse_unmount_asked = cb_fuse_unmount_asked;
	{
		ntfsmac_da *da = NULL;

		st = ntfsmac_da_start(&cb, NULL, &da);
		if (st != NTFSMAC_DMN_OK) {
			fprintf(stderr, "ntfsmacd: Disk Arbitration did not start: %s\n", ntfsmac_dmn_status_name(st));
			return 1;
		}
		ntfsmac_da_guard_set(&g_da_guard, da); /* the one set: it does not change (T-M7-28) */
	}
	dispatch_semaphore_signal(g_da_ready);

	signal(SIGTERM, SIG_IGN);
	signal(SIGINT, SIG_IGN);
	sig_term = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGTERM, 0, dispatch_get_main_queue());
	sig_int = dispatch_source_create(DISPATCH_SOURCE_TYPE_SIGNAL, SIGINT, 0, dispatch_get_main_queue());
	dispatch_source_set_event_handler_f(sig_term, on_term);
	dispatch_source_set_event_handler_f(sig_int, on_term);
	dispatch_resume(sig_term);
	dispatch_resume(sig_int);

	NTFSMAC_LOGI("ntfsmacd: started");
	dispatch_main();
	return 0;
}
