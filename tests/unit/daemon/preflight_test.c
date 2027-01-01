/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-ATT-01..04: the attach pre-flight (src/daemon/preflight.c, T-M7-21; ARCHITECTURE.md
 * section 7, macFUSE row). Host test, no device and no mount.
 *
 *   01 macFUSE missing: no session
 *   02 version too old or unreadable: no session
 *   03 extension NOT_APPROVED or NOT_FOUND: no session; ENABLED and UNKNOWN (owner decision 2026-12-01): go
 *   04 the facts: the bundle and its version under a temporary directory, the helper asked only
 *      when the bundle passes, its ENABLED answer kept for 30 s for one console uid only, no other
 *      answer kept, and an older answer never replacing a newer kept one
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "check.h"
#include "internal.h"

static const ntfsmac_doctor_ext_state g_all_ext[] = {NTFSMAC_EXT_UNKNOWN, NTFSMAC_EXT_ENABLED,
						     NTFSMAC_EXT_NOT_APPROVED, NTFSMAC_EXT_NOT_FOUND};

static void test_missing(void)
{
	ntfsmac_version v = {5, 5, 0};
	size_t i;

	/* U-DMN-ATT-01: whatever the version and the extension say */
	for (i = 0; i < sizeof g_all_ext / sizeof g_all_ext[0]; i++) {
		CHECK_EQ_INT(ntfsmac_preflight_decide(false, true, &v, g_all_ext[i]),
			     NTFSMAC_PREFLIGHT_MACFUSE_MISSING);
		CHECK_EQ_INT(ntfsmac_preflight_decide(false, false, NULL, g_all_ext[i]),
			     NTFSMAC_PREFLIGHT_MACFUSE_MISSING);
	}
}

static void test_version(void)
{
	static const ntfsmac_version old[] = {{5, 4, 99}, {4, 9, 9}, {0, 0, 0}, {5, 4, 0}};
	static const ntfsmac_version ok[] = {{5, 5, 0}, {5, 5, 1}, {5, 6, 0}, {6, 0, 0}};
	size_t i, k;

	/* U-DMN-ATT-02: too old, or unreadable, with every extension state */
	for (k = 0; k < sizeof g_all_ext / sizeof g_all_ext[0]; k++) {
		for (i = 0; i < sizeof old / sizeof old[0]; i++)
			CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &old[i], g_all_ext[k]),
				     NTFSMAC_PREFLIGHT_MACFUSE_VERSION);
		CHECK_EQ_INT(ntfsmac_preflight_decide(true, false, &ok[0], g_all_ext[k]),
			     NTFSMAC_PREFLIGHT_MACFUSE_VERSION);
		CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, NULL, g_all_ext[k]),
			     NTFSMAC_PREFLIGHT_MACFUSE_VERSION);
	}
	/* the minimum itself and anything newer pass this step */
	for (i = 0; i < sizeof ok / sizeof ok[0]; i++)
		CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &ok[i], NTFSMAC_EXT_ENABLED),
			     NTFSMAC_PREFLIGHT_GO);
}

static void test_extension(void)
{
	ntfsmac_version v = {5, 5, 0};

	/* U-DMN-ATT-03 */
	CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &v, NTFSMAC_EXT_NOT_APPROVED),
		     NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED);
	CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &v, NTFSMAC_EXT_NOT_FOUND),
		     NTFSMAC_PREFLIGHT_EXT_NOT_FOUND);
	CHECK(strstr(ntfsmac_preflight_result_name(NTFSMAC_PREFLIGHT_EXT_NOT_FOUND), "does not know") != NULL);
	CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &v, NTFSMAC_EXT_ENABLED), NTFSMAC_PREFLIGHT_GO);
	CHECK_EQ_INT(ntfsmac_preflight_decide(true, true, &v, NTFSMAC_EXT_UNKNOWN), NTFSMAC_PREFLIGHT_GO);
	/* every result has a name for the log; GO is 0 */
	CHECK_EQ_INT(NTFSMAC_PREFLIGHT_GO, 0);
	CHECK(strcmp(ntfsmac_preflight_result_name(NTFSMAC_PREFLIGHT_GO), "go") == 0);
	CHECK(strstr(ntfsmac_preflight_result_name(NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED), "not approved") != NULL);
	CHECK(strstr(ntfsmac_preflight_result_name(NTFSMAC_PREFLIGHT_MACFUSE_MISSING), "not installed") != NULL);
	CHECK(strstr(ntfsmac_preflight_result_name(NTFSMAC_PREFLIGHT_MACFUSE_VERSION), "version") != NULL);
}

/* ---- 04: the facts (the test drops the kept answer through a test seam) ---- */

#if defined(NTFSMAC_TEST_SEAMS)

typedef struct helper {
	ntfsmac_doctor_ext_state answer;
	unsigned calls;
} helper;

static ntfsmac_doctor_ext_state ask(void *ctx)
{
	helper *h = ctx;

	h->calls++;
	return h->answer;
}

static char g_dir[200];

static void write_plist(const char *version)
{
	char path[300];
	FILE *f;

	snprintf(path, sizeof path, "%s/macfuse.fs", g_dir);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/macfuse.fs/Contents", g_dir);
	(void)mkdir(path, 0700);
	snprintf(path, sizeof path, "%s/macfuse.fs/Contents/Info.plist", g_dir);
	f = fopen(path, "w");
	CHECK(f != NULL);
	if (f == NULL)
		return;
	fprintf(f, "<?xml version=\"1.0\"?>\n<plist><dict>\n"
		   "\t<key>CFBundleShortVersionString</key>\n\t<string>%s</string>\n</dict></plist>\n",
		version);
	fclose(f);
}

static void test_facts(void)
{
	const char *t = getenv("TMPDIR");
	char cmd[300];
	helper h;
	ntfsmac_version v;

	snprintf(g_dir, sizeof g_dir, "%s%sntfsmac-pf-XXXXXX", t != NULL ? t : "/tmp",
		 (t != NULL && t[strlen(t) - 1] == '/') ? "" : "/");
	CHECK(mkdtemp(g_dir) != NULL);
	ntfsmac_preflight_ext_forget();
	memset(&h, 0, sizeof h);
	h.answer = NTFSMAC_EXT_ENABLED;

	/* no bundle: missing, and the helper is not asked */
	CHECK(!ntfsmac_macfuse_installed(g_dir));
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000), NTFSMAC_PREFLIGHT_MACFUSE_MISSING);
	CHECK_EQ_INT(h.calls, 0);

	/* a bundle with an old version, then with a version that cannot be read */
	write_plist("5.4.2");
	CHECK(ntfsmac_macfuse_installed(g_dir));
	CHECK(ntfsmac_macfuse_version(g_dir, &v) && v.major == 5 && v.minor == 4 && v.patch == 2);
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000), NTFSMAC_PREFLIGHT_MACFUSE_VERSION);
	write_plist("five");
	CHECK(!ntfsmac_macfuse_version(g_dir, &v));
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000), NTFSMAC_PREFLIGHT_MACFUSE_VERSION);
	CHECK_EQ_INT(h.calls, 0);

	/* a good bundle: the helper decides; ENABLED is kept for 30 s */
	write_plist("5.5.0");
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000), NTFSMAC_PREFLIGHT_GO);
	CHECK_EQ_INT(h.calls, 1);
	h.answer = NTFSMAC_EXT_NOT_APPROVED; /* changed, but the kept answer stands for 30 s */
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000 + NTFSMAC_PREFLIGHT_EXT_CACHE_MS - 1),
		     NTFSMAC_PREFLIGHT_GO);
	CHECK_EQ_INT(h.calls, 1);
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 1000 + NTFSMAC_PREFLIGHT_EXT_CACHE_MS),
		     NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED);
	CHECK_EQ_INT(h.calls, 2);
	/* NOT_APPROVED is not kept: an approval counts at the next attach */
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 40000), NTFSMAC_PREFLIGHT_GO);
	CHECK_EQ_INT(h.calls, 3);
	/* UNKNOWN goes and is not kept either */
	ntfsmac_preflight_ext_forget();
	h.answer = NTFSMAC_EXT_UNKNOWN;
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 50000), NTFSMAC_PREFLIGHT_GO);
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 501, 50001), NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED);
	CHECK_EQ_INT(h.calls, 5);
	/* a clock that went back never makes a kept answer fresh; no helper is UNKNOWN (go) */
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 90000), NTFSMAC_EXT_ENABLED);
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 80000), NTFSMAC_EXT_NOT_APPROVED);
	ntfsmac_preflight_ext_forget();
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(NULL, NULL, 501, 1), NTFSMAC_EXT_UNKNOWN);
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, NULL, NULL, 501, 2), NTFSMAC_PREFLIGHT_GO);
	ntfsmac_preflight_ext_forget();

	/* the kept answer is the console user's: another uid, or an unknown one, asks again */
	h.calls = 0;
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100000), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100001), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 1);
	h.answer = NTFSMAC_EXT_NOT_APPROVED; /* user 502 switched in and never approved */
	CHECK_EQ_INT(ntfsmac_preflight_macfuse(g_dir, ask, &h, 502, 100002), NTFSMAC_PREFLIGHT_EXT_NOT_APPROVED);
	CHECK_EQ_INT(h.calls, 2);
	/* that answer dropped the kept one: user 501 is asked again too */
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100003), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 3);
	/* an unknown uid is never matched and never kept */
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, -1, 100004), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 4);
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, -1, 100005), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 5);
	ntfsmac_preflight_ext_forget();
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, -1, 100006), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100007), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 7); /* the unknown uid's answer was not kept for 501 */
	/* an answer taken earlier than the kept one does not replace it (a slower helper run) */
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 502, 90000), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 8);
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100008), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 8); /* still 501's from 100007 */
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 502, 100009), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 9);
	ntfsmac_preflight_ext_forget();

	/*
	 * A slow ENABLED run that started before a NOT_APPROVED one was taken in must not bring the
	 * kept answer back: NOT_APPROVED started at 95 s, then ENABLED that started at 90 s returns;
	 * a call at 100 s asks the helper again.
	 */
	h.calls = 0;
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 95000), NTFSMAC_EXT_NOT_APPROVED);
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 90000), NTFSMAC_EXT_ENABLED);
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 100000), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(h.calls, 3);
	ntfsmac_preflight_ext_forget();

	/* the same millisecond: NOT_APPROVED and ENABLED both from 95 s; a call at 96 s asks again */
	h.calls = 0;
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 95000), NTFSMAC_EXT_NOT_APPROVED);
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 95000), NTFSMAC_EXT_ENABLED);
	h.answer = NTFSMAC_EXT_NOT_APPROVED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 96000), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(h.calls, 3);
	/* two ENABLED answers from the same millisecond: kept */
	ntfsmac_preflight_ext_forget();
	h.calls = 0;
	h.answer = NTFSMAC_EXT_ENABLED;
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 95000), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ntfsmac_preflight_ext_state(ask, &h, 501, 95000), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(h.calls, 1); /* the second was answered from the kept one */
	ntfsmac_preflight_ext_forget();

	snprintf(cmd, sizeof cmd, "rm -rf '%s'", g_dir); /* our own temporary directory */
	if (system(cmd) != 0)
		fprintf(stderr, "cleanup of %s failed\n", g_dir);
}
#endif

/* U-DMN-ATT-05 (T-M7-163): the repeated question, on a clock of its own. */
static uint64_t g_ask_now;
static unsigned g_ask_n, g_ask_cost, g_ask_found_at, g_ask_last_wait;
static ntfsmac_doctor_ext_state g_ask_then;
static uint64_t ask_now(void)
{
	return g_ask_now;
}
static void ask_sleep(unsigned ms)
{
	g_ask_now += ms;
}
/* NOT_FOUND until try `g_ask_found_at`, then `g_ask_then`; a try that gets less time than it costs: no answer */
static ntfsmac_doctor_ext_state ask_query(void *ctx, unsigned wait_ms)
{
	CHECK(ctx == &g_ask_n);
	g_ask_n++;
	g_ask_last_wait = wait_ms;
	g_ask_now += wait_ms < g_ask_cost ? wait_ms : g_ask_cost;
	if (wait_ms < g_ask_cost)
		return NTFSMAC_EXT_UNKNOWN;
	return g_ask_found_at != 0 && g_ask_n >= g_ask_found_at ? g_ask_then : NTFSMAC_EXT_NOT_FOUND;
}
static ntfsmac_doctor_ext_state ask_all(unsigned cost, unsigned found_at, ntfsmac_doctor_ext_state then)
{
	g_ask_now = 1000;
	g_ask_n = 0;
	g_ask_cost = cost;
	g_ask_found_at = found_at;
	g_ask_then = then;
	return ntfsmac_ext_ask(ask_query, &g_ask_n, 3000u, ask_now, ask_sleep);
}
static void test_ext_ask(void)
{
	unsigned cost;

	/* a clear answer, and none at all: one question */
	CHECK_EQ_INT(ask_all(50, 1, NTFSMAC_EXT_ENABLED), NTFSMAC_EXT_ENABLED);
	CHECK(g_ask_n == 1 && g_ask_last_wait == 3000u);
	CHECK_EQ_INT(ask_all(50, 1, NTFSMAC_EXT_NOT_APPROVED), NTFSMAC_EXT_NOT_APPROVED);
	CHECK_EQ_INT(ask_all(50, 1, NTFSMAC_EXT_UNKNOWN), NTFSMAC_EXT_UNKNOWN);
	CHECK(g_ask_n == 1);
	CHECK_EQ_INT(ask_all(4000, 0, NTFSMAC_EXT_UNKNOWN), NTFSMAC_EXT_UNKNOWN);
	/* FSKit was starting */
	CHECK_EQ_INT(ask_all(50, 3, NTFSMAC_EXT_ENABLED), NTFSMAC_EXT_ENABLED);
	CHECK_EQ_INT(ask_all(50, 3, NTFSMAC_EXT_NOT_APPROVED), NTFSMAC_EXT_NOT_APPROVED);
	CHECK(g_ask_n == 3);
	/* it stays: not found for every length of a question, also when the last one gets too little time */
	for (cost = 1; cost <= 3000; cost++) {
		CHECK_EQ_INT(ask_all(cost, 0, NTFSMAC_EXT_UNKNOWN), NTFSMAC_EXT_NOT_FOUND);
		CHECK(g_ask_now <= 1000 + 3000u + NTFSMAC_EXT_PAUSE_MS);
	}
}

int main(void)
{
	test_missing();
	test_version();
	test_extension();
	test_ext_ask();
#if defined(NTFSMAC_TEST_SEAMS)
	test_facts();
#endif
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
