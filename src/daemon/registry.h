/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_REGISTRY_H
#define NTFSMAC_DAEMON_REGISTRY_H

/*
 * The registry of the volumes: one record for each BSD name, and the lock of the records (registry.c, T-M7-91). It
 * needs no Disk Arbitration and no worker, so a host test uses the real one. macOS only (each record has a dispatch
 * queue). The names are those that main.c always used for them.
 *
 * g_mu is never held across a slow call, a queue hop or a system call that can block. A function whose name ends in
 * `_locked`, and session_forget(), needs g_mu held by the caller; every other one takes it itself.
 */

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

#include "eject.h"
#include "internal.h"
#include "report.h"
#include "sanitize.h"
#include "unreaped.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MAX_VOLS 64u

typedef struct vol vol;

/*
 * The disk that a `mount` or an `unmount` request named by its serial number (T-M7-174). `gone_seq` is that of the
 * record when the request came: it changes when disk_gone_run() has handled that the disk went. From then on a disk
 * with the name is another one for the request, also when it has the same serial number (a clone). A clone that takes
 * the name before that is not noticed here.
 */
typedef struct vol_ask {
	bool set; /* false: the request named no disk, and each one is right */
	uint64_t serial;
	uint64_t gone_seq;
} vol_ask;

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
	unsigned mount_rq_changed;            /* (m) the id of the last request whose attach ended because
					       * the disk was not the one it named (T-M7-174) */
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
	vol_ask console_disk;                 /* (m) and for which disk */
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

extern pthread_mutex_t g_mu;
extern vol *g_vols; /* (m) the list of the records */

static inline void copy_str(char *dst, size_t cap, const char *src)
{
	snprintf(dst, cap, "%s", src != NULL ? src : "");
}

/* The record of a BSD name, NULL when there is none. */
vol *vol_find_locked(const char *bsd);
vol *vol_find(const char *bsd);
/* The record for a disk that appeared, held; NULL when there is no place for one. See registry.c. */
vol *vol_get_or_create(const char *bsd);
vol *vol_hold(const char *bsd);
void vol_release(vol *v);

/*
 * The disk that a request names; `serial` NULL: it names none. And: is the disk of the record that one now? Only when
 * it is there, its last check read a serial number and the number is the same. Ask under the same g_mu, or on the
 * volume's queue, as what depends on the answer: a disk goes and appears only on that queue.
 */
vol_ask vol_ask_locked(const vol *v, const uint64_t *serial);
bool vol_is_asked_locked(const vol *v, const vol_ask *a);
/* What became of the attach of the `mount` request `id`, which named `a`. */
ntfsmac_mount_rq_state vol_mount_rq_locked(const vol *v, unsigned id, const vol_ask *a);

/* An event of the state machine: the record part, the log part, and both. `token` NULL: the one of the reason. */
ntfsmac_vol_result sm_apply_locked(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode, ntfsmac_vol_reason reason,
				   const char *token, ntfsmac_vol_state *before_out);
ntfsmac_dmn_status sm_applied(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_state before, ntfsmac_vol_result r);
ntfsmac_dmn_status sm_apply(vol *v, ntfsmac_vol_event ev, ntfsmac_vol_mode mode, ntfsmac_vol_reason reason,
			    const char *token);
void sm_refail(vol *v, ntfsmac_vol_reason reason, const char *why);
ntfsmac_vol_state vol_state(vol *v);

void session_forget(vol *v);

/* What Disk Arbitration said of a disk that appeared. */
typedef struct appeared_arg {
	vol *v;
	char volume_kind[NTFSMAC_DISK_KIND_SIZE]; /* DAVolumeKind (T-M7-11), as ntfsmac_disk_info */
	bool has_volume_path;
	bool dissent;
	uint64_t size_bytes;
} appeared_arg;

bool vol_appeared(vol *v, const appeared_arg *ap);
void vol_gone_forget(vol *v);

/* A copy of what `list` and `status` show of a record. The report points into the view. */
typedef struct vol_view {
	char bsd[32];
	char label[NTFSMAC_LABEL_PART_SIZE];
	char mountpoint[128];
	char reason[32];
	const char *state;
	const char *mount;
} vol_view;

void vol_view_locked(const vol *v, vol_view *o);
void vol_view_report(const vol_view *o, ntfsmac_report_vol *r);

#ifdef __cplusplus
}
#endif

#endif /* __APPLE__ */

#endif /* NTFSMAC_DAEMON_REGISTRY_H */
