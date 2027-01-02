/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_INTERNAL_H
#define NTFSMAC_DAEMON_INTERNAL_H

/*
 * Internal interfaces of the daemon `ntfsmacd` (T-M4-00).
 *
 * Source of truth: docs/ARCHITECTURE.md section 3 (components), section 3.4
 * (control protocol), section 4.1 and 4.5 (data flows), section 5 (the volume
 * state machine), section 7 (session channel).
 *
 * Rules:
 *  - volume.c is pure C: no Disk Arbitration, no CoreFoundation, no I/O.
 *    It builds and is tested on the macOS host and on Linux.
 *  - macOS-only APIs stay behind the interfaces below. Only da.c (T-M4-02)
 *    and main.c (T-M4-08) may include DiskArbitration or CoreFoundation
 *    headers. Everything else here is plain POSIX.
 *  - Every function that is not implemented yet returns
 *    NTFSMAC_DMN_E_NOTIMPL. A later task replaces the stub in its own file
 *    and does not change a signature without a coordinator-scheduled edit of
 *    this header.
 *  - Disk-derived strings (label, probe text) never appear in these
 *    interfaces unless they have passed the sanitiser of ADR-016.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "ntfsmac/ctl_proto.h"
#include "ntfsmac/journal.h"
#include "ntfsmac/policy.h"
#include "ntfsmac/probe.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* Common status                                                       */
/* ------------------------------------------------------------------ */

typedef enum ntfsmac_dmn_status {
	NTFSMAC_DMN_OK = 0,
	NTFSMAC_DMN_E_NOTIMPL,  /* stub: the owning task has not run yet */
	NTFSMAC_DMN_E_INVAL,    /* bad argument */
	NTFSMAC_DMN_E_STATE,    /* the volume is in a state that refuses the call */
	NTFSMAC_DMN_E_BUSY,     /* a retry later may work (unmount with open files) */
	NTFSMAC_DMN_E_IO,       /* system call failed; errno in the caller's out field */
	NTFSMAC_DMN_E_TIMEOUT,  /* a deadline of section 4.1 passed */
	NTFSMAC_DMN_E_DENIED,   /* refused by a gate, a peer check or the policy */
	NTFSMAC_DMN_E_RANGE     /* larger than a bound of the daemon (a mount table over its rows) */
} ntfsmac_dmn_status;

/* Fixed name of the status, for logs. Never NULL. */
const char *ntfsmac_dmn_status_name(ntfsmac_dmn_status s);
/* The word of the status in the member `status` of a failed reply (NTFSMAC_CTL_STATUS_LIST). Never NULL. */
const char *ntfsmac_dmn_status_word(ntfsmac_dmn_status s);

/* ------------------------------------------------------------------ */
/* Volume state machine (volume.c; section 5)                          */
/* ------------------------------------------------------------------ */

/*
 * States of one volume, keyed by BSD name, owned by that volume's serial
 * queue. `Mounted` has a mode (rw or ro) kept in the volume record, not as
 * two states.
 */
typedef enum ntfsmac_vol_state {
	NTFSMAC_VOL_APPEARED = 0, /* disk seen, nothing done; also: unmounted, disk still there */
	NTFSMAC_VOL_PROBING,      /* descriptor A open, probe running (section 4.1 step 4) */
	NTFSMAC_VOL_DECIDING,     /* verdict in hand; policy and binding (steps 5 and 6) */
	NTFSMAC_VOL_MOUNTING,     /* mount point, volmark, worker spawn, mount wait (steps 7, 8) */
	NTFSMAC_VOL_MOUNTED,      /* mounted rw or ro (step 9) */
	NTFSMAC_VOL_UNMOUNTING,   /* unmount, worker exit, session end, cleanup (section 4.5) */
	NTFSMAC_VOL_GONE,         /* the disk is gone and cleanup is done; terminal */
	NTFSMAC_VOL_FAILED,       /* refused or failed; `mount` may try again */
	NTFSMAC_VOL_STATE_COUNT_
} ntfsmac_vol_state;

/* Events that drive the machine. Each names the fact that happened. */
typedef enum ntfsmac_vol_event {
	NTFSMAC_VEV_START = 0,   /* disk approved for handling or a `mount` request */
	NTFSMAC_VEV_PROBE_DONE,  /* probe finished (a timeout or crash is verdict unknown) */
	NTFSMAC_VEV_PROBE_FAILED,/* probe could not run: open failed, spawn failed */
	NTFSMAC_VEV_DECIDED,     /* policy gave rw or ro and the binding holds */
	NTFSMAC_VEV_REFUSED,     /* policy gave refuse, or the binding or setup failed */
	NTFSMAC_VEV_MOUNTED,     /* mount seen in getfsstat, flags compared with the decision */
	NTFSMAC_VEV_MOUNT_FAILED,/* spawn, wait deadline, mode mismatch (ro decision, rw mount) */
	NTFSMAC_VEV_UNMOUNT,     /* eject, `unmount` request, worker exit, outside unmount */
	NTFSMAC_VEV_UNMOUNT_BUSY,/* plain unmount kept failing with EBUSY; volume stays mounted */
	NTFSMAC_VEV_UNMOUNTED,   /* cleanup finished (mount gone, worker gone, journal handled) */
	NTFSMAC_VEV_UNMOUNT_FAILED, /* the mount could not be removed even with the forced path */
	NTFSMAC_VEV_DISK_GONE,   /* Disk Arbitration reported the disk disappeared */
	NTFSMAC_VEV_COUNT_
} ntfsmac_vol_event;

/* Why a volume is in `Failed`. Mapped to user text by the daemon and CLI. */
typedef enum ntfsmac_vol_reason {
	NTFSMAC_VREASON_NONE = 0,
	NTFSMAC_VREASON_PROBE_FAILED,   /* section 4.1 step 4 */
	NTFSMAC_VREASON_POLICY_REFUSED, /* section 3.2 `refuse` */
	NTFSMAC_VREASON_BINDING,        /* ADR-020 check failed, no ro fallback possible */
	NTFSMAC_VREASON_MOUNT_POINT,    /* all leaf names taken or mkdirat failed */
	NTFSMAC_VREASON_ARGV_REJECTED,  /* `argv_check()` refused the vector (section 3.3) */
	NTFSMAC_VREASON_SPAWN,          /* worker or volmark did not start */
	NTFSMAC_VREASON_MOUNT_TIMEOUT,  /* the 30 s wait of step 8 */
	NTFSMAC_VREASON_MODE_MISMATCH,  /* ro decision, writable mount (step 8) */
	NTFSMAC_VREASON_UNMOUNT,        /* unmount failed (section 4.5) */
	NTFSMAC_VREASON_STRAY_MOUNT,    /* the worker mounted another file system (T-M4-08, H1) */
	NTFSMAC_VREASON_NOT_NTFS,       /* the probe or Disk Arbitration says another file system;
	                                 * no `mount` until the disk appears again (T-M7-11) */
	NTFSMAC_VREASON_MACFUSE,        /* the pre-flight found macFUSE missing, too old or its extension
	                                 * not approved: no session, the disk is left to the system (T-M7-21) */
	NTFSMAC_VREASON_NO_CONSOLE_USER, /* no user at the console, so no worker can run: the disk is left
	                                  * to the system until a user logs in (T-M7-23) */
	NTFSMAC_VREASON_PASSIVE_MODE,   /* a volume that waited for a user: at login another NTFS driver
	                                 * is installed (passive mode), so no attach follows (T-M7-23) */
	NTFSMAC_VREASON_STOPPING,       /* the daemon was stopping (SIGTERM): the attach ended before its
	                                 * session; the next start attaches the disk again (T-M7-28) */
	NTFSMAC_VREASON_MOUNTS_UNCHECKED, /* the mount table could not be judged, so the worker was stopped as
	                                   * for a stray mount; none was found (T-M7-89) */
	NTFSMAC_VREASON_DISK_ACCESS,    /* macOS refused the daemon the disk (EPERM): it needs Full Disk
	                                 * Access (T-M7-162) */
	NTFSMAC_VREASON_COUNT_
} ntfsmac_vol_reason;

/* Mode of the current or planned mount. */
typedef enum ntfsmac_vol_mode {
	NTFSMAC_VMODE_NONE = 0,
	NTFSMAC_VMODE_RO,
	NTFSMAC_VMODE_RW
} ntfsmac_vol_mode;

/*
 * The machine's own record of one volume. It holds no pointer and no string:
 * the daemon keeps the rest (BSD name, descriptors, session) beside it.
 * Not thread-safe: one volume record belongs to one serial queue.
 */
typedef struct ntfsmac_volume {
	ntfsmac_vol_state state;
	ntfsmac_vol_mode planned_mode; /* set by DECIDED; NONE before it */
	ntfsmac_vol_mode mode;         /* set by MOUNTED; kept in Unmounting; NONE otherwise */
	ntfsmac_vol_reason reason;     /* meaningful in Failed, NONE otherwise */
	bool disk_present;             /* false after DISK_GONE */
} ntfsmac_volume;

/*
 * Arguments of an event. Only the fields named in the comments are read.
 * Pass NULL for an event that takes none.
 */
typedef struct ntfsmac_vol_event_arg {
	ntfsmac_vol_mode mode;     /* DECIDED: planned mode (RO or RW). MOUNTED: the
				    * mode the mount really has (from MNT_RDONLY). */
	ntfsmac_vol_reason reason; /* PROBE_FAILED, REFUSED, MOUNT_FAILED,
				    * UNMOUNT_FAILED: why. NONE is replaced by the
				    * default reason of the event. */
} ntfsmac_vol_event_arg;

typedef enum ntfsmac_vol_result {
	NTFSMAC_VRES_OK = 0,
	NTFSMAC_VRES_INVALID_TRANSITION, /* event not allowed in this state; record unchanged */
	NTFSMAC_VRES_BAD_ARG,            /* NULL record, event or state out of range, missing or
					  * wrong mode or reason; record unchanged */
	NTFSMAC_VRES_MODE_MISMATCH       /* MOUNTED with a writable mount for a ro decision;
					  * the caller reports MOUNT_FAILED instead; record unchanged */
} ntfsmac_vol_result;

/* Fresh record: Appeared, disk present, no mode, no reason. */
void ntfsmac_volume_init(ntfsmac_volume *v);

/*
 * The transition table. Returns the next state for `event` in `state` when
 * the disk is (`disk_present` true) or is not present, or
 * NTFSMAC_VOL_STATE_COUNT_ if the event is not allowed there. Pure.
 */
ntfsmac_vol_state ntfsmac_vol_next_state(ntfsmac_vol_state state,
					 ntfsmac_vol_event event,
					 bool disk_present);

/* Apply one event. On anything but NTFSMAC_VRES_OK the record is unchanged. */
ntfsmac_vol_result ntfsmac_volume_apply(ntfsmac_volume *v,
					ntfsmac_vol_event event,
					const ntfsmac_vol_event_arg *arg);

/*
 * True if a `mount` request is accepted now: state Appeared or Failed (section 5), except Failed
 * with reason NOT_NTFS, which is final for this appearance of the disk (T-M7-11).
 */
bool ntfsmac_volume_accepts_mount(const ntfsmac_volume *v);
/*
 * Why `mount` is refused: NULL if it is accepted, else "unmount_running" (state Unmounting: an
 * unmount of this volume is still running, T-M7-60), "not_ntfs" or "wrong_state".
 */
const char *ntfsmac_volume_mount_refusal(const ntfsmac_volume *v);
/*
 * The reason that `list` and `status` show in place of the record's own (a read-only reason, for
 * example): in Unmounting "unmount_running", so that the CLI tells the user not to unplug the disk
 * (T-M7-60); NULL in every other state.
 */
const char *ntfsmac_volume_shown_reason(const ntfsmac_volume *v);
/* False for a disk that is none of our business (Failed, NOT_NTFS): `list` leaves it out. */
bool ntfsmac_volume_listed(const ntfsmac_volume *v);
/*
 * True if the volume waits for a user at the console (T-M7-23): state Failed with reason
 * NO_CONSOLE_USER while the disk is present. Only such a volume gets the automatic attach again
 * when a user logs in; no other Failed reason does. Pure.
 */
bool ntfsmac_volume_retry_on_console(const ntfsmac_volume *v);

/*
 * What the attach that ended NO_CONSOLE_USER was asked (T-M7-23): a `mount` request (`manual`, with
 * or without `--ro`) or the automatic attach of an appearance. The daemon keeps it on the volume
 * until the next attach of the volume replaces it.
 */
typedef struct ntfsmac_console_ask {
	bool manual;     /* a `mount` request; false: the automatic attach */
	bool request_ro; /* `mount --ro` */
} ntfsmac_console_ask;

typedef enum ntfsmac_console_plan {
	NTFSMAC_CPLAN_NONE = 0, /* the volume does not wait (any more): nothing */
	NTFSMAC_CPLAN_ATTACH,   /* attach as `*automatic` and `*request_ro` say */
	NTFSMAC_CPLAN_PASSIVE   /* passive mode refuses that kind of attach now: reason PASSIVE_MODE */
} ntfsmac_console_plan;

/*
 * The attach of a volume that waited for a user, once a user is at the console. `passive_ok` is
 * the caller's answer of passive mode for the kind of attach that was asked (the automatic one,
 * or a `mount` request). The attach repeats what was asked: a request stays a request (not
 * automatic) with its `--ro`; the automatic attach stays automatic and carries no `--ro` (the
 * automount mode applies). A NULL `asked` counts as the automatic attach. Pure.
 */
ntfsmac_console_plan ntfsmac_console_retry_plan(const ntfsmac_volume *v,
						const ntfsmac_console_ask *asked, bool passive_ok,
						bool *automatic, bool *request_ro);

/*
 * The end of an attach at login that does not attach, or NONE to attach. PASSIVE: reason
 * PASSIVE_MODE. An automatic attach needs our dissent, as at an appearance (cb_disk_appeared):
 * without it (`dissent_held` false) there is no attach and the reason is PROBE_FAILED, which
 * promises nothing and still takes `mount`. A `mount` request keeps its own rules (it goes on
 * without the dissent, as op_mount_held does). Pure.
 */
ntfsmac_vol_reason ntfsmac_console_retry_end(ntfsmac_console_plan plan, bool automatic,
					     bool dissent_held);

/*
 * Failed to Failed with another reason in one step: START then PROBE_FAILED(`reason`) on a copy,
 * kept only if both are accepted, so nobody sees the Probing in between (T-M7-23). For a volume
 * in Failed (or Appeared) with the disk present; anything else is refused and `v` is unchanged.
 */
ntfsmac_vol_result ntfsmac_volume_refail(ntfsmac_volume *v, ntfsmac_vol_reason reason);

/*
 * M7-D03: does this daemon use the volume, as the gates of `repair` and `journal_clear` must see it?
 * Yes while it is Mounting, Mounted or Unmounting, and, whatever the state, while the record has a
 * begun session: `session` is that session's mode, NONE without one. The session begins on the
 * journal queue before the attach applies DECIDED, and a failed start applies Failed before its
 * session has ended and its worker is gone. `*rw`: it is, or is going to be, read/write. Pure.
 */
void ntfsmac_volume_in_use(const ntfsmac_volume *v, ntfsmac_vol_mode session, bool *in_use, bool *rw);
/*
 * Is the journal session `asked` the one of a record whose session id is `own` (0: none)? The id is
 * there from the begin of the session to its end, so the state does not matter. Pure.
 */
bool ntfsmac_volume_session_live(uint64_t own, uint64_t asked);

/*
 * Reuse of volume records (T-M7-15). The daemon keeps one record per BSD name, in a table of
 * fixed size, and never frees one (queued blocks and control requests hold plain pointers). When
 * the table is full, a new BSD name may take over a record in place, if the record is Gone and
 * nothing can still act on it: no live worker, and nothing pending (an appearance queued for it, a
 * stray-mount action queued, a control request that holds the pointer). Of those, a record whose
 * last probe found no NTFS volume goes first, then the one that went Gone first.
 */
typedef struct ntfsmac_vol_slot {
	ntfsmac_vol_state state;
	bool worker_live;   /* a worker process is running */
	bool pending;       /* something queued or a request holds the record */
	bool not_ntfs;      /* the last probe found no NTFS volume */
	uint64_t gone_seq;  /* when it went Gone, as a counter: smaller is older */
} ntfsmac_vol_slot;

/* Index of the record a new name may take, or -1 if none may be reused. Pure. */
long ntfsmac_vol_reuse_pick(const ntfsmac_vol_slot *slots, size_t n);

const char *ntfsmac_vol_state_name(ntfsmac_vol_state s);
const char *ntfsmac_vol_event_name(ntfsmac_vol_event e);
const char *ntfsmac_vol_result_name(ntfsmac_vol_result r);

/* ------------------------------------------------------------------ */
/* What a volume record knows of the disk there now (volrec.c, T-M7-16) */
/* ------------------------------------------------------------------ */

/*
 * The part of a volume record that describes one disk, not the BSD name: a disk that appears
 * under a name the daemon has seen before is another disk, so ntfsmac_volrec_reset() runs for
 * every appearance (and when the disk goes) and nothing of the earlier disk survives the reuse
 * of the name. The verdict is stored at one place only, after a probe of this disk gave one.
 * The caller locks (registry.h: g_mu).
 */
/* Size of a DAVolumeKind as the daemon keeps it, NUL included (da_filter.h normalises it). */
#define NTFSMAC_DISK_KIND_SIZE 64

/*
 * Size of a DAMediaPath as the daemon keeps it, NUL included: io_string_t (da.c checks it). A
 * hot-attached image gives 147 bytes for the whole disk and 182 for a GPT slice (T-M7-29,
 * tests/results/evidence/t-m7-29); "" means "no path" and the binding takes it as no answer.
 */
#define NTFSMAC_DISK_MEDIA_PATH_SIZE 512

typedef struct ntfsmac_volrec {
	ntfsmac_probe_verdict *verdict; /* the last probe of this disk; NULL: no verdict yet */
	/*
	 * T-M7-81: the reason codes that the probes of this disk have given, for the repairs
	 * (ntfsmac_policy_earlier_finding()). A stored verdict replaces them, but one with
	 * NAMES_TIMED_OUT only adds: its walk did not come to what an earlier one found. The probes
	 * of the privileged requests only add as well.
	 */
	uint32_t codes;
	char kind[NTFSMAC_DISK_KIND_SIZE]; /* DAVolumeKind as ntfsmac_disk_info.volume_kind */
	bool we_unmounted;              /* this daemon removed another driver's mount of it */
} ntfsmac_volrec;

/* Forget everything about the disk: no verdict. The record stays usable. */
void ntfsmac_volrec_reset(ntfsmac_volrec *r);
/* Keep a copy of `pv`, the verdict of a probe of this disk. E_IO: no memory (no verdict kept). */
ntfsmac_dmn_status ntfsmac_volrec_set_verdict(ntfsmac_volrec *r, const ntfsmac_probe_verdict *pv);
/* Add the codes of a probe whose verdict is not stored (T-M7-81), and get all that are known. */
uint32_t ntfsmac_volrec_add_codes(ntfsmac_volrec *r, uint32_t codes);
/* The stored verdict, or NULL when this disk has none yet (never a zeroed verdict). */
const ntfsmac_probe_verdict *ntfsmac_volrec_verdict(const ntfsmac_volrec *r);
/* Note the DAVolumeKind of the disk (from Disk Arbitration; "" or NULL: none). A kind that does
 * not fit is kept as "?" (unreadable, so never taken for "no kind"). */
void ntfsmac_volrec_set_kind(ntfsmac_volrec *r, const char *kind);
/*
 * T-M7-27: what the record keeps of its mount point after a teardown or a failed start: true (keep
 * the mount point, the directory's identity and the mount's f_fsid) while the mount is still
 * present, false (remove the directory, forget the mount point) once it is gone. A kept mount
 * point is the volume's own to the stray-mount rule, so a mount that outlived the teardown never
 * stops the user's other volumes. The teardown (section 4.5 step 7) and the end of a failed start
 * both use it. Pure.
 */
bool ntfsmac_volrec_keep_mount(bool still_mounted);
/*
 * T-M7-67: a look at the mount table for the volume's mount is 1 (listed), 0 (not listed) or -1
 * (the table could not be read). Where the answer decides about safety (the teardown, the end of a
 * failed start, the clean-up of a kept mount point, the end of an unmount call that did not answer
 * OK), -1 counts as "may still be mounted": a mount that is forgotten while it is there becomes
 * stray at the next good read and stops the user's other volumes. True unless `seen` is 0. Pure.
 */
bool ntfsmac_volrec_may_be_mounted(int seen);
/*
 * T-M7-67: what the record keeps after a look (`seen`) and, when that look did not say "gone", a
 * forced unmount with its verify-after looks, the last of which is `after` (ignored when `seen` is
 * 0). True (keep the mount point, ntfsmac_volrec_keep_mount()) unless one of the looks read the
 * table and did not find the mount. Pure.
 */
bool ntfsmac_volrec_keep_after_look(int seen, int after);

/*
 * T-M7-138: is a FUSE mount that is listed at a kept mount point (its f_fsid is `id`) this volume's own?
 * While its mount never left the table (`left_table` false), any one at the path is, as T-M7-27 has it. macOS
 * does not list a mount while its unmount runs, and lists it again when that unmount ends without success, so
 * a mount that left the table can come back. By then another volume of the same name can be mounted at the
 * path. So the mount must have the recorded f_fsid (`own`, when `has_id`), and, as those values are used
 * again, `other_live` must be false: no other volume is mounted, or being mounted, at the path.
 */
bool ntfsmac_volrec_own_mount(bool left_table, bool has_id, uint64_t own, uint64_t id, bool other_live);

/* ------------------------------------------------------------------ */
/* Another driver's mount at attach time (claim.c, T-M7-11)            */
/* ------------------------------------------------------------------ */

/*
 * Step 3 of section 4.1 decides from Disk Arbitration alone, because no probe can run yet: while
 * a driver has the disk mounted even a root O_RDONLY open of /dev/diskN fails with EBUSY (U18,
 * ADR-003), so the probe cannot come first. DAVolumeKind is set from the first appearance, mounted
 * or not (U18), and it is what decides whether a mount may be removed.
 */
typedef enum ntfsmac_kind_class {
	NTFSMAC_KIND_UNKNOWN = 0, /* no DAVolumeKind at all ("" or NULL) */
	NTFSMAC_KIND_NTFS,        /* "ntfs": Apple's driver (U18) */
	NTFSMAC_KIND_OTHER_NTFS,  /* another NTFS driver's kind: "ntfs" anywhere in it, any case
				   * (Paragon's ufsd_NTFS, a dotted FSKit kind, ...) */
	NTFSMAC_KIND_OTHER,       /* a kind that is there but could not be read ("?"): left alone */
	NTFSMAC_KIND_NOT_NTFS     /* any other file system: exfat, msdos, hfs, apfs, ... */
} ntfsmac_kind_class;

ntfsmac_kind_class ntfsmac_kind_classify(const char *kind);

/* The Disk Arbitration calls of the claim, behind a seam (main.c: g_da; tests: a fake). */
typedef struct ntfsmac_claim_ops {
	void *ctx;
	/* DADiskUnmount of another driver's mount; OK, or E_STATE when nothing was mounted */
	ntfsmac_dmn_status (*unmount)(void *ctx, const char *bsd);
	/* ntfsmac_da_release(): drop the dissent; `mount_again`: ask the system to mount the disk */
	ntfsmac_dmn_status (*release)(void *ctx, const char *bsd, bool mount_again);
} ntfsmac_claim_ops;

typedef enum ntfsmac_claim_result {
	NTFSMAC_CLAIM_FREE = 0,       /* no other mount now: the probe may open the device */
	NTFSMAC_CLAIM_NOT_NTFS,       /* Disk Arbitration knows another file system: left alone */
	NTFSMAC_CLAIM_OTHER_DRIVER,   /* another NTFS driver has it mounted: left alone */
	NTFSMAC_CLAIM_UNMOUNT_FAILED  /* Apple's mount (or one of unknown kind) stays */
} ntfsmac_claim_result;

/*
 * Before the probe. `mounted`: some driver has the disk mounted (DAVolumePath); `kind`: its
 * DAVolumeKind. A disk of a kind that is known and not NTFS is never unmounted and never probed;
 * a mount of another NTFS driver, or of a kind that could not be read, is never removed; Apple's
 * mount, or one of a disk without any kind, is removed with ops->unmount. *we_unmounted is set to
 * true only when that unmount succeeded.
 */
ntfsmac_claim_result ntfsmac_claim_take(const ntfsmac_claim_ops *ops, const char *bsd, bool mounted,
					const char *kind, bool *we_unmounted);

/*
 * At every end of the attach flow, with the state it ended in: Mounting, Mounted or Unmounting
 * keep the dissent (our own volume). Every other state releases it, and asks the system to mount
 * the disk again when `we_unmounted` (the daemon removed another driver's mount and did not mount
 * the volume itself) -- but only when `device_free`: after a worker was started, the clean-up must
 * have shown that no mount of ours is left and no process holds the device. Otherwise the dissent
 * stays and nothing is mounted, so that Apple's driver cannot mount a device that a worker of
 * ours may still write (section 4.1 step 3, ADR-003). True when the dissent was released.
 */
bool ntfsmac_claim_finish(const ntfsmac_claim_ops *ops, const char *bsd, ntfsmac_vol_state end,
			  bool we_unmounted, bool device_free);

/*
 * What the volume record keeps of an attach end that kept the claim only because the device was
 * not proven free (T-M7-33): `busy` (a later re-check of the device may release it) and
 * `we_unmounted` (the daemon had removed another driver's mount, so the release must still ask the
 * system to mount the disk again, though the attach that removed it is over).
 */
typedef struct ntfsmac_claim_keep {
	bool busy;
	bool we_unmounted;
} ntfsmac_claim_keep;

/*
 * ntfsmac_claim_finish() at an attach end, or at the re-check that may release a kept claim, with
 * the record's `keep`: the removed mount is asked for again if this attach removed it
 * (`we_unmounted`) or a kept end did. Afterwards `keep` describes this end: kept only when the
 * claim was not released, the device is not proven free and the state is not ours. True when the
 * dissent was released. Pure, apart from `ops`.
 */
bool ntfsmac_claim_end(const ntfsmac_claim_ops *ops, const char *bsd, ntfsmac_vol_state end,
		       bool we_unmounted, bool device_free, ntfsmac_claim_keep *keep);

/*
 * What the record keeps after an attach end (T-M7-88). ntfsmac_claim_end() works on a copy of the record's
 * `keep`, without the lock; a `mount` request can take the dissent for its own attach meanwhile and then
 * clears `busy`. `now`: the record's `keep` after the call; `result`: the copy; `same_request`: no request
 * came since the copy was made. Then the record gets the result. Otherwise the request's answer stays:
 * `busy` is not written back over it, or a re-check could release the claim under the attach of the
 * request. Only "the system's mount was removed" is handed on by an end that kept the claim, so that the
 * end of that attach asks for the mount again. Pure.
 */
ntfsmac_claim_keep ntfsmac_claim_keep_merge(ntfsmac_claim_keep now, ntfsmac_claim_keep result,
					    bool same_request, bool released);

/*
 * The last look before a kept claim is released (T-M7-33, M7-D02), after `keep.busy` was taken:
 * RELEASE; DROP when a `mount` request took the dissent since (its attach decides about the claim);
 * LATER when `repairs` repairs run: `keep.busy` is put back and the end of the repair releases it.
 * Pure.
 */
typedef enum ntfsmac_claim_look {
	NTFSMAC_CLAIM_LOOK_RELEASE = 0,
	NTFSMAC_CLAIM_LOOK_DROP,
	NTFSMAC_CLAIM_LOOK_LATER
} ntfsmac_claim_look;
ntfsmac_claim_look ntfsmac_claim_last_look(bool mount_requested, unsigned repairs);

/* True for a verdict that says the volume is not NTFS (and not BitLocker): reason NOT_NTFS. */
/*
 * The sticky "device busy" of one volume record (T-M7-11 review). A clean-up that could not prove
 * the device free makes it busy; it stays busy, across later attaches that end before a worker
 * is started, until a later device check returns OK with no mount left, or the disk goes
 * (ntfsmac_devbusy_reset). `check` is the result of ntfsmac_child_device_check(); E_STATE (no
 * device known) changes nothing. Pure.
 */
void ntfsmac_devbusy_note(bool *busy, ntfsmac_dmn_status check, bool mount_left);
/*
 * "The device is proven free" after a worker (T-M7-88): the device check found no holder or knows no device
 * (E_STATE), no mount of the volume is left, and no volmark that could not be reaped has it. Only then may
 * another driver have the disk. Pure.
 */
bool ntfsmac_settle_device_free(ntfsmac_dmn_status check, bool mount_left, bool volmark_free);
/*
 * The device check as a clean-up or a re-check counts it: E_BUSY while a killed and unreaped child
 * may hold the device (ntfsmac_unreaped_may_hold(); a start killed and not reaped runs as root, and
 * the check cannot see it), whatever the check found; else `check`. Pure (M7-F05 review, M7-D02).
 */
ntfsmac_dmn_status ntfsmac_devbusy_after_start(bool unreaped, ntfsmac_dmn_status check);
/*
 * M7-D02: the killed and unreaped child of one volume record: a worker, or a worker start. `pid` is
 * its pid in the list of unreaped children until the re-check after its reap (0: none); `gen` is +1
 * at each hand-over, because a pid can be reused; `lost`: there is (or was) a child that no re-check
 * can follow, so the device is not proven free until the disk goes.
 */
typedef struct ntfsmac_unreaped_rec {
	pid_t pid;
	unsigned gen;
	bool lost;
} ntfsmac_unreaped_rec;
/*
 * A child was handed over. `pid` of 1 or less: the list was full and did not take it. `earlier_pending`:
 * the record's earlier pid is still in the list; the record follows one pid, so the earlier one is
 * then lost. Pure.
 */
void ntfsmac_unreaped_hand_over(ntfsmac_unreaped_rec *r, pid_t pid, bool earlier_pending);
/* May such a child still hold the device? `pending`: the record's pid is still in the list. Pure. */
bool ntfsmac_unreaped_may_hold(const ntfsmac_unreaped_rec *r, bool pending);
/* Nothing of the old disk: pid and `lost` go, `gen` stays. Pure. */
void ntfsmac_unreaped_reset(ntfsmac_unreaped_rec *r);
/*
 * M7-D02: must a repair request re-check the device before it is judged? Only for a busy state, and
 * never for a volmark that may hold the device, which no check can see (T-M7-30). Pure.
 */
bool ntfsmac_repair_recheck_wanted(bool busy, bool volmark_held);
void ntfsmac_devbusy_reset(bool *busy);
/*
 * T-M7-149: the next check of a device whose last check gave no whole answer: none in time (E_TIMEOUT), or a
 * process that could not be inspected (E_IO, T-M7-153). It is due once the child of
 * that look has ended (`pid`, 0 when it has already), because the call that held it has then ended too; and at most
 * NTFSMAC_RELOOKS_MAX times in a row, the first at once and then after 4, 8, 16, 32 and 64 s. (macOS was seen busy
 * with an unmount for 50 s.) After that the device stays busy until the disk goes, a repair is asked for or a later
 * session ends. A child that does not end (a file of a network share whose server is gone) gets the time of all
 * these pauses; then one check, which finds it still there and makes no look, is the last. Pure.
 */
#define NTFSMAC_RELOOKS_MAX 6u
#define NTFSMAC_RELOOK_STUCK_MS 124000u /* 4 + 8 + 16 + 32 + 64 s */
typedef struct ntfsmac_relook {
	bool wanted;
	pid_t pid;
	unsigned made; /* re-checks in a row without a whole answer */
	uint64_t not_before_ms;
	uint64_t stuck_ms; /* when `pid` is taken for one that does not end */
} ntfsmac_relook;
/* Did the check end without a whole answer? The device is then not proven free, and nobody is known to hold it. */
bool ntfsmac_relook_undecided(ntfsmac_dmn_status check);
/* A device check has ended with `check`. `again`: it was such a re-check, else the first one of a clean-up. */
void ntfsmac_relook_note(ntfsmac_relook *r, ntfsmac_dmn_status check, pid_t look_pid, bool again,
			 uint64_t now_ms);
/* Is the re-check due? `pending`: `pid` is still in the list of unreaped children. */
bool ntfsmac_relook_due(const ntfsmac_relook *r, bool pending, uint64_t now_ms);
/* What attach_finish() passes to ntfsmac_claim_finish(): this attach's proof AND not busy. */
bool ntfsmac_devbusy_free(bool busy, bool this_attach_free);
/*
 * T-M7-33: a worker that was not reaped in time was handed to the list of unreaped children
 * (ntfsmac_child_abandon()) and its pid kept in the volume record. True once that pid has left
 * the list (`still_pending` false: reaped, or never listed): the device is then checked once more
 * and the busy state revised with ntfsmac_devbusy_note(). False for a pid of 1 or less. Pure.
 */
bool ntfsmac_devbusy_recheck_due(pid_t unreaped_pid, bool still_pending);
/*
 * What attach_finish() passes to ntfsmac_claim_finish(): ntfsmac_devbusy_free(busy,
 * this_attach_free), and no volmark that may hold the device (`volmark_held`). Pure.
 */
bool ntfsmac_claim_device_free(bool busy, bool volmark_held, bool this_attach_free);
/*
 * The last gate of an attach, on the journal queue right before its session begins. NONE: go.
 * STOPPING: the daemon stops (T-M7-28). SPAWN: a volmark killed and not reaped may hold the device
 * (T-M7-30); a privileged repair that held the journal queue while this attach waited for it can
 * have set that after the attach's first check (M7-D01). Not NONE: no session, no journal entry, no
 * volmark. Pure.
 */
ntfsmac_vol_reason ntfsmac_begin_gate(bool stopping, bool volmark_held);

bool ntfsmac_verdict_not_ntfs(const ntfsmac_probe_verdict *pv);

/* ------------------------------------------------------------------ */
/* Process spawn and supervision (spawn.c, T-M4-01)                    */
/* ------------------------------------------------------------------ */

/* A holder of a worker's device that was logged; the numbers are the executable file's, 0 if unknown. */
typedef struct ntfsmac_holder_told {
	pid_t pid;
	bool killed;
	dev_t exe_dev;
	ino_t exe_ino;
} ntfsmac_holder_told;
#define NTFSMAC_HOLDERS_TOLD_MAX 32

/* Handle of one spawned child (probe, volmark or worker). */
typedef struct ntfsmac_child {
	pid_t pid;
	uint64_t born; /* when the process of `pid` started (ntfsmac_proc_born()); 0: not known (T-M7-96) */
	/*
	 * Worker only. The user it runs as and its device (the device and inode numbers of the
	 * descriptor it was given), kept after the worker is gone so that
	 * ntfsmac_child_device_check() can look for a process that still holds the device.
	 */
	uid_t owner;
	dev_t dev_dev;
	ino_t dev_ino;
	bool dev_known;
	/*
	 * Worker only. How the start chain ended when ntfsmac_spawn_worker() returned E_IO because
	 * the worker exited before the mount appeared (it was reaped there). The chain is exec all the
	 * way (launchctl asuser, --exec-as, sandbox-exec), so the status is the worker's own.
	 * UNKNOWN for every other result, and when the process could not be reaped.
	 */
	int exit_kind; /* ntfsmac_child_exit_kind */
	int exit_code; /* the exit code, or the signal number */
	/*
	 * Worker only (T-M7-21). False when ntfsmac_spawn_worker() returned before any program of the
	 * start chain ran: the vector was refused, the sandbox wrap failed, or the first exec failed
	 * (the forked copy of the daemon reported it and was killed). True once the first program ran
	 * or might have (the exec status did not arrive in time): from then on a worker process may
	 * have opened the volume read/write.
	 */
	bool ran;
	/*
	 * Worker only (T-M7-31). Set when ntfsmac_spawn_worker() returned OK: the f_fsid of the one
	 * mount row it took as the worker's mount, the identity the daemon records for the volume.
	 */
	bool mount_known;
	uint64_t mount_id;
	/*
	 * Worker only (M7-F05 review). The start was killed (no exec status in time, or a failed
	 * exec) and the process could not be reaped: it was handed to the list of unreaped children,
	 * and `pid` is -1. That process runs as root and holds the device descriptor, which the device
	 * check (it looks at the processes of the worker's user) cannot see, so the device is not
	 * proven free (ntfsmac_devbusy_after_start()). `start_unreaped_pid` is its pid in that list, or
	 * -1 when the list was full and did not take it (M7-D02).
	 */
	bool start_unreaped;
	pid_t start_unreaped_pid;
	/*
	 * Worker only (T-M7-79). The leftovers of the worker that were killed when it ended, by
	 * ntfsmac_spawn_worker() or ntfsmac_child_poll(). They are gone when the daemon asks
	 * ntfsmac_child_device_check(), whose `*killed` does not count them, so this is the only
	 * trace of them: with one of them the worker is not started again.
	 */
	unsigned leftovers_killed;
	/*
	 * Worker only (T-M7-79). A look at the device since the start of this worker could not tell
	 * whether a leftover holds it: the list of processes or the descriptors of one could not be
	 * read, or the program of a holder. The process can end by itself before the next look, which
	 * then finds the device free, so this stays and the worker is not started again.
	 */
	bool look_unknown;
	/*
	 * Worker only (T-M7-149). The child of the last look at the device, when it gave no answer and was not
	 * reaped: it is on the list of unreaped children, and as long as it is, a device check makes no new look
	 * and says E_TIMEOUT. 0: none.
	 */
	pid_t look_pid;
	unsigned looked_ms; /* what the look at the end of the worker took: the check that follows has less time */
	/*
	 * Worker only (T-M7-79). The holders of the device that were logged for this worker, so that
	 * each has one log line over all checks of the handle (ntfsmac_holder_note()).
	 */
	ntfsmac_holder_told told[NTFSMAC_HOLDERS_TOLD_MAX];
	unsigned ntold;
} ntfsmac_child;

typedef enum ntfsmac_child_exit_kind {
	NTFSMAC_CHILD_EXIT_UNKNOWN = 0,
	NTFSMAC_CHILD_EXIT_CODE,
	NTFSMAC_CHILD_EXIT_SIGNAL
} ntfsmac_child_exit_kind;

/* ntfs-3g exits with this when fuse_mount() is refused (NTFS_VOLUME_FUSE_ERROR). */
#define NTFSMAC_WORKER_EXIT_FUSE_REFUSED 21

/* "exited with status 21", "was killed by signal 9" or "ended with an unknown status". */
void ntfsmac_child_exit_text(const ntfsmac_child *child, char *buf, size_t cap);

/*
 * Is this start failure the one macFUSE refusal that is worth one more try? Only when the chain
 * ended on its own before the mount (E_IO, never E_TIMEOUT or E_DENIED), was reaped (no process
 * left), and the worker's own exit status is NTFSMAC_WORKER_EXIT_FUSE_REFUSED. The caller adds
 * the facts only it knows (no S record, nothing mounted, the device free, no stray mount).
 */
bool ntfsmac_spawn_retry_wanted(ntfsmac_dmn_status st, const ntfsmac_child *child);

/*
 * The device part of the same decision (T-M7-79): may the worker be started again on the device of
 * `child`? Only when no process of the worker's user holds the device and no leftover of the first
 * worker had to be killed, neither when it ended (`leftovers_killed`) nor by the device check that
 * this call makes (ntfsmac_child_device_check(), with its wait). A killed leftover had the device
 * open and may have held the write end of the session channel. The same for one that no look could
 * rule out (`look_unknown`), also when the device is free now: unknown is "no".
 */
bool ntfsmac_spawn_retry_device_ok(ntfsmac_child *child);

typedef struct ntfsmac_probe_run {
	int device_fd;            /* descriptor A, O_RDONLY, O_CLOEXEC */
	unsigned timeout_s;       /* NTFSMAC_PROBE_LIMIT_S in production (section 4.1 step 4) */
} ntfsmac_probe_run;

/*
 * Run `ntfsmac-probe` as `nobody` with descriptor A and wait. On success
 * `verdict` holds the parsed verdict; any failure, timeout or parse error
 * gives state `unknown` in `verdict` and a non-OK status (section 3.1).
 */
ntfsmac_dmn_status ntfsmac_spawn_probe(const ntfsmac_probe_run *run,
				       ntfsmac_probe_verdict *verdict);

typedef struct ntfsmac_volmark_run {
	int device_fd;            /* descriptor B, O_RDWR */
	uint64_t serial;          /* --expect-serial */
	uint64_t total_sectors;   /* --expect-sectors */
	unsigned timeout_s;       /* NTFSMAC_VOLMARK_LIMIT_S before the first write (section 3) */
} ntfsmac_volmark_run;

/*
 * The `*exit_code` for a volmark that ended by itself: `code` is its exit code, or 128 + n for a death
 * by signal n, and `go_sent` says whether it had the go byte (M7-F08), without which it writes
 * nothing. Volmark's own codes are passed on. A code that is not its own (a signal; 65 and 71 of
 * sandbox-exec, which did not start it) becomes -1 without the go byte and stays as it is after it.
 * A code of volmark for "nothing written" after the go byte contradicts the byte: -2, because in
 * doubt a write may have been cut. Pure.
 */
int ntfsmac_volmark_result(int code, bool go_sent);

/* Exit code of volmark for a failed binding (VOLMARK_EXIT_BINDING in src/volmark/volmark.h). */
#define NTFSMAC_VOLMARK_EXIT_BINDING 15

/*
 * What a volmark run that did not succeed did to the disk (T-M7-76), from the `*exit_code` of
 * ntfsmac_spawn_volmark_op() or ntfsmac_session_marker_write(). The one rule for `set`, `clear`,
 * `clear-repair` and `sync-mirror`:
 *   WROTE_NOTHING     -1, -3 and the exits 2, 3, 10, 11 and 13, which all come before the go byte;
 *   WRONG_DEVICE      exit 15, from volmark or from the daemon's own binding: nothing was written,
 *                     because the device is not the volume that was checked;
 *   MAY_HAVE_WRITTEN  every other code, so a new one is never called harmless by mistake: -2, -4 (it
 *                     may have had the go byte), exits 12 and 14 (the write, the sync or the read-back
 *                     failed), 128 + n, a code that is not volmark's own (the spawn module passes it
 *                     on only after the go byte), and 0 (volmark succeeded, but sector 0 changed).
 *                     A record may be partly written, and the journal entry of a `set` stays
 *                     `pending`, as after a crash at the same point (section 3.6, M7-F09).
 */
typedef enum ntfsmac_volmark_effect {
	NTFSMAC_VOLMARK_WROTE_NOTHING = 0,
	NTFSMAC_VOLMARK_WRONG_DEVICE,
	NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN
} ntfsmac_volmark_effect;
ntfsmac_volmark_effect ntfsmac_volmark_classify(int exit_code);

/*
 * The volmark commands: the three marker commands of section 3.6 (T-M4-14 adds `clear-repair`,
 * ADR-017) and the stale-mirror repair `sync-mirror` of section 3.7 (T-M4-16, ADR-021).
 */
typedef enum ntfsmac_volmark_op {
	NTFSMAC_VOLMARK_SET = 0,
	NTFSMAC_VOLMARK_CLEAR,
	NTFSMAC_VOLMARK_CLEAR_REPAIR,
	NTFSMAC_VOLMARK_SYNC_MIRROR
} ntfsmac_volmark_op;
/*
 * Run one volmark command; the result is volmark's exit code mapped.
 * `*exit_code` is volmark's exit code, or 128 + n (died by signal n after the go byte), -1
 * (stopped, died by a signal, or ended with a code that is not volmark's own, before the go byte was
 * sent: nothing was written), -2 (stopped after it: a write may have been cut, ARCHITECTURE.md
 * section 3.6, M7-F08), -3 (not run) or -4 (status E_BUSY: SIGKILL was sent and the child could not
 * be reaped, so it may still hold the device: the caller must not go on with this descriptor).
 * ntfsmac_volmark_classify() says what a code means for the disk; no caller judges the number itself.
 */
ntfsmac_dmn_status ntfsmac_spawn_volmark_op(const ntfsmac_volmark_run *run,
					    ntfsmac_volmark_op op, int *exit_code);

struct ntfsmac_errwatch;

typedef struct ntfsmac_worker_run {
	int device_fd;            /* A for ro, B for rw */
	int errfd_write;          /* write end of the session channel (section 7) */
	/*
	 * T-M7-31: the read end of the same channel (non-blocking, as ntfsmac_errwatch_pipe_open()
	 * makes it) and the parser state the records go to. With `ew` set, the mount wait reads the
	 * channel and takes the mount only after the worker's `S rw|ro` record (written right after
	 * its mount_fuse() succeeded); the caller keeps `ew` and the read end for the session. The
	 * daemon always sets both; NULL (no confirmation) is for tests and the guest harnesses.
	 */
	struct ntfsmac_errwatch *ew;
	int errfd_read;
	const char *mount_point;  /* absolute, created by mountpoint.c */
	bool read_only;
	uid_t console_uid;
	gid_t console_gid;
	unsigned mount_wait_s;    /* 30 in production (section 4.1 step 8) */
} ntfsmac_worker_run;

/*
 * Build the vector, run `argv_check()`, spawn the worker in its own process
 * group with POSIX_SPAWN_CLOEXEC_DEFAULT, wait for the mount. On the
 * deadline the process group gets SIGKILL and the status is E_TIMEOUT.
 * `mounted_ro` is the MNT_RDONLY flag of the mount that appeared. Which
 * mount counts as the worker's (T-M7-31) is in spawn_config.h.
 */
ntfsmac_dmn_status ntfsmac_spawn_worker(const ntfsmac_worker_run *run,
					ntfsmac_child *child, bool *mounted_ro);
/*
 * What ntfsmac_spawn_worker() checks before it starts anything (T-M7-21): the arguments, the
 * privileges, the vector built and passed through the text rules of `ntfsmac_argv_check_text()`
 * (without `usermapping=`, which the spawn decides on its own), the worker program (executable)
 * and its sandbox profile (read and checked as the spawn does, into a scratch command). Nothing
 * is started. Called before the session begins, with descriptor A in `device_fd`, which is
 * read-only also for an rw decision: the access mode of the descriptor is not checked here; the
 * spawn builds the vector again and runs the full `argv_check()` on the session's descriptor, so
 * it can still refuse after this check passed. OK; E_INVAL for a bad argument; E_DENIED only when the
 * vector is refused (the log names the rule); E_IO for missing privileges, a worker program that cannot
 * be executed or a profile the spawn would refuse. The spawn gives the same status for each of them.
 */
ntfsmac_dmn_status ntfsmac_spawn_worker_check(const ntfsmac_worker_run *run);

/*
 * `ntfsmacd --exec-as UID GID PROGRAM [ARG...]`: the step of the worker's start that runs inside
 * the console user's bootstrap context (`launchctl asuser`): drop from root to UID and GID, then
 * exec PROGRAM. Returns only when it fails: 2 bad arguments, 126 not root or the drop failed, 127
 * the exec failed.
 */
#define NTFSMAC_EXEC_AS_FLAG "--exec-as"
int ntfsmac_spawn_exec_as(int argc, char **argv);
/*
 * In a child: become `uid` and `gid`, with no other group, and prove that root cannot be regained. 0 or -1. Only
 * system calls, so it is safe after a fork without an exec. The one way in which the daemon's children drop root.
 */
int ntfsmac_spawn_drop_privileges(uid_t uid, gid_t gid);
/* Passive disk I/O for this process and what it starts (docs/spikes/M5-perf.md). 0 or -1 and errno. */
int ntfsmac_spawn_io_passive(void);

/*
 * Non-blocking wait on a child. OK with *exited false while it runs, is stopped, or a debugger has it. E_IO: it is
 * gone, and how it ended is not known.
 */
ntfsmac_dmn_status ntfsmac_child_poll(ntfsmac_child *child, bool *exited,
				      int *exit_status);
/*
 * SIGKILL to the child's process group and to every descendant of the child, also those that
 * left the group with setpgid() or setsid(). The descendants are found while the child is alive
 * (it and each one found are stopped first, so that none can start another unseen), and the
 * search repeats until a round finds no new one, at most 16 rounds. E_STATE, and no signal, when the pid is
 * not certainly that of the child (ntfsmac_reap_ours()).
 */
ntfsmac_dmn_status ntfsmac_child_kill_group(ntfsmac_child *child);

/*
 * T-M7-33: let go of a child that got SIGKILL and was not reaped in time (the handle still has its
 * pid). A pid above 1 is handed to the list of unreaped children (ntfsmac_mw_track_unreaped()),
 * which reaps it by pid later; the handle's pid becomes -1 in every case. The worker's user and
 * device stay in the handle, so ntfsmac_child_device_check() still works. Only for a pid that is
 * a child of this process and not reaped yet: a pid that is gone already must not be handed over,
 * since the list could then reap a later child that has the same number. True when a pid was
 * handed over and the list took it; false without a pid, or when the list was full (the pid is
 * then dropped, which ntfsmac_mw_track_unreaped() logs).
 */
bool ntfsmac_child_abandon(ntfsmac_child *child);

/*
 * How long ntfsmac_child_device_check() waits for the processes that hold the device to let go of
 * it (T-M7-79). A look that began before the limit is finished, and there are at least two looks,
 * so on a slow machine the check may take longer. With a shorter limit more short readers (lsof,
 * diskutil) count as holding the device, and the session is then unclean. ARCHITECTURE.md
 * section 4.5 names the same number (U-SPN-51 compares them).
 */
#define NTFSMAC_DEVICE_CHECK_WAIT_MS 2000u

/*
 * The limits of one look at the device (T-M7-149). It is made in a child, because a question about an open file of a
 * volume waits in the kernel while macOS is busy with the unmount of that volume: 30 s in the test guest. The look
 * has at least NTFSMAC_DEVICE_LOOK_MS (one at 700 processes with 47000 open files took 50 ms, macOS 27.2). A child
 * without an answer is killed; one that is still there NTFSMAC_DEVICE_LOOK_END_MS later is held in the kernel, and
 * goes to the list of unreaped children. All looks after the end of a worker, the one look when it ended and those of
 * the check, together keep NTFSMAC_DEVICE_CHECK_WAIT_MS.
 */
#define NTFSMAC_DEVICE_LOOK_MS 500u
#define NTFSMAC_DEVICE_LOOK_END_MS 100u

/*
 * To be called after the worker is gone and before the volume is reported detached: no process
 * of the worker's user may still hold the device. A descendant that left the group and lost its
 * parent cannot be found by walking the tree, but it still holds the descriptor it inherited.
 * The call scans the processes of that user (not of others) for the device and looks again, 20 ms
 * later, until none holds it, for NTFSMAC_DEVICE_CHECK_WAIT_MS at most. It sends SIGKILL only to a
 * leftover of the worker: a process running the worker binary or the macFUSE helper (same device
 * and inode as cfg.worker_path or NTFSMAC_PATH_MACFUSE_HELPER), or, while the worker is alive, the
 * worker and its descendants.
 * Every other holder (lsof, diskutil, a backup agent, a process whose executable cannot be read,
 * a leftover of a worker binary that was replaced since) is not killed, but it still counts as
 * holding the device. Both kinds are logged at warning level with pid and executable path, each
 * process once for each worker. `*killed` (may be NULL) counts the processes this call killed, not
 * the ones an earlier look for the same worker had killed.
 *
 * ntfsmac_child_poll() takes one such look when it reports an exit, and ntfsmac_spawn_worker()
 * when it gives up on a worker: the look kills and does not wait, and it gives no status. The
 * number of killed processes (`leftovers_killed`) and whether the look could not see everything
 * (`look_unknown`) stay in the handle. The daemon calls this
 * function before the volume is reported detached, with the handle of the worker, and a non-OK
 * result there makes the session unclean (state write_error; the entry and the marker stay, so the
 * next attach is read-only). The device is the one of the descriptor the last
 * ntfsmac_spawn_worker() call was given, so no new worker of the same volume may be running.
 *   OK      no process holds the device.
 *   BUSY    a process still did at the last look (killed leftover or not).
 *   STATE   the handle has no device (no worker was started with it).
 *   IO      no holder was found, but the look could not see everything: the list of processes or the
 *           descriptors of one of them could not be read. The device is not proven free; the check is
 *           made again as after TIMEOUT (T-M7-153).
 *   TIMEOUT a look gave no answer in its time, or its child crashed (T-M7-149). Not proven free; the check can
 *           be made again once `look_pid` has left the list of unreaped children (ntfsmac_relook).
 */
ntfsmac_dmn_status ntfsmac_child_device_check(ntfsmac_child *child, unsigned *killed);

/* ------------------------------------------------------------------ */
/* Disk Arbitration (da.c, T-M4-02; the only module that may use it)    */
/* ------------------------------------------------------------------ */

/* DAMediaEjectable. UNKNOWN: the description has no such value. */
typedef enum ntfsmac_ejectable {
	NTFSMAC_EJECTABLE_UNKNOWN = 0,
	NTFSMAC_EJECTABLE_NO,
	NTFSMAC_EJECTABLE_YES
} ntfsmac_ejectable;

/* What the daemon needs to know about a disk. Plain C, no CF types. */
typedef struct ntfsmac_disk_info {
	char bsd_name[32];        /* "disk4s1" */
	uint64_t size_bytes;
	bool whole_disk;
	bool is_ntfs_candidate;   /* passed the filter of section 4.1 step 1 */
	bool has_volume_path;     /* DAVolumePath present: some driver mounted it (ADR-020) */
	ntfsmac_ejectable ejectable;
	/* DAMediaPath, for the binding check; "" when absent, not a string or longer than this */
	char media_path[NTFSMAC_DISK_MEDIA_PATH_SIZE];
	/*
	 * DAVolumeKind folded to lower case ("ntfs" for Apple's driver, U18); "" when the disk has
	 * none; NTFSMAC_DA_KIND_UNREADABLE ("?") when it has one that is not a string, is longer
	 * than this field or has a byte outside [a-z0-9._-] after folding (T-M7-11 review).
	 */
	char volume_kind[NTFSMAC_DISK_KIND_SIZE];
	char volume_path[128];    /* DAVolumePath as a file system path, "" if none or too long */
} ntfsmac_disk_info;

typedef struct ntfsmac_da_callbacks {
	void (*disk_appeared)(const ntfsmac_disk_info *disk, void *ctx);
	void (*disk_disappeared)(const char *bsd_name, void *ctx);
	/* Mount of an NTFS disk by anyone (Apple's driver included) was seen. */
	void (*disk_mounted)(const ntfsmac_disk_info *disk, void *ctx);
	/* The disk was unmounted (user eject, `umount`, or our own). */
	void (*disk_unmounted)(const char *bsd_name, void *ctx);
	/*
	 * macFUSE's own disk of a mount (kind "macfuse-local") disappeared: the mount that
	 * fuse_volume_mounted reported for `bsd_name` was taken down through the file system layer,
	 * by `umount`, Finder eject or our own unmount. It does not happen when the FSKit module
	 * process is killed (T-M5-05). May be NULL.
	 */
	void (*fuse_volume_gone)(const char *bsd_name, void *ctx);
	/* A macFUSE disk got a volume path (the mount): the BSD name and the path, to bind it. */
	void (*fuse_volume_mounted)(const char *bsd_name, const char *mount_path, void *ctx);
	/*
	 * Somebody asks Disk Arbitration to unmount a macFUSE disk that got a volume path (T-M7-98, eject.h). The
	 * answer is always yes and macOS waits for it, so this must return at once. May be NULL.
	 */
	void (*fuse_unmount_asked)(const char *bsd_name, void *ctx);
} ntfsmac_da_callbacks;

typedef struct ntfsmac_da ntfsmac_da; /* opaque */

ntfsmac_dmn_status ntfsmac_da_start(const ntfsmac_da_callbacks *cb, void *ctx,
				    ntfsmac_da **out);
/*
 * Unregister every callback and wait for the ones in flight; the object stays valid (its
 * calls still work, no callback comes any more). The daemon's stop uses it alone when a
 * thread may still hold the pointer (T-M7-28): the process exits next, nothing is freed.
 */
void ntfsmac_da_quiesce(ntfsmac_da *da);
/* ntfsmac_da_quiesce(), then free the object: no thread may use `da` after this. */
void ntfsmac_da_stop(ntfsmac_da *da);
/* Mount-approval dissenter for one disk (section 4.1 step 3). */
ntfsmac_dmn_status ntfsmac_da_dissent(ntfsmac_da *da, const char *bsd_name);
/*
 * Its withdrawal. When a mount was refused meanwhile, Disk Arbitration is asked to mount the disk with
 * default options. When `mount_again` is true it is asked even if no mount was refused: the daemon removed
 * another driver's mount and did not mount the volume itself (T-M7-11). The answer of the mount is not
 * awaited.
 */
ntfsmac_dmn_status ntfsmac_da_release(ntfsmac_da *da, const char *bsd_name, bool mount_again);
/*
 * True if two file system paths name the same thing under Unicode normalisation (NFC/NFD), by the
 * rule of the worker's lookups (patch 0017, ADR-023 amendment item 4(b)): when either path holds a
 * code point at or above U+10000, both are normalised by the probe's tables (ntfsmac_nfc_utf8())
 * and compared byte by byte; otherwise CFStringNormalize NFC. NULL is never the same. On a host
 * without CoreFoundation: byte equality.
 */
bool ntfsmac_da_same_path(const char *a, const char *b);
/* Fresh description, for the binding check (step 6). */
ntfsmac_dmn_status ntfsmac_da_describe(ntfsmac_da *da, const char *bsd_name,
				       ntfsmac_disk_info *out);
ntfsmac_dmn_status ntfsmac_da_unmount(ntfsmac_da *da, const char *bsd_name);
/*
 * Eject the whole disk of `bsd_name`, without force. Returns at once. After OK `done` is called once, on the DA
 * queue, with the DAReturn (0: ejected; ntfsmac_eject_answer()), or never when macOS does not answer or the
 * object is quiesced before. After any other status it is not called.
 */
typedef void (*ntfsmac_da_eject_fn)(uint32_t dareturn, void *ctx);
ntfsmac_dmn_status ntfsmac_da_eject(ntfsmac_da *da, const char *bsd_name, ntfsmac_da_eject_fn done, void *ctx);

/* ------------------------------------------------------------------ */
/* Mount point and unmount (mountpoint.c, unmount.c, T-M4-03)          */
/* ------------------------------------------------------------------ */

typedef struct ntfsmac_mountpoint {
	int dirfd;                /* the created directory, opened O_DIRECTORY | O_NOFOLLOW */
	dev_t dev;                /* recorded by fstat, section 4.1 step 7 */
	ino_t ino;
	char path[128];           /* "/Volumes/<leaf>", built from the sanitised leaf */
} ntfsmac_mountpoint;

/*
 * `label` is the raw label from the verdict; it goes through the sanitiser first. While macOS is still busy
 * with an unmount of the same name this call waits in the kernel: ask ntfsmac_mw_probe_mountpoint() first.
 */
ntfsmac_dmn_status ntfsmac_mountpoint_create(const char *label, size_t label_len,
					     uint64_t serial, uid_t console_uid,
					     gid_t console_gid, ntfsmac_mountpoint *mp);
/* Removes the directory only if device and inode match and it is empty. */
ntfsmac_dmn_status ntfsmac_mountpoint_remove(ntfsmac_mountpoint *mp);
/*
 * T-M7-32: close the descriptor of the directory (if open) and set it to -1. Nothing is removed;
 * `path`, `dev` and `ino` stay, so ntfsmac_mountpoint_remove() still works. The daemon releases
 * the descriptor as soon as the record is stored and on every path that gives the record up
 * without a successful removal, so that no descriptor outlives the record.
 */
void ntfsmac_mountpoint_release(ntfsmac_mountpoint *mp);

typedef struct ntfsmac_unmount_opts {
	bool force;               /* explicit forced eject or the worker is gone */
	unsigned retries;         /* plain unmount retries on EBUSY */
	bool any_path;            /* a path from the mount table, unmounted as its user: `.` and `..` may be in it */
} ntfsmac_unmount_opts;

/*
 * Rule 3 of the clean-session proof (ARCHITECTURE section 7): the daemon saw the unmount before
 * the worker exited. A mount that is merely gone does not count (a killed macFUSE module ends the
 * mount the same way, T-M5-05): the daemon must also have requested the unmount itself, or
 * Disk Arbitration must have reported macFUSE's disk of the volume gone.
 */
bool ntfsmac_unmount_seen(bool mount_gone, bool daemon_requested, bool da_volume_gone);

/*
 * Spotlight and Quick Look hold a volume for a while after heavy writes (an indexer opens the new files;
 * the M5 soak runs saw a refused eject). The product lets them index (docs/TECHNICAL_DECISIONS.md ADR-028),
 * so `ntfsmac unmount` asks again while every holder found is one of them, up to a wall-clock deadline.
 * holder_is_indexer: the process name is mds, mds_*, mdworker*, QuickLook* or quicklook*.
 * holders: every process that holds the volume (up to `cap`); 0 where the lookup is not available.
 * `*unknown` (may be NULL): the number of processes that may hold it, because a look at them failed; a search
 * that got no list of the processes gives 1 (T-M7-140), and so does one without an answer in its time
 * (T-M7-149). It is logged once for each search.
 * classify: counts the indexers among pids[0..n) and names the process to report: the first non-indexer,
 * else the first holder.
 * wait_decide (pure): WAIT while all holders are indexers and the deadline is ahead; ABORT at once when the
 * daemon stops (a forced request and a volume that is gone cancel the wait, ntfsmac_umwait_cancel()); BUSY
 * (report the holder) when any holder is not an indexer, when a look at a process failed, when no holder is
 * known at the first look, or at the deadline. In a wait that already runs, no known holder means WAIT: the
 * indexer that held the volume a moment ago has let go of it, so one more try.
 */
bool ntfsmac_unmount_holder_is_indexer(const char *name);
bool ntfsmac_unmount_pid_is_indexer(pid_t pid);
size_t ntfsmac_unmount_holders(const char *path, pid_t *pids, size_t cap, size_t *unknown);
/* T-M7-149: a search ends without an answer when `stop` says true, so that it does not delay the end of the daemon. */
void ntfsmac_unmount_search_stop(bool (*stop)(void));
size_t ntfsmac_unmount_classify(const pid_t *pids, size_t n, bool (*is_indexer)(void *ctx, pid_t pid), void *ctx,
				pid_t *report, size_t *nindexers);

typedef enum ntfsmac_umw_action {
	NTFSMAC_UMW_WAIT = 0,
	NTFSMAC_UMW_BUSY,
	NTFSMAC_UMW_ABORT
} ntfsmac_umw_action;

typedef struct ntfsmac_umw_in {
	bool stopping;             /* the daemon is shutting down */
	bool running;              /* the wait already runs (false: the first look, which may start it) */
	size_t nholders, nindexers;
	size_t nunknown;           /* processes that could not be looked at */
	uint64_t now_ms, deadline_ms; /* monotonic */
} ntfsmac_umw_in;

ntfsmac_umw_action ntfsmac_unmount_wait_decide(const ntfsmac_umw_in *in);

/*
 * The indexer wait of one volume (ADR-028) as a small state machine, so it can be tested with fakes.
 * Queue of the volume only. `gen` changes on every start and every cancel: a retry job carries the
 * generation it was queued with, and a job whose generation no longer matches does nothing.
 */
typedef struct ntfsmac_umwait {
	bool waiting;
	unsigned gen;
	uint64_t deadline_ms; /* monotonic */
} ntfsmac_umwait;

typedef struct ntfsmac_umwait_ops {
	/* every holder of the volume, and the number of failed looks (0 before the call): the one search of a step */
	size_t (*holders)(void *ctx, pid_t *pids, size_t cap, size_t *unknown);
	bool (*is_indexer)(void *ctx, pid_t pid);
	uint64_t (*now_ms)(void *ctx);
	bool (*stopping)(void *ctx);
	void (*schedule)(void *ctx, unsigned gen); /* queue um_retry(gen) after the step delay */
	unsigned wait_ms;                          /* the bound of one wait: the single source of the 60 s */
	void *ctx;
} ntfsmac_umwait_ops;

typedef enum ntfsmac_umw_retry {
	NTFSMAC_UMR_STALE = 0, /* old generation or no wait: do nothing */
	NTFSMAC_UMR_STOP,      /* shutdown or the volume left: the wait is over, nothing to report */
	NTFSMAC_UMR_TRY        /* try the plain unmount now, then call ntfsmac_umwait_after() */
} ntfsmac_umw_retry;

typedef enum ntfsmac_umw_after {
	NTFSMAC_UMA_DONE = 0, /* unmounted (or not our wait any more) */
	NTFSMAC_UMA_AGAIN,    /* only indexers hold it: a retry is queued */
	NTFSMAC_UMA_BUSY,     /* report `*report` as the holder; the wait is over */
	NTFSMAC_UMA_STOPPING, /* refused as busy, and the daemon stops: the wait is over, no holder is to blame */
	NTFSMAC_UMA_FAILED    /* another error: the wait is over; log the status, not "busy" */
} ntfsmac_umw_after;

/*
 * The first refusal (start) and each later one (after). Both ask `holders` once for the full list and decide
 * from it; the unmount call before them must be made without a search of its own, so that a step has one.
 * `*report` is the process to name: the first holder that is not an indexer, else the first, 0 when none is
 * known. start returns true when the wait started.
 */
bool ntfsmac_umwait_start(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, pid_t *report);
void ntfsmac_umwait_cancel(ntfsmac_umwait *w); /* force, shutdown, teardown */
ntfsmac_umw_retry ntfsmac_umwait_retry(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, unsigned gen,
				       bool volume_ok);
ntfsmac_umw_after ntfsmac_umwait_after(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, ntfsmac_dmn_status st,
				       pid_t *report);

/*
 * What happens to an `unmount` request when the queue of the volume comes to it; unmount_run() in main.c does
 * what this function answers. Only CALL and FORCE_WAITING make an unmount call. Once the stop of the daemon
 * began, no request makes one, in any state (T-M7-148): shutdown_vol() is behind it on the same queue, with
 * its own calls and the time limit of the stop. `same_disk`: the disk is the one that the request named, or the
 * request named none (vol_is_asked_locked(), T-M7-174). `waiting`: the indexer wait runs. `mounted_here`: the
 * record has a mount point.
 */
typedef enum ntfsmac_um_request {
	NTFSMAC_UMRQ_CALL = 0,      /* mounted: the unmount call */
	NTFSMAC_UMRQ_FORCE_WAITING, /* a forced request ends the indexer wait, then the forced call */
	NTFSMAC_UMRQ_WAITING,       /* a plain request during that wait: it is under way already */
	NTFSMAC_UMRQ_RUNNING,       /* an unmount runs, and its own end decides (T-M7-60) */
	NTFSMAC_UMRQ_WRONG_STATE,   /* not mounted by this daemon */
	NTFSMAC_UMRQ_STOPPING,      /* the daemon stops: left to shutdown_vol() */
	NTFSMAC_UMRQ_DISK_CHANGED   /* not the disk that the request named */
} ntfsmac_um_request;

ntfsmac_um_request ntfsmac_unmount_request_decide(bool stopping, bool same_disk, ntfsmac_vol_state state,
						  bool waiting, bool force, bool mounted_here);

/*
 * After the first write error of a session the daemon wants the volume unmounted (section 7). This function
 * says at each look, one every 2 s, what to do next (T-M7-147): PLAIN_TRIES plain calls and a forced one, each at
 * the next look, whatever the earlier ones left behind. While the mount stays, FORCE_AGAIN more forced calls
 * follow, each FORCE_PAUSE_MS or more after the end of the last call and never while the killed child of that
 * call is not reaped. So the queue of the volume is free in between, and one volume has at most
 * PLAIN_TRIES + 1 of these children at a time in the list of 64 that serves all volumes. A mount that is gone
 * gets no further call. The number and the pause are those of a mount that is left after the teardown (T-M7-27).
 */
#define NTFSMAC_UME_PLAIN_TRIES 5u
#define NTFSMAC_UME_FORCE_AGAIN 6u
#define NTFSMAC_UME_FORCE_PAUSE_MS 10000u

typedef struct ntfsmac_ume_in {
	unsigned tries;    /* calls made so far */
	int mount_seen;    /* 1 present, 0 gone, -1 the table could not be read; not read for the first six calls */
	bool child_left;   /* the child of the last call was killed and is not reaped yet */
	uint64_t since_ms; /* since the end of the last call */
} ntfsmac_ume_in;

typedef enum ntfsmac_ume_step {
	NTFSMAC_UME_WAIT = 0, /* no call at this look */
	NTFSMAC_UME_PLAIN,
	NTFSMAC_UME_FORCE,
	NTFSMAC_UME_STOP /* no more calls until something changes */
} ntfsmac_ume_step;

ntfsmac_ume_step ntfsmac_unmount_error_decide(const ntfsmac_ume_in *in);

/*
 * What one session knows about its unmount (unmount_ev.c, pure; the caller locks). `requested`:
 * the daemon's own unmount call returned OK and no mount was left (never on a timeout or busy).
 * `fuse_bsd`: macFUSE's disk of THIS session's mount, bound when a `macfuse-local` disk gets the
 * session's mount point as its volume path while the session is current. `da_seen`: that disk
 * disappeared while the session was still current.
 */
typedef struct ntfsmac_unmount_ev {
	uint64_t session_id; /* 0: no session */
	bool requested;
	bool da_seen;
	char fuse_bsd[32];
} ntfsmac_unmount_ev;

void ntfsmac_uev_begin(ntfsmac_unmount_ev *e, uint64_t session_id); /* attach */
void ntfsmac_uev_reset(ntfsmac_unmount_ev *e);                       /* teardown */
/* After a daemon unmount call: sets `requested` only for OK with no mount left, else clears it. */
void ntfsmac_uev_note_unmount_call(ntfsmac_unmount_ev *e, ntfsmac_dmn_status st, bool still_mounted);
void ntfsmac_uev_unmount_failed(ntfsmac_unmount_ev *e); /* the UNMOUNT_BUSY path */
/*
 * The verify-after rule: an unmount answer of OK or E_STATE ("not a mount any more") is only
 * trusted when the mount is gone. With the mount still there the answer becomes E_BUSY (the
 * volume goes back to Mounted); E_STATE with the mount gone is OK. Other answers are unchanged.
 */
ntfsmac_dmn_status ntfsmac_unmount_verify(ntfsmac_dmn_status st, bool still_mounted);
/*
 * What an unmount call of the daemon leads to (T-M7-60, ARCHITECTURE.md section 4.5), from its raw
 * answer and the mount table afterwards. The mount table decides, not the answer alone: the kernel
 * can remove the mount at once while the unmount(2) call stays in the kernel for minutes (macFUSE's
 * FSKit module still writes the volume's data), so the call times out with the mount already gone.
 *   answer          mount afterwards   outcome
 *   OK              gone               UNMOUNTING      as before: the worker ends, the tick tears down
 *   not OK (any)    gone               STILL_RUNNING   stay Unmounting the same way; the status says
 *                                                      that the unmount is still running
 *   any             present            MOUNTED         UNMOUNT_BUSY: back to Mounted, holder reported
 * "not OK" is every other status: timeout, busy, E_IO, E_DENIED, E_INVAL; E_STATE ("not a mount")
 * with the mount gone counts as OK (ntfsmac_unmount_verify()). A volume that is no longer in the
 * mount table can never be Mounted again, whatever the call answered.
 */
typedef enum ntfsmac_unmount_outcome {
	NTFSMAC_UMO_UNMOUNTING = 0,
	NTFSMAC_UMO_STILL_RUNNING,
	NTFSMAC_UMO_MOUNTED
} ntfsmac_unmount_outcome;

ntfsmac_unmount_outcome ntfsmac_unmount_outcome_of(ntfsmac_dmn_status answer, bool still_mounted);
/*
 * The event that main.c applies after an unmount call that did not answer OK (T-M7-60): UNMOUNT_BUSY
 * for the outcome MOUNTED, else NTFSMAC_VEV_COUNT_ (no event: the volume stays Unmounting). Every
 * such call site in main.c goes through unmount_settle() or unmount_still_running(), which use it.
 */
ntfsmac_vol_event ntfsmac_unmount_failed_event(ntfsmac_dmn_status answer, bool still_mounted);
/*
 * T-M7-60, one look of the 250 ms tick: true when a Mounted volume's mount has left the mount table
 * while its worker still runs (an eject that the daemon did not make, or a mount that went after a
 * refused unmount), seen in NTFSMAC_GONE_READS looks in a row: the volume then goes to Unmounting
 * (event UNMOUNT) and the tick follows the worker as after a daemon unmount. `*gone_reads` counts
 * those looks; any other look (mount present, table unreadable, another state, no mount point, no
 * live worker) sets it to 0. `mount_seen` is 1 present, 0 gone, -1 the table could not be read.
 * Only Mounted counts, so the mount set-up (Mounting) and the teardown never see it; two looks keep
 * one read that misses a present mount from moving the volume.
 */
#define NTFSMAC_GONE_READS 2u
bool ntfsmac_mount_gone_while_mounted(unsigned *gone_reads, ntfsmac_vol_state state, bool mp_valid,
				      bool worker_alive, int mount_seen);
/* A volume that has been Unmounting for `bound_ms` or longer (monotonic ms; 0 = not tracked). */
bool ntfsmac_unmount_stuck(uint64_t since_ms, uint64_t now_ms, uint64_t bound_ms);
/*
 * False (nothing bound) unless `current_session` is the session of `e` and is not 0. A disk already
 * bound to the session is never replaced (T-M7-59): binding the same BSD name again is true and
 * changes nothing, another BSD name is false (the caller logs it). A session has one macFUSE disk;
 * keeping the first stops a later, unrelated disk from taking its evidence.
 */
bool ntfsmac_uev_bind(ntfsmac_unmount_ev *e, uint64_t current_session, const char *bsd);
/* True and `da_seen` set only for the bound BSD name while the session is current. */
bool ntfsmac_uev_da_gone(ntfsmac_unmount_ev *e, uint64_t current_session, const char *bsd);
bool ntfsmac_uev_have(const ntfsmac_unmount_ev *e);
/*
 * Which volume a macFUSE disk with the volume path `mount_path` belongs to (cb_fuse_volume_mounted,
 * T-M7-59). The volumes are walked from `first` with `next`; `live_mountpoint` gives the mount point
 * of a volume that is Mounting or Mounted and has one, else NULL. Returns the one volume whose mount
 * point is the same path (ntfsmac_da_same_path()); NULL when none is, and also NULL when more than
 * one is (an ambiguous match binds nothing: a missing bind only removes evidence, so none of those
 * sessions can be proven clean by that disk's disappearance; the daemon's own unmount call, rule
 * 3 (a), still counts). `*matches` (may be NULL) receives the number of matching volumes.
 */
typedef struct ntfsmac_fuse_bind_ops {
	const void *(*next)(const void *vol);
	const char *(*live_mountpoint)(const void *vol);
} ntfsmac_fuse_bind_ops;
const void *ntfsmac_fuse_bind_target(const void *first, const ntfsmac_fuse_bind_ops *ops,
				     const char *mount_path, unsigned *matches);
/* The bounded wait after a worker exit: keep waiting while nothing is known. */
bool ntfsmac_uev_wait_more(const ntfsmac_unmount_ev *e, unsigned waited_ms, unsigned max_ms,
			   bool stopping);

/*
 * The stop of one volume at SIGTERM (shutdown.c, pure; T-M7-20, ARCHITECTURE section 4.5 step 1).
 * ntfsmac_shutdown_run() asks this function before every step and does what it answers:
 * - the worker is no longer alive: TEARDOWN (no kill);
 * - the plain unmount did not succeed and no forced one was tried: FORCE_UNMOUNT, with the worker
 *   still alive, so that it gets FUSE_DESTROY and closes the volume itself;
 * - one of the two unmounts succeeded: WAIT_WORKER while `waited_ms` is under
 *   NTFSMAC_SHUTDOWN_WORKER_WAIT_MS, then KILL;
 * - the forced unmount failed too: KILL at once (no wait for a worker that has no reason to end).
 * `plain` and `forced` are statuses of unmount_checked() (OK only with the mount gone); `forced` is
 * read only when `forced_tried`. `waited_ms` counts the time spent in WAIT_WORKER. A caller with no
 * plain unmount to make (an unmount made before the stop, no mount point) passes OK as `plain`.
 */
#define NTFSMAC_SHUTDOWN_WORKER_WAIT_MS 8000u

typedef enum ntfsmac_shutdown_step {
	NTFSMAC_SD_FORCE_UNMOUNT = 0,
	NTFSMAC_SD_WAIT_WORKER,
	NTFSMAC_SD_KILL,
	NTFSMAC_SD_TEARDOWN
} ntfsmac_shutdown_step;

ntfsmac_shutdown_step ntfsmac_shutdown_next(ntfsmac_dmn_status plain, bool forced_tried,
					    ntfsmac_dmn_status forced, bool worker_alive,
					    unsigned waited_ms);

/* What the loop needs from shutdown_vol() (T-M7-91). No pointer may be NULL. */
typedef struct ntfsmac_shutdown_ops {
	void *ctx;
	bool (*worker_ended)(void *ctx, int *exit_status);   /* true: ended and reaped, or gone (status -1) */
	ntfsmac_dmn_status (*force_unmount)(void *ctx);      /* with the worker alive; OK only with the mount gone */
	void (*sleep_ms)(void *ctx, unsigned ms);
} ntfsmac_shutdown_ops;

/*
 * From the answer of the plain unmount to the end of the worker: NTFSMAC_SD_TEARDOWN when it ended, with
 * `*exit_status` set, or NTFSMAC_SD_KILL when the caller must kill it. On the volume's queue.
 */
ntfsmac_shutdown_step ntfsmac_shutdown_run(const char *bsd, ntfsmac_dmn_status plain,
					   const ntfsmac_shutdown_ops *ops, int *exit_status);

/* ------------------------------------------------------------------ */
/* Session channel watcher (errwatch.c pure parser, errwatch_io.c pipe) */
/* ------------------------------------------------------------------ */

#define NTFSMAC_ERRWATCH_LINE_MAX 32
#define NTFSMAC_ERRWATCH_RECORDS_MAX 64
/* End-of-file must arrive this long after the worker exit (section 7). */
#define NTFSMAC_ERRWATCH_EOF_WAIT_MS 2000

typedef enum ntfsmac_errwatch_flag {
	NTFSMAC_EW_SAW_S_RW = 1u << 0,
	NTFSMAC_EW_SAW_S_RO = 1u << 1,
	NTFSMAC_EW_SAW_E = 1u << 2,
	NTFSMAC_EW_SAW_W = 1u << 3,
	NTFSMAC_EW_SAW_U0 = 1u << 4,
	NTFSMAC_EW_PROTOCOL_ERROR = 1u << 5,
	NTFSMAC_EW_EOF = 1u << 6,
	NTFSMAC_EW_SAW_U = 1u << 7 /* any U record, whatever its count */
} ntfsmac_errwatch_flag;

/* Parser state. No allocation; fixed size. */
typedef struct ntfsmac_errwatch {
	uint32_t flags;           /* ntfsmac_errwatch_flag bits */
	unsigned records;
	size_t line_len;
	char line[NTFSMAC_ERRWATCH_LINE_MAX + 1];
} ntfsmac_errwatch;

void ntfsmac_errwatch_init(ntfsmac_errwatch *w);
/*
 * Feed bytes read from the pipe. OK while the stream is within the grammar;
 * E_STATE once a protocol error has happened (now or before): the bytes are
 * discarded and the session can no longer be clean; E_INVAL for bad arguments.
 * A U record with a count above 0 also sets NTFSMAC_EW_SAW_E.
 */
ntfsmac_dmn_status ntfsmac_errwatch_feed(ntfsmac_errwatch *w, const char *buf,
					 size_t len);
/* End of file reached. A line without its newline is a protocol error. */
void ntfsmac_errwatch_eof(ntfsmac_errwatch *w);
/*
 * Positive clean-session proof of section 7 for a rw session. The caller adds
 * the facts the parser cannot know (unmount seen before exit, exit status 0)
 * through the arguments.
 */
bool ntfsmac_errwatch_clean_proof(const ntfsmac_errwatch *w, bool unmount_seen_first,
				  int worker_exit_status);

/*
 * The pipe and the reading (errwatch_io.c). `pipe_open` makes both ends
 * O_CLOEXEC and at least descriptor 3; the read end is non-blocking. The
 * write end goes to ntfsmac_worker_run.errfd_write; the daemon closes its
 * copy after the spawn and keeps the read end open while the worker runs.
 * Pass the worker's exit code as `worker_exit_status`, and a non-zero value
 * (for example -1) when it ended by a signal or was killed.
 */
ntfsmac_dmn_status ntfsmac_errwatch_pipe_open(int *rd, int *wr);
/*
 * Read what is there now (at most 64 KiB per call) into the parser, without
 * blocking. Sets NTFSMAC_EW_EOF at end-of-file. E_IO on a read error.
 */
ntfsmac_dmn_status ntfsmac_errwatch_pump(ntfsmac_errwatch *w, int rd);
/*
 * After the worker exit: pump until end-of-file or `timeout_ms`
 * (NTFSMAC_ERRWATCH_EOF_WAIT_MS). OK at end-of-file; E_TIMEOUT when it did
 * not come (the EOF flag stays unset, so the session is not clean).
 */
ntfsmac_dmn_status ntfsmac_errwatch_drain(ntfsmac_errwatch *w, int rd, unsigned timeout_ms);

/* ------------------------------------------------------------------ */
/* Session lifecycle (session.c, T-M4-14)                              */
/* ------------------------------------------------------------------ */

/*
 * One session is one mount of one volume, from the journal entry to the removal of the entry
 * (ARCHITECTURE.md sections 3.5, 3.6, 4.1 steps 6 and 9, 4.5). The module owns the device
 * descriptor of the session: begin() takes over descriptor A (the probe's, O_RDONLY) and hands
 * back the descriptor the worker gets, end() closes it. All system facts come through
 * ntfsmac_session_sys, so every decision is tested on the host with fakes; the real one
 * (ntfsmac_session_sys_real_init) opens device nodes by BSD name and runs the real volmark.
 *
 * How T-M4-08 calls it, in this order, on the volume's serial queue:
 *   1. step 4: open A (O_RDONLY), read the first 4096 bytes through A into `block0`, run the
 *      probe (ntfsmac_spawn_probe), note the DAMediaPath (ntfsmac_disk_info.media_path);
 *   2. step 5: ntfsmac_session_decide() (journal lookup, evidence rule, policy table);
 *   3. step 6 and the marker: ntfsmac_session_begin(); on NTFSMAC_DMN_E_DENIED the volume is
 *      `Failed` with the reason in `res->failed`; otherwise spawn the worker with
 *      ntfsmac_session_device_fd() and `res->mode` (never the decision: the session may have
 *      fallen back to ro);
 *   4. while it runs: when the errwatch parser reports an `E` record or a protocol error, call
 *      ntfsmac_session_note_write_error();
 *   5. step 3 of 4.5: ntfsmac_session_end() after the worker exit and ntfsmac_errwatch_drain();
 *      show the notification that matches `res->report`, then ntfsmac_session_free().
 * A session of an earlier daemon has no ntfsmac_session object: after a restart its read/write
 * mount is unmounted by force, and the entry and the marker stay (section 7, reconcile.c).
 */

#define NTFSMAC_BLOCK0_BYTES 4096u /* the bytes of section 4.1 step 4 that bind the device */

/* Identity of an open device: st_rdev of a device node, or st_dev and st_ino of a file. */
typedef struct ntfsmac_dev_id {
	uint64_t a;
	uint64_t b;
} ntfsmac_dev_id;

typedef struct ntfsmac_session_sys {
	void *ctx;
	/* Open the buffered node /dev/<bsd> (never /dev/rdisk*) with O_CLOEXEC; fd or -1. */
	int (*open_device)(void *ctx, const char *bsd, bool writable);
	void (*close_fd)(void *ctx, int fd);
	/* Identity of the open descriptor; 0 on success. */
	int (*dev_identity)(void *ctx, int fd, ntfsmac_dev_id *out);
	/* Read the first NTFSMAC_BLOCK0_BYTES bytes through `fd` (offset 0); 0 on success. */
	int (*read_block0)(void *ctx, int fd, uint8_t *buf);
	/* F_SETFL reset of the status flags of descriptor A after the probe; 0 on success. */
	int (*reset_flags)(void *ctx, int fd);
	/* Fresh Disk Arbitration description of the disk (the "no other mount" part of the binding). */
	ntfsmac_dmn_status (*describe)(void *ctx, const char *bsd, ntfsmac_disk_info *out);
	/* ntfsmac_spawn_volmark_op() with the same meaning of `*exit_code`. */
	ntfsmac_dmn_status (*volmark)(void *ctx, const ntfsmac_volmark_run *run,
				      ntfsmac_volmark_op op, int *exit_code);
	/* Section 4.5 step 3: fsync, then the drive flush. OK iff fsync worked; *flush_ok = flush. */
	ntfsmac_dmn_status (*sync_device)(void *ctx, int fd, bool *flush_ok);
	int64_t (*now)(void *ctx);             /* seconds since the epoch */
	uint64_t (*new_session_id)(void *ctx); /* non-zero, unique per read/write session */
} ntfsmac_session_sys;

/*
 * The real facts; none of them uses `ctx`. The caller sets its own describe() after this call. The one that
 * is set here answers NTFSMAC_DMN_E_NOTIMPL, so that without it every binding fails closed.
 */
void ntfsmac_session_sys_real_init(ntfsmac_session_sys *s);

/* Configuration of the daemon that the session code reads. */
typedef struct ntfsmac_session_config {
	bool automount_ro;          /* `automount_mode=ro`: attaches are ro, no journal entry, no volmark */
	bool evidence_rule_enabled; /* section 3.5 rule 2; false until U12 is resolved */
#if defined(NTFSMAC_TEST_SEAMS)
	bool marker_disabled;       /* test seam: marker=none, volmark is not run (absent in `product`) */
#endif
	unsigned volmark_timeout_s; /* 0 means NTFSMAC_VOLMARK_LIMIT_S */
} ntfsmac_session_config;

/*
 * The policy input mode of an attach (section 3.2 request column). `automatic` is an attach
 * seen by Disk Arbitration; a `mount` request from the CLI is not. With automount_mode=ro an
 * automatic attach is `ro` (the user then unmounts and runs `ntfsmac mount` for rw, section
 * 3.6); a request is `ro` only when it asked for it. Pure.
 */
ntfsmac_policy_mode ntfsmac_session_policy_mode(const ntfsmac_session_config *cfg,
						bool automatic, bool request_ro);

typedef struct ntfsmac_session_decision {
	ntfsmac_policy_result policy;
	bool evidence_removed; /* path 2 fired now: the entry went to the tombstones; stays ro */
	bool entry_corrupt;    /* the entry could not be read: treated as an entry that blocks rw */
	bool serial_live;      /* the entry belongs to a live session: another attached disk has this serial */
} ntfsmac_session_decision;

/*
 * The journal entry of a volume, and what an entry means that is corrupt or cannot be read (section
 * 3.5, T-M7-103). The decision, `journal_clear`, `repair` and `status` all ask here, so none of them
 * takes such an entry for "no entry".
 */
typedef enum ntfsmac_entry_found {
	NTFSMAC_ENTRY_NONE = 0,  /* the volume has no entry; `*e` is not to be used */
	NTFSMAC_ENTRY_READ,      /* `*e` is the entry */
	NTFSMAC_ENTRY_UNREADABLE /* `*e` stands in for it: marker `failed`, state `write_error`, no session, no times */
} ntfsmac_entry_found;
/*
 * The entry of the volume (serial and total_sectors, T-M7-13): an entry of another volume with the same
 * serial is not looked at; a format-1 entry of the serial has no identity and applies.
 */
ntfsmac_entry_found ntfsmac_session_entry(ntfsmac_journal *j, uint64_t serial, uint64_t total_sectors,
					  ntfsmac_journal_entry *e);

/*
 * Section 4.1 step 5: look up the entry of the volume (ntfsmac_session_entry()), let
 * ntfsmac_policy_decide() decide, and apply the journal action `remove` (rule 2, evidence of an
 * external check) through ntfsmac_journal_remove_if(), unless `session_live` (may be NULL) says
 * the entry's session is live. The stand-in for an entry that cannot be read blocks rw and rule 2.
 * After a removal that failed the entry counts as still there (`evidence_removed` false), also when only a
 * sync failed and it is in cleared/ (journal.h, ERR_IO). The decision is never rw while an entry exists.
 */
/*
 * "same_serial" when the entry that led to the decision belongs to a live session (another attached disk
 * has this serial) and the note is one the entry produced (external_check, unclean_session,
 * dirty_flag_journal); NULL otherwise, and the policy note's own token stands.
 */
const char *ntfsmac_session_serial_token(const ntfsmac_session_decision *d);

ntfsmac_dmn_status ntfsmac_session_decide(const ntfsmac_session_config *cfg, ntfsmac_journal *j,
					  const ntfsmac_probe_verdict *v, bool automatic,
					  bool request_ro, int64_t now,
					  bool (*session_live)(void *, uint64_t), void *live_ctx,
					  ntfsmac_session_decision *out);

/*
 * Remove the entry for expected->serial only if it is still the one `expected` describes (same
 * session_id and created; a stand-in with both 0 matches a corrupt entry). ERR_PATH_CONDITION
 * when another entry is there now, NOT_FOUND when none. Serialised with the entry creation of
 * ntfsmac_session_begin(): an entry that appeared after the caller looked is never removed.
 * Every removal that follows a gate or a slow step uses this, not ntfsmac_journal_remove().
 */
ntfsmac_journal_status ntfsmac_journal_remove_if(ntfsmac_journal *j,
						 const ntfsmac_journal_entry *expected,
						 ntfsmac_journal_removal path, int64_t now);
/*
 * T-M7-151: after a removal that did not return OK: has the volume of `expected` no entry any more? True when
 * only a sync failed after the rename (journal.h, ERR_IO): the next attach finds no entry, but a power cut may
 * bring it back, so the removal is still not "done". False when an entry is there or cannot be read. For what
 * the user is told, never for a decision about the volume.
 */
bool ntfsmac_journal_entry_gone(ntfsmac_journal *j, const ntfsmac_journal_entry *expected);

/* Binding (ADR-020), pure parts. */
typedef enum ntfsmac_bind_result {
	NTFSMAC_BIND_OK = 0,
	NTFSMAC_BIND_APPLE_MOUNTED, /* only Apple's read-only driver has the disk: ro */
	NTFSMAC_BIND_OTHER_MOUNTED, /* another file system has it: Failed */
	NTFSMAC_BIND_DISK_CHANGED,  /* not the object the probe ran on (BSD name, DAMediaPath) */
	NTFSMAC_BIND_NO_ANSWER      /* no description, or no DAMediaPath now or at probe time: fail closed */
} ntfsmac_bind_result;
ntfsmac_bind_result ntfsmac_bind_check_disk(const char *probed_bsd, const char *probed_media_path,
					    const ntfsmac_disk_info *now,
					    ntfsmac_dmn_status describe_status);
bool ntfsmac_bind_same_device(const ntfsmac_dev_id *a, const ntfsmac_dev_id *b);

/* Clear O_NONBLOCK, O_APPEND and O_ASYNC on `fd`; F_SETFL only when one is set (device nodes refuse it). */
int ntfsmac_fd_reset_flags(int fd);

typedef struct ntfsmac_session ntfsmac_session; /* opaque, one per mounted volume */

/* Everything the attach flow knows at step 6. */
typedef struct ntfsmac_session_begin_in {
	const char *bsd;                   /* "disk4s1"; validated again here */
	const ntfsmac_probe_verdict *verdict;
	ntfsmac_policy_decision decision;  /* RW or RO; REFUSE is E_INVAL */
	int probe_fd;                      /* descriptor A; the session owns it from the call on */
	uint8_t block0[NTFSMAC_BLOCK0_BYTES]; /* first 4096 bytes read through A before the probe ran */
	char media_path[NTFSMAC_DISK_MEDIA_PATH_SIZE]; /* DAMediaPath at probe time; "": none */
} ntfsmac_session_begin_in;

/* Why the session is ro although rw was decided. Fixed texts only. */
typedef enum ntfsmac_session_reason {
	NTFSMAC_SREASON_NONE = 0,          /* rw as decided, or ro as decided */
	NTFSMAC_SREASON_OTHER_DRIVER,      /* Apple's driver has the disk mounted: ro */
	NTFSMAC_SREASON_JOURNAL,           /* the entry could not be created (or exists): ro */
	NTFSMAC_SREASON_BINDING,           /* the writable descriptor did not match the probe: ro, nothing was written */
	NTFSMAC_SREASON_MARKER_FAILED,     /* "could not mark the volume; mounted read-only" */
	NTFSMAC_SREASON_MARKER_INTERRUPTED, /* the same, and a write may have been cut (section 3.6) */
	NTFSMAC_SREASON_BINDING_AFTER_MARK  /* sector 0 differs after volmark: the flag may be on the disk
					     * (repair --clear-dirty applies), unlike BINDING */
} ntfsmac_session_reason;

typedef struct ntfsmac_session_start {
	ntfsmac_vol_mode mode;     /* the mode the worker gets: RO or RW; NONE on E_DENIED */
	ntfsmac_session_reason reason;
	ntfsmac_vol_reason failed; /* on E_DENIED: NTFSMAC_VREASON_BINDING, or _SPAWN when volmark
				    * could not be reaped after SIGKILL */
	uint64_t session_id;       /* 0 for a ro session without an entry */
	/*
	 * T-M7-30: `volmark set` was killed and not reaped (E_BUSY, exit code -4): a process that may
	 * still write to the device. The device is not proven free (ntfsmac_session_device_free()).
	 */
	bool device_held;
} ntfsmac_session_start;

/*
 * Section 4.1 step 6 and section 3.6 "Ordering in the daemon", steps 1 and 2. For rw:
 *   journal entry (marker pending), synced
 *   -> open B (O_RDWR) while A is open; identity(A) == identity(B) and the first 4096 bytes
 *      through B equal block0; only then close A
 *   -> volmark set (--expect-serial/--expect-sectors from the verdict; 20 s until `w`, then up
 *      to 120 s, enforced by the spawn module); exit 0
 *   -> first 4096 bytes through B equal block0 again
 *   -> journal marker=set, synced
 * Any failure on that path closes B, records marker=failed where the entry exists, opens a fresh
 * O_RDONLY descriptor, binds it again (identity, bytes, Disk Arbitration) and returns mode RO
 * with the reason; no worker ever writes in that attach. Before any of this the Disk Arbitration
 * description must show the same disk (BSD name and DAMediaPath) with no mount path; Apple's
 * read-only mount gives ro, another mount gives E_DENIED. For ro the session uses A itself after
 * resetting its flags and checking the first 4096 bytes again; no entry, no volmark.
 * Returns OK with `*out` set (also for a ro fallback), E_DENIED (`res->failed`) or E_INVAL.
 * On any return the probe descriptor is no longer the caller's: it is closed or owned by `*out`.
 */
ntfsmac_dmn_status ntfsmac_session_begin(const ntfsmac_session_sys *sys,
					 const ntfsmac_session_config *cfg, ntfsmac_journal *j,
					 const ntfsmac_session_begin_in *in,
					 ntfsmac_session **out, ntfsmac_session_start *res);

int ntfsmac_session_device_fd(const ntfsmac_session *s); /* the descriptor for the worker */
/* For the tests and the VM driver journal_vm.c; the daemon takes `res->mode` of ntfsmac_session_begin(). */
ntfsmac_vol_mode ntfsmac_session_mode(const ntfsmac_session *s);
uint64_t ntfsmac_session_id(const ntfsmac_session *s);   /* 0 without an entry (ro) */
/* True while the session holds a journal entry (a rw session): for the live-session gate. */
bool ntfsmac_session_owns_entry(const ntfsmac_session *s);

/*
 * First `E` record, or a broken channel (section 7): journal state=write_error, synced.
 * Idempotent; a ro session has no entry and does nothing.
 */
ntfsmac_dmn_status ntfsmac_session_note_write_error(ntfsmac_session *s);
/*
 * Record in the session's journal entry the mount its worker made (T-M7-12): owner, f_fsid and
 * f_mntfromname from the mount table, so that a restart can tell this mount from any other with
 * the same name. Once per session; OK without an entry (a read-only session) or when it is
 * recorded already; E_INVAL for an empty or unprintable source; E_IO when the journal update
 * failed: the entry then stays without it, and a restart leaves the mount alone; or only the sync after
 * it failed and the entry has it, unless a power cut takes it away.
 */
ntfsmac_dmn_status ntfsmac_session_note_mount(ntfsmac_session *s, uint32_t owner, uint64_t fsid,
					      const char *from);

typedef enum ntfsmac_session_report {
	NTFSMAC_SREPORT_RO_CLOSED = 0,  /* ro session: nothing to settle */
	NTFSMAC_SREPORT_CLEAN,          /* "all data written" */
	NTFSMAC_SREPORT_CLEAN_NO_FLUSH, /* clean, but the drive did not confirm the flush (W or flush failed) */
	NTFSMAC_SREPORT_UNCLEAN,        /* no positive proof, or a failed device sync: entry and marker stay;
					 * or a failed removal of the entry: the marker is clear, `entry_gone` */
	NTFSMAC_SREPORT_CLEAR_FAILED    /* proof held, volmark clear failed: marker stays set, run chkdsk */
} ntfsmac_session_report;

typedef struct ntfsmac_session_end_result {
	ntfsmac_session_report report;
	bool entry_removed;
	bool entry_gone; /* UNCLEAN only: the removal failed, but the entry is not there (ntfsmac_journal_entry_gone()) */
	bool clear_interrupted; /* volmark clear failed or was cut after the go byte: the residual text of section 3.6 */
	/* T-M7-30: `volmark clear` was killed and not reaped (E_BUSY, exit code -4); see device_held above */
	bool device_held;
} ntfsmac_session_end_result;

/*
 * Section 4.5 step 3. A rw session is clean only if all hold: the positive proof of section 7
 * (ntfsmac_errwatch_clean_proof), the journal state is `open`, the daemon's
 * device sync (`fsync`) succeeded, and `volmark clear` exited 0 (skipped when marker=none).
 * Then the entry is removed (path 1). Anything less leaves the entry and the flag in place
 * ("silence is never success"). An `E` record or a protocol error also records state=write_error.
 * `force_unclean` (a stray mount, or a holder of the device that could not be cleared) is a hard
 * "not clean": the report is UNCLEAN and the entry and marker stay, whatever the proof and the
 * state of the journal entry say (also if recording state=write_error failed).
 * Closes the descriptor. The session stays allocated until ntfsmac_session_free().
 */
ntfsmac_dmn_status ntfsmac_session_end(ntfsmac_session *s, const ntfsmac_errwatch *w,
				       bool unmount_seen_first, int worker_exit_status, bool force_unclean,
				       ntfsmac_session_end_result *res);
void ntfsmac_session_free(ntfsmac_session *s); /* closes the descriptor if end() did not */

/*
 * T-M7-30: a volmark that was killed and not reaped may still hold the device, and no device check
 * can see it (it runs as `nobody`, not as the worker's user). These give the answer "device free"
 * of a session result: false when `device_held` is set, and for NULL. The volume record then keeps
 * a second sticky flag, `volmark_held`, that only the disk going (or a new disk under the name)
 * clears. Pure (claim.c).
 */
bool ntfsmac_session_device_free(const ntfsmac_session_start *res);
bool ntfsmac_session_end_device_free(const ntfsmac_session_end_result *res);
/*
 * M7-D03: what a begin puts on the volume record before its job on the journal queue ends, for the
 * next job there: the mode of the begun session (NONE when it was refused), and `*held`: its
 * `volmark set` was killed and not reaped and may hold the device (`volmark_held`, T-M7-30). Pure.
 */
ntfsmac_vol_mode ntfsmac_begin_publish(ntfsmac_dmn_status st, const ntfsmac_session_start *res, bool *held);
/*
 * End a session whose worker never started (T-M7-21): no worker process existed, so only volmark
 * wrote to the volume. The clean path of ntfsmac_session_end() without the proof of section 7:
 * device sync, `volmark clear` (skipped when marker=none), then the removal of the entry, in that
 * order; the first that fails stops it (UNCLEAN after a failed sync or removal, CLEAR_FAILED after a
 * failed clear). After a failed sync or clear the entry and the marker stay; after a failed removal the
 * marker is clear, and the entry stays or, with `entry_gone`, is in cleared/. An entry that is not in state `open`, or
 * whose marker is neither `set` nor `none`, stays (UNCLEAN). A ro session has nothing to settle (RO_CLOSED). Closes the descriptor.
 */
ntfsmac_dmn_status ntfsmac_session_abort_unstarted(ntfsmac_session *s,
						   ntfsmac_session_end_result *res);
#if defined(NTFSMAC_TEST_SEAMS)
/* Test seam: the marker the session holds for its entry (the journal file is not changed). */
void ntfsmac_session_test_set_marker(ntfsmac_session *s, ntfsmac_journal_marker m);
#endif

/*
 * A bound marker write outside a session (ADR-017 `repair --clear-dirty`). `in` is what was
 * captured before the gate probe ran on descriptor A (bsd, verdict, probe_fd, block0 read before
 * the probe, DAMediaPath), exactly as for ntfsmac_session_begin(); the call takes over probe_fd
 * and closes it. The fresh Disk Arbitration description must show the same disk and no mount
 * (Apple's included: the gate needs the volume unmounted), B (O_RDWR) must be the same device
 * with the same first 4096 bytes as before the probe, A is closed, volmark `op` runs on B with
 * the serial and sector count of the verdict, the first 4096 bytes are compared again and B is
 * closed. Volmark itself checks serial, sector count and flags (exits 15, 13) as well.
 * OK: volmark exited 0. Every failure: `*exit_code` says what happened to the disk
 * (ntfsmac_volmark_classify()). It is NTFSMAC_VOLMARK_EXIT_BINDING, with E_DENIED, when the binding
 * failed here (volmark was not started), else as in ntfsmac_spawn_volmark_op(): E_DENIED with -3 is a
 * volmark that could not be started (its sandbox profile, for example), not a wrong device. E_IO with
 * exit code 0: sector 0 changed during the run.
 */
ntfsmac_dmn_status ntfsmac_session_marker_write(const ntfsmac_session_sys *sys,
						const ntfsmac_session_begin_in *in,
						ntfsmac_volmark_op op, unsigned timeout_s,
						int *exit_code);

/* ------------------------------------------------------------------ */
/* Restart reconciliation (reconcile.c, T-M4-05)                       */
/* ------------------------------------------------------------------ */

/*
 * What reconcile decided for one journal entry (section 7, `ntfsmacd` crash).
 * The decision is pure (reconcile.c): it takes the journal entries and the
 * list of live mounts and gives one item per entry or per mount to act on.
 */
typedef enum ntfsmac_reconcile_action {
	NTFSMAC_RECONCILE_KEEP_ENTRY = 0, /* no writable live mount: entry stays, next mount is ro */
	NTFSMAC_RECONCILE_FORCE_UNMOUNT   /* a writable live mount of the entry: the entry stays too */
} ntfsmac_reconcile_action;

/*
 * One live mount, as the platform lister sees it. `mount_point` is the path
 * under /Volumes; it is a name the daemon created, never read from a disk.
 */
typedef struct ntfsmac_live_mount {
	char mount_point[128];   /* same size as ntfsmac_mountpoint.path */
	bool read_only;           /* MNT_RDONLY */
	/* T-M7-12: what the entry recorded at mount time is compared with these (struct statfs) */
	uint32_t owner;           /* f_owner */
	uint64_t fsid;            /* f_fsid */
	char from[NTFSMAC_JOURNAL_MOUNT_FROM_MAX + 1]; /* f_mntfromname; "" if longer or not printable */
} ntfsmac_live_mount;

/*
 * The callback gets the entry, the action and, for FORCE_UNMOUNT, the live
 * mount to unmount (NULL for KEEP_ENTRY). The pointer is valid only during
 * the call. A non-zero return stops the run.
 */
typedef int (*ntfsmac_reconcile_cb)(const ntfsmac_journal_entry *e,
				    ntfsmac_reconcile_action action,
				    const ntfsmac_live_mount *mount, void *ctx);

/* One decision of the pure planner. `mount_index` is -1 for KEEP_ENTRY. */
typedef struct ntfsmac_reconcile_item {
	size_t entry_index;
	ntfsmac_reconcile_action action;
	long mount_index;
} ntfsmac_reconcile_item;

/*
 * Pure planner. Every entry gets at least one item. Returns the number of
 * items written, or 0 when `cap` is below `n_entries + n_mounts`, the most it
 * can write.
 */
size_t ntfsmac_reconcile_plan(const ntfsmac_journal_entry *entries, size_t n_entries,
			      const ntfsmac_live_mount *mounts, size_t n_mounts,
			      ntfsmac_reconcile_item *items, size_t cap);

/* True if `mount_point` is /Volumes/<leaf> where <leaf> is the entry's label, or
 * the label followed by " 2" to " 99" (section 4.1 step 7). Pure. */
bool ntfsmac_reconcile_name_matches(const ntfsmac_journal_entry *e, const char *mount_point);

/*
 * True if `m` is the mount of the entry's session (T-M7-12): the name matches, and the entry
 * recorded the mount (has_mount) with the owner, f_fsid and source that `m` has now. An entry
 * without the record (format 1, or a daemon that stopped before it was written) matches nothing:
 * its mount is never unmounted, and the entry stays (the next mount is read-only).
 * Pure.
 */
bool ntfsmac_reconcile_mount_matches(const ntfsmac_journal_entry *e, const ntfsmac_live_mount *m);

/*
 * Owner decision 2026-11-26 (#9): a writable mount that has the name of a journal entry and is
 * the recorded mount of no entry is left mounted, with a warning. True for such a mount. Pure.
 */
bool ntfsmac_reconcile_left_alone(const ntfsmac_journal_entry *entries, size_t n_entries,
				  const ntfsmac_live_mount *m);
/* The number of mounts of `mounts` for which ntfsmac_reconcile_left_alone() is true. Pure. */
size_t ntfsmac_reconcile_count_left(const ntfsmac_journal_entry *entries, size_t n_entries,
				    const ntfsmac_live_mount *mounts, size_t n_mounts);
/*
 * The count of the last reconciliation run (every run that listed the journal sets it; the second
 * look of T-M7-43 keeps the larger of its own and the first look's; 0 before the first run). `doctor` reports it (NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED) and `status` shows it.
 * Thread safe.
 */
void ntfsmac_reconcile_set_left_mounted(size_t n);
size_t ntfsmac_reconcile_left_mounted(void);
/*
 * T-M7-43: the restart reconciliation did not see everything. Set by a run that failed (the journal
 * or the mount table could not be read; `skipped` 0) or that skipped journal entries whose file could
 * not be read (`skipped` their number). `doctor` reports it (NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE) and
 * `status` shows it. ntfsmac_reconcile_incomplete() sets `*skipped` (may be NULL). Thread safe.
 */
void ntfsmac_reconcile_set_incomplete(bool incomplete, size_t skipped);
bool ntfsmac_reconcile_incomplete(size_t *skipped);

/*
 * T-M7-43: an entry whose session may still get a mount after the first look: marker `set` or
 * `pending` (the worker of the earlier daemon may have been started) and no mount record. Pure.
 */
bool ntfsmac_reconcile_mount_may_come(const ntfsmac_journal_entry *e);

/*
 * T-M7-145: an entry whose recorded mount can come back. When a worker hangs, macOS can be busy with the
 * unmount for about 60 s; the mount is out of the table meanwhile, and it is listed again, without a worker,
 * when that unmount ends without success. True for an entry with a mount record that was written at or after
 * `boot` (when the Mac started, in seconds since the epoch; 0: not known, every record counts). A mount does
 * not outlive a restart of the Mac, and after one the same f_fsid can be that of a mount of the user. Pure.
 */
bool ntfsmac_reconcile_mount_may_return(const ntfsmac_journal_entry *e, int64_t boot);

/* A session of this daemon, as the later looks of the reconciliation must leave it alone. */
typedef struct ntfsmac_reconcile_live {
	uint64_t session_id;     /* its journal session id; 0 without an entry */
	char mount_point[128];   /* its mount point; "" if none */
} ntfsmac_reconcile_live;

/*
 * T-M7-43, the filter of the second look. Removes in place, keeping the order, every entry of
 * `entries[0..*n_entries)` whose session id is one of `live` (not 0), and every mount of
 * `mounts[0..*n_mounts)` whose mount point is one of `live` (not ""), and updates the two counts.
 * Either list may be NULL. Returns the number of entries and mounts removed. Pure.
 */
size_t ntfsmac_reconcile_drop_live(ntfsmac_journal_entry *entries, size_t *n_entries,
				   ntfsmac_live_mount *mounts, size_t *n_mounts,
				   const ntfsmac_reconcile_live *live, size_t n_live);

/* How a run is made (zero: the first look, with the default bound of the listing). */
typedef struct ntfsmac_reconcile_opts {
	size_t max_items;                   /* bound of the journal listing; 0: NTFSMAC_JOURNAL_LIST_MAX
					     * (tests use a small one) */
	const ntfsmac_reconcile_live *live; /* sessions of this daemon, left out of the run (second look) */
	size_t n_live;
	bool second;                        /* the second look: the counts of the first are kept (the larger
					     * left-mounted count, an incomplete mark of either run) instead
					     * of being replaced */
	bool back;                          /* T-M7-145: the look for recorded mounts that came back: only entries
					     * for which ntfsmac_reconcile_mount_may_return() is true are looked
					     * at, and no mount is counted as left mounted: one that has only
					     * the name of an entry is newer than the first look */
	int64_t boot;                       /* `boot` of ntfsmac_reconcile_mount_may_return() */
} ntfsmac_reconcile_opts;

/* What a run saw. */
typedef struct ntfsmac_reconcile_out {
	size_t unlisted;     /* entries over the bound of the listing */
	size_t skipped;      /* entries whose file could not be read */
	size_t left_mounted; /* this run's count of ntfsmac_reconcile_count_left() */
	size_t late;         /* entries for which ntfsmac_reconcile_mount_may_come() is true */
	size_t back;         /* entries for which ntfsmac_reconcile_mount_may_return() is true, also when this run
			      * unmounted the mount: that unmount can be the one that hangs */
} ntfsmac_reconcile_out;

/* Copy f_mntfromname (`src`, `srcsize` bytes) when it fits `cap` and is printable ASCII; else "". */
void ntfsmac_mount_from_copy(char *dst, size_t cap, const char *src, size_t srcsize);

/*
 * Read the journal, decide over the given live mounts, and call `cb` once per item (`opts` NULL: the
 * first look). A journal with more entries than the bound of the listing (`max_items`) is reconciled
 * on the entries that were listed; the run logs how many were left out and gives the number in
 * `out->unlisted`. Entries left out stay as they are: a mount of such a volume still finds its entry
 * by serial and is decided from it (T-M7-15). Every run sets the counts of `doctor` and `status`
 * (ntfsmac_reconcile_left_mounted(), ntfsmac_reconcile_incomplete(); see `second`); `out->skipped`
 * gives the entries that could not be read (T-M7-43). `out` may be NULL.
 */
ntfsmac_dmn_status ntfsmac_reconcile_run_opts(ntfsmac_journal *j, const ntfsmac_live_mount *mounts,
					      size_t n_mounts, const ntfsmac_reconcile_opts *opts,
					      ntfsmac_reconcile_cb cb, void *ctx,
					      ntfsmac_reconcile_out *out);
/* The same over the platform lister; a lister that fails fails the run and marks it incomplete. */
ntfsmac_dmn_status ntfsmac_reconcile_run_live(ntfsmac_journal *j, const ntfsmac_reconcile_opts *opts,
					      ntfsmac_reconcile_cb cb, void *ctx,
					      ntfsmac_reconcile_out *out);

/*
 * Platform lister (macOS: getfsstat(MNT_NOWAIT) through ntfsmac_mounts_read() of mounts.c, no
 * call into the served file system). Fills a new array; the caller frees it with free(). E_IO when
 * the table could not be read, E_RANGE when it is over NTFSMAC_MW_LIST_ROWS_MAX rows. Not
 * implemented off macOS (E_NOTIMPL).
 */
ntfsmac_dmn_status ntfsmac_reconcile_list_mounts(ntfsmac_live_mount **out, size_t *n);

/* ------------------------------------------------------------------ */
/* Conflict detection and doctor (conflict.c, doctor.c, T-M4-07)       */
/* ------------------------------------------------------------------ */

/* Fixed bundle directory of third-party file systems on macOS. */
#define NTFSMAC_FS_DIR_DEFAULT "/Library/Filesystems"

/* Kinds of other NTFS drivers. The CLI has the text for each (reasons.c). */
typedef enum ntfsmac_conflict_kind {
	NTFSMAC_CONFLICT_NONE = 0,
	NTFSMAC_CONFLICT_PARAGON,  /* ufsd_NTFS.fs */
	NTFSMAC_CONFLICT_TUXERA,   /* tuxera_ntfs.fs */
	NTFSMAC_CONFLICT_OTHER     /* any other non-Apple "*ntfs*.fs" bundle */
} ntfsmac_conflict_kind;

typedef struct ntfsmac_conflict_report {
	bool passive;             /* another NTFS driver is installed (section 8.4) */
	unsigned drivers_found;   /* count; names are fixed strings, never disk-derived */
	unsigned kind_mask;       /* bit (1u << kind) for each kind found at least once */
} ntfsmac_conflict_report;

/*
 * Pure rule: classify one directory entry name of /Library/Filesystems.
 * Case is ignored. macFUSE, fuse-t, our own names (`ntfsmac*`) and Apple's
 * `ntfs.fs` are not conflicts. NTFSMAC_CONFLICT_NONE for anything else.
 */
ntfsmac_conflict_kind ntfsmac_conflict_classify(const char *name);

/*
 * Scan `fs_dir` (a directory of bundles). Counts each entry that is a
 * directory (symbolic links followed) and classifies as a conflict. A
 * missing `fs_dir` means no driver. Any other read error gives E_IO and
 * `passive` true: when the daemon cannot tell, it stays out of the way.
 * `out` is always filled.
 */
ntfsmac_dmn_status ntfsmac_conflict_scan(const char *fs_dir, ntfsmac_conflict_report *out);

/* Scan NTFSMAC_FS_DIR_DEFAULT. */
ntfsmac_dmn_status ntfsmac_conflict_detect(ntfsmac_conflict_report *out);

/* Passive-mode gates (section 8.4); `r` NULL is treated as passive. */
bool ntfsmac_passive_allows_claim(const ntfsmac_conflict_report *r); /* the dissent and the automatic attach */
/*
 * `ntfsmac mount` in passive mode: OK only when no file system has the
 * volume mounted now (`volume_mounted_by_other`, from DAVolumePath);
 * E_DENIED otherwise. In active mode always OK here.
 */
ntfsmac_dmn_status ntfsmac_passive_check_manual_mount(const ntfsmac_conflict_report *r,
						      bool volume_mounted_by_other);

/* ---- doctor (doctor.c, setup_facts.c) ---- */

/* Oldest macFUSE the product accepts (ADR-013). */
#define NTFSMAC_MACFUSE_MIN_MAJOR 5
#define NTFSMAC_MACFUSE_MIN_MINOR 5
#define NTFSMAC_MACFUSE_MIN_PATCH 0

typedef struct ntfsmac_version {
	unsigned major, minor, patch;
} ntfsmac_version;

/* Pure: parse "5.5.0", "5.5" or "5.5.1-beta" (text after the digits is ignored). */
bool ntfsmac_version_parse(const char *s, ntfsmac_version *out);
/* Pure: -1, 0 or 1. */
int ntfsmac_version_cmp(const ntfsmac_version *a, const ntfsmac_version *b);
/*
 * Pure: find `<key>KEY</key><string>VALUE</string>` in an XML property list
 * and copy VALUE (at most cap - 1 bytes). False if absent, too long or not
 * XML (a binary plist is not parsed).
 */
bool ntfsmac_plist_string(const char *buf, size_t len, const char *key, char *out,
			  size_t cap);

/* Codes of `doctor` findings. The CLI maps them to text; ntfsmac_report_doctor_name() gives each its name. */
typedef enum ntfsmac_doctor_code {
	NTFSMAC_DOCTOR_MACFUSE_INSTALLED = 1, /* macfuse.fs bundle present */
	NTFSMAC_DOCTOR_MACFUSE_VERSION,       /* value = major * 10000 + minor * 100 + patch */
	NTFSMAC_DOCTOR_MACFUSE_EXTENSION,     /* value = ntfsmac_doctor_ext_state */
	NTFSMAC_DOCTOR_CONFLICT_NONE,         /* no other NTFS driver (ok) */
	NTFSMAC_DOCTOR_CONFLICT_PARAGON,      /* found, passive mode (not ok) */
	NTFSMAC_DOCTOR_CONFLICT_TUXERA,
	NTFSMAC_DOCTOR_CONFLICT_OTHER,
	NTFSMAC_DOCTOR_CONFLICT_UNREADABLE,   /* the bundle directory could not be read */
	NTFSMAC_DOCTOR_JOURNAL_ENTRIES,       /* value = entries, without those of a session that is mounted
					       * read/write now (`in_use`); not ok if any (next mount ro) */
	NTFSMAC_DOCTOR_JOURNAL_CORRUPT,       /* value = unreadable entries; not ok if any */
	NTFSMAC_DOCTOR_JOURNAL_CLEARED,       /* value = tombstones kept; always ok */
	NTFSMAC_DOCTOR_JOURNAL_UNREADABLE,    /* the journal directory could not be opened */
	NTFSMAC_DOCTOR_NOTIFY_DELIVERY,       /* value = ntfsmac_banner_value(); ok when no banner yet */
	/*
	 * value = entries in the journal directory; only sent (not ok) when they are
	 * NTFSMAC_JOURNAL_SOFT_MAX or more, or more than one listing holds (then JOURNAL_ENTRIES counts
	 * only the listed ones). The text names `journal-clear` (T-M7-15).
	 */
	NTFSMAC_DOCTOR_JOURNAL_LARGE,
	NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, /* value = writable mounts left mounted at the restart
					       * (ntfsmac_reconcile_left_mounted()); not ok if any */
	NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY,     /* value = ntfsmac_lib_fail (0 ok): only root can replace
					       * macFUSE's libfuse, which every worker loads (T-M7-50);
					       * not sent when the macFUSE bundle is missing */
	NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE,  /* T-M7-43: not ok when the restart reconciliation failed
					       * or skipped entries (ntfsmac_reconcile_incomplete());
					       * value = the skipped entries, 0 for a failed run */
	NTFSMAC_DOCTOR_DISK_ACCESS            /* T-M7-162: value = ntfsmac_disk_access; not ok for MISSING and
					       * REFUSED */
} ntfsmac_doctor_code;

/* May the daemon read the devices of external disks (Full Disk Access, section 8.4)? */
typedef enum ntfsmac_disk_access {
	NTFSMAC_ACCESS_OK = 0,
	NTFSMAC_ACCESS_MISSING,    /* the daemon has no Full Disk Access */
	NTFSMAC_ACCESS_REFUSED,    /* macOS refused the daemon the last disk it opened */
	NTFSMAC_ACCESS_UNKNOWN     /* could not be determined */
} ntfsmac_disk_access;
/* After each open of a disk at its attach: was it refused (EPERM)? For DISK_ACCESS. Any thread. */
void ntfsmac_disk_access_note(bool refused);

typedef enum ntfsmac_doctor_ext_state {
	NTFSMAC_EXT_UNKNOWN = 0,   /* could not be determined */
	NTFSMAC_EXT_ENABLED,
	NTFSMAC_EXT_NOT_APPROVED,  /* the switch in System Settings is off */
	NTFSMAC_EXT_NOT_FOUND      /* macOS gives no module of that name (not registered, or FSKit has an error) */
} ntfsmac_doctor_ext_state;

/*
 * Reads the answer of NTFSMAC_EXT_QUERY_ARGV (T-M4-07, T-M7-163; section 8.4): mount(8) asks FSKit for the
 * module and says so when the switch in System Settings is off. It can mount nothing: the source does not
 * exist, below a directory that only root can change. `buf` is the whole output, stdout and stderr. What is
 * not one of the known answers, or is over NTFSMAC_EXT_OUT_MAX bytes: NTFSMAC_EXT_UNKNOWN. The election mark
 * of `pluginkit` is not used: it says nothing about the switch.
 */
/*
 * Asks `query` (which gets the time that is left, in ms) for the state, for `wait_ms` in all. "Not found" is also
 * what mount says while FSKit starts or has another error, so it is asked again every NTFSMAC_EXT_PAUSE_MS. One
 * that stays is the answer, also when the last try was too slow to say anything: the worker's mount would ask
 * FSKit the same, and would leave the volume with an open session.
 */
#define NTFSMAC_EXT_PAUSE_MS 500u
ntfsmac_doctor_ext_state ntfsmac_ext_ask(ntfsmac_doctor_ext_state (*query)(void *ctx, unsigned wait_ms), void *ctx,
					 unsigned wait_ms, uint64_t (*now_ms)(void), void (*sleep_ms)(unsigned ms));
#define NTFSMAC_EXT_OUT_MAX 4096u
#define NTFSMAC_EXT_MODULE_ID "io.macfuse.app.fsmodule.macfuse-local"
#define NTFSMAC_EXT_QUERY_ARGV \
	{(char *)"/sbin/mount", (char *)"-F", (char *)"-t", (char *)"macfuse-local", \
	 (char *)"/var/empty/none", (char *)"/var/empty", NULL}
ntfsmac_doctor_ext_state ntfsmac_doctor_ext_parse(const char *buf, size_t len);

/* One `doctor` finding: a fixed code, mapped to text by the CLI. */
typedef struct ntfsmac_doctor_finding {
	int code;                 /* ntfsmac_doctor_code */
	bool ok;
	long value;               /* meaning per code above; 0 if none */
} ntfsmac_doctor_finding;

typedef int (*ntfsmac_doctor_cb)(const ntfsmac_doctor_finding *f, void *ctx);

/* Source of the extension state. It needs a system query that is not plain
 * POSIX, so the daemon supplies it (T-M4-08); NULL means unknown. */
typedef ntfsmac_doctor_ext_state (*ntfsmac_doctor_ext_fn)(void *ctx);

typedef struct ntfsmac_doctor_env {
	const char *fs_dir;       /* NULL: NTFSMAC_FS_DIR_DEFAULT */
	const char *journal_dir;  /* NULL: NTFSMAC_JOURNAL_DEFAULT_DIR */
	ntfsmac_doctor_ext_fn ext_fn;
	void *ext_ctx;
	size_t journal_list_max;  /* tests: the bound of the journal listing; 0: the default */
	size_t journal_soft_max;  /* tests: the warning limit of JOURNAL_LARGE; 0: NTFSMAC_JOURNAL_SOFT_MAX */
	const char *lib_path;     /* NULL: NTFSMAC_LIBFUSE_PATH (T-M7-50) */
	uid_t lib_owner;          /* tests: an owner accepted besides root; 0 (root only) in production */
	/*
	 * T-M7-150: does the entry belong to a session of this daemon whose volume is mounted read/write now?
	 * Its clean end removes it, so it is not "left open". Not asked for an entry with a write error, which
	 * always counts. NULL: every entry counts.
	 */
	bool (*in_use)(void *ctx, const ntfsmac_journal_entry *e);
	void *in_use_ctx;
	int (*access_fn)(void);   /* tests: 0 or an errno instead of the open that asks for Full Disk Access */
} ntfsmac_doctor_env;

/*
 * Run every check and call `cb` once per finding; a non-zero return of `cb`
 * stops the run (still status OK). `env` NULL means all defaults.
 * Checks read only; a missing journal directory is not created.
 */
ntfsmac_dmn_status ntfsmac_doctor_run_env(const ntfsmac_doctor_env *env,
					  ntfsmac_doctor_cb cb, void *ctx);
/*
 * The first part of the run (setup_facts.c, T-M7-180): macFUSE, its library and other NTFS drivers, what can be
 * seen without the daemon. `env` and `cb` are not NULL. Non-zero when `cb` stopped it.
 */
int ntfsmac_doctor_run_setup(const ntfsmac_doctor_env *env, ntfsmac_doctor_cb cb, void *ctx);

/*
 * T-M7-50: only root can replace the library every worker loads. `path` is walked from `/` with
 * lstat: every directory on the way is a real directory (not a symbolic link) owned by root or by
 * `owner` and not writable by group or others (a missing directory ends the walk, and the file is
 * then missing); the file is such a regular file, or a symbolic link whose target is an absolute
 * path or a bare name in the same directory, whose target's directory passes the same walk and
 * whose target is such a regular file and not a link (no other link is followed). The rule of
 * lib_root_only in packaging/scripts/preinstall, except that this walk checks owner, mode and
 * link only and not access control lists (the shell check refuses an "allow" entry; ARCHITECTURE.md
 * section 10). `owner` is 0 in production. True when it holds; `out` (may be NULL) names the
 * first component that failed and why. Only reads.
 */
#define NTFSMAC_LIBFUSE_PATH "/usr/local/lib/libfuse.2.dylib"
#define NTFSMAC_LIB_PATH_MAX 1024u
typedef enum ntfsmac_lib_fail {
	NTFSMAC_LIB_OK = 0,
	NTFSMAC_LIB_BAD_PATH,      /* not absolute, too long, or an empty, `.` or `..` component */
	NTFSMAC_LIB_UNREADABLE,    /* lstat or readlink failed (not ENOENT) */
	NTFSMAC_LIB_DIR_LINK,      /* a directory on the way is a symbolic link */
	NTFSMAC_LIB_NOT_DIR,       /* a component on the way is not a directory */
	NTFSMAC_LIB_DIR_WRITABLE,  /* a directory of another owner, or writable by group or others */
	NTFSMAC_LIB_LINK_RELATIVE, /* the link's target is relative and not a name in its directory */
	NTFSMAC_LIB_LINK_TO_LINK,  /* the link's target is a link itself */
	NTFSMAC_LIB_NOT_FILE,      /* the library is missing or not a regular file */
	NTFSMAC_LIB_FILE_WRITABLE  /* the library has another owner, or group or others may write it */
} ntfsmac_lib_fail;
typedef struct ntfsmac_lib_check {
	ntfsmac_lib_fail fail;
	char bad[NTFSMAC_LIB_PATH_MAX]; /* the component that failed ("" when OK) */
} ntfsmac_lib_check;
bool ntfsmac_lib_root_only(const char *path, uid_t owner, ntfsmac_lib_check *out);
const char *ntfsmac_lib_fail_name(ntfsmac_lib_fail f);

/* The macFUSE facts that `doctor` and the attach pre-flight share. `fs_dir` NULL: the default. */
bool ntfsmac_macfuse_installed(const char *fs_dir); /* <fs_dir>/macfuse.fs is a directory */
/* The bundle's version (CFBundleShortVersionString, else CFBundleVersion); false if unreadable. */
bool ntfsmac_macfuse_version(const char *fs_dir, ntfsmac_version *out);

/* ---- attach pre-flight (preflight.c, T-M7-21) ---- */

/*
 * What must hold before a session starts (ARCHITECTURE.md section 7, macFUSE row): checked
 * after the policy decision and before the mount point, the journal entry and volmark exist.
 * Anything but GO means no session: the disk is left to the system, reason `macfuse`.
 */
typedef enum ntfsmac_preflight_result {
	NTFSMAC_PREFLIGHT_GO = 0,
	NTFSMAC_PREFLIGHT_MACFUSE_MISSING,  /* no macfuse.fs bundle */
	NTFSMAC_PREFLIGHT_MACFUSE_VERSION,  /* version unreadable, or below NTFSMAC_MACFUSE_MIN_* */
	NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED, /* the extension is not approved for the console user */
	NTFSMAC_PREFLIGHT_EXT_NOT_FOUND     /* macOS does not know the extension */
} ntfsmac_preflight_result;

/*
 * Pure. Not installed, version unknown or too old, NTFSMAC_EXT_NOT_APPROVED or _NOT_FOUND: no session.
 * NTFSMAC_EXT_ENABLED goes, and so does NTFSMAC_EXT_UNKNOWN (the helper timed out, or nobody is
 * at the console): owner decision 2026-12-01, the attach proceeds as before the pre-flight.
 */
ntfsmac_preflight_result ntfsmac_preflight_decide(bool installed, bool version_known,
						  const ntfsmac_version *have,
						  ntfsmac_doctor_ext_state ext);
const char *ntfsmac_preflight_result_name(ntfsmac_preflight_result r);

/*
 * The extension state for the pre-flight, through `fn` (the helper of section 8.4, bounded at
 * 3 s), for the console user `uid` (-1: unknown). An ENABLED answer is kept for
 * NTFSMAC_PREFLIGHT_EXT_CACHE_MS with the uid it was given for and answers without the helper for
 * that uid only (the approval is per user: fast user switching must not reuse it); an unknown uid
 * is never kept or matched. Any other answer drops what was kept, so that an approval given just
 * now counts at the next attach. An ENABLED answer is not kept when an answer whose helper run
 * started later was taken in already, or one that started in the same millisecond and was not
 * ENABLED. `now_ms` is the start of the call, on a monotonic clock. The helper runs with no lock
 * of this module held.
 */
#define NTFSMAC_PREFLIGHT_EXT_CACHE_MS 30000u
ntfsmac_doctor_ext_state ntfsmac_preflight_ext_state(ntfsmac_doctor_ext_fn fn, void *ctx,
						     long uid, uint64_t now_ms);
#if defined(NTFSMAC_TEST_SEAMS)
void ntfsmac_preflight_ext_forget(void); /* test seam: drop the kept answer */
#endif

/*
 * The macFUSE part of the pre-flight: the facts of `doctor` (bundle, version under `fs_dir`, NULL
 * for the default) and the extension state (asked only when the first two hold), then the
 * decision.
 */
ntfsmac_preflight_result ntfsmac_preflight_macfuse(const char *fs_dir, ntfsmac_doctor_ext_fn fn,
						   void *ctx, long uid, uint64_t now_ms);

/* ---- automount mode (config.c, T-M7-22) ---- */

/*
 * The setting of automount_mode (ARCHITECTURE.md section 3.6, owner decision 2026-12-02): a
 * root-only file that is not payload, so no upgrade replaces it; `uninstall.sh --purge-state`
 * removes it with the rest of /var/db/ntfs-macos. Its content is exactly `ro` or `auto`, with an
 * optional final newline.
 */
#define NTFSMAC_CFG_AUTOMOUNT_FILE "/var/db/ntfs-macos/automount-mode"
#define NTFSMAC_CFG_AUTOMOUNT_MAX 16 /* bytes read at most; a longer file is not valid */

typedef enum ntfsmac_cfg_status {
	NTFSMAC_CFG_ABSENT = 0, /* no file */
	NTFSMAC_CFG_OK,         /* a valid file; its value is in *ro */
	NTFSMAC_CFG_INVALID     /* a file that is there but cannot be trusted or read */
} ntfsmac_cfg_status;

/*
 * Reads the automount mode file `path` (opened with O_NOFOLLOW, checked with fstat on the
 * descriptor, at most NTFSMAC_CFG_AUTOMOUNT_MAX bytes read). ABSENT when it does not exist. OK,
 * with *ro set, for a regular file owned by `owner` (0 in the daemon; the unit test passes its own
 * uid), not writable by group or others, whose content is exactly `ro` or `auto` with an optional
 * final newline. INVALID for anything else: a symbolic link, another type, another owner, a
 * writable mode, another content, a read error; *why (when not NULL) then names the reason, a
 * fixed text. *ro is not changed unless OK.
 */
ntfsmac_cfg_status ntfsmac_cfg_automount_read(const char *path, uid_t owner, bool *ro,
					      const char **why);

typedef enum ntfsmac_cfg_source {
	NTFSMAC_CFG_FROM_ARGUMENT = 0, /* --automount-mode= on the command line */
	NTFSMAC_CFG_FROM_FILE,         /* the file, OK */
	NTFSMAC_CFG_FROM_DEFAULT,      /* no file: auto */
	NTFSMAC_CFG_FROM_INVALID_FILE  /* the file is INVALID: ro */
} ntfsmac_cfg_source;

/*
 * Pure. The precedence of section 3.6: an argument given on the command line wins (`arg_ro`);
 * else the file when OK (`file_ro`); else `auto` when it is ABSENT; else (INVALID) `ro`, the mode
 * that writes less. Returns true for `ro`; *src (when not NULL) says where the value came from.
 */
bool ntfsmac_cfg_automount_pick(bool arg_given, bool arg_ro, ntfsmac_cfg_status st, bool file_ro,
				ntfsmac_cfg_source *src);
const char *ntfsmac_cfg_source_name(ntfsmac_cfg_source s);

/* ------------------------------------------------------------------ */
/* Control socket (ctl.c, T-M4-04)                                     */
/* ------------------------------------------------------------------ */

/* Peer identity from LOCAL_PEERCRED and LOCAL_PEERPID, filled by ctl.c. */
typedef struct ntfsmac_ctl_peer {
	uid_t uid;
	pid_t pid;
	bool console_user;
	bool admin;
	/* LOCAL_PEERTOKEN (audit_token_t, 8 words). The signature check (ADR-019
	 * check 3) uses it, not the pid, so a reused pid cannot pass. */
	bool has_audit_token;
	uint32_t audit_token[8];
} ntfsmac_ctl_peer;

/*
 * The daemon core implements these; ctl.c authenticates the peer, parses one
 * request line and calls the matching function. Each writes one JSON reply
 * line into `reply` (at most `cap` bytes, NUL terminated) and returns the
 * status. `journal_clear` and `repair` are reached only after the checks of
 * section 3.4 (ADR-019). `version` has no function here: ctl.c answers it.
 */
typedef struct ntfsmac_ctl_ops {
	ntfsmac_dmn_status (*list)(void *ctx, char *reply, size_t cap);
	ntfsmac_dmn_status (*status)(void *ctx, const char *bsd, char *reply, size_t cap);
	/*
	 * `serial`: act only on the disk with this serial number, and only while the name is its name; any other
	 * answer is `disk_changed` (T-M7-174). NULL: the request did not say.
	 */
	ntfsmac_dmn_status (*mount)(void *ctx, const char *bsd, bool read_only, const uint64_t *serial,
				    char *reply, size_t cap);
	ntfsmac_dmn_status (*unmount)(void *ctx, const char *bsd, bool force, const uint64_t *serial,
				      char *reply, size_t cap);
	ntfsmac_dmn_status (*doctor)(void *ctx, char *reply, size_t cap);
	/*
	 * Called only after checks 1 to 4 of ADR-019 passed. Check 5 (volume gate,
	 * both confirmation fields match) belongs to the implementation, so it
	 * receives the typed fields: `confirm_label` is UTF-8, `confirm_serial` is
	 * exactly 8 upper-case hex digits (both already validated for shape).
	 */
	ntfsmac_dmn_status (*journal_clear)(void *ctx, const ntfsmac_ctl_peer *peer,
					    const char *bsd, const char *confirm_label,
					    const char *confirm_serial, char *reply, size_t cap);
	/* `action` is one of NTFSMAC_CTL_REPAIR_ACTION_LIST, never NONE. Same rules as above. */
	ntfsmac_dmn_status (*repair)(void *ctx, const ntfsmac_ctl_peer *peer, const char *bsd,
				     ntfsmac_ctl_repair_action action, const char *confirm_label,
				     const char *confirm_serial, char *reply, size_t cap);
	/*
	 * Check 2 of ADR-019: true if `pid` is a live probe, volmark or worker of
	 * this daemon. Every spawn runs in its own process group, so the pid is
	 * also the process group id of that child. NULL means "cannot tell": the
	 * privileged requests are then refused (fail closed).
	 */
	bool (*is_spawned)(void *ctx, pid_t pid);
} ntfsmac_ctl_ops;

typedef struct ntfsmac_ctl ntfsmac_ctl; /* opaque */

/* Started by ntfsmac_ctl_start_env() (ctl_priv.h). */
void ntfsmac_ctl_stop(ntfsmac_ctl *c);

/*
 * One daemon per machine (instance.c, T-M7-35). The lock file is NTFSMAC_INSTANCE_LOCK_NAME in
 * the parent directory of the journal directory: /var/db/ntfs-macos/ntfsmacd.lock for the
 * default journal. Never in /var/run, which group daemon may write.
 */
#define NTFSMAC_INSTANCE_LOCK_NAME "ntfsmacd.lock"
/* The lock path for `journal_dir` (absolute). false if it does not fit or the name is relative. */
bool ntfsmac_instance_lock_path(const char *journal_dir, char *out, size_t cap);
/*
 * open(O_RDWR | O_CREAT | O_NOFOLLOW | O_CLOEXEC, 0600), then a regular file owned by the
 * effective uid with one link, then flock(LOCK_EX | LOCK_NB). OK: `*fd_out` holds the lock; keep
 * it open for the life of the process. E_BUSY: another descriptor holds it (another daemon runs;
 * two open() calls conflict inside one process too). E_DENIED: not such a file. E_IO: open or
 * flock failed (errno says why). `*fd_out` is -1 on every failure.
 */
ntfsmac_dmn_status ntfsmac_instance_lock(const char *path, int *fd_out);

/* ------------------------------------------------------------------ */
/* Privileged requests (ctl_journal.c, T-M4-14)                        */
/* ------------------------------------------------------------------ */

/*
 * `journal_clear` and `repair --clear-dirty` behind the five checks of ADR-019. Checks 1 to 4
 * are done by ctl.c before these functions run (and only on the XPC door); check 5, the
 * policy gates (section 3.2) and the typed label and serial, is done here. The fresh probe and
 * the writes are the daemon's, so they come in through ntfsmac_priv_sys. The functions fit
 * ntfsmac_ctl_ops.journal_clear and .repair with `ctx` pointing to a ntfsmac_priv; T-M4-08's
 * ops table calls them from small wrappers, on the volume's queue or under the daemon's lock
 * for the volume registry (they serialise among themselves with one mutex and nothing more).
 * A repair `sync_mirror` is handed to ntfsmac_priv_repair_mirror() (ctl_repair_mirror.c, T-M4-16).
 */
typedef struct ntfsmac_priv_volume {
	bool mounted;    /* Mounting, Mounted or Unmounting, in any mode */
	bool mounted_rw; /* mounted read/write now */
	/*
	 * T-M7-81: an attach is probing the disk now (Probing). What it finds is not known yet, and it
	 * mounts the volume next: both repair actions are refused (reason `mounted`) before any probe.
	 */
	bool probing;
	/*
	 * M7-F06 (T-M7-66): a process may still hold the device: a volmark killed and not reaped
	 * (`volmark_held`, T-M7-30) or a device not proven free since a clean-up (`device_busy`,
	 * T-M7-11). Both repair actions are then refused (reason `device_busy`) before any probe.
	 */
	bool held;
} ntfsmac_priv_volume;

/*
 * What a fresh probe leaves behind for the write that may follow (section 4.1 steps 4 and 6):
 * descriptor A, still open, the first 4096 bytes read through it before the probe ran, and the
 * DAMediaPath of the disk at that time.
 */
typedef struct ntfsmac_priv_bind {
	int fd; /* -1 when nothing is held */
	uint8_t block0[NTFSMAC_BLOCK0_BYTES];
	char media_path[NTFSMAC_DISK_MEDIA_PATH_SIZE];
} ntfsmac_priv_bind;

typedef struct ntfsmac_priv_sys {
	void *ctx;
	/* The daemon's record of `bsd`. false: no such volume. */
	bool (*volume)(void *ctx, const char *bsd, ntfsmac_priv_volume *out);
	/*
	 * A probe run for this request on the volume: open A (O_RDONLY), read block 0, note the
	 * DAMediaPath, run ntfsmac_spawn_probe() on A. A stays open in `bind` (fd -1 on failure).
	 */
	ntfsmac_dmn_status (*probe_fresh)(void *ctx, const char *bsd, ntfsmac_probe_verdict *out,
					  ntfsmac_priv_bind *bind);
	/*
	 * T-M7-81: tell the registry the reason codes of a fresh probe of `bsd`, and get the codes of
	 * all probes of this attached disk (ntfsmac_volrec_add_codes()); 0 if it has no such volume. It
	 * is asked after the probe, so that an attach that ended in the meantime counts. This request
	 * is not on the volume's queue: if another disk took the name since the probe, that disk gets
	 * the codes too, which can only refuse a repair. NULL: nothing is known of earlier probes.
	 * false: an attach is probing the disk at this moment, so `*known` can lack what it finds, and
	 * no repair is made.
	 */
	bool (*known_codes)(void *ctx, const char *bsd, uint32_t fresh, uint32_t *known);
	/* Close the descriptor in `bind` and set it to -1 (every path that does not write). May be NULL. */
	void (*bind_release)(void *ctx, ntfsmac_priv_bind *bind);
	/* Is a volume, on any BSD name, Mounting or Mounted with this journal session id? */
	bool (*session_live)(void *ctx, uint64_t session_id);
	/*
	 * Bound `volmark clear-repair` (ntfsmac_session_marker_write) on the descriptor in `bind`,
	 * which it takes over and closes. *exit_code as there.
	 */
	ntfsmac_dmn_status (*clear_dirty)(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
					  ntfsmac_priv_bind *bind, int *exit_code);
	/*
	 * Bound `volmark sync-mirror` (T-M4-16, same contract as clear_dirty). NULL: the request is
	 * answered NOTIMPL and nothing is probed.
	 */
	ntfsmac_dmn_status (*sync_mirror)(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
					  ntfsmac_priv_bind *bind, int *exit_code);
	int64_t (*now)(void *ctx);
	/*
	 * M7-F06: the repair's own volmark (clear_dirty or sync_mirror) returned E_BUSY with exit code
	 * -4: it was killed and not reaped and may still hold the device. The record of `bsd` keeps
	 * `volmark_held` until the disk goes, as after a session's volmark (T-M7-30). May be NULL.
	 */
	void (*volmark_held)(void *ctx, const char *bsd);
} ntfsmac_priv_sys;

typedef struct ntfsmac_priv {
	const ntfsmac_priv_sys *sys;
	ntfsmac_journal *journal;
} ntfsmac_priv;

ntfsmac_dmn_status ntfsmac_priv_journal_clear(void *priv, const ntfsmac_ctl_peer *peer,
					      const char *bsd, const char *confirm_label,
					      const char *confirm_serial, char *reply, size_t cap);
ntfsmac_dmn_status ntfsmac_priv_repair(void *priv, const ntfsmac_ctl_peer *peer, const char *bsd,
				       ntfsmac_ctl_repair_action action, const char *confirm_label,
				       const char *confirm_serial, char *reply, size_t cap);

/*
 * The `journal` member that the `status` reply carries for a volume that has a journal entry
 * (T-M4-08 puts it into the reply), so that the CLI can show the specific warning of ADR-017
 * BEFORE it asks for the typed confirmation and the password:
 *   "journal":{"marker":"set","state":"write_error","warning":"write_error","left_open":"2026-11-17T08:00:00Z"}
 * `warning` is none, write_error or lost_flush (ntfsmac_policy_journal_clear_warning(), with the
 * last probe of the volume, which may be NULL); `left_open` is the creation time of the entry in
 * UTC. With `unreadable`, `e` is the stand-in of ntfsmac_session_entry(). Its marker, state and time
 * are not those of the entry, so the member says only this (T-M7-103):
 *   "journal":{"state":"unreadable","warning":"unreadable"}
 * Fixed words and a formatted time only. Returns the number of bytes written (without the NUL), or 0
 * if `e` is NULL or `cap` is too small.
 */
size_t ntfsmac_priv_journal_member(const ntfsmac_journal_entry *e, bool unreadable,
				   const ntfsmac_probe_verdict *last, char *buf, size_t cap);

/*
 * The `name_check` member of the reply to a repair that was made (T-M7-81), with the comma before it:
 * `,"name_check":"timed_out"` if the name walk of this verdict ran out of time, else "" (no member).
 * The gates accept such a verdict, so the reply must let the CLI say that a part of the volume was
 * not looked at. For `sync_mirror` it covers the probe before the write and the one after it.
 */
const char *ntfsmac_priv_name_check_member(const ntfsmac_probe_verdict *v);

/* Fixed wire name of a policy gate result, the `reason` of a refusal ("probe_not_clean"). */
const char *ntfsmac_priv_gate_name(ntfsmac_policy_gate g);

/*
 * `repair` with action `sync_mirror` (ctl_repair_mirror.c, T-M4-16, ADR-021, section 3.7): fresh
 * probe, gate ntfsmac_policy_gate_sync_mirror(), the bound write by `ntfsmac-volmark sync-mirror`,
 * then a fresh probe whose state goes into the reply:
 *   {"ok":true,"result":"repaired","state":"clean","journal_entry":"untouched"}
 * and ntfsmac_priv_name_check_member() after it if a name walk ran out of time.
 * The journal is neither read nor written. Called by ntfsmac_priv_repair() with the mutex of the
 * privileged requests held, after its argument checks (so `p`, `bsd`, the strings and `reply` are
 * not NULL); the reply conventions are those of ntfsmac_priv_repair().
 */
ntfsmac_dmn_status ntfsmac_priv_repair_mirror(ntfsmac_priv *p, const char *bsd,
					      const char *confirm_label, const char *confirm_serial,
					      char *reply, size_t cap);

/* Shared by ctl_journal.c and ctl_repair_mirror.c (fixed-word replies of the privileged requests). */
ntfsmac_dmn_status ntfsmac_priv_refuse(char *reply, size_t cap, const char *reason);
ntfsmac_dmn_status ntfsmac_priv_failed(char *reply, size_t cap, ntfsmac_dmn_status st,
				       const char *reason);
bool ntfsmac_priv_confirmation_ok(const ntfsmac_probe_verdict *v, const char *label,
				  const char *serial);
void ntfsmac_priv_release_bind(const ntfsmac_priv *p, ntfsmac_priv_bind *bind);
/*
 * probe_fresh, and known_codes after a probe that gave a verdict: what one request finds is known to
 * the next one. The codes and the state of the disk go into `in` (NULL: not a repair):
 * `earlier_codes`, and `mounted` when an attach is probing the disk now.
 */
ntfsmac_dmn_status ntfsmac_priv_probe(const ntfsmac_priv *p, const char *bsd, ntfsmac_probe_verdict *v,
				      ntfsmac_priv_bind *bind, ntfsmac_policy_repair_input *in);
/* M7-F06: after a repair write, tell the registry of a volmark that may still hold the device. */
void ntfsmac_priv_note_write(const ntfsmac_priv *p, const char *bsd, ntfsmac_dmn_status ws, int vexit);
/*
 * The `reason` of a repair whose write did not succeed: `volmark_refused` or `binding` (nothing was
 * written; the reply is a denial) or `volmark_failed` (a write may have been cut; `failed`).
 */
const char *ntfsmac_priv_write_reason(ntfsmac_volmark_effect e);

/*
 * The real system facts: the fresh probe is open A (O_RDONLY), ntfsmac_spawn_probe(), close A;
 * clear_dirty is ntfsmac_session_marker_write() with `clear-repair`. `volume` and
 * `session_live` are the daemon's registry (T-M4-08) and are given by the caller.
 */
typedef struct ntfsmac_priv_sys_real {
	ntfsmac_priv_sys sys;
	const ntfsmac_session_sys *ss;
	bool (*volume)(void *ctx, const char *bsd, ntfsmac_priv_volume *out);
	bool (*session_live)(void *ctx, uint64_t session_id);
	void *registry_ctx;
	/* M7-F06: the registry's side of ntfsmac_priv_sys.volmark_held; NULL after init, set by the caller. */
	void (*volmark_held)(void *ctx, const char *bsd);
	/* T-M7-81: the same for ntfsmac_priv_sys.known_codes. */
	bool (*known_codes)(void *ctx, const char *bsd, uint32_t fresh, uint32_t *known);
} ntfsmac_priv_sys_real;
void ntfsmac_priv_sys_real_init(ntfsmac_priv_sys_real *r, const ntfsmac_session_sys *ss,
				bool (*volume)(void *, const char *, ntfsmac_priv_volume *),
				bool (*session_live)(void *, uint64_t), void *registry_ctx);

/* ------------------------------------------------------------------ */
/* Notifications (notify.c, T-M4-08)                                   */
/* ------------------------------------------------------------------ */

typedef enum ntfsmac_notify_kind {
	NTFSMAC_NOTIFY_MOUNTED_RW = 0,
	NTFSMAC_NOTIFY_MOUNTED_RO,
	/* T-M7-98: "ejected" only when the disk was. `reason` of the other three: why it was not, although it was
	 * asked (ntfsmac_report_eject_text()), or NULL */
	NTFSMAC_NOTIFY_UNMOUNTED_CLEAN,
	NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM,
	NTFSMAC_NOTIFY_NOT_EJECTED,
	NTFSMAC_NOTIFY_EJECTED_CLEAN,
	NTFSMAC_NOTIFY_EJECTED_NO_FLUSH_CONFIRM,
	NTFSMAC_NOTIFY_EJECTED_RO,
	NTFSMAC_NOTIFY_SESSION_UNCLEAN,
	NTFSMAC_NOTIFY_WRITE_ERROR,
	NTFSMAC_NOTIFY_REFUSED,
	NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED,
	NTFSMAC_NOTIFY_MIRROR_SPLIT,
	NTFSMAC_NOTIFY_STRAY_MOUNT, /* T-M4-08: the worker mounted another file system (H1) */
	NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, /* T-M7-89: stopped because the mounts could not be checked */
	NTFSMAC_NOTIFY_END_NOT_SAVED, /* T-M7-151: a clean end, but the removal of the entry is not proven to be on the disk */
	NTFSMAC_NOTIFY_LEFT_MOUNTED /* #9: a writable mount with a journal entry's name was left mounted */
} ntfsmac_notify_kind;

/* `label` is the sanitised label only; `reason` is a fixed daemon text, not disk-derived. */
ntfsmac_dmn_status ntfsmac_notify_post(ntfsmac_notify_kind kind, const char *label,
				       const char *reason);

/*
 * The text of a notification, from a fixed template, `label` (sanitised) and `reason` (a fixed
 * text of the daemon, or a time for WRITE_ERROR; both may be NULL). Control bytes are replaced.
 * Returns the length (without the NUL), or 0 with an empty `buf` for a kind out of range or a
 * `buf` that is too small. Pure.
 */
size_t ntfsmac_notify_text(ntfsmac_notify_kind kind, const char *label, const char *reason,
			   char *buf, size_t cap);

/*
 * The notification of a refused NTFS volume (ARCHITECTURE.md section 3.6, R-33; M7-F09). When the
 * probe says `mirror_split` (`note`) or `corrupt` and the journal entry shows a marker step that
 * did not complete (marker `pending`, which a `set` stopped after the go byte also leaves, or `set`
 * with state `open` after a `clear` attempt): VOLMARK_INTERRUPTED, with the remedy of the state in
 * `*remedy`. `mirror_split` without such an entry: MIRROR_SPLIT. Anything else: REFUSED (`*remedy`
 * NULL; the caller adds the reason of the policy). An entry with marker `failed` (volmark wrote
 * nothing) never gives VOLMARK_INTERRUPTED. Pure.
 */
ntfsmac_notify_kind ntfsmac_notify_refused_kind(const ntfsmac_probe_verdict *pv, ntfsmac_policy_note note,
						bool have_entry, const ntfsmac_journal_entry *e,
						const char **remedy);

/*
 * What a teardown tells the user and in which state it leaves the volume (section 4.5, T-M7-88; volrec.c).
 *
 * The notice, the first that fits: a stray mount; a check of the mounts that could not decide (the volume was
 * stopped for it); nothing when the session could not be settled; a clean-up
 * of the marker that was cut (the volume may not mount any more, so its remedy goes before all that is
 * said about the end of the session); then the report of the session. A session that did not end clean is
 * told with the holder of the device when there was one, else not at all when the write error that caused
 * it was told already; one whose entry is gone all the same gets a text of its own, because the next mount is
 * read/write unless a power cut brings the entry back. A read-only session has no notice. `reason` is for ntfsmac_notify_post(). Pure.
 */
typedef struct ntfsmac_teardown_facts {
	bool stray;             /* the worker mounted another file system */
	bool unchecked;         /* the mounts could not be checked, which is handled like a stray mount (T-M7-89) */
	bool settled;           /* the journal step could end the session; `report` and the next are valid */
	bool clear_interrupted; /* ntfsmac_session_end_result.clear_interrupted */
	bool device_held;       /* the device check found a holder */
	bool write_error_told;  /* the notice of the first E record was sent */
	bool entry_gone;        /* ntfsmac_session_end_result.entry_gone */
	ntfsmac_session_report report;
} ntfsmac_teardown_facts;

typedef struct ntfsmac_teardown_note {
	bool post; /* false: no notice */
	ntfsmac_notify_kind kind;
	const char *reason; /* a fixed text, or NULL */
} ntfsmac_teardown_note;
ntfsmac_teardown_note ntfsmac_teardown_notice(const ntfsmac_teardown_facts *f);

/*
 * Did the session end so well that its disk may be ejected (T-M7-98, eject.h)? A read-only session has no report
 * of a bad end, so the worker and the mount say it: `by_force`, the teardown had to remove the mount; `killed`,
 * the worker was made to go; `exit_status` of the worker. Pure.
 */
bool ntfsmac_teardown_eject_clean(const ntfsmac_teardown_facts *f, bool by_force, bool killed, int exit_status);

/*
 * The last event of a teardown: a stray mount goes before mounts that could not be checked, these before a
 * mount that is still there, and that before "unmounted". `reason` is for the event. Pure.
 */
typedef struct ntfsmac_teardown_end {
	ntfsmac_vol_event ev;
	ntfsmac_vol_reason reason;
} ntfsmac_teardown_end;
ntfsmac_teardown_end ntfsmac_teardown_event(bool stray, bool unchecked, bool still_mounted);

#if defined(NTFSMAC_TEST_SEAMS)
/*
 * Test seam: `fn` gets the text in place of the banner to the console user, and
 * ntfsmac_notify_post() then returns OK. NULL restores the banner.
 */
typedef void (*ntfsmac_notify_sink_fn)(ntfsmac_notify_kind kind, const char *text, void *ctx);
void ntfsmac_notify_set_sink(ntfsmac_notify_sink_fn fn, void *ctx);
#endif

/*
 * The Mac app shows the banner (T-M7-188, ADR-033): the daemon runs its program as the console user with
 * `--notify text=TEXT`, so that macOS counts the banner as the app's and a click opens the app. A banner of osascript
 * counts as Script Editor's. It is used only when the app is not installed or could not show the banner.
 * The exit status is the contract with app/Sources/NtfsmacModel/Banner.swift.
 */
#define NTFSMAC_BANNER_APP "/Library/Application Support/ntfs-macos/ntfs-macos.app/Contents/MacOS/ntfs-macos"
#define NTFSMAC_BANNER_APP_NOT_ASKED 10 /* the user has not answered yet whether the app may show notifications */
#define NTFSMAC_BANNER_APP_OFF 11 /* the user has turned the notifications of the app off */
#define NTFSMAC_BANNER_APP_FAILED 12 /* macOS refused the banner */
#define NTFSMAC_BANNER_APP_NO_ANSWER 13 /* macOS did not answer in time; the banner can still come */
/*
 * Pure: whether osascript shows the banner after the app ended so. Not when it was shown or may still come, and not
 * against the decision of the user.
 */
bool ntfsmac_banner_app_gives_up(bool started, bool timed_out, int status);

/*
 * Outcome of the last banner (T-M7-06, audit M4 F-05). The banner needs root's sudoers to allow
 * `sudo -n -u #UID`; when it does not, the helper fails and nothing was shown. The daemon keeps
 * the last outcome so that `doctor` can say why a banner is missing. It only ever feeds the
 * report and one warning in the log: no decision reads it.
 *
 * What can be told apart (the helper is `launchctl asuser UID sudo -n -u #UID TOOL ...`, all
 * output discarded):
 *  - TIMEOUT (our own SIGKILL after NTFSMAC_BANNER_WAIT_MS ended it) and START_FAILED are exact.
 *  - A non-zero exit is NONZERO_EXIT with its status. Status 1 has two sources: `sudo -n` when it
 *    would need a password, and the tool or launchctl. So on status 1 the same thread runs
 *    `sudo -n -u #UID /usr/bin/true` once (bounded by NTFSMAC_BANNER_PROBE_WAIT_MS, never in
 *    doctor). Probe status 1: SUDO_REFUSED (exact). Probe status 0 or anything else (not started,
 *    timed out): stays NONZERO_EXIT 1, which is all that is known.
 */
#define NTFSMAC_BANNER_WAIT_MS 10000u      /* the helper is killed after this long */
#define NTFSMAC_BANNER_PROBE_WAIT_MS 3000u /* the sudo precondition probe */

typedef enum ntfsmac_banner_state {
	NTFSMAC_BANNER_NEVER = 0, /* no banner was handed to the helper yet: unknown */
	NTFSMAC_BANNER_OK,        /* the helper exited 0 */
	NTFSMAC_BANNER_START_FAILED,
	NTFSMAC_BANNER_SUDO_REFUSED, /* helper status 1 and the probe says sudo refuses */
	NTFSMAC_BANNER_TIMEOUT,
	NTFSMAC_BANNER_NONZERO_EXIT
} ntfsmac_banner_state;

typedef struct ntfsmac_banner_outcome {
	ntfsmac_banner_state state;
	int exit_code; /* 1..255 for SUDO_REFUSED and NONZERO_EXIT, else 0 */
} ntfsmac_banner_outcome;

/*
 * Pure: the outcome of one helper run. `started` is false when posix_spawn failed; `timed_out`
 * when our SIGKILL ended it; `status` as ntfsmac_banner_status() (-1: unknown, reported as
 * NONZERO_EXIT 255). Status 1 is NONZERO_EXIT 1 here; see ntfsmac_banner_refine().
 */
ntfsmac_banner_outcome ntfsmac_banner_classify(bool started, bool timed_out, int status);
/* Pure: from a wait status: the exit status, 128 + signal, or -1 when !waited or unreadable. */
int ntfsmac_banner_status(bool waited, int wst);
/* Pure: whether the outcome (NONZERO_EXIT 1) needs the sudo probe to be told apart. */
bool ntfsmac_banner_needs_probe(const ntfsmac_banner_outcome *o);
/* Pure: apply the probe's status (-1: probe not run or not conclusive) to an outcome. */
ntfsmac_banner_outcome ntfsmac_banner_refine(ntfsmac_banner_outcome o, int probe_status);
/* Pure: a fixed name for logs. */
const char *ntfsmac_banner_state_name(ntfsmac_banner_state s);

/* Pure: the doctor finding of an outcome. NEVER is ok (unknown), OK is ok, turned off by the user is ok, the rest are not. */
ntfsmac_doctor_finding ntfsmac_banner_finding(const ntfsmac_banner_outcome *o);
/* Pure: the `value` of that finding: state * 1000 + exit_code. */
long ntfsmac_banner_value(const ntfsmac_banner_outcome *o);

/*
 * Thread-safe store of the last outcome. Recording NEVER forgets the last one. A banner takes a sequence
 * number when it starts; its result is stored only if no newer banner has stored one, so a slow older
 * helper never overwrites a newer outcome. Returns whether stored.
 */
uint64_t ntfsmac_banner_begin(void);
bool ntfsmac_banner_record_seq(uint64_t seq, const ntfsmac_banner_outcome *o);
ntfsmac_banner_outcome ntfsmac_banner_last(void);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_INTERNAL_H */
