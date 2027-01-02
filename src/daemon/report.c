/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * JSON replies of `list`, `status`, `mount`, `unmount` and `doctor`, and the fixed reason tokens (T-M4-08).
 * See report.h. Pure C, no allocation.
 */
#include "report.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "ntfsmac/ctl_proto.h"
#include "sanitize.h"

/* ------------------------------------------------------------------ */
/* Writer                                                              */
/* ------------------------------------------------------------------ */

typedef struct jw {
	char *buf;
	size_t cap;
	size_t len;
	bool ovf;
} jw;

static void jw_init(jw *w, char *buf, size_t cap)
{
	w->buf = buf;
	w->cap = cap;
	w->len = 0;
	w->ovf = cap == 0;
	if (cap > 0)
		buf[0] = '\0';
}

static void jw_raw(jw *w, const char *s)
{
	size_t n = strlen(s);

	if (w->ovf || n >= w->cap - w->len) {
		w->ovf = true;
		return;
	}
	memcpy(w->buf + w->len, s, n + 1);
	w->len += n;
}

static void jw_fmt(jw *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void jw_fmt(jw *w, const char *fmt, ...)
{
	va_list ap;
	int n;

	if (w->ovf)
		return;
	va_start(ap, fmt);
	n = vsnprintf(w->buf + w->len, w->cap - w->len, fmt, ap);
	va_end(ap);
	if (n < 0 || (size_t)n >= w->cap - w->len) {
		w->ovf = true;
		return;
	}
	w->len += (size_t)n;
}

/* A JSON string: quote, backslash and control bytes escaped; other bytes as they are. */
static void jw_str(jw *w, const char *s)
{
	const unsigned char *p = (const unsigned char *)(s != NULL ? s : "");

	jw_raw(w, "\"");
	/* NOLINTNEXTLINE(clang-analyzer-security.ArrayBound): the analyzer does not model the NUL of the literal "" */
	for (; *p != '\0' && !w->ovf; p++) {
		if (*p == '"')
			jw_raw(w, "\\\"");
		else if (*p == '\\')
			jw_raw(w, "\\\\");
		else if (*p < 0x20u || *p == 0x7Fu)
			jw_fmt(w, "\\u%04x", (unsigned)*p);
		else {
			char c[2] = {(char)*p, '\0'};

			jw_raw(w, c);
		}
	}
	jw_raw(w, "\"");
}

static void jw_kv(jw *w, const char *key, const char *val)
{
	jw_str(w, key);
	jw_raw(w, ":");
	jw_str(w, val);
}

static size_t jw_done(jw *w)
{
	if (w->ovf) {
		if (w->cap > 0)
			w->buf[0] = '\0';
		return 0;
	}
	return w->len;
}

/* ------------------------------------------------------------------ */
/* Volumes                                                             */
/* ------------------------------------------------------------------ */

static void put_vol(jw *w, const ntfsmac_report_vol *v)
{
	jw_raw(w, "{");
	jw_kv(w, "bsd", v->bsd);
	jw_raw(w, ",");
	jw_kv(w, "label", v->label);
	jw_raw(w, ",");
	jw_kv(w, "state", v->state);
	jw_raw(w, ",");
	jw_kv(w, "mount", v->mount != NULL && v->mount[0] != '\0' ? v->mount : "none");
	jw_raw(w, ",");
	jw_kv(w, "mountpoint", v->mountpoint);
	jw_raw(w, ",");
	jw_kv(w, "reason", v->reason);
}

size_t ntfsmac_report_list(const ntfsmac_report_vol *vols, size_t n, char *buf, size_t cap)
{
	jw w;
	size_t i;

	jw_init(&w, buf, cap);
	jw_raw(&w, "{\"ok\":true,\"volumes\":[");
	for (i = 0; i < n; i++) {
		if (i > 0)
			jw_raw(&w, ",");
		put_vol(&w, &vols[i]);
		jw_raw(&w, "}");
	}
	jw_raw(&w, "]}");
	return jw_done(&w);
}

/* ------------------------------------------------------------------ */
/* Status                                                              */
/* ------------------------------------------------------------------ */

static void put_bits(jw *w, const char *key, uint32_t bits, unsigned count,
		     const char *(*name)(unsigned))
{
	unsigned i;
	bool first = true;

	jw_str(w, key);
	jw_raw(w, ":[");
	for (i = 0; i < count; i++) {
		if ((bits & (UINT32_C(1) << i)) == 0u)
			continue;
		if (!first)
			jw_raw(w, ",");
		first = false;
		jw_str(w, name(i));
	}
	jw_raw(w, "]");
}

static const char *reason_name(unsigned i)
{
	const char *s = ntfsmac_probe_reason_name((ntfsmac_probe_reason)i);

	return s != NULL ? s : "?";
}

static const char *volflag_name(unsigned i)
{
	const char *s = ntfsmac_probe_volflag_name((ntfsmac_probe_volflag)i);

	return s != NULL ? s : "?";
}

static void put_probe(jw *w, const ntfsmac_probe_verdict *v, size_t room_for_tail, size_t cap_total)
{
	uint32_t i;
	bool first = true;
	char serial[24];

	(void)cap_total;
	jw_raw(w, "\"probe\":{");
	jw_kv(w, "state", ntfsmac_probe_state_name(v->state));
	snprintf(serial, sizeof serial, "0x%016" PRIX64, v->serial);
	jw_raw(w, ",");
	jw_kv(w, "serial", serial);
	jw_raw(w, ",");
	put_bits(w, "reason_codes", v->reason_codes, NTFSMAC_PROBE_REASON_COUNT_, reason_name);
	jw_raw(w, ",");
	jw_kv(w, "logfile", ntfsmac_probe_logfile_name(v->logfile));
	jw_raw(w, ",");
	jw_kv(w, "hiberfile", ntfsmac_probe_hiberfile_name(v->hiberfile));
	jw_raw(w, ",");
	put_bits(w, "volume_flags", v->volume_flags, NTFSMAC_PROBE_VOLFLAG_COUNT_, volflag_name);
	jw_fmt(w, ",\"nonnfc_count\":%" PRIu32 ",\"nonnfc_paths\":[", v->nonnfc_count);
	for (i = 0; i < v->nonnfc_path_count && i < NTFSMAC_PROBE_MAX_NONNFC_PATHS; i++) {
		char disp[NTFSMAC_PATH_DISPLAY_SIZE];
		jw trial = *w;
		size_t len = strnlen(v->nonnfc_paths[i], NTFSMAC_PROBE_NONNFC_PATH_MAX_BYTES);

		(void)ntfsmac_path_display(v->nonnfc_paths[i], len, disp, sizeof disp);
		if (!first)
			jw_raw(&trial, ",");
		jw_str(&trial, disp);
		/* Whole paths only, and leave room for what follows the list. */
		if (trial.ovf || trial.len + room_for_tail >= trial.cap)
			break;
		*w = trial;
		first = false;
	}
	jw_raw(w, "]}");
}

size_t ntfsmac_report_status_ex(const ntfsmac_report_vol *vol, const ntfsmac_probe_verdict *last,
				const ntfsmac_journal_entry *je, bool je_unreadable, size_t left_mounted,
				bool reconcile_incomplete, char *buf, size_t cap)
{
	jw w;
	char jm[256];

	if (vol == NULL)
		return 0;
	jw_init(&w, buf, cap);
	jw_raw(&w, "{\"ok\":true,\"volume\":");
	put_vol(&w, vol);
	jw_raw(&w, "}");
	if (last != NULL) {
		jw_raw(&w, ",");
		put_probe(&w, last, sizeof jm + 8u, cap);
	}
	if (je != NULL && ntfsmac_priv_journal_member(je, je_unreadable, last, jm, sizeof jm) > 0) {
		jw_raw(&w, ",");
		jw_raw(&w, jm);
	}
	if (left_mounted > 0) /* #9: a count only, never a path */
		jw_fmt(&w, ",\"restart_left_mounted\":%zu", left_mounted);
	if (reconcile_incomplete) /* T-M7-43 */
		jw_raw(&w, ",\"restart_reconcile_incomplete\":true");
	jw_raw(&w, "}");
	return jw_done(&w);
}

/* ------------------------------------------------------------------ */
/* Mount                                                               */
/* ------------------------------------------------------------------ */

/* `failed_reason`: NULL for an ok line, else the reason of the failed line ("" for none). */
static size_t mount_line(const char *failed_reason, ntfsmac_vol_state state,
			 const ntfsmac_report_vol *rv, bool with_volume, char *buf, size_t cap)
{
	jw w;

	jw_init(&w, buf, cap);
	if (failed_reason != NULL) {
		jw_raw(&w, "{\"ok\":false,\"error\":\"failed\"");
		if (failed_reason[0] != '\0') {
			jw_raw(&w, ",");
			jw_kv(&w, "reason", failed_reason); /* a fixed token */
		}
	} else {
		jw_raw(&w, state == NTFSMAC_VOL_MOUNTED ? "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_MOUNTED "\""
						       : "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_STARTED "\"");
	}
	if (rv != NULL && with_volume) {
		jw_raw(&w, ",\"volume\":");
		put_vol(&w, rv);
		jw_raw(&w, "}");
	}
	jw_raw(&w, "}");
	return jw_done(&w);
}

ntfsmac_dmn_status ntfsmac_report_mount_reply(ntfsmac_vol_state state, ntfsmac_mount_rq_state rs,
					      const char *refusal, const ntfsmac_report_vol *rv,
					      char *buf, size_t cap)
{
	const char *failed = NULL;

	if (rs == NTFSMAC_MOUNT_RQ_DISK_CHANGED)
		return ntfsmac_report_failed(NTFSMAC_DMN_E_STATE, NTFSMAC_CTL_REASON_DISK_CHANGED, buf, cap);
	if (state == NTFSMAC_VOL_FAILED && rs == NTFSMAC_MOUNT_RQ_BEGUN)
		failed = rv != NULL && rv->reason != NULL ? rv->reason : "";
	else if (state != NTFSMAC_VOL_MOUNTED && rs == NTFSMAC_MOUNT_RQ_NOT_STARTED)
		failed = refusal != NULL && refusal[0] != '\0' ? refusal : NTFSMAC_CTL_REASON_WRONG_STATE;
	if (mount_line(failed, state, rv, true, buf, cap) == 0 && rv != NULL)
		(void)mount_line(failed, state, rv, false, buf, cap);
	return failed != NULL ? NTFSMAC_DMN_E_STATE : NTFSMAC_DMN_OK;
}

/* ------------------------------------------------------------------ */
/* Refused requests, unmount                                           */
/* ------------------------------------------------------------------ */

ntfsmac_dmn_status ntfsmac_report_failed(ntfsmac_dmn_status st, const char *reason, char *buf, size_t cap)
{
	snprintf(buf, cap, "{\"ok\":false,\"error\":\"%s\",\"reason\":\"%s\"}",
		 st == NTFSMAC_DMN_E_DENIED ? "denied" : "failed", reason);
	return st;
}

ntfsmac_dmn_status ntfsmac_report_unmount_reply(const ntfsmac_report_unmount *a, char *buf, size_t cap)
{
	if (a->st == NTFSMAC_DMN_OK) {
		snprintf(buf, cap, a->waiting ? "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_STARTED "\"}"
					      : "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_UNMOUNTING "\"}");
	} else if (a->st == NTFSMAC_DMN_E_BUSY) {
		snprintf(buf, cap,
			 "{\"ok\":false,\"error\":\"failed\",\"status\":\"" NTFSMAC_CTL_STATUS_BUSY
			 "\",\"busy_pid\":%d}",
			 (int)a->busy);
	} else if (a->st == NTFSMAC_DMN_E_STATE) {
		return ntfsmac_report_failed(a->st, a->stopping ? NTFSMAC_CTL_REASON_STOPPING
						    : a->changed ? NTFSMAC_CTL_REASON_DISK_CHANGED
						    : a->running ? NTFSMAC_CTL_REASON_UNMOUNT_RUNNING
								 : NTFSMAC_CTL_REASON_WRONG_STATE, buf, cap);
	} else {
		buf[0] = '\0';
	}
	return a->st;
}

/* ------------------------------------------------------------------ */
/* Doctor                                                              */
/* ------------------------------------------------------------------ */

/* No default: a code of the enum without a name here must not compile (-Wswitch). */
const char *ntfsmac_report_doctor_name(int code)
{
	switch ((ntfsmac_doctor_code)code) {
	case NTFSMAC_DOCTOR_MACFUSE_INSTALLED: return "macfuse_installed";
	case NTFSMAC_DOCTOR_MACFUSE_VERSION: return "macfuse_version";
	case NTFSMAC_DOCTOR_MACFUSE_EXTENSION: return "macfuse_extension";
	case NTFSMAC_DOCTOR_CONFLICT_NONE: return "conflict_none";
	case NTFSMAC_DOCTOR_CONFLICT_PARAGON: return "conflict_paragon";
	case NTFSMAC_DOCTOR_CONFLICT_TUXERA: return "conflict_tuxera";
	case NTFSMAC_DOCTOR_CONFLICT_OTHER: return "conflict_other";
	case NTFSMAC_DOCTOR_CONFLICT_UNREADABLE: return "conflict_unreadable";
	case NTFSMAC_DOCTOR_JOURNAL_ENTRIES: return "journal_entries";
	case NTFSMAC_DOCTOR_JOURNAL_CORRUPT: return "journal_corrupt";
	case NTFSMAC_DOCTOR_JOURNAL_CLEARED: return "journal_cleared";
	case NTFSMAC_DOCTOR_JOURNAL_UNREADABLE: return "journal_unreadable";
	case NTFSMAC_DOCTOR_NOTIFY_DELIVERY: return "notify_delivery";
	case NTFSMAC_DOCTOR_JOURNAL_LARGE: return "journal_large";
	case NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED: return "reconcile_left_mounted";
	case NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY: return "libfuse_root_only";
	case NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE: return "reconcile_incomplete";
	case NTFSMAC_DOCTOR_DISK_ACCESS: return "disk_access";
	}
	return "unknown";
}

/*
 * The four switches below have no default either, so a new value without a word does not compile. Each gets a
 * number that has passed CAUSE_ENUM(): a cast alone could turn a number that is none of the enum into one that is.
 */
#define CAUSE_ENUM(type, v) ((long)(type)(v) == (v))

static const char *ext_cause(ntfsmac_doctor_ext_state s)
{
	switch (s) {
	case NTFSMAC_EXT_UNKNOWN: return "not_determined";
	case NTFSMAC_EXT_ENABLED: return NULL;
	case NTFSMAC_EXT_NOT_APPROVED: return "turned_off";
	case NTFSMAC_EXT_NOT_FOUND: return "not_found";
	}
	return NULL;
}

static const char *notify_cause(ntfsmac_banner_state s)
{
	switch (s) {
	case NTFSMAC_BANNER_NEVER: return "none_sent";
	case NTFSMAC_BANNER_OK: return NULL;
	case NTFSMAC_BANNER_START_FAILED: return "helper_not_started";
	case NTFSMAC_BANNER_SUDO_REFUSED: return "sudo_refused";
	case NTFSMAC_BANNER_TIMEOUT: return "timed_out";
	case NTFSMAC_BANNER_NONZERO_EXIT: return "helper_failed";
	}
	return NULL;
}

static const char *lib_cause(ntfsmac_lib_fail s)
{
	switch (s) {
	case NTFSMAC_LIB_OK: return NULL;
	case NTFSMAC_LIB_BAD_PATH: return "bad_path";
	case NTFSMAC_LIB_UNREADABLE: return "unreadable";
	case NTFSMAC_LIB_DIR_LINK: return "folder_is_link";
	case NTFSMAC_LIB_NOT_DIR: return "not_a_folder";
	case NTFSMAC_LIB_DIR_WRITABLE: return "folder_not_protected";
	case NTFSMAC_LIB_LINK_RELATIVE: return "relative_link";
	case NTFSMAC_LIB_LINK_TO_LINK: return "link_to_link";
	case NTFSMAC_LIB_NOT_FILE: return "no_file";
	case NTFSMAC_LIB_FILE_WRITABLE: return "file_not_protected";
	}
	return NULL;
}

static const char *access_cause(ntfsmac_disk_access s)
{
	switch (s) {
	case NTFSMAC_ACCESS_OK: return NULL;
	case NTFSMAC_ACCESS_MISSING: return "no_access";
	case NTFSMAC_ACCESS_REFUSED: return "disk_refused";
	case NTFSMAC_ACCESS_UNKNOWN: return "not_determined";
	}
	return NULL;
}

const char *ntfsmac_report_doctor_cause(const ntfsmac_doctor_finding *f)
{
	const long v = f->value;
	const char *c = NULL;

	switch (f->code) {
	case NTFSMAC_DOCTOR_MACFUSE_VERSION:
		if (!f->ok && v >= 0)
			c = v == 0 ? "unreadable" : "too_old";
		break;
	case NTFSMAC_DOCTOR_MACFUSE_EXTENSION:
		if (CAUSE_ENUM(ntfsmac_doctor_ext_state, v))
			c = ext_cause((ntfsmac_doctor_ext_state)v);
		break;
	case NTFSMAC_DOCTOR_NOTIFY_DELIVERY: /* ntfsmac_banner_value() */
		if (v >= 0 && CAUSE_ENUM(ntfsmac_banner_state, v / 1000))
			c = notify_cause((ntfsmac_banner_state)(v / 1000));
		break;
	case NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY:
		if (CAUSE_ENUM(ntfsmac_lib_fail, v))
			c = lib_cause((ntfsmac_lib_fail)v);
		break;
	case NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE:
		if (!f->ok && v >= 0)
			c = v == 0 ? "check_failed" : "entries_skipped";
		break;
	case NTFSMAC_DOCTOR_DISK_ACCESS:
		if (CAUSE_ENUM(ntfsmac_disk_access, v))
			c = access_cause((ntfsmac_disk_access)v);
		break;
	default: /* the name says all */
		return NULL;
	}
	return c == NULL && !f->ok ? "unknown" : c;
}

size_t ntfsmac_report_doctor(const ntfsmac_doctor_finding *f, size_t n, char *buf, size_t cap)
{
	jw w;
	size_t i;

	jw_init(&w, buf, cap);
	jw_raw(&w, "{\"ok\":true,\"findings\":[");
	for (i = 0; i < n; i++) {
		const char *cause = ntfsmac_report_doctor_cause(&f[i]);

		if (i > 0)
			jw_raw(&w, ",");
		jw_fmt(&w, "{\"code\":%d,\"ok\":%s,\"value\":%ld,\"name\":\"%s\"", f[i].code,
		       f[i].ok ? "true" : "false", f[i].value, ntfsmac_report_doctor_name(f[i].code));
		if (cause != NULL) { /* T-M7-178 */
			jw_raw(&w, ",");
			jw_kv(&w, "cause", cause);
		}
		jw_raw(&w, "}");
	}
	jw_raw(&w, "]}");
	return jw_done(&w);
}

/* ------------------------------------------------------------------ */
/* Tokens                                                              */
/* ------------------------------------------------------------------ */

const char *ntfsmac_report_vreason_token(ntfsmac_vol_reason r)
{
	switch (r) {
	case NTFSMAC_VREASON_PROBE_FAILED: return NTFSMAC_CTL_REASON_PROBE_FAILED;
	case NTFSMAC_VREASON_POLICY_REFUSED: return "policy_refused";
	case NTFSMAC_VREASON_BINDING: return "binding";
	case NTFSMAC_VREASON_MOUNT_POINT: return "mount_point";
	case NTFSMAC_VREASON_ARGV_REJECTED: return "argv_rejected";
	case NTFSMAC_VREASON_SPAWN: return "spawn";
	case NTFSMAC_VREASON_MOUNT_TIMEOUT: return "mount_timeout";
	case NTFSMAC_VREASON_MODE_MISMATCH: return "mode_mismatch";
	case NTFSMAC_VREASON_UNMOUNT: return "unmount";
	case NTFSMAC_VREASON_STRAY_MOUNT: return "stray_mount";
	case NTFSMAC_VREASON_NOT_NTFS: return NTFSMAC_CTL_REASON_NOT_NTFS;
	case NTFSMAC_VREASON_MACFUSE: return "macfuse";
	case NTFSMAC_VREASON_NO_CONSOLE_USER: return NTFSMAC_CTL_REASON_NO_CONSOLE_USER;
	case NTFSMAC_VREASON_PASSIVE_MODE: return NTFSMAC_CTL_REASON_PASSIVE_MODE;
	case NTFSMAC_VREASON_STOPPING: return NTFSMAC_CTL_REASON_STOPPING;
	case NTFSMAC_VREASON_MOUNTS_UNCHECKED: return "mounts_unchecked";
	case NTFSMAC_VREASON_DISK_ACCESS: return "disk_access";
	default: return "";
	}
}

const char *ntfsmac_report_policy_note_token(ntfsmac_policy_note n)
{
	switch (n) {
	case NTFSMAC_POLICY_NOTE_MODE_RO_REQUESTED: return "ro_requested";
	case NTFSMAC_POLICY_NOTE_EXTERNAL_CHECK: return "external_check";
	case NTFSMAC_POLICY_NOTE_UNCLEAN_SESSION: return "unclean_session";
	case NTFSMAC_POLICY_NOTE_DIRTY_FLAG: return "dirty_flag";
	case NTFSMAC_POLICY_NOTE_DIRTY_FLAG_JOURNAL: return "dirty_flag_journal";
	case NTFSMAC_POLICY_NOTE_UNCLEAN_LOG: return "unclean_log";
	case NTFSMAC_POLICY_NOTE_HIBERNATED: return "hibernated";
	case NTFSMAC_POLICY_NOTE_UNKNOWN: return "unknown";
	case NTFSMAC_POLICY_NOTE_REFUSED: return "refused";
	case NTFSMAC_POLICY_NOTE_MIRROR_SPLIT: return "mirror_split";
	case NTFSMAC_POLICY_NOTE_NAMES_NOT_NFC: return "names_not_nfc";
	default: return "";
	}
}

const char *ntfsmac_report_session_reason_token(ntfsmac_session_reason r)
{
	switch (r) {
	case NTFSMAC_SREASON_OTHER_DRIVER: return "other_driver";
	case NTFSMAC_SREASON_JOURNAL: return "journal";
	case NTFSMAC_SREASON_BINDING: return "session_binding";
	case NTFSMAC_SREASON_MARKER_FAILED: return "marker_failed";
	case NTFSMAC_SREASON_MARKER_INTERRUPTED: return "marker_interrupted";
	case NTFSMAC_SREASON_BINDING_AFTER_MARK: return "binding_after_mark";
	default: return "";
	}
}
