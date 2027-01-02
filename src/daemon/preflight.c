/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The attach pre-flight (T-M7-21; docs/ARCHITECTURE.md section 7, macFUSE row): what must hold
 * before a session starts. A session writes the journal entry and the on-disk marker before the
 * worker runs, and a worker that cannot run leaves both behind (the session cannot be proven
 * clean). So what is known to stop every worker is checked first, and the answer is "no session":
 * the disk is left to the system and nothing is written.
 *
 * The decision is pure. The facts are the ones `doctor` reads (setup_facts.c) and the extension state
 * of the daemon's helper (section 8.4), whose ENABLED answer is kept for a short time so that the
 * helper does not run on every attach.
 */
#include "internal.h"

#include <pthread.h>

ntfsmac_doctor_ext_state ntfsmac_ext_ask(ntfsmac_doctor_ext_state (*query)(void *ctx, unsigned wait_ms), void *ctx,
					 unsigned wait_ms, uint64_t (*now_ms)(void), void (*sleep_ms)(unsigned ms))
{
	uint64_t until = now_ms() + wait_ms, now;
	ntfsmac_doctor_ext_state st = NTFSMAC_EXT_UNKNOWN, a;

	while ((now = now_ms()) < until) {
		a = query(ctx, (unsigned)(until - now));
		if (a == NTFSMAC_EXT_UNKNOWN)
			break;
		if (a != NTFSMAC_EXT_NOT_FOUND)
			return a;
		st = a;
		sleep_ms(NTFSMAC_EXT_PAUSE_MS);
	}
	return st;
}

ntfsmac_preflight_result ntfsmac_preflight_decide(bool installed, bool version_known,
						  const ntfsmac_version *have,
						  ntfsmac_doctor_ext_state ext)
{
	static const ntfsmac_version min = {NTFSMAC_MACFUSE_MIN_MAJOR, NTFSMAC_MACFUSE_MIN_MINOR,
					    NTFSMAC_MACFUSE_MIN_PATCH};

	if (!installed)
		return NTFSMAC_PREFLIGHT_MACFUSE_MISSING;
	if (!version_known || have == NULL || ntfsmac_version_cmp(have, &min) < 0)
		return NTFSMAC_PREFLIGHT_MACFUSE_VERSION;
	if (ext == NTFSMAC_EXT_NOT_APPROVED)
		return NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED;
	if (ext == NTFSMAC_EXT_NOT_FOUND)
		return NTFSMAC_PREFLIGHT_EXT_NOT_FOUND;
	/* ENABLED; and UNKNOWN by the owner decision of 2026-12-01: proceed as before */
	return NTFSMAC_PREFLIGHT_GO;
}

const char *ntfsmac_preflight_result_name(ntfsmac_preflight_result r)
{
	switch (r) {
	case NTFSMAC_PREFLIGHT_GO: return "go";
	case NTFSMAC_PREFLIGHT_MACFUSE_MISSING: return "macFUSE is not installed";
	case NTFSMAC_PREFLIGHT_MACFUSE_VERSION: return "the macFUSE version is unreadable or too old";
	case NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED: return "the macFUSE extension is not approved";
	case NTFSMAC_PREFLIGHT_EXT_NOT_FOUND: return "macOS does not know the macFUSE extension";
	default: return "unknown";
	}
}

/*
 * The kept ENABLED answer and the console user it was given for (the approval is per user: after
 * a switch to another user the kept answer does not count). g_ext_mu is never held while the
 * helper runs.
 */
static pthread_mutex_t g_ext_mu = PTHREAD_MUTEX_INITIALIZER;
static bool g_ext_enabled;
static uint64_t g_ext_at_ms;
static long g_ext_uid = -1;
static uint64_t g_ext_newest_ms;   /* start time of the newest answer of any kind taken in */
static bool g_ext_newest_enabled; /* that answer was ENABLED */

ntfsmac_doctor_ext_state ntfsmac_preflight_ext_state(ntfsmac_doctor_ext_fn fn, void *ctx,
						     long uid, uint64_t now_ms)
{
	ntfsmac_doctor_ext_state s;
	bool fresh;

	pthread_mutex_lock(&g_ext_mu);
	fresh = g_ext_enabled && uid >= 0 && uid == g_ext_uid && now_ms >= g_ext_at_ms &&
		now_ms - g_ext_at_ms < NTFSMAC_PREFLIGHT_EXT_CACHE_MS;
	pthread_mutex_unlock(&g_ext_mu);
	if (fresh)
		return NTFSMAC_EXT_ENABLED;
	s = fn != NULL ? fn(ctx) : NTFSMAC_EXT_UNKNOWN; /* `now_ms` is the time this helper run started */
	pthread_mutex_lock(&g_ext_mu);
	if (s != NTFSMAC_EXT_ENABLED || uid < 0) {
		g_ext_enabled = false; /* any other answer drops what was kept, whenever it started */
	} else if (now_ms > g_ext_newest_ms || (now_ms == g_ext_newest_ms && g_ext_newest_enabled)) {
		/*
		 * Kept only when no other answer that started later, or in the same millisecond, was
		 * taken in already: a slow ENABLED run must not undo a NOT_APPROVED that started after it.
		 */
		g_ext_enabled = true;
		g_ext_uid = uid;
		g_ext_at_ms = now_ms;
	}
	if (now_ms > g_ext_newest_ms) {
		g_ext_newest_ms = now_ms;
		g_ext_newest_enabled = s == NTFSMAC_EXT_ENABLED && uid >= 0;
	} else if (now_ms == g_ext_newest_ms && (s != NTFSMAC_EXT_ENABLED || uid < 0)) {
		g_ext_newest_enabled = false; /* in the same millisecond, a "no" wins */
	}
	pthread_mutex_unlock(&g_ext_mu);
	return s;
}

#if defined(NTFSMAC_TEST_SEAMS)
void ntfsmac_preflight_ext_forget(void)
{
	pthread_mutex_lock(&g_ext_mu);
	g_ext_enabled = false;
	g_ext_at_ms = 0;
	g_ext_uid = -1;
	g_ext_newest_ms = 0;
	g_ext_newest_enabled = false;
	pthread_mutex_unlock(&g_ext_mu);
}
#endif

ntfsmac_preflight_result ntfsmac_preflight_macfuse(const char *fs_dir, ntfsmac_doctor_ext_fn fn,
						   void *ctx, long uid, uint64_t now_ms)
{
	ntfsmac_version have = {0, 0, 0};
	bool installed, version_known = false;
	ntfsmac_doctor_ext_state ext = NTFSMAC_EXT_UNKNOWN;
	ntfsmac_preflight_result r;

	installed = ntfsmac_macfuse_installed(fs_dir);
	if (installed)
		version_known = ntfsmac_macfuse_version(fs_dir, &have);
	r = ntfsmac_preflight_decide(installed, version_known, &have, ext);
	if (r != NTFSMAC_PREFLIGHT_GO)
		return r; /* the helper is not asked when the bundle already says no */
	ext = ntfsmac_preflight_ext_state(fn, ctx, uid, now_ms);
	return ntfsmac_preflight_decide(installed, version_known, &have, ext);
}
