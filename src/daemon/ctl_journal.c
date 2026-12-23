/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The privileged requests `journal_clear` and `repair --clear-dirty` (T-M4-14,
 * docs/ARCHITECTURE.md sections 3.2, 3.4, 3.5, ADR-017, ADR-019).
 *
 * By the time these functions run, checks 1 to 4 of ADR-019 have passed on the XPC door. What is
 * left is check 5: the volume exists, a probe run for this request shows what the gate in
 * section 3.2 needs, and the typed label and serial match what a fresh probe says (a guard
 * against mistakes: `list` publishes both). Then the one write: the journal entry moves to the
 * tombstones, or volmark clears the dirty flag.
 *
 * Every refusal is `{"ok":false,"error":"denied","reason":"<gate>"}` with a fixed word; no text
 * taken from a disk or from the request is echoed. The warnings of section 3.5 go back as fixed
 * words in the success reply, for the CLI to turn into text.
 */
#include <inttypes.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "internal.h"
#include "ntfsmac/ctl_proto.h"
#include "ntfsmac/log.h"
#include "ntfsmac/time_limits.h"
#include "sanitize.h"

/* One privileged request at a time: probe, gate and write form one step. */
static pthread_mutex_t g_priv_mu = PTHREAD_MUTEX_INITIALIZER;

const char *ntfsmac_priv_gate_name(ntfsmac_policy_gate g)
{
	switch (g) {
	case NTFSMAC_GATE_ALLOWED:
		return "allowed"; /* never in a reply */
#define X(id, word)               \
	case NTFSMAC_GATE_##id:   \
		return word;
		NTFSMAC_CTL_GATE_LIST(X)
#undef X
	}
	return NTFSMAC_CTL_GATE_INVALID_INPUT;
}

ntfsmac_dmn_status ntfsmac_priv_probe(const ntfsmac_priv *p, const char *bsd, ntfsmac_probe_verdict *v,
				      ntfsmac_priv_bind *bind, ntfsmac_policy_repair_input *in)
{
	ntfsmac_dmn_status st = p->sys->probe_fresh(p->sys->ctx, bsd, v, bind);
	uint32_t codes = 0;
	bool settled = true;

	if (st == NTFSMAC_DMN_OK && p->sys->known_codes != NULL)
		settled = p->sys->known_codes(p->sys->ctx, bsd, v->reason_codes, &codes);
	if (in != NULL) {
		in->earlier_codes = codes;
		if (!settled)
			in->mounted = true; /* it is being mounted (T-M7-81) */
	}
	return st;
}

void ntfsmac_priv_release_bind(const ntfsmac_priv *p, ntfsmac_priv_bind *bind)
{
	if (p->sys->bind_release != NULL)
		p->sys->bind_release(p->sys->ctx, bind);
	bind->fd = -1;
}

void ntfsmac_priv_note_write(const ntfsmac_priv *p, const char *bsd, ntfsmac_dmn_status ws, int vexit)
{
	/* The pair of T-M7-30: killed, not reaped, may still hold the device (M7-F05, M7-F06). */
	if (ws == NTFSMAC_DMN_E_BUSY && vexit == -4 && p->sys->volmark_held != NULL)
		p->sys->volmark_held(p->sys->ctx, bsd);
}

const char *ntfsmac_priv_write_reason(ntfsmac_volmark_effect e)
{
	switch (e) {
	case NTFSMAC_VOLMARK_WROTE_NOTHING:
		return NTFSMAC_CTL_REASON_VOLMARK_REFUSED;
	case NTFSMAC_VOLMARK_WRONG_DEVICE:
		return NTFSMAC_CTL_REASON_BINDING;
	case NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN:
		break;
	}
	return NTFSMAC_CTL_REASON_VOLMARK_FAILED;
}

ntfsmac_dmn_status ntfsmac_priv_refuse(char *reply, size_t cap, const char *reason)
{
	snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\",\"reason\":\"%s\"}",
		 ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_DENIED), reason);
	return NTFSMAC_DMN_E_DENIED;
}

ntfsmac_dmn_status ntfsmac_priv_failed(char *reply, size_t cap, ntfsmac_dmn_status st,
				       const char *reason)
{
	snprintf(reply, cap, "{\"ok\":false,\"error\":\"%s\",\"status\":\"%s\",\"reason\":\"%s\"}",
		 ntfsmac_ctl_error_name(NTFSMAC_CTL_ERR_FAILED), ntfsmac_dmn_status_name(st), reason);
	return st;
}

/* The typed label is the sanitised label `list` shows; the serial is its last 8 hex digits. */
bool ntfsmac_priv_confirmation_ok(const ntfsmac_probe_verdict *v, const char *label,
				  const char *serial)
{
	char want_label[NTFSMAC_LABEL_PART_SIZE];
	char want_serial[16];

	if (ntfsmac_label_sanitize(v->label, v->label_len, v->serial, want_label,
				   sizeof want_label) == 0)
		return false;
	snprintf(want_serial, sizeof want_serial, "%08" PRIX32, (uint32_t)(v->serial & 0xFFFFFFFFu));
	return strcmp(label, want_label) == 0 && strcmp(serial, want_serial) == 0;
}

static const char *warning_name(ntfsmac_policy_clear_warning w);

/* NULL for a value that is no marker. */
static const char *marker_name(ntfsmac_journal_marker m)
{
	switch (m) {
#define X(id, word)                         \
	case NTFSMAC_JOURNAL_MARKER_##id:   \
		return word;
		NTFSMAC_CTL_JOURNAL_MARKER_LIST(X)
#undef X
	}
	return NULL;
}

size_t ntfsmac_priv_journal_member(const ntfsmac_journal_entry *e, bool unreadable,
				   const ntfsmac_probe_verdict *last, char *buf, size_t cap)
{
	struct tm tm;
	time_t t;
	char when[32];
	int n;

	if (e == NULL || buf == NULL || marker_name(e->marker) == NULL)
		return 0;
	if (unreadable) {
		n = snprintf(buf, cap, "\"journal\":{\"state\":\"%s\",\"warning\":\"%s\"}",
			     NTFSMAC_CTL_JOURNAL_STATE_UNREADABLE, NTFSMAC_CTL_WARNING_UNREADABLE);
		return n > 0 && (size_t)n < cap ? (size_t)n : 0;
	}
	t = (time_t)e->created;
	if (gmtime_r(&t, &tm) == NULL || strftime(when, sizeof when, "%Y-%m-%dT%H:%M:%SZ", &tm) == 0)
		snprintf(when, sizeof when, NTFSMAC_CTL_JOURNAL_LEFT_OPEN_UNKNOWN);
	n = snprintf(buf, cap,
		     "\"journal\":{\"marker\":\"%s\",\"state\":\"%s\",\"warning\":\"%s\",\"left_open\":\"%s\"}",
		     marker_name(e->marker),
		     e->state == NTFSMAC_JOURNAL_STATE_WRITE_ERROR ? NTFSMAC_CTL_JOURNAL_STATE_WRITE_ERROR
								   : NTFSMAC_CTL_JOURNAL_STATE_OPEN,
		     warning_name(ntfsmac_policy_journal_clear_warning(e, last)), when);
	return n > 0 && (size_t)n < cap ? (size_t)n : 0;
}

static const char *warning_name(ntfsmac_policy_clear_warning w)
{
	return w == NTFSMAC_CLEAR_WARNING_WRITE_ERROR  ? NTFSMAC_CTL_WARNING_WRITE_ERROR
	       : w == NTFSMAC_CLEAR_WARNING_LOST_FLUSH ? NTFSMAC_CTL_WARNING_LOST_FLUSH
							: NTFSMAC_CTL_WARNING_NONE;
}

ntfsmac_dmn_status ntfsmac_priv_journal_clear(void *ctx, const ntfsmac_ctl_peer *peer,
					      const char *bsd, const char *confirm_label,
					      const char *confirm_serial, char *reply, size_t cap)
{
	ntfsmac_priv *p = ctx;
	ntfsmac_priv_volume vol;
	ntfsmac_probe_verdict *v;
	ntfsmac_priv_bind bind;
	ntfsmac_journal_entry e;
	const ntfsmac_journal_entry *ep;
	ntfsmac_policy_journal_clear_input in;
	ntfsmac_policy_gate gate;
	ntfsmac_dmn_status st;
	ntfsmac_journal_status js;
	bool present;
	static ntfsmac_probe_verdict verdict; /* big (about 10 KiB); serialised by g_priv_mu */

	if (p == NULL || p->sys == NULL || p->journal == NULL || peer == NULL || bsd == NULL ||
	    confirm_label == NULL || confirm_serial == NULL || reply == NULL || cap == 0)
		return NTFSMAC_DMN_E_INVAL;
	pthread_mutex_lock(&g_priv_mu);
	v = &verdict;
	memset(&vol, 0, sizeof vol);
	if (!p->sys->volume(p->sys->ctx, bsd, &vol)) {
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_NO_VOLUME);
		goto out;
	}
	memset(v, 0, sizeof *v);
	bind.fd = -1;
	if (ntfsmac_priv_probe(p, bsd, v, &bind, NULL) != NTFSMAC_DMN_OK) {
		ntfsmac_priv_release_bind(p, &bind);
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_PROBE_FAILED);
		goto out;
	}
	ntfsmac_priv_release_bind(p, &bind); /* journal-clear writes nothing to the volume */
	/* an entry that cannot be read may still be moved away: the stand-in goes through the gate */
	present = ntfsmac_session_entry(p->journal, v->serial, v->total_sectors, &e) != NTFSMAC_ENTRY_NONE;
	ep = present ? &e : NULL;

	memset(&in, 0, sizeof in);
	in.entry = ep;
	in.probe = v;
	in.mounted_rw = vol.mounted_rw;
	in.live_session_owns_entry = present && e.session_id != 0 &&
				     p->sys->session_live(p->sys->ctx, e.session_id);
	in.peer_authorised = true; /* checks 1 to 4 ran before this function was called */
	in.confirmation_ok = ntfsmac_priv_confirmation_ok(v, confirm_label, confirm_serial);
	gate = ntfsmac_policy_gate_journal_clear(&in);
	if (gate != NTFSMAC_GATE_ALLOWED) {
		st = ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(gate));
		goto out;
	}

	/* Only the entry the gate looked at: a new session of this serial may have started since. */
	js = ntfsmac_journal_remove_if(p->journal, ep, NTFSMAC_JOURNAL_REMOVE_JOURNAL_CLEAR,
				       p->sys->now(p->sys->ctx));
	if (js == NTFSMAC_JOURNAL_ERR_PATH_CONDITION || js == NTFSMAC_JOURNAL_ERR_NOT_FOUND) {
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_ENTRY_CHANGED);
		goto out;
	}
	if (js != NTFSMAC_JOURNAL_OK) {
		/* also when only a sync failed and the entry is gone: the text of the CLI covers both */
		st = ntfsmac_priv_failed(reply, cap, NTFSMAC_DMN_E_IO, NTFSMAC_CTL_REASON_JOURNAL);
		goto out;
	}
	snprintf(reply, cap, "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_CLEARED "\",\"warning\":\"%s\"}",
		 warning_name(ntfsmac_policy_journal_clear_warning(ep, v)));
	st = NTFSMAC_DMN_OK;
out:
	pthread_mutex_unlock(&g_priv_mu);
	return st;
}

const char *ntfsmac_priv_name_check_member(const ntfsmac_probe_verdict *v)
{
	return (v->reason_codes & NTFSMAC_PROBE_REASON_BIT(NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT)) != 0
		       ? ",\"name_check\":\"" NTFSMAC_CTL_NAME_CHECK_TIMED_OUT "\""
		       : "";
}

ntfsmac_dmn_status ntfsmac_priv_repair(void *ctx, const ntfsmac_ctl_peer *peer, const char *bsd,
				       ntfsmac_ctl_repair_action action, const char *confirm_label,
				       const char *confirm_serial, char *reply, size_t cap)
{
	ntfsmac_priv *p = ctx;
	ntfsmac_priv_volume vol;
	ntfsmac_probe_verdict *v;
	ntfsmac_priv_bind bind;
	ntfsmac_journal_entry e;
	ntfsmac_policy_repair_input in;
	ntfsmac_policy_gate gate;
	ntfsmac_dmn_status st, ws;
	bool present, removed = false;
	int vexit = -3;
	static ntfsmac_probe_verdict verdict;

	if (p == NULL || p->sys == NULL || p->journal == NULL || peer == NULL || bsd == NULL ||
	    confirm_label == NULL || confirm_serial == NULL || reply == NULL || cap == 0)
		return NTFSMAC_DMN_E_INVAL;
	if (action == NTFSMAC_CTL_REPAIR_SYNC_MIRROR) {
		ntfsmac_dmn_status ms;

		pthread_mutex_lock(&g_priv_mu);
		ms = ntfsmac_priv_repair_mirror(p, bsd, confirm_label, confirm_serial, reply, cap);
		pthread_mutex_unlock(&g_priv_mu);
		return ms;
	}
	if (action != NTFSMAC_CTL_REPAIR_CLEAR_DIRTY) {
		reply[0] = '\0'; /* not an action of this daemon: the dispatcher answers "not implemented" */
		return NTFSMAC_DMN_E_NOTIMPL;
	}
	pthread_mutex_lock(&g_priv_mu);
	v = &verdict;
	bind.fd = -1;
	memset(&vol, 0, sizeof vol);
	if (!p->sys->volume(p->sys->ctx, bsd, &vol)) {
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_NO_VOLUME);
		goto out;
	}
	if (vol.held) {
		/* M7-F06: a process may still hold the device; no new volmark, not even a probe. */
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_DEVICE_BUSY);
		goto out;
	}
	if (vol.probing) { /* T-M7-81: what the attach finds is not known yet */
		st = ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(NTFSMAC_GATE_MOUNTED));
		goto out;
	}
	memset(v, 0, sizeof *v);
	memset(&in, 0, sizeof in);
	in.mounted = vol.mounted;
	if (ntfsmac_priv_probe(p, bsd, v, &bind, &in) != NTFSMAC_DMN_OK) {
		ntfsmac_priv_release_bind(p, &bind);
		st = ntfsmac_priv_refuse(reply, cap, NTFSMAC_CTL_REASON_PROBE_FAILED);
		goto out;
	}

	in.probe = v;
	in.peer_authorised = true;
	in.confirmation_ok = ntfsmac_priv_confirmation_ok(v, confirm_label, confirm_serial);
	gate = ntfsmac_policy_gate_repair(&in);
	if (gate != NTFSMAC_GATE_ALLOWED) {
		st = ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(gate));
		goto out;
	}
	/*
	 * The entry that path 4 will remove must not belong to a live session (a clone of a volume
	 * that another disk has mounted rw): the same condition as the journal-clear gate.
	 */
	present = ntfsmac_session_entry(p->journal, v->serial, v->total_sectors, &e) != NTFSMAC_ENTRY_NONE;
	if (present && e.session_id != 0 && p->sys->session_live(p->sys->ctx, e.session_id)) {
		st = ntfsmac_priv_refuse(reply, cap, ntfsmac_priv_gate_name(NTFSMAC_GATE_LIVE_SESSION));
		goto out;
	}

	ws = p->sys->clear_dirty(p->sys->ctx, bsd, v, &bind, &vexit);
	bind.fd = -1; /* taken over and closed by the write, whatever it returned */
	ntfsmac_priv_note_write(p, bsd, ws, vexit);
	if (ws != NTFSMAC_DMN_OK) {
		/* The entry stays in every case. No new probe here: the reply carries no state. */
		ntfsmac_volmark_effect effect = ntfsmac_volmark_classify(vexit);
		const char *reason = ntfsmac_priv_write_reason(effect);

		st = effect == NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN ? ntfsmac_priv_failed(reply, cap, ws, reason)
								: ntfsmac_priv_refuse(reply, cap, reason);
		goto out;
	}
	if (present) {
		/*
		 * Path 4. After a failure the entry is still there, and the next attach is ro until journal-clear;
		 * or only a sync failed and it is gone, unless a power cut brings it back (T-M7-151).
		 */
		removed = ntfsmac_journal_remove_if(p->journal, &e, NTFSMAC_JOURNAL_REMOVE_REPAIR,
						    p->sys->now(p->sys->ctx)) == NTFSMAC_JOURNAL_OK;
		if (!removed && ntfsmac_journal_entry_gone(p->journal, &e)) {
			NTFSMAC_LOGW("%s: the journal entry was removed, but that is not proven to be on the disk: "
				     "after a power cut the next mount may be read-only", bsd);
			removed = true;
		}
	}
	snprintf(reply, cap,
		 "{\"ok\":true,\"result\":\"" NTFSMAC_CTL_RESULT_REPAIRED
		 "\",\"journal_entry\":\"%s\",\"warning\":\"%s\"%s}",
		 !present  ? NTFSMAC_CTL_ENTRY_NONE
		 : removed ? NTFSMAC_CTL_ENTRY_REMOVED
			   : NTFSMAC_CTL_ENTRY_KEPT,
		 present ? NTFSMAC_CTL_WARNING_JOURNAL_ENTRY : NTFSMAC_CTL_WARNING_NONE,
		 ntfsmac_priv_name_check_member(v));
	st = NTFSMAC_DMN_OK;
out:
	ntfsmac_priv_release_bind(p, &bind);
	pthread_mutex_unlock(&g_priv_mu);
	return st;
}

/* ------------------------------------------------------------------ */
/* The real facts                                                      */
/* ------------------------------------------------------------------ */

static bool real_volume(void *ctx, const char *bsd, ntfsmac_priv_volume *out)
{
	const ntfsmac_priv_sys_real *r = ctx;

	return r->volume(r->registry_ctx, bsd, out);
}

static bool real_session_live(void *ctx, uint64_t id)
{
	const ntfsmac_priv_sys_real *r = ctx;

	return r->session_live(r->registry_ctx, id);
}

/*
 * Section 4.1 steps 4 and 6 for one request: open A (O_RDONLY), read block 0 and note the
 * DAMediaPath before the probe runs, then run the probe on that same A and keep A open.
 */
static ntfsmac_dmn_status real_probe_fresh(void *ctx, const char *bsd, ntfsmac_probe_verdict *out,
					   ntfsmac_priv_bind *bind)
{
	const ntfsmac_priv_sys_real *r = ctx;
	ntfsmac_probe_run run;
	ntfsmac_disk_info di;
	ntfsmac_dmn_status st;
	int fd;

	bind->fd = -1;
	memset(&di, 0, sizeof di);
	if (r->ss->describe(r->ss->ctx, bsd, &di) != NTFSMAC_DMN_OK)
		return NTFSMAC_DMN_E_IO;
	fd = r->ss->open_device(r->ss->ctx, bsd, false);
	if (fd < 0)
		return NTFSMAC_DMN_E_IO;
	if (r->ss->read_block0(r->ss->ctx, fd, bind->block0) != 0) {
		r->ss->close_fd(r->ss->ctx, fd);
		return NTFSMAC_DMN_E_IO;
	}
	snprintf(bind->media_path, sizeof bind->media_path, "%s", di.media_path);
	memset(&run, 0, sizeof run);
	run.device_fd = fd;
	run.timeout_s = NTFSMAC_PROBE_LIMIT_S;
	st = ntfsmac_spawn_probe(&run, out);
	if (st != NTFSMAC_DMN_OK) {
		r->ss->close_fd(r->ss->ctx, fd);
		return st;
	}
	bind->fd = fd;
	return NTFSMAC_DMN_OK;
}

static void real_bind_release(void *ctx, ntfsmac_priv_bind *bind)
{
	const ntfsmac_priv_sys_real *r = ctx;

	if (bind->fd >= 0)
		r->ss->close_fd(r->ss->ctx, bind->fd);
	bind->fd = -1;
}

/* A bound volmark write on the descriptor in `bind`, which it takes over (clear-repair, sync-mirror). */
static ntfsmac_dmn_status real_bound_write(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
					   ntfsmac_priv_bind *bind, ntfsmac_volmark_op op, int *exit_code)
{
	const ntfsmac_priv_sys_real *r = ctx;
	ntfsmac_session_begin_in in;
	ntfsmac_dmn_status st;

	memset(&in, 0, sizeof in);
	in.bsd = bsd;
	in.verdict = v;
	in.probe_fd = bind->fd;
	memcpy(in.block0, bind->block0, sizeof in.block0);
	snprintf(in.media_path, sizeof in.media_path, "%s", bind->media_path);
	st = ntfsmac_session_marker_write(r->ss, &in, op, NTFSMAC_VOLMARK_LIMIT_S, exit_code);
	bind->fd = -1;
	return st;
}

static ntfsmac_dmn_status real_clear_dirty(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
					   ntfsmac_priv_bind *bind, int *exit_code)
{
	return real_bound_write(ctx, bsd, v, bind, NTFSMAC_VOLMARK_CLEAR_REPAIR, exit_code);
}

static ntfsmac_dmn_status real_sync_mirror(void *ctx, const char *bsd, const ntfsmac_probe_verdict *v,
					   ntfsmac_priv_bind *bind, int *exit_code)
{
	return real_bound_write(ctx, bsd, v, bind, NTFSMAC_VOLMARK_SYNC_MIRROR, exit_code);
}

static bool real_known_codes(void *ctx, const char *bsd, uint32_t fresh, uint32_t *known)
{
	const ntfsmac_priv_sys_real *r = ctx;

	*known = 0;
	return r->known_codes == NULL || r->known_codes(r->registry_ctx, bsd, fresh, known);
}

static void real_volmark_held(void *ctx, const char *bsd)
{
	const ntfsmac_priv_sys_real *r = ctx;

	if (r->volmark_held != NULL)
		r->volmark_held(r->registry_ctx, bsd);
}

static int64_t real_priv_now(void *ctx)
{
	const ntfsmac_priv_sys_real *r = ctx;

	return r->ss->now(r->ss->ctx);
}

void ntfsmac_priv_sys_real_init(ntfsmac_priv_sys_real *r, const ntfsmac_session_sys *ss,
				bool (*volume)(void *, const char *, ntfsmac_priv_volume *),
				bool (*session_live)(void *, uint64_t), void *registry_ctx)
{
	memset(r, 0, sizeof *r);
	r->ss = ss;
	r->volume = volume;
	r->session_live = session_live;
	r->registry_ctx = registry_ctx;
	r->sys.ctx = r;
	r->sys.volume = real_volume;
	r->sys.probe_fresh = real_probe_fresh;
	r->sys.bind_release = real_bind_release;
	r->sys.session_live = real_session_live;
	r->sys.clear_dirty = real_clear_dirty;
	r->sys.sync_mirror = real_sync_mirror;
	r->sys.now = real_priv_now;
	r->sys.volmark_held = real_volmark_held; /* forwards to r->volmark_held when the caller sets it */
	r->sys.known_codes = real_known_codes;   /* the same */
}
