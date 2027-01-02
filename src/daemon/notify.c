/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * User notifications (T-M4-08; docs/ARCHITECTURE.md sections 3.2, 3.6, 3.7, 4.1 step 9, 4.5 step 3
 * and 7).
 *
 * The text of every notification is built here from a fixed template, the sanitised label
 * (ADR-016) and a fixed reason text of the daemon, never from a string of the disk or of a
 * request (ntfsmac_notify_text(), pure, tested on every host). Delivery shows a banner to the
 * console user with the Mac app, or with osascript when the app cannot, which the daemon starts in the
 * user's login session with `launchctl asuser`, as that user, and gives the text as an argument (never as
 * script source), so no text can act as a script. The call returns at once; a detached thread waits for
 * each helper for at most 10 s and then kills it. When no one is at the console, or off macOS, the
 * text is only logged.
 */
#include "../common/posix.h"

#include "console.h"
#include "internal.h"
#include "helper.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "ntfsmac/log.h"

#define NOTIFY_TEXT_MAX 512u
#define NOTIFY_TITLE "ntfs-macos"

/* ------------------------------------------------------------------ */
/* Text                                                                */
/* ------------------------------------------------------------------ */

/* Copy `s` into out (cap bytes), replacing every control byte, so that no text breaks a line. */
static void put_safe(char *out, size_t cap, const char *s)
{
	size_t i;

	if (cap == 0)
		return;
	for (i = 0; i + 1 < cap && s != NULL && s[i] != '\0'; i++) {
		unsigned char c = (unsigned char)s[i];

		out[i] = (c < 0x20u || c == 0x7Fu) ? '?' : (char)c;
	}
	out[i] = '\0';
}

ntfsmac_notify_kind ntfsmac_notify_refused_kind(const ntfsmac_probe_verdict *pv, ntfsmac_policy_note note,
						bool have_entry, const ntfsmac_journal_entry *e,
						const char **remedy)
{
	bool interrupted = have_entry && e != NULL &&
			   (e->marker == NTFSMAC_JOURNAL_MARKER_PENDING ||
			    (e->marker == NTFSMAC_JOURNAL_MARKER_SET &&
			     e->state == NTFSMAC_JOURNAL_STATE_OPEN));

	*remedy = NULL;
	if (note == NTFSMAC_POLICY_NOTE_MIRROR_SPLIT) {
		if (!interrupted)
			return NTFSMAC_NOTIFY_MIRROR_SPLIT;
		*remedy = "Run ntfsmac repair --sync-mirror, or Windows chkdsk.";
		return NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED;
	}
	if (interrupted && pv != NULL && pv->state == NTFSMAC_PROBE_STATE_CORRUPT) {
		*remedy = "Run Windows chkdsk.";
		return NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED;
	}
	return NTFSMAC_NOTIFY_REFUSED;
}

size_t ntfsmac_notify_text(ntfsmac_notify_kind kind, const char *label, const char *reason,
			   char *buf, size_t cap)
{
	char name[NTFSMAC_JOURNAL_LABEL_MAX_BYTES * 4u + 8u];
	char why[160];
	const char *vol;
	int n;

	if (buf == NULL || cap == 0)
		return 0;
	buf[0] = '\0';
	put_safe(name, sizeof name, label);
	put_safe(why, sizeof why, reason);
	vol = name[0] != '\0' ? name : "the volume";

	switch (kind) {
	case NTFSMAC_NOTIFY_MOUNTED_RW:
		n = snprintf(buf, cap, "%s is mounted read/write.", vol);
		break;
	case NTFSMAC_NOTIFY_MOUNTED_RO:
		/* Section 4.1 step 9: the mode and, for ro, the reason. */
		if (why[0] != '\0')
			n = snprintf(buf, cap, "%s is mounted read-only: %s.", vol, why);
		else
			n = snprintf(buf, cap, "%s is mounted read-only.", vol);
		break;
	case NTFSMAC_NOTIFY_UNMOUNTED_CLEAN:
	case NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM:
		/* Section 4.5 step 3, and why step 4 did not eject the disk */
		n = snprintf(buf, cap, "%s unmounted, all data written%s.%s%s%s", vol,
			     kind == NTFSMAC_NOTIFY_UNMOUNTED_CLEAN
				     ? ""
				     : "; this drive did not confirm that its cache was flushed",
			     why[0] != '\0' ? " The disk was not ejected: " : "", why, why[0] != '\0' ? "." : "");
		break;
	case NTFSMAC_NOTIFY_NOT_EJECTED:
		n = snprintf(buf, cap, "The disk of %s was not ejected%s%s.", vol, why[0] != '\0' ? ": " : "", why);
		break;
	case NTFSMAC_NOTIFY_EJECTED_RO:
		n = snprintf(buf, cap, "%s ejected.", vol);
		break;
	case NTFSMAC_NOTIFY_EJECTED_CLEAN:
		n = snprintf(buf, cap, "%s ejected, all data written.", vol);
		break;
	case NTFSMAC_NOTIFY_EJECTED_NO_FLUSH_CONFIRM:
		/* Section 4.5 step 3, the wording of a `W` record or a failed daemon flush. */
		n = snprintf(buf, cap,
			     "%s ejected, all data written; this drive did not confirm that its "
			     "cache was flushed.",
			     vol);
		break;
	case NTFSMAC_NOTIFY_SESSION_UNCLEAN:
		n = snprintf(buf, cap,
			     "%s did not end its session cleanly. The volume will be read-only next "
			     "time; run chkdsk /f on Windows, then attach it to this Mac, run sudo "
			     "ntfsmac journal-clear, and unmount and mount it again.%s%s",
			     vol, why[0] != '\0' ? " " : "", why);
		break;
	case NTFSMAC_NOTIFY_END_NOT_SAVED:
		n = snprintf(buf, cap,
			     "%s was unmounted, but this Mac could not confirm that the end of its session "
			     "was saved. The volume may be read-only next time. If it is, run chkdsk /f on "
			     "Windows, then attach it to this Mac, run sudo ntfsmac journal-clear, and "
			     "unmount and mount it again.",
			     vol);
		break;
	case NTFSMAC_NOTIFY_WRITE_ERROR:
		/* Section 7, first `E` record; `reason` is the time the session started. */
		if (why[0] != '\0')
			n = snprintf(buf, cap,
				     "Write error on %s: unmounting. Data written after %s may be lost.",
				     vol, why);
		else
			n = snprintf(buf, cap,
				     "Write error on %s: unmounting. Data written in this session may "
				     "be lost.",
				     vol);
		break;
	case NTFSMAC_NOTIFY_REFUSED:
		if (why[0] != '\0')
			n = snprintf(buf, cap, "%s was not mounted: %s.", vol, why);
		else
			n = snprintf(buf, cap, "%s was not mounted.", vol);
		break;
	case NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED:
		/* Section 3.6, residual risk R-33: the text of the interrupted marking; `reason`
		 * names the remedy of the state. */
		n = snprintf(buf, cap,
			     "%s: this Mac was interrupted while marking the volume; data was not "
			     "changed.%s%s",
			     vol, why[0] != '\0' ? " " : "", why);
		break;
	case NTFSMAC_NOTIFY_MIRROR_SPLIT:
		/* Sections 3.2 and 3.7: no journal entry with an interrupted marker behind it. */
		n = snprintf(buf, cap,
			     "%s: this volume was interrupted while NTFS-3G updated its file table; "
			     "the data region was not touched. Run ntfsmac repair --sync-mirror, or "
			     "Windows chkdsk.",
			     vol);
		break;
	case NTFSMAC_NOTIFY_STRAY_MOUNT:
		/* T-M4-06 review H1 */
		n = snprintf(buf, cap,
			     "%s: the program that serves the volume mounted another file system. "
			     "It was stopped and the volume was detached.",
			     vol);
		break;
	case NTFSMAC_NOTIFY_MOUNTS_UNCHECKED:
		/*
		 * T-M7-89: the same action as for a stray mount, and no word of one. Also after an unmount
		 * by the user whose last look failed, so the text does not say why the volume was detached.
		 */
		n = snprintf(buf, cap,
			     "%s was detached. The mounts on this Mac could not be checked, so its session "
			     "counts as not clean: if the volume was read/write, it will be read-only next "
			     "time. The log of ntfsmac names the cause.",
			     vol);
		break;
	case NTFSMAC_NOTIFY_LEFT_MOUNTED:
		/* #9, owner decision 2026-11-26: no label, the mount is not known to be ours */
		n = snprintf(buf, cap,
			     "A read/write volume was left mounted when ntfsmac restarted: it has the "
			     "name of a volume that was left open, but ntfsmac cannot prove that it is "
			     "that volume. Eject it before you unplug its disk; `ntfsmac doctor` says more.");
		break;
	default:
		n = -1;
		break;
	}
	if (n < 0 || (size_t)n >= cap) {
		buf[0] = '\0';
		return 0;
	}
	return (size_t)n;
}

/* ------------------------------------------------------------------ */
/* Delivery                                                            */
/* ------------------------------------------------------------------ */

#if defined(NTFSMAC_TEST_SEAMS)
static pthread_mutex_t g_sink_mu = PTHREAD_MUTEX_INITIALIZER;
static ntfsmac_notify_sink_fn g_sink;
static void *g_sink_ctx;

void ntfsmac_notify_set_sink(ntfsmac_notify_sink_fn fn, void *ctx)
{
	pthread_mutex_lock(&g_sink_mu);
	g_sink = fn;
	g_sink_ctx = ctx;
	pthread_mutex_unlock(&g_sink_mu);
}
#endif

/* ---- outcome of the last banner (T-M7-06) ---- */

int ntfsmac_banner_status(bool waited, int wst)
{
	if (!waited)
		return -1;
	if (WIFEXITED(wst))
		return WEXITSTATUS(wst);
	if (WIFSIGNALED(wst))
		return 128 + WTERMSIG(wst);
	return -1;
}

ntfsmac_banner_outcome ntfsmac_banner_classify(bool started, bool timed_out, int status)
{
	ntfsmac_banner_outcome o = {NTFSMAC_BANNER_OK, 0};

	if (!started) {
		o.state = NTFSMAC_BANNER_START_FAILED;
	} else if (timed_out) {
		o.state = NTFSMAC_BANNER_TIMEOUT;
	} else if (status != 0) {
		o.state = NTFSMAC_BANNER_NONZERO_EXIT;
		o.exit_code = status < 0 || status > 255 ? 255 : status;
	}
	return o;
}

bool ntfsmac_banner_needs_probe(const ntfsmac_banner_outcome *o)
{
	return o->state == NTFSMAC_BANNER_NONZERO_EXIT && o->exit_code == 1;
}

ntfsmac_banner_outcome ntfsmac_banner_refine(ntfsmac_banner_outcome o, int probe_status)
{
	/* `sudo -n -u #UID /usr/bin/true` exits 1 when sudo would need a password; /usr/bin/true
	 * never exits 1 itself. Exit 0 proves sudo allows it, so the 1 came from osascript or
	 * launchctl. Anything else (probe not started, timed out, other status) proves nothing. */
	if (ntfsmac_banner_needs_probe(&o) && probe_status == 1)
		o.state = NTFSMAC_BANNER_SUDO_REFUSED;
	return o;
}

const char *ntfsmac_banner_state_name(ntfsmac_banner_state s)
{
	switch (s) {
	case NTFSMAC_BANNER_NEVER: return "never";
	case NTFSMAC_BANNER_OK: return "ok";
	case NTFSMAC_BANNER_START_FAILED: return "start-failed";
	case NTFSMAC_BANNER_SUDO_REFUSED: return "sudo-refused";
	case NTFSMAC_BANNER_TIMEOUT: return "timeout";
	case NTFSMAC_BANNER_NONZERO_EXIT: return "nonzero-exit";
	default: return "unknown";
	}
}

bool ntfsmac_banner_app_gives_up(bool started, bool timed_out, int status)
{
	if (!started)
		return true;
	return !timed_out && status != 0 && status != NTFSMAC_BANNER_APP_OFF && status != NTFSMAC_BANNER_APP_NO_ANSWER;
}

long ntfsmac_banner_value(const ntfsmac_banner_outcome *o)
{
	return (long)o->state * 1000L + o->exit_code;
}

ntfsmac_doctor_finding ntfsmac_banner_finding(const ntfsmac_banner_outcome *o)
{
	ntfsmac_doctor_finding f;

	f.code = (int)NTFSMAC_DOCTOR_NOTIFY_DELIVERY;
	f.ok = o->state == NTFSMAC_BANNER_NEVER || o->state == NTFSMAC_BANNER_OK ||
	       (o->state == NTFSMAC_BANNER_NONZERO_EXIT && o->exit_code == NTFSMAC_BANNER_APP_OFF);
	f.value = ntfsmac_banner_value(o);
	return f;
}

static pthread_mutex_t g_banner_mu = PTHREAD_MUTEX_INITIALIZER;
static ntfsmac_banner_outcome g_banner_last; /* zero: NEVER */
static uint64_t g_banner_issued;             /* last sequence number handed out */
static uint64_t g_banner_stored;             /* sequence number of g_banner_last */

uint64_t ntfsmac_banner_begin(void)
{
	uint64_t seq;

	pthread_mutex_lock(&g_banner_mu);
	seq = ++g_banner_issued;
	pthread_mutex_unlock(&g_banner_mu);
	return seq;
}

bool ntfsmac_banner_record_seq(uint64_t seq, const ntfsmac_banner_outcome *o)
{
	bool took = false;

	pthread_mutex_lock(&g_banner_mu);
	if (seq >= g_banner_stored) { /* a slow, older banner never overwrites a newer one */
		g_banner_last = *o;
		g_banner_stored = seq;
		took = true;
	}
	pthread_mutex_unlock(&g_banner_mu);
	return took;
}

ntfsmac_banner_outcome ntfsmac_banner_last(void)
{
	ntfsmac_banner_outcome o;

	pthread_mutex_lock(&g_banner_mu);
	o = g_banner_last;
	pthread_mutex_unlock(&g_banner_mu);
	return o;
}

#if defined(__APPLE__)

typedef struct banner {
	uid_t uid;
	uint64_t seq;
	char text[NOTIFY_TEXT_MAX];
} banner;

/* How the helper ended, as ntfsmac_banner_status() says it: -1 when that is not known. */
static int banner_status(const ntfsmac_helper_end *end)
{
	return ntfsmac_banner_status(end->reaped, end->wst);
}

static void *banner_thread(void *arg)
{
	banner *b = arg;
	char who[24];
	char data[NOTIFY_TEXT_MAX + sizeof "text="];
	/* "text=": no label makes it an option that the frameworks of macOS read from the arguments */
	char *app[] = {(char *)NTFSMAC_BANNER_APP, (char *)"--notify", data, NULL};
	/* osascript gives the arguments after the scripts to `on run argv`: the text is data. */
	char *tool[] = {(char *)"/usr/bin/osascript",
			(char *)"-e", (char *)"on run argv",
			(char *)"-e", (char *)"display notification (item 1 of argv) with title (item 2 of argv)",
			(char *)"-e", (char *)"end run",
			/* "--": the text is never read as an option, even if it starts with "-" (M4 F-01) */
			(char *)"--", b->text, (char *)NOTIFY_TITLE, NULL};
	char *probe[] = {(char *)"/usr/bin/sudo", (char *)"-n", (char *)"-u", who,
			 (char *)"/usr/bin/true", NULL};
	ntfsmac_helper_end end;
	ntfsmac_banner_outcome o;
	bool stored;

	snprintf(data, sizeof data, "text=%s", b->text);
	memset(&end, 0, sizeof end);
	if (access(NTFSMAC_BANNER_APP, X_OK) == 0)
		ntfsmac_helper_run_as(b->uid, app, NTFSMAC_BANNER_WAIT_MS, NULL, 0, &end);
	if (ntfsmac_banner_app_gives_up(end.started, end.timed_out, banner_status(&end)))
		ntfsmac_helper_run_as(b->uid, tool, NTFSMAC_BANNER_WAIT_MS, NULL, 0, &end);
	o = ntfsmac_banner_classify(end.started, end.timed_out, banner_status(&end));
	if (ntfsmac_banner_needs_probe(&o)) {
		/* Exit 1 has two possible sources; ask sudo alone, bounded, in this thread (never in
		 * doctor), to tell them apart. */
		snprintf(who, sizeof who, "#%u", (unsigned)b->uid);
		ntfsmac_helper_run(probe, NTFSMAC_BANNER_PROBE_WAIT_MS, NULL, 0, &end);
		o = ntfsmac_banner_refine(o, end.started && !end.timed_out ? banner_status(&end) : -1);
	}
	/* Only the report learns of a failure; nothing else reads it (T-M7-06). */
	/* Every failure is logged; only the store depends on the order (a newer outcome wins). */
	stored = ntfsmac_banner_record_seq(b->seq, &o);
	if (o.state != NTFSMAC_BANNER_OK)
		NTFSMAC_LOGW("notification banner not delivered: %s, exit status %d%s",
			     ntfsmac_banner_state_name(o.state), o.exit_code,
			     stored ? "" : " (superseded by a newer banner)");
	free(b);
	return NULL;
}

/* No helper thread could be made: the banner is not shown; the report says so. */
static ntfsmac_dmn_status banner_not_started(uint64_t seq)
{
	ntfsmac_banner_outcome o = ntfsmac_banner_classify(false, false, 0);

	(void)ntfsmac_banner_record_seq(seq, &o);
	NTFSMAC_LOGW("notification banner not delivered: %s",
		     ntfsmac_banner_state_name(o.state));
	return NTFSMAC_DMN_E_IO;
}

static ntfsmac_dmn_status deliver_banner(const char *text)
{
	uid_t uid;
	banner *b;
	pthread_t t;
	pthread_attr_t at;
	uint64_t seq;

	if (!ntfsmac_console_uid(&uid)) /* no one is logged in */
		return NTFSMAC_DMN_E_STATE;
	seq = ntfsmac_banner_begin();
	b = calloc(1, sizeof *b);
	if (b == NULL)
		return banner_not_started(seq);
	b->uid = uid;
	b->seq = seq;
	snprintf(b->text, sizeof b->text, "%s", text);
	if (pthread_attr_init(&at) != 0) {
		free(b);
		return banner_not_started(seq);
	}
	(void)pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
	if (pthread_create(&t, &at, banner_thread, b) != 0) {
		pthread_attr_destroy(&at);
		free(b);
		return banner_not_started(seq);
	}
	pthread_attr_destroy(&at);
	return NTFSMAC_DMN_OK;
}

#else

static ntfsmac_dmn_status deliver_banner(const char *text)
{
	(void)text;
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif

ntfsmac_dmn_status ntfsmac_notify_post(ntfsmac_notify_kind kind, const char *label,
				       const char *reason)
{
	char text[NOTIFY_TEXT_MAX];
#if defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_notify_sink_fn sink;
	void *sctx;
#endif

	if (ntfsmac_notify_text(kind, label, reason, text, sizeof text) == 0)
		return NTFSMAC_DMN_E_INVAL;
	NTFSMAC_LOGI("notification: %s", text);
#if defined(NTFSMAC_TEST_SEAMS)
	pthread_mutex_lock(&g_sink_mu);
	sink = g_sink;
	sctx = g_sink_ctx;
	pthread_mutex_unlock(&g_sink_mu);
	if (sink != NULL) {
		sink(kind, text, sctx);
		return NTFSMAC_DMN_OK;
	}
#endif
	return deliver_banner(text);
}
