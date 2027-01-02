/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-UM-01..05: unmount retry logic (src/daemon/unmount.c) driven through
 * the hooks. No mount is made and nothing sleeps.
 * U-DMN-UM-09 (T-M7-80): when the bounded unmount call of the daemon (src/daemon/mountwatch.c)
 * searches for a holder, and what it reports as its duration.
 * U-DMN-UM-10 (T-M7-80): that call and the decision after it make one search together.
 * U-DMN-UM-12 (T-M7-148): what a queued `unmount` request does, also once the daemon stops.
 * U-DMN-UM-13 (T-M7-147): the retries of the unmount after a write error: their order, pause and limit.
 * U-DMN-UM-14 (T-M7-95): the child of the daemon's unmount call runs the loop of U-DMN-UM-01..05.
 * U-DMN-UM-15 (T-M7-95): the child that unmounts a stray mount does it as the user, and only as the user.
 */
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

#include "check.h"
#include "kill_guard.h"
#include "mountwatch.h"
#include "unmount_impl.h"

typedef struct fake {
	int fail_errno;       /* errno of each failing call */
	unsigned fail_times;  /* number of calls that fail before one succeeds; UINT_MAX = always */
	unsigned calls;
	unsigned forced_calls;
	unsigned sleeps;
	unsigned slept_ms;
	unsigned busy_lookups;
	pid_t busy;
	char last_path[64];
} fake;

static int f_unmount(void *ctx, const char *path, bool force)
{
	fake *f = ctx;

	f->calls++;
	if (force)
		f->forced_calls++;
	snprintf(f->last_path, sizeof f->last_path, "%s", path);
	if (f->fail_times == (unsigned)-1 || f->calls <= f->fail_times) {
		errno = f->fail_errno;
		return -1;
	}
	return 0;
}

static pid_t f_busy(void *ctx, const char *path)
{
	fake *f = ctx;

	(void)path;
	f->busy_lookups++;
	return f->busy;
}

static void f_sleep(void *ctx, unsigned ms)
{
	fake *f = ctx;

	f->sleeps++;
	f->slept_ms += ms;
}

static ntfsmac_dmn_status run(fake *f, const char *path, bool force, unsigned retries, pid_t *busy)
{
	ntfsmac_unmount_hooks h = { f_unmount, f_busy, f_sleep, f };
	ntfsmac_unmount_opts o = { force, retries, false };

	return ntfsmac_unmount_run(path, &o, busy, &h);
}

static bool fake_is_indexer(pid_t p)
{
	return p == 10 || p == 30;
}

typedef struct wfake {
	pid_t holders[64]; /* as many as the wait asks for */
	size_t nholders;
	size_t unknown; /* processes that could not be looked at */
	unsigned scans;
	uint64_t now;
	bool stopping;
	unsigned scheduled;
	unsigned last_gen;
} wfake;

static size_t w_holders(void *c, pid_t *p, size_t cap, size_t *unknown)
{
	wfake *f = c;
	size_t i;

	f->scans++;
	for (i = 0; i < f->nholders && i < cap; i++)
		p[i] = f->holders[i];
	*unknown = f->unknown;
	return f->nholders;
}
static bool w_ind(void *c, pid_t p)
{
	(void)c;
	return fake_is_indexer(p);
}
static uint64_t w_now(void *c)
{
	return ((wfake *)c)->now;
}
static bool w_stop(void *c)
{
	return ((wfake *)c)->stopping;
}
static void w_sched(void *c, unsigned gen)
{
	wfake *f = c;

	f->scheduled++;
	f->last_gen = gen;
}

static void test_umwait(void)
{
	wfake f;
	ntfsmac_umwait w;
	ntfsmac_umwait_ops o = { w_holders, w_ind, w_now, w_stop, w_sched, 60000u, &f };
	pid_t rep;
	unsigned g;

	/* first try: a holder that is no indexer is reported at once, from one scan */
	memset(&f, 0, sizeof f);
	memset(&w, 0, sizeof w);
	f.holders[0] = 20; f.nholders = 1;
	CHECK(!ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(rep, 20);
	CHECK_EQ_INT(f.scans, 1);
	CHECK(!w.waiting && f.scheduled == 0);

	/* first try: nobody is found: busy at once, with no process to name */
	f.nholders = 0;
	CHECK(!ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(rep, 0);
	CHECK_EQ_INT(f.scans, 2);
	CHECK(!w.waiting && f.scheduled == 0);

	/* only indexers: the wait starts, a retry is queued with the new generation */
	f.holders[0] = 10; f.holders[1] = 30; f.nholders = 2; f.now = 1000;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK(w.waiting && f.scheduled == 1 && f.last_gen == w.gen);
	g = w.gen;
	CHECK_EQ_INT(w.deadline_ms, 61000);

	/* a retry of this generation tries; still busy with indexers: queued again, same generation */
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, g, true), NTFSMAC_UMR_TRY);
	f.now = 5000;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_AGAIN);
	CHECK(f.scheduled == 2 && f.last_gen == g);

	/* a mix appears: the non-indexer is reported */
	f.holders[2] = 20; f.nholders = 3;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_BUSY);
	CHECK_EQ_INT(rep, 20);
	CHECK(!w.waiting);

	/* force cancel: the pending retry is stale */
	f.nholders = 2; f.now = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	g = w.gen;
	ntfsmac_umwait_cancel(&w);
	CHECK(!w.waiting && w.gen != g);
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, g, true), NTFSMAC_UMR_STALE);

	/* a stale generation after a restart */
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK(w.gen != g);
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, g, true), NTFSMAC_UMR_STALE);
	CHECK(w.waiting);

	/* shutdown during the wait, and a volume that left Unmounting: STOP, nothing to report */
	f.stopping = true;
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, w.gen, true), NTFSMAC_UMR_STOP);
	CHECK(!w.waiting);
	f.stopping = false;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, w.gen, false), NTFSMAC_UMR_STOP);

	/* T-M7-100: the stop begins during the unmount call, which answered "busy": the wait ends, and the
	 * result says why, not that somebody holds the volume; a call that worked is still done */
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.stopping = true; f.scheduled = 0;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_STOPPING);
	CHECK(!w.waiting && f.scheduled == 0);
	f.stopping = false;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.stopping = true;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_OK, &rep), NTFSMAC_UMA_DONE);
	CHECK(!ntfsmac_umwait_start(&w, &o, &rep)); /* no wait starts any more */
	f.stopping = false;

	/* the wait runs and the indexer is gone from the scan: one more try, not busy, up to the deadline */
	f.now = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.nholders = 0; f.now = 59999;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_AGAIN);
	CHECK(w.waiting && f.last_gen == w.gen);
	f.now = 60000;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_BUSY);
	CHECK_EQ_INT(rep, 0); /* nobody to name */
	CHECK(!w.waiting);
	f.holders[0] = 10; f.holders[1] = 30; f.nholders = 2;

	/* T-M7-140: a look at a process failed: no wait starts, the indexer is named; the same in a wait that runs,
	 * also when no holder is left, and a holder that is not an indexer is still the one to name */
	f.now = 0; f.unknown = 1; f.scheduled = 0;
	CHECK(!ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(rep, 10);
	CHECK(!w.waiting && f.scheduled == 0);
	f.unknown = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.unknown = 1;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_BUSY);
	CHECK_EQ_INT(rep, 10);
	CHECK(!w.waiting && f.scheduled == 1);
	f.unknown = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.unknown = 2; f.nholders = 0;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_BUSY);
	CHECK_EQ_INT(rep, 0);
	f.holders[2] = 20; f.nholders = 3;
	CHECK(!ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(rep, 20);
	f.unknown = 0;

	/* as many indexers as the array has places: the search ended early, so another holder can be missing */
	{
		size_t i;

		for (i = 0; i < sizeof f.holders / sizeof f.holders[0]; i++)
			f.holders[i] = 10;
		f.nholders = i;
		CHECK(!ntfsmac_umwait_start(&w, &o, &rep));
		CHECK_EQ_INT(rep, 10);
		f.nholders = i - 1;
		CHECK(ntfsmac_umwait_start(&w, &o, &rep));
		ntfsmac_umwait_cancel(&w);
	}
	f.holders[0] = 10; f.holders[1] = 30;
	f.nholders = 2;

	/* the deadline ends it with the holder; other errors are not "busy"; OK ends it */
	f.now = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	f.now = 60000;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_BUSY);
	f.now = 0;
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_TIMEOUT, &rep), NTFSMAC_UMA_FAILED);
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_OK, &rep), NTFSMAC_UMA_DONE);
	CHECK(!w.waiting);
}

#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)

static int g_um_errno;        /* what the unmount(2) of the bounded child fails with; 0: it works */
/*
 * Searches for holders, whoever asks for them. In a page that the forked child of the bounded call shares, so
 * that a search made there counts too: it would use up the time limit of the call and be in its duration.
 * A count and not a time, so that a busy host changes nothing.
 */
static _Atomic unsigned *g_searches;
static unsigned g_search_ms;  /* how long each takes */

static void nap_ms(unsigned ms)
{
	struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };

	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

static uint64_t mono_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int b_unmount(void *ctx, const char *path, bool force)
{
	(void)ctx;
	(void)path;
	(void)force;
	errno = g_um_errno;
	return g_um_errno == 0 ? 0 : -1;
}

static pid_t b_find(void *ctx, const char *path)
{
	(void)ctx;
	(void)path;
	(*g_searches)++;
	nap_ms(g_search_ms);
	return 4242;
}

static const ntfsmac_unmount_hooks b_hooks = { b_unmount, b_find, NULL, NULL };

/*
 * U-DMN-UM-09: the call that the daemon makes. It searches for a holder only after EBUSY and only for
 * a caller that gave a place for the pid (the retries after a device error and the stop of the daemon
 * give none), never in the forked child, and the duration it reports does not contain the search.
 */
static void test_bounded_search(void)
{
	ntfsmac_mw_um_info info;
	pid_t busy = 7;
	uint64_t t0;

	ntfsmac_mw_set_unmount_hooks(&b_hooks);
	g_um_errno = EBUSY;
	*g_searches = 0;
	g_search_ms = 0;
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 0, 10000, NULL, &info), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(*g_searches, 0);
	CHECK_EQ_INT(info.err, 0);

	g_search_ms = 400;
	t0 = mono_ms();
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 0, 10000, &busy, &info), NTFSMAC_DMN_E_BUSY);
	CHECK(mono_ms() - t0 >= info.ms + 400u); /* the call and the search are counted apart */
	CHECK_EQ_INT(*g_searches, 1);
	CHECK_EQ_INT(busy, 4242);

	g_um_errno = EPERM; /* not busy: nobody to search for */
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 0, 10000, &busy, &info), NTFSMAC_DMN_E_DENIED);
	CHECK_EQ_INT(info.err, EPERM);
	g_um_errno = 0;
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 0, 10000, &busy, &info), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(*g_searches, 1);
	CHECK_EQ_INT(busy, 0);
	ntfsmac_mw_set_unmount_hooks(NULL);
}

/* What the child of U-DMN-UM-14 did, in the same shared page as the count of the searches. */
typedef struct cshared {
	_Atomic unsigned searches, calls, forced, sleeps, slept_ms;
	char path[64]; /* of the last call, with the rights that it was made with */
	uid_t uid;
	gid_t gid, group;
} cshared;
static unsigned g_ok_after; /* this many calls fail with g_um_errno, the next one works */

/*
 * The rights of this process, for U-DMN-UM-15: these functions take the place of the system's, also for the daemon's
 * code that is linked here. A test that is not run as root could not change them. `bad` is the fault to show: that
 * call fails, or answers 0 and changes only a part.
 */
enum bad { GOOD, GROUPS_FAIL, GID_FAIL, GID_ONLY_REAL, GID_ONLY_EFF, UID_FAIL, UID_ONLY_REAL, UID_ONLY_EFF, ROOT_AGAIN };
static struct {
	uid_t uid, euid;
	gid_t gid, egid, group;
	enum bad bad;
} g_cred; /* zero: root */

uid_t getuid(void) { return g_cred.uid; }
uid_t geteuid(void) { return g_cred.euid; }
gid_t getgid(void) { return g_cred.gid; }
gid_t getegid(void) { return g_cred.egid; }

int setgroups(int n, const gid_t *g)
{
	if (g_cred.euid != 0 || g_cred.bad == GROUPS_FAIL || n != 1) {
		errno = EPERM;
		return -1;
	}
	g_cred.group = g[0];
	return 0;
}

int setgid(gid_t gid)
{
	if (g_cred.euid != 0 || g_cred.bad == GID_FAIL) {
		errno = EPERM;
		return -1;
	}
	if (g_cred.bad != GID_ONLY_EFF)
		g_cred.gid = gid;
	if (g_cred.bad != GID_ONLY_REAL)
		g_cred.egid = gid;
	return 0;
}

int setuid(uid_t uid)
{
	bool back = uid == 0 && g_cred.uid != 0;

	if ((back && g_cred.bad != ROOT_AGAIN) || g_cred.bad == UID_FAIL) {
		errno = EPERM;
		return -1;
	}
	if (g_cred.bad != UID_ONLY_EFF)
		g_cred.uid = uid;
	if (g_cred.bad != UID_ONLY_REAL)
		g_cred.euid = uid;
	return 0;
}

/* U-DMN-UM-18: an unmount that stays in the call; the child has its mark when `calls` goes up. */
static int slow_unmount(void *ctx, const char *path, bool force)
{
	(void)path;
	(void)force;
	((cshared *)ctx)->calls++;
	nap_ms(1500);
	return 0;
}

static void *unmount_thread(void *path)
{
	(void)ntfsmac_mw_unmount_bounded_ex(path, true, 0, 20000, NULL, NULL);
	return NULL;
}

/* The slow unmount of `path`, in a thread, up to its call. */
static bool slow_start(pthread_t *th, char *path)
{
	volatile cshared *s = (volatile cshared *)(void *)g_searches;
	int i;

	s->calls = 0;
	if (pthread_create(th, NULL, unmount_thread, path) != 0)
		return false;
	for (i = 0; i < 2000 && s->calls == 0; i++)
		nap_ms(10);
	return s->calls != 0;
}

/*
 * U-DMN-UM-18 (T-M7-179): an unmount that still runs is found by its path, and only by that one: a child of this
 * process, and one whose daemon has ended, which launchd has taken over. None is found before and after, and not
 * for another child of this program. The pid in the path: another run of this test is not taken for this one.
 */
static void test_unmount_runs(void)
{
	const ntfsmac_unmount_hooks slow = { slow_unmount, b_find, NULL, g_searches };
	struct proc_bsdshortinfo me;
	char x[64], other_case[64], longer[64], shorter[64];
	pthread_t th;
	pid_t pid;
	int i, st = 0;

	snprintf(x, sizeof x, "/Volumes/%d Runs X", (int)getpid());
	snprintf(other_case, sizeof other_case, "/Volumes/%d RUNS x", (int)getpid());
	snprintf(longer, sizeof longer, "%s 2", x);
	snprintf(shorter, sizeof shorter, "/Volumes/%d Runs", (int)getpid());
	/* the stand-in of getuid() says root: here it must say who this process is */
	CHECK_EQ_INT(proc_pidinfo(getpid(), PROC_PIDT_SHORTBSDINFO, 0, &me, (int)sizeof me), (int)sizeof me);
	g_cred.uid = me.pbsi_ruid;
	pid = fork(); /* not an unmount */
	if (pid == 0) {
		nap_ms(300);
		_exit(0);
	}
	CHECK(pid > 1);
	CHECK(!ntfsmac_mw_unmount_runs(x));
	CHECK(pid > 1 && waitpid(pid, &st, 0) == pid);

	ntfsmac_mw_set_unmount_hooks(&slow);
	CHECK(slow_start(&th, x));
	CHECK(ntfsmac_mw_unmount_runs(x));
	CHECK(ntfsmac_mw_unmount_runs(other_case));
	CHECK(!ntfsmac_mw_unmount_runs(longer));
	CHECK(!ntfsmac_mw_unmount_runs(shorter));
	g_cred.uid = me.pbsi_ruid + 1; /* a process of another user is never taken for one */
	CHECK(!ntfsmac_mw_unmount_runs(x));
	g_cred.uid = me.pbsi_ruid;
	CHECK_EQ_INT(pthread_join(th, NULL), 0);
	CHECK(!ntfsmac_mw_unmount_runs(x));

	/* the earlier daemon: it ends while its child still runs */
	pid = fork();
	if (pid == 0)
		_exit(slow_start(&th, x) ? 0 : 1);
	CHECK(pid > 1 && waitpid(pid, &st, 0) == pid);
	CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
	CHECK(ntfsmac_mw_unmount_runs(x));
	CHECK(!ntfsmac_mw_unmount_runs(longer));
	for (i = 0; i < 1000 && ntfsmac_mw_unmount_runs(x); i++)
		nap_ms(10);
	CHECK(!ntfsmac_mw_unmount_runs(x));
	g_cred.uid = 0;
	ntfsmac_mw_set_unmount_hooks(NULL);
}

static int c_unmount(void *ctx, const char *path, bool force)
{
	cshared *s = ctx;

	snprintf(s->path, sizeof s->path, "%s", path);
	s->uid = geteuid();
	s->gid = getegid();
	s->group = g_cred.group;
	s->calls++;
	s->forced += force;
	errno = g_um_errno;
	return s->calls > g_ok_after ? 0 : -1;
}

static void c_sleep(void *ctx, unsigned ms)
{
	cshared *s = ctx;

	s->sleeps++;
	s->slept_ms += ms;
}

/*
 * U-DMN-UM-14 (T-M7-95): the child of the daemon's unmount call runs ntfsmac_unmount_run(), the loop of
 * U-DMN-UM-01..05, with its pause and its limit of retries, and each result has the exit code that the log prints.
 * The pause is the hook's, so nothing waits here. Before, the child had a loop of its own.
 */
static void test_child_runs_the_loop(void)
{
	static const struct {
		int err;
		unsigned ok_after, retries;
		bool force;
		ntfsmac_dmn_status want;
		unsigned calls, sleeps;
		int code, info_err;
	} row[] = {
		{ EBUSY, (unsigned)-1, 99, false, NTFSMAC_DMN_E_BUSY, 1 + NTFSMAC_UNMOUNT_RETRIES_MAX,
		  NTFSMAC_UNMOUNT_RETRIES_MAX, 12, 0 },
		{ EBUSY, 2, 4, false, NTFSMAC_DMN_OK, 3, 2, 0, 0 },
		{ EBUSY, (unsigned)-1, 0, true, NTFSMAC_DMN_E_BUSY, 1, 0, 12, 0 },
		{ EINTR, 1, 4, false, NTFSMAC_DMN_OK, 2, 0, 0, 0 },
		{ EPERM, (unsigned)-1, 4, false, NTFSMAC_DMN_E_DENIED, 1, 0, 128 + EPERM, EPERM },
		{ EINVAL, (unsigned)-1, 4, true, NTFSMAC_DMN_E_STATE, 1, 0, 128 + EINVAL, EINVAL },
		{ ENXIO, (unsigned)-1, 4, false, NTFSMAC_DMN_E_IO, 1, 0, 128 + ENXIO, ENXIO },
	};
	cshared *s = (cshared *)(void *)g_searches;
	ntfsmac_unmount_hooks h = { c_unmount, b_find, c_sleep, s };
	ntfsmac_mw_um_info info;
	size_t i;

	ntfsmac_mw_set_unmount_hooks(&h);
	for (i = 0; i < sizeof row / sizeof row[0]; i++) {
		s->searches = s->calls = s->forced = s->sleeps = s->slept_ms = 0;
		g_um_errno = row[i].err;
		g_ok_after = row[i].ok_after;
		CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", row[i].force, row[i].retries, 20000, NULL,
							   &info), row[i].want);
		CHECK_EQ_INT(s->calls, row[i].calls);
		CHECK_EQ_INT(s->forced, row[i].force ? row[i].calls : 0);
		CHECK_EQ_INT(s->sleeps, row[i].sleeps);
		CHECK_EQ_INT(s->slept_ms, row[i].sleeps * NTFSMAC_UNMOUNT_RETRY_DELAY_MS);
		CHECK_EQ_INT(s->searches, 0);
		CHECK_EQ_INT(info.child_code, row[i].code);
		CHECK_EQ_INT(info.err, row[i].info_err);
	}
	/* the forced unmount of the clean-up: the same call, with force and without a retry */
	s->calls = s->forced = s->sleeps = 0;
	g_um_errno = EBUSY;
	g_ok_after = (unsigned)-1;
	CHECK_EQ_INT(ntfsmac_mw_force_unmount("/Volumes/X", 20000), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(s->calls, 1);
	CHECK_EQ_INT(s->forced, 1);
	CHECK_EQ_INT(s->sleeps, 0);
	ntfsmac_mw_set_unmount_hooks(NULL);
}

/*
 * U-DMN-UM-15 (T-M7-95): the unmount of a stray mount. Its path is what the user wrote in the mount call, with `.`
 * and `..` in it, and it must reach unmount(2) as it is. The child has the user's rights then, all of them. When one
 * step of the change does not work, or does not do all of it, no unmount is made: a path of the user is never
 * unmounted with a right of root.
 */
static void test_stray_unmount_as_user(void)
{
	static const char path[] = "/Users/u/./a/../trap";
	cshared *s = (cshared *)(void *)g_searches;
	ntfsmac_unmount_hooks h = { c_unmount, b_find, c_sleep, s };
	enum bad b;

	ntfsmac_mw_set_unmount_hooks(&h);
	g_ok_after = 0;
	for (b = GOOD; b <= ROOT_AGAIN; b++) {
		memset(s, 0, sizeof *s);
		memset(&g_cred, 0, sizeof g_cred);
		g_cred.bad = b;
		CHECK_EQ_INT(ntfsmac_mw_unmount_as_user(path, 501, 20, 20000),
			     b == GOOD ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_DENIED);
		CHECK_EQ_INT(s->calls, b == GOOD ? 1 : 0);
		if (b != GOOD)
			continue;
		CHECK_EQ_INT(s->forced, 1);
		CHECK(strcmp(s->path, path) == 0);
		CHECK(s->uid == 501 && s->gid == 20 && s->group == 20);
	}
	/* never as root */
	memset(s, 0, sizeof *s);
	memset(&g_cred, 0, sizeof g_cred);
	CHECK_EQ_INT(ntfsmac_mw_unmount_as_user(path, 0, 0, 20000), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(s->calls, 0);
	ntfsmac_mw_set_unmount_hooks(NULL);
}

static size_t b_holders(void *c, pid_t *p, size_t cap, size_t *unknown)
{
	(*g_searches)++;
	return w_holders(c, p, cap, unknown);
}

/*
 * U-DMN-UM-10: a step of the wait as unmount_run() and um_retry() in main.c make it, the refused
 * unmount call and then the decision, with one counter for every search. The first try and a retry
 * have one each, also when the holder is an indexer or when nobody is found (two before T-M7-80).
 */
static void test_one_search_per_step(void)
{
	wfake f;
	ntfsmac_umwait w;
	ntfsmac_umwait_ops o = { b_holders, w_ind, w_now, w_stop, w_sched, 60000u, &f };
	pid_t rep;

	memset(&f, 0, sizeof f);
	memset(&w, 0, sizeof w);
	ntfsmac_mw_set_unmount_hooks(&b_hooks);
	g_um_errno = EBUSY;
	g_search_ms = 0;
	f.holders[0] = 10; f.nholders = 1; /* an indexer */

	*g_searches = 0;
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 1, 10000, NULL, NULL), NTFSMAC_DMN_E_BUSY);
	CHECK(ntfsmac_umwait_start(&w, &o, &rep));
	CHECK_EQ_INT(rep, 10);
	CHECK_EQ_INT(*g_searches, 1);

	*g_searches = 0;
	CHECK_EQ_INT(ntfsmac_umwait_retry(&w, &o, w.gen, true), NTFSMAC_UMR_TRY);
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 1, 10000, NULL, NULL), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_AGAIN);
	CHECK_EQ_INT(*g_searches, 1);

	*g_searches = 0;
	f.nholders = 0; /* nobody */
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("/Volumes/X", false, 1, 10000, NULL, NULL), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_E_BUSY, &rep), NTFSMAC_UMA_AGAIN);
	CHECK_EQ_INT(*g_searches, 1);

	/* an unmount that worked or failed otherwise: no search */
	*g_searches = 0;
	CHECK_EQ_INT(ntfsmac_umwait_after(&w, &o, NTFSMAC_DMN_OK, &rep), NTFSMAC_UMA_DONE);
	CHECK_EQ_INT(*g_searches, 0);
	ntfsmac_mw_set_unmount_hooks(NULL);
}

#endif

/*
 * U-DMN-UM-12 (T-M7-148): the decision that unmount_run() in main.c makes when the queue comes to a request.
 * Once the stop began no request makes an unmount call, whatever it finds. Nor does one that named another disk
 * (T-M7-174), in any state, also with force and also during the wait for an indexer.
 */
static void test_request_decide(void)
{
	static const struct {
		ntfsmac_vol_state state;
		bool waiting, force, mounted_here;
		ntfsmac_um_request want;
	} row[] = {
		{ NTFSMAC_VOL_MOUNTED, false, false, true, NTFSMAC_UMRQ_CALL },
		{ NTFSMAC_VOL_MOUNTED, false, true, true, NTFSMAC_UMRQ_CALL },
		{ NTFSMAC_VOL_MOUNTED, false, true, false, NTFSMAC_UMRQ_WRONG_STATE },
		{ NTFSMAC_VOL_UNMOUNTING, true, true, true, NTFSMAC_UMRQ_FORCE_WAITING },
		{ NTFSMAC_VOL_UNMOUNTING, true, false, true, NTFSMAC_UMRQ_WAITING },
		{ NTFSMAC_VOL_UNMOUNTING, false, true, true, NTFSMAC_UMRQ_RUNNING },
		{ NTFSMAC_VOL_UNMOUNTING, false, false, true, NTFSMAC_UMRQ_RUNNING },
		{ NTFSMAC_VOL_APPEARED, false, true, false, NTFSMAC_UMRQ_WRONG_STATE },
		{ NTFSMAC_VOL_MOUNTING, false, true, true, NTFSMAC_UMRQ_WRONG_STATE },
		{ NTFSMAC_VOL_FAILED, false, true, true, NTFSMAC_UMRQ_WRONG_STATE },
		{ NTFSMAC_VOL_GONE, false, true, true, NTFSMAC_UMRQ_WRONG_STATE },
	};
	size_t i;

	for (i = 0; i < sizeof row / sizeof row[0]; i++) {
		CHECK_EQ_INT(ntfsmac_unmount_request_decide(false, true, row[i].state, row[i].waiting, row[i].force,
							    row[i].mounted_here),
			     row[i].want);
		CHECK_EQ_INT(ntfsmac_unmount_request_decide(false, false, row[i].state, row[i].waiting, row[i].force,
							    row[i].mounted_here),
			     NTFSMAC_UMRQ_DISK_CHANGED);
		for (int same = 0; same < 2; same++)
			CHECK_EQ_INT(ntfsmac_unmount_request_decide(true, same != 0, row[i].state, row[i].waiting,
								    row[i].force, row[i].mounted_here),
				     NTFSMAC_UMRQ_STOPPING);
	}
}

/*
 * The retries as unmount_after_error() in main.c makes them, at a look every 2 s while the volume is Mounted:
 * each call takes `call_ms`, and the child of a call is reaped `reaped_after_ms` after its end (0: it ended by
 * itself, ~0u: never). The mount goes away at `gone_at_ms`. Runs until STOP, or for an hour.
 */
typedef struct retries {
	unsigned call_ms, reaped_after_ms, gone_at_ms; /* in */
	unsigned plain, forced, stops;                 /* out: calls of each kind, STOP answers */
	unsigned forced_before_plain_end;
	unsigned min_pause_ms;                         /* the shortest time between two forced calls */
	unsigned most_children;                        /* not reaped at one time */
	unsigned last_call_ms;                         /* when the last call began */
	unsigned end_ms;
} retries;

static void run_retries(retries *r, unsigned tries_before)
{
	unsigned now = 2000, last_end = 0, tries = tries_before, i, n = 0, left, pause;
	unsigned reaped_at[64];

	r->min_pause_ms = ~0u;
	while (now < 3600000u) {
		ntfsmac_ume_in in;
		ntfsmac_ume_step step;

		memset(&in, 0, sizeof in);
		in.tries = tries;
		in.mount_seen = now >= r->gone_at_ms ? 0 : 1;
		in.child_left = n > 0 && reaped_at[n - 1] > now;
		in.since_ms = now - last_end;
		step = ntfsmac_unmount_error_decide(&in);
		if (step == NTFSMAC_UME_STOP) {
			r->stops++;
			break;
		}
		if (step != NTFSMAC_UME_WAIT) {
			if (step == NTFSMAC_UME_PLAIN) {
				r->plain++;
				if (r->forced > 0)
					r->forced_before_plain_end++;
			} else {
				pause = now - last_end;
				if (r->forced++ > 0 && pause < r->min_pause_ms)
					r->min_pause_ms = pause;
			}
			tries++;
			r->last_call_ms = now;
			now += r->call_ms;
			last_end = now;
			if (n < 64)
				reaped_at[n++] = r->reaped_after_ms == ~0u ? ~0u : now + r->reaped_after_ms;
			for (left = 0, i = 0; i < n; i++)
				left += reaped_at[i] > now;
			if (left > r->most_children)
				r->most_children = left;
		}
		now += 2000;
	}
	r->end_ms = now;
}

/* U-DMN-UM-13 (T-M7-147) */
static void test_error_retries(void)
{
	retries r;
	ntfsmac_ume_in in;
	unsigned t;

	/* the first six calls come at every look, whatever the earlier ones left behind */
	for (t = 0; t <= NTFSMAC_UME_PLAIN_TRIES; t++) {
		memset(&in, 0, sizeof in);
		in.tries = t;
		in.mount_seen = 1;
		in.child_left = true;
		CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in),
			     t < 5 ? NTFSMAC_UME_PLAIN : NTFSMAC_UME_FORCE);
	}
	/* then a pause, the child of the last call, and the limit; a table that cannot be read counts as mounted */
	in.tries = 6;
	in.child_left = false;
	in.since_ms = 9999;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_WAIT);
	in.since_ms = 10000;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_FORCE);
	in.mount_seen = -1;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_FORCE);
	in.child_left = true;
	in.since_ms = 3600000;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_WAIT);
	in.tries = 12;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_STOP);
	in.mount_seen = 0; /* gone: neither a call nor the report that it is still mounted */
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_WAIT);
	in.tries = 6;
	in.child_left = false;
	CHECK_EQ_INT(ntfsmac_unmount_error_decide(&in), NTFSMAC_UME_WAIT);

	/* every call is refused at once: five plain ones, seven forced ones 10 s or more apart, then the end */
	memset(&r, 0, sizeof r);
	r.gone_at_ms = ~0u;
	run_retries(&r, 0);
	CHECK_EQ_INT(r.plain, 5);
	CHECK_EQ_INT(r.forced, 7);
	CHECK_EQ_INT(r.forced_before_plain_end, 0);
	CHECK_EQ_INT(r.stops, 1);
	CHECK(r.min_pause_ms >= 10000u && r.min_pause_ms <= 12000u);
	CHECK(r.end_ms < 120000u);

	/* every call runs into its limit, and its child ends when it is killed: the same number of calls */
	memset(&r, 0, sizeof r);
	r.call_ms = 11000;
	r.gone_at_ms = ~0u;
	run_retries(&r, 0);
	CHECK_EQ_INT(r.plain, 5);
	CHECK_EQ_INT(r.forced, 7);
	CHECK_EQ_INT(r.stops, 1);
	CHECK(r.min_pause_ms >= 10000u);
	CHECK_EQ_INT(r.most_children, 0);

	/* no child is ever reaped (the worker stays stopped): no call after the sixth, for an hour */
	memset(&r, 0, sizeof r);
	r.call_ms = 11000;
	r.reaped_after_ms = ~0u;
	r.gone_at_ms = ~0u;
	run_retries(&r, 0);
	CHECK_EQ_INT(r.plain, 5);
	CHECK_EQ_INT(r.forced, 1);
	CHECK_EQ_INT(r.stops, 0);
	CHECK_EQ_INT(r.most_children, 6);

	/* each child is reaped after 5 minutes: the next call waits for that, so there is one at a time */
	memset(&r, 0, sizeof r);
	r.call_ms = 11000;
	r.reaped_after_ms = 300000;
	r.gone_at_ms = ~0u;
	run_retries(&r, 6); /* the first six calls are over */
	CHECK_EQ_INT(r.forced, 6);
	CHECK_EQ_INT(r.stops, 1);
	CHECK(r.min_pause_ms >= 300000u);
	CHECK_EQ_INT(r.most_children, 1);

	/* the mount goes away after a minute: no further call, and no report */
	memset(&r, 0, sizeof r);
	r.gone_at_ms = 60000;
	run_retries(&r, 0);
	CHECK(r.forced >= 1 && r.last_call_ms < 60000u);
	CHECK_EQ_INT(r.stops, 0);
}

int main(void)
{
	fake f;
	pid_t busy = 99;
	ntfsmac_unmount_hooks h = { f_unmount, f_busy, f_sleep, &f };
	ntfsmac_unmount_opts o = { false, 3, false };

	/* U-DMN-UM-01: first call works: no retry, no sleep, no lookup. */
	memset(&f, 0, sizeof f);
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 1);
	CHECK_EQ_INT(f.sleeps, 0);
	CHECK_EQ_INT(f.busy_lookups, 0);
	CHECK_EQ_INT(busy, 0);
	CHECK_EQ_INT(f.forced_calls, 0);

	/* U-DMN-UM-02: transient EBUSY (T-M2-04): one or two failures, then success, with delays. */
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = 1;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 2);
	CHECK_EQ_INT(f.sleeps, 1);
	CHECK_EQ_INT(f.slept_ms, NTFSMAC_UNMOUNT_RETRY_DELAY_MS);
	CHECK_EQ_INT(f.busy_lookups, 0);
	CHECK_EQ_INT(f.forced_calls, 0); /* never escalates to force on its own */
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = 3;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 4);

	/* U-DMN-UM-03: permanent EBUSY: 1 + retries calls, then Busy with the holder's pid. */
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = (unsigned)-1;
	f.busy = 4242;
	busy = 0;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(f.calls, 4);
	CHECK_EQ_INT(f.sleeps, 3);
	CHECK_EQ_INT(f.busy_lookups, 1);
	CHECK_EQ_INT(busy, 4242);
	CHECK_EQ_INT(f.forced_calls, 0);
	CHECK_EQ_INT(errno, EBUSY);
	/* No retries and an unknown holder. */
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = (unsigned)-1;
	busy = 7;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 0, &busy), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(f.calls, 1);
	CHECK_EQ_INT(f.sleeps, 0);
	CHECK_EQ_INT(busy, 0);
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 0, NULL), NTFSMAC_DMN_E_BUSY); /* busy_pid may be NULL */
	/* Absurd retry count is capped. */
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = (unsigned)-1;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 1000000, &busy), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(f.calls, 1 + NTFSMAC_UNMOUNT_RETRIES_MAX);

	/* U-DMN-UM-06: Spotlight and Quick Look holders are waited for, anything else is not. */
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("mds"), 1);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("mds_stores"), 1);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("mdworker_shared"), 1);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("QuickLookUIService"), 1);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("quicklookd"), 1);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("mdsx"), 0);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("Finder"), 0);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer("bash"), 0);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer(""), 0);
	CHECK_EQ_INT(ntfsmac_unmount_holder_is_indexer(NULL), 0);
	CHECK_EQ_INT(ntfsmac_unmount_pid_is_indexer(0), 0);
	CHECK_EQ_INT(ntfsmac_unmount_pid_is_indexer(getpid()), 0); /* this test is no indexer */

	/* U-DMN-UM-07: the loop decisions (pure). */
	{
		ntfsmac_umw_in in;

		memset(&in, 0, sizeof in);
		in.nholders = 2;
		in.nindexers = 2;
		in.now_ms = 1000;
		in.deadline_ms = 61000;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_WAIT);
		in.now_ms = 60999; /* the bound is the deadline on the monotonic clock */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_WAIT);
		in.now_ms = 61000;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.now_ms = 1000;
		in.nindexers = 1; /* one indexer and one other process: report the other one at once */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.nindexers = 0;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.nholders = 0; /* no holder known: busy as before */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.running = true; /* in a wait that runs, the indexer is gone: one more try, up to the deadline */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_WAIT);
		in.now_ms = 61000;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.now_ms = 1000;
		in.nholders = 1; /* one that is not an indexer is reported at once, also in a wait that runs */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.running = false;
		in.nholders = 2;
		in.nindexers = 2;
		in.nunknown = 1; /* only indexers are known, but a look at a process failed: no wait (T-M7-140) */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.running = true;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.nholders = in.nindexers = 0;
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_BUSY);
		in.stopping = true; /* the end of the wait comes first */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_ABORT);
		in.stopping = in.running = false;
		in.nunknown = 0;
		in.nholders = in.nindexers = 2;
		in.stopping = true; /* the daemon stops */
		CHECK_EQ_INT(ntfsmac_unmount_wait_decide(&in), NTFSMAC_UMW_ABORT);
	}
	/* classify: a mix of indexer and other holders names the other one */
	{
		pid_t pids[3] = { 10, 20, 30 }; /* 10 and 30 are indexers, 20 is not */
		pid_t rep = 0;
		size_t ind = 9;

		CHECK_EQ_INT(ntfsmac_unmount_classify(pids, 3, w_ind, NULL, &rep, &ind), 3);
		CHECK_EQ_INT(ind, 2);
		CHECK_EQ_INT(rep, 20);
		pids[1] = 10;
		CHECK_EQ_INT(ntfsmac_unmount_classify(pids, 3, w_ind, NULL, &rep, &ind), 3);
		CHECK_EQ_INT(ind, 3);
		CHECK_EQ_INT(rep, 10); /* all indexers: the first holder */
		CHECK_EQ_INT(ntfsmac_unmount_classify(pids, 0, w_ind, NULL, &rep, &ind), 0);
		CHECK_EQ_INT(rep, 0);
	}

	/* U-DMN-UM-08: the wait state machine with fakes. */
	test_umwait();
	test_request_decide();
	test_error_retries();

	/* U-DMN-UM-09, -10, -14: the daemon's bounded call, its search and its loop; one search in each step. */
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	g_searches = mmap(NULL, sizeof(cshared), PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	if (g_searches == MAP_FAILED) {
		perror("mmap");
		return 1;
	}
	test_bounded_search();
	test_one_search_per_step();
	test_child_runs_the_loop();
	test_stray_unmount_as_user();
	test_unmount_runs();
#elif defined(__APPLE__)
	fprintf(stderr, "U-DMN-UM-09, -10, -14, -18: NOTE: no test seams in this build; skipped\n");
#endif

	/* U-DMN-UM-04: forced unmount passes the flag on every attempt, and only then. */
	memset(&f, 0, sizeof f);
	CHECK_EQ_INT(run(&f, "/Volumes/X", true, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 1);
	CHECK_EQ_INT(f.forced_calls, 1);
	memset(&f, 0, sizeof f);
	f.fail_errno = EBUSY;
	f.fail_times = 1;
	CHECK_EQ_INT(run(&f, "/Volumes/X", true, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.forced_calls, 2);

	/* U-DMN-UM-05: other errors are not retried and are mapped. */
	{
		static const struct {
			int err;
			ntfsmac_dmn_status want;
		} t[] = {
			{ EINVAL, NTFSMAC_DMN_E_STATE }, { ENOENT, NTFSMAC_DMN_E_STATE },
			{ EPERM, NTFSMAC_DMN_E_DENIED },  { EACCES, NTFSMAC_DMN_E_DENIED },
			{ EIO, NTFSMAC_DMN_E_IO },        { ENXIO, NTFSMAC_DMN_E_IO },
		};
		size_t i;

		for (i = 0; i < sizeof t / sizeof t[0]; i++) {
			memset(&f, 0, sizeof f);
			f.fail_errno = t[i].err;
			f.fail_times = (unsigned)-1;
			busy = 5;
			CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), t[i].want);
			CHECK_EQ_INT(f.calls, 1);
			CHECK_EQ_INT(f.busy_lookups, 0);
			CHECK_EQ_INT(busy, 0);
		}
	}
	/* EINTR is retried without a delay. */
	memset(&f, 0, sizeof f);
	f.fail_errno = EINTR;
	f.fail_times = 2;
	CHECK_EQ_INT(run(&f, "/Volumes/X", false, 3, &busy), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 3);
	CHECK_EQ_INT(f.sleeps, 0);

	/* Arguments: nothing is called for a bad path or a NULL option block. */
	{
		static const char *const bad[] = {
			NULL, "", "relative", "/Volumes/../etc", "/Volumes/./X", "/..", "/Volumes/X/..",
		};
		size_t i;

		for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
			memset(&f, 0, sizeof f);
			busy = 3;
			CHECK_EQ_INT(run(&f, bad[i], false, 1, &busy), NTFSMAC_DMN_E_INVAL);
			CHECK_EQ_INT(f.calls, 0);
			CHECK_EQ_INT(busy, 0);
		}
	}
	memset(&f, 0, sizeof f);
	CHECK_EQ_INT(ntfsmac_unmount_run("/Volumes/X", NULL, NULL, &h), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_unmount_run("/Volumes/X", &o, NULL, NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(f.calls, 0);
	/* Names with dots and spaces that are not "." or ".." are fine. */
	CHECK_EQ_INT(run(&f, "/Volumes/a..b/.c d", false, 0, NULL), NTFSMAC_DMN_OK);
	CHECK(strcmp(f.last_path, "/Volumes/a..b/.c d") == 0);
	/* T-M7-95: the path of a stray mount is what the user wrote, and it must be unmounted all the same */
	memset(&f, 0, sizeof f);
	o.any_path = true;
	CHECK_EQ_INT(ntfsmac_unmount_run("/Users/u/./a/../trap", &o, NULL, &h), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(f.calls, 1);
	CHECK(strcmp(f.last_path, "/Users/u/./a/../trap") == 0);
	CHECK_EQ_INT(ntfsmac_unmount_run("relative", &o, &busy, &h), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(f.calls, 1);
	o.any_path = false;

	/*
	 * U-DMN-UM-xx: rule 3 of the clean-session proof. The mount must be gone AND the unmount must
	 * have been seen: requested by the daemon, or reported by Disk Arbitration (macFUSE's disk of
	 * the volume gone). A mount that is merely gone (a killed FSKit module, T-M5-05) is not enough.
	 * The inputs are monotone flags, so the result does not depend on the order in which the
	 * request, the DA report and the mount-table change arrived.
	 */
	CHECK(!ntfsmac_unmount_seen(true, false, false));
	CHECK(ntfsmac_unmount_seen(true, true, false));
	CHECK(ntfsmac_unmount_seen(true, false, true));
	CHECK(ntfsmac_unmount_seen(true, true, true));
	CHECK(!ntfsmac_unmount_seen(false, false, false));
	CHECK(!ntfsmac_unmount_seen(false, true, false));
	CHECK(!ntfsmac_unmount_seen(false, false, true));
	CHECK(!ntfsmac_unmount_seen(false, true, true));

	CHECK_EQ_INT(g_kill_refused, 0);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
