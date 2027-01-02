/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_REPORT_H
#define NTFSMAC_DAEMON_REPORT_H

/*
 * Replies of `list`, `status`, `mount`, `unmount` and `doctor` and the fixed tokens behind them (T-M4-08;
 * docs/ARCHITECTURE.md section 3.4). Pure C: the daemon (main.c) copies what it knows about a
 * volume into plain structs and these functions write one JSON line. Every string is escaped,
 * and the only strings that go in are fixed tokens, the sanitised label (ADR-016) and the path
 * display form of ADR-023, so a reply never carries a raw byte of a disk.
 */

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "internal.h"
#include "reason_text.h"

#ifdef __cplusplus
extern "C" {
#endif

/* One volume as `list` and `status` show it. Every pointer may be NULL (shown as ""). */
typedef struct ntfsmac_report_vol {
	const char *bsd;
	const char *label;      /* sanitised */
	const char *state;      /* ntfsmac_vol_state_name() */
	const char *mount;      /* "rw", "ro" or "none" */
	const char *mountpoint; /* /Volumes/<leaf> or "" */
	const char *reason;     /* a fixed token or "" */
} ntfsmac_report_vol;

/*
 * {"ok":true,"volumes":[{"bsd":..,"label":..,"state":..,"mount":..,"mountpoint":..,"reason":..},..]}
 * Returns the length written, or 0 if `cap` is too small (the buffer then holds an empty string).
 */
size_t ntfsmac_report_list(const ntfsmac_report_vol *vols, size_t n, char *buf, size_t cap);

/*
 * {"ok":true,"volume":{...as above...},"probe":{..."serial":..,...},"journal":{...}}
 * `last` (the last probe verdict of the volume) and `je` (its journal entry) may be NULL: the
 * member is then left out. The `journal` member is the text of ntfsmac_priv_journal_member() for an
 * entry that was read.
 * The path list is cut, whole paths only, so that the reply fits in `cap`.
 * `je_unreadable`: `je` stands in for an entry that could not be read, and the member says so
 * (T-M7-103). The reply has "restart_left_mounted":N when N > 0: the writable mounts that the restart left
 * mounted because they have a journal entry's name and are no entry's recorded mount (#9, owner
 * decision 2026-11-26; ntfsmac_reconcile_left_mounted()), and "restart_reconcile_incomplete":true
 * when `reconcile_incomplete`: the restart could not check every entry (T-M7-43;
 * ntfsmac_reconcile_incomplete()). Both members are daemon wide.
 */
size_t ntfsmac_report_status_ex(const ntfsmac_report_vol *vol, const ntfsmac_probe_verdict *last,
				const ntfsmac_journal_entry *je, bool je_unreadable, size_t left_mounted,
				bool reconcile_incomplete, char *buf, size_t cap);

/* What became of the attach of one `mount` request by the end of its wait (T-M7-37). */
typedef enum ntfsmac_mount_rq_state {
	NTFSMAC_MOUNT_RQ_WAITING = 0, /* not started yet: queued behind another job of the volume */
	NTFSMAC_MOUNT_RQ_BEGUN,       /* started: every state since is this request's */
	NTFSMAC_MOUNT_RQ_NOT_STARTED, /* ended without starting: the volume's state refused it */
	NTFSMAC_MOUNT_RQ_DISK_CHANGED /* the disk is not the one that the request named (T-M7-174) */
} ntfsmac_mount_rq_state;

/*
 * The reply of `mount` after its short wait (T-M7-37), from the volume's state at that moment and
 * what became of this request's attach (`rs`):
 *   DISK_CHANGED (any state)  {"ok":false,"error":"failed","reason":"disk_changed"}  NTFSMAC_DMN_E_STATE
 *                             (no `volume`: the one that is there is not the one that was asked for)
 *   Mounted (any other rs)    {"ok":true,"result":"mounted","volume":{...}}        NTFSMAC_DMN_OK
 *   Failed, BEGUN             {"ok":false,"error":"failed","reason":<rv->reason>,"volume":{...}}
 *                             (no `reason` member when rv->reason is NULL or "") NTFSMAC_DMN_E_STATE
 *   not Mounted, NOT_STARTED  {"ok":false,"error":"failed","reason":<refusal>,"volume":{...}},
 *                             `refusal` the token of ntfsmac_volume_mount_refusal(), wrong_state
 *                             when it is NULL                                    NTFSMAC_DMN_E_STATE
 *   any other                 {"ok":true,"result":"started","volume":{...}}        NTFSMAC_DMN_OK
 *                             (WAITING: a Failed then is an earlier attach's)
 * The `volume` member is that of `status`. `rv` may be NULL, and when the line does not fit in
 * `cap` it is written without the `volume` member (an empty string if even that does not fit);
 * the status depends on `state` and `rs` only.
 */
ntfsmac_dmn_status ntfsmac_report_mount_reply(ntfsmac_vol_state state, ntfsmac_mount_rq_state rs,
					      const char *refusal, const ntfsmac_report_vol *rv,
					      char *buf, size_t cap);

/*
 * A request that was not carried out: {"ok":false,"error":"failed","reason":<reason>}, with "denied" in place of
 * "failed" when `st` is NTFSMAC_DMN_E_DENIED. `reason` is a fixed word of ctl_proto.h. Returns `st`.
 */
ntfsmac_dmn_status ntfsmac_report_failed(ntfsmac_dmn_status st, const char *reason, char *buf, size_t cap);

/* What became of one `unmount` request by the end of its wait. */
typedef struct ntfsmac_report_unmount {
	ntfsmac_dmn_status st;
	pid_t busy;    /* E_BUSY: a process that holds the volume; 0 when none was found */
	bool waiting;  /* OK: not made yet (the queue is busy, or Spotlight or Quick Look holds the volume) */
	bool running;  /* E_STATE because an unmount of the volume is still running */
	bool stopping; /* E_STATE because the daemon stops */
	bool changed;  /* E_STATE because the disk is not the one that the request named (T-M7-174) */
} ntfsmac_report_unmount;

/*
 * The reply of `unmount`; returns `a->st`:
 *   OK        {"ok":true,"result":"unmounting"}, or "started" when `waiting`
 *   E_BUSY    {"ok":false,"error":"failed","status":"busy","busy_pid":N}
 *   E_STATE   {"ok":false,"error":"failed","reason":R}: "stopping", "disk_changed",
 *             "unmount_running" or "wrong_state"
 *   any other an empty string: the control socket writes the reply from the status
 */
ntfsmac_dmn_status ntfsmac_report_unmount_reply(const ntfsmac_report_unmount *a, char *buf, size_t cap);

/* The most findings in one reply of `doctor`; U-DMN-RP-09 checks that they fit in NTFSMAC_CTL_REPLY_MAX. */
#define NTFSMAC_REPORT_DOCTOR_MAX 64
/* {"ok":true,"findings":[{"code":N,"ok":bool,"value":N,"name":S,"cause":S},..]} from the doctor findings;
 * without `cause` when ntfsmac_report_doctor_cause() gives none. */
size_t ntfsmac_report_doctor(const ntfsmac_doctor_finding *f, size_t n, char *buf, size_t cap);

/* The fixed name of a finding (ntfsmac_doctor_code), "unknown" for any other number. Never NULL. */
const char *ntfsmac_report_doctor_name(int code);

/*
 * The fixed word for what is behind a finding (T-M7-178, point a of ADR-030), or NULL when its name and `ok`
 * say all. Without `ok` each of the six findings that can have a cause has one: "unknown" when `value` is none
 * that this version knows. The words are in docs/REASONS.md, "Causes of a finding".
 */
const char *ntfsmac_report_doctor_cause(const ntfsmac_doctor_finding *f);

/* Fixed wire tokens. Never NULL; "" for NONE. */
const char *ntfsmac_report_vreason_token(ntfsmac_vol_reason r);
const char *ntfsmac_report_policy_note_token(ntfsmac_policy_note n);
const char *ntfsmac_report_session_reason_token(ntfsmac_session_reason r);
/* The text of these tokens: ntfsmac_report_reason_text() in reason_text.h. */

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_REPORT_H */
