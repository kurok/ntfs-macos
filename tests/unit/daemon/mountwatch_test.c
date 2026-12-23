/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-MW-01..27: the mount-table watcher of T-M4-08 (src/daemon/mountwatch.c, T-M4-06 review H1).
 * The decision is a pure function over lists; the bounded child runs real processes but touches
 * no mount. The real mount table and the force-unmount are covered by the VM driver.
 */
#include <errno.h>
#include <stdlib.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/wait.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif

#include "check.h"
#include "kill_guard.h"
#include "mountwatch.h"
#include "spawn_config.h"
#include "wait_hook.h"

#define UID_A 501u
#define UID_B 502u

static void mnt(ntfsmac_mw_mount *m, const char *path, uid_t owner, bool fuse, uint64_t id)
{
	memset(m, 0, sizeof *m);
	snprintf(m->path, sizeof m->path, "%s", path);
	m->owner = owner;
	m->fuse = fuse;
	m->id = id;
}

static void wrk(ntfsmac_mw_worker *w, uid_t uid, const char *mp, bool live)
{
	memset(w, 0, sizeof *w);
	w->uid = uid;
	snprintf(w->mount_point, sizeof w->mount_point, "%s", mp);
	w->live = live;
}

/* U-DMN-MW-01: the worker's own mount is not stray; an extra FUSE mount of its uid is. */
static void test_basic(void)
{
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[1];
	bool stray[3], kill_w[1];

	mnt(&m[0], "/", 0, false, 1);
	mnt(&m[1], "/Volumes/Data", UID_A, true, 2);
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, NULL, 0, stray, kill_w), 0);
	CHECK(!stray[0] && !stray[1] && !kill_w[0]);

	mnt(&m[2], "/Users/u/trap", UID_A, true, 3);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 1, NULL, 0, stray, kill_w), 1);
	CHECK(!stray[0] && !stray[1] && stray[2] && kill_w[0]);
}

/* U-DMN-MW-02: only FUSE mounts of the worker's own uid count. */
static void test_owner_and_type(void)
{
	ntfsmac_mw_mount m[4];
	ntfsmac_mw_worker w[1];
	bool stray[4], kill_w[1];

	wrk(&w[0], UID_A, "/Volumes/Data", true);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Volumes/Other", UID_B, true, 3); /* another user's FUSE mount */
	mnt(&m[2], "/Volumes/Apfs", UID_A, false, 4); /* not FUSE, same user */
	mnt(&m[3], "/Volumes/Root", 0, true, 5);      /* root's FUSE mount */
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 4, w, 1, NULL, 0, stray, kill_w), 0);
	CHECK(!kill_w[0]);
}

/* U-DMN-MW-03: with no live worker there is nothing to protect and nothing to kill. */
static void test_no_live_worker(void)
{
	ntfsmac_mw_mount m[2];
	ntfsmac_mw_worker w[1];
	bool stray[2], kill_w[1];

	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Users/u/trap", UID_A, true, 3);
	wrk(&w[0], UID_A, "/Volumes/Data", false);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, NULL, 0, stray, kill_w), 0);
	CHECK(!kill_w[0]);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, NULL, 0, NULL, 0, stray, NULL), 0);
	CHECK(!stray[0] && !stray[1]);
}

/* U-DMN-MW-04: the baseline names mounts by id; a new mount on an old path is still stray. */
static void test_baseline(void)
{
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[1];
	const uint64_t base[] = {77};
	bool stray[3], kill_w[1];

	wrk(&w[0], UID_A, "/Volumes/Data", true);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Volumes/sshfs", UID_A, true, 77); /* there before the worker */
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, base, 1, stray, kill_w), 0);
	CHECK(!kill_w[0]);
	mnt(&m[2], "/Volumes/sshfs", UID_A, true, 78); /* stacked on the same path */
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 1, base, 1, stray, kill_w), 1);
	CHECK(!stray[1] && stray[2] && kill_w[0]);
}

/*
 * U-DMN-MW-09 (review items 2 and 5): why the baseline is taken before a worker is live, and why
 * the table is looked at once more in the teardown, while the worker still counts as live.
 */
static void test_order(void)
{
	ntfsmac_mw_mount m[2];
	ntfsmac_mw_worker w[1];
	const uint64_t base[] = {77};
	bool stray[2], kill_w[1];

	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Users/u/sshfs", UID_A, true, 77); /* the user's own mount, made before the attach */
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	/* A live worker and no baseline: the earlier mount looks like a stray one (the old order). */
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, NULL, 0, stray, kill_w), 1);
	CHECK(stray[1] && kill_w[0]);
	/* With the baseline taken first it is never touched. */
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, base, 1, stray, kill_w), 0);
	CHECK(!stray[1] && !kill_w[0]);
	/* A mount that appeared after the baseline is stray while the worker is live ... */
	mnt(&m[1], "/Users/u/evil", UID_A, true, 99);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, base, 1, stray, kill_w), 1);
	/* ... and is not seen once the worker is marked dead: the teardown looks before that. */
	w[0].live = false;
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 1, base, 1, stray, kill_w), 0);
}

/* U-DMN-MW-10: the bounded unmount and the unmount as the user refuse bad input and never use root. */
static void test_unmount_calls(void)
{
	pid_t busy = 1;
	ntfsmac_dmn_status st;

	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex(NULL, false, 0, 1000, &busy, NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex("relative", false, 0, 1000, &busy, NULL), NTFSMAC_DMN_E_INVAL);
	/* A path that does not exist: refused by the kernel, quickly, with a status. */
	st = ntfsmac_mw_unmount_bounded_ex("/nonexistent-ntfsmac-test", false, 0, 5000, &busy, NULL);
#if defined(__APPLE__)
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_STATE);
#else
	CHECK_EQ_INT(st, NTFSMAC_DMN_E_IO); /* unmount(2) of the daemon is macOS only; no other host unmounts */
#endif
	CHECK_EQ_INT(ntfsmac_mw_unmount_as_user("/tmp", 0, 0, 1000), NTFSMAC_DMN_E_INVAL); /* never root */
	CHECK_EQ_INT(ntfsmac_mw_unmount_as_user(NULL, 501, 20, 1000), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_mw_unmount_as_user("relative", 501, 20, 1000), NTFSMAC_DMN_E_INVAL);
	if (geteuid() != 0) /* the drop to another user needs root: refused, nothing is unmounted */
		CHECK_EQ_INT(ntfsmac_mw_unmount_as_user("/tmp", geteuid() + 1, 20, 5000), NTFSMAC_DMN_E_DENIED);
}

/*
 * U-DMN-MW-27 (T-M7-95): the plain and the forced unmount are one call path. A directory that is not a mount point
 * gives the same status for both (E_IO for the forced one before). The kernel refuses it before it does anything.
 */
static void test_unmount_same_status(void)
{
	char dir[] = "/tmp/ntfsmac-mw-XXXXXX";
#if defined(__APPLE__)
	const ntfsmac_dmn_status want = NTFSMAC_DMN_E_STATE;
#else
	const ntfsmac_dmn_status want = NTFSMAC_DMN_E_IO; /* no call is made there */
#endif

	if (mkdtemp(dir) == NULL) {
		CHECK(!"mkdtemp");
		return;
	}
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex(dir, false, 0, 5000, NULL, NULL), want);
	CHECK_EQ_INT(ntfsmac_mw_unmount_bounded_ex(dir, true, 0, 5000, NULL, NULL), want);
	CHECK_EQ_INT(ntfsmac_mw_force_unmount(dir, 5000), want);
	CHECK_EQ_INT(rmdir(dir), 0);
}

/* U-DMN-MW-05: the mount point of a volume being torn down (worker dead) is still expected. */
static void test_dead_worker_path(void)
{
	ntfsmac_mw_mount m[2];
	ntfsmac_mw_worker w[2];
	bool stray[2], kill_w[2];

	wrk(&w[0], UID_A, "/Volumes/Old", false); /* the worker is gone, the mount lingers */
	wrk(&w[1], UID_A, "/Volumes/New", true);
	mnt(&m[0], "/Volumes/Old", UID_A, true, 2);
	mnt(&m[1], "/Volumes/New", UID_A, true, 3);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 2, NULL, 0, stray, kill_w), 0);
	CHECK(!kill_w[0] && !kill_w[1]);
}

/* U-DMN-MW-06: a stray mount marks every live worker of that uid and no worker of another uid. */
static void test_kill_scope(void)
{
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[4];
	bool stray[3], kill_w[4];

	wrk(&w[0], UID_A, "/Volumes/A1", true);
	wrk(&w[1], UID_A, "/Volumes/A2", true);
	wrk(&w[2], UID_B, "/Volumes/B1", true);
	wrk(&w[3], UID_A, "/Volumes/A3", false);
	mnt(&m[0], "/Volumes/A1", UID_A, true, 2);
	mnt(&m[1], "/Volumes/B1", UID_B, true, 3);
	mnt(&m[2], "/tmp/trap", UID_A, true, 4);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 4, NULL, 0, stray, kill_w), 1);
	CHECK(kill_w[0] && kill_w[1] && !kill_w[2] && !kill_w[3]);
	CHECK(!stray[0] && !stray[1] && stray[2]);
}

/* U-DMN-MW-07: path comparison is exact: a prefix or a longer name is another path. */
static void test_path_exact(void)
{
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[1];
	bool stray[3], kill_w[1];

	wrk(&w[0], UID_A, "/Volumes/Data", true);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Volumes/Data 2", UID_A, true, 3);
	mnt(&m[2], "/Volumes/Dat", UID_A, true, 4);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 1, NULL, 0, stray, kill_w), 2);
	CHECK(!stray[0] && stray[1] && stray[2]);
	/* A worker with no mount point yet protects nothing. */
	wrk(&w[0], UID_A, "", true);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 1, w, 1, NULL, 0, stray, kill_w), 1);
}

static int fn_ok(void *a)
{
	(void)a;
	return 0;
}
static int fn_fail(void *a)
{
	(void)a;
	return 1;
}
static int fn_hang(void *a)
{
	(void)a;
	alarm(60); /* one that is not killed ends by itself: ctest waits for it (it has the test's stderr) */
	for (;;)
		pause();
	return 0;
}

/* The bounded child of the daemon with the time that its callers give a killed child; exit code 0 is OK. */
static ntfsmac_dmn_status run_bounded(int (*fn)(void *), unsigned timeout_ms)
{
	int code;
	ntfsmac_dmn_status st = ntfsmac_mw_run_child(fn, NULL, timeout_ms, 1000, NULL, &code);

	return st == NTFSMAC_DMN_OK && code != 0 ? NTFSMAC_DMN_E_IO : st;
}

static int g_probe_fd = -1;

/* In the child: 0 if the descriptor that the parent had open is closed here. */
static int fn_fd_closed(void *a)
{
	(void)a;
	return fcntl(g_probe_fd, F_GETFD) == -1 && errno == EBADF ? 0 : 1;
}

/* In the child: stdin, stdout and stderr stay. */
static int fn_std_open(void *a)
{
	(void)a;
	return fcntl(0, F_GETFD) != -1 && fcntl(1, F_GETFD) != -1 && fcntl(2, F_GETFD) != -1 ? 0 : 1;
}

/* U-DMN-MW-09: the bounded child holds no descriptor of the daemon; a killed child is not left a zombie. */
static void test_child_fds_and_reap(void)
{
	int p[2], fd;
	pid_t c;
	unsigned i;
	int st;

	CHECK(pipe(p) == 0);
	/* A descriptor without O_CLOEXEC, as the device descriptor of a session is: still closed. */
	fd = open("/dev/null", O_RDWR);
	CHECK(fd >= 3);
	g_probe_fd = fd;
	CHECK_EQ_INT(run_bounded(fn_fd_closed, 2000), NTFSMAC_DMN_OK);
	g_probe_fd = p[1];
	CHECK_EQ_INT(run_bounded(fn_fd_closed, 2000), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(run_bounded(fn_std_open, 2000), NTFSMAC_DMN_OK);
	/* The parent keeps its own descriptors. */
	CHECK(fcntl(p[1], F_GETFD) != -1 && fcntl(fd, F_GETFD) != -1);
	close(fd);
	close(p[0]);
	close(p[1]);

	/* A hung child is killed and reaped at once: nothing left to wait for. */
	CHECK_EQ_INT(run_bounded(fn_hang, 200), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);
	CHECK(waitpid(-1, &st, WNOHANG) == -1 && errno == ECHILD);

	/* A child that was killed but is still there (as one stuck in the kernel) is kept and reaped later. */
	c = fork();
	if (c < 0) {
		perror("fork");
		exit(2);
	}
	if (c == 0) {
		for (;;)
			pause();
	}
	ntfsmac_mw_track_unreaped(c);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 1);
	CHECK(test_kill(c, SIGKILL) == 0);
	for (i = 0; i < 200 && ntfsmac_mw_reap_pending() != 0; i++)
		usleep(10000);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);
	CHECK(waitpid(c, &st, WNOHANG) == -1 && errno == ECHILD);

	/*
	 * T-M7-96: a child whose status is lost is an error, not "done" (it was exit code 0), and it does not go on
	 * the list, also when it was killed. With SIGCHLD ignored the system reaps each child itself.
	 */
	(void)ntfsmac_mw_take_handed_over();
	signal(SIGCHLD, SIG_IGN);
	CHECK_EQ_INT(run_bounded(fn_fail, 5000), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(run_bounded(fn_ok, 5000), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(run_bounded(fn_hang, 200), NTFSMAC_DMN_E_TIMEOUT);
	signal(SIGCHLD, SIG_DFL);
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);

	/* U-SPN-62: a debugger has the child, so no wait knows it. It is not gone: its limit, then the list. */
	g_wait_away = -1;
	CHECK_EQ_INT(run_bounded(fn_hang, 200), NTFSMAC_DMN_E_TIMEOUT);
	c = ntfsmac_mw_take_handed_over();
	CHECK(c > 1);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 1);
	g_wait_away = 0;
	if (c > 1)
		(void)test_kill(c, SIGKILL); /* Linux has no start time to tell the child by, so it was not killed */
	for (i = 0; i < 200 && ntfsmac_mw_reap_pending() != 0; i++)
		usleep(10000);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);
	CHECK(waitpid(-1, &st, WNOHANG) == -1 && errno == ECHILD);
}

/* U-DMN-MW-08: bad arguments mark nothing; the type name list; the bounded child. */
static void test_misc(void)
{
	ntfsmac_mw_mount m[1];
	ntfsmac_mw_worker w[1];
	bool stray[1] = {true}, kill_w[1] = {true};
	time_t t0;

	mnt(&m[0], "/x", UID_A, true, 1);
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	CHECK_EQ_INT(ntfsmac_mw_decide(NULL, 1, w, 1, NULL, 0, stray, kill_w), 0);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 1, w, 1, NULL, 0, NULL, kill_w), 0);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 1, w, 1, NULL, 1, stray, kill_w), 0);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 65537, w, 1, NULL, 0, stray, kill_w), 0); /* over the rows a table may have */

	CHECK(ntfsmac_mw_fstype_is_fuse("macfuse"));
	CHECK(ntfsmac_mw_fstype_is_fuse("osxfuse"));
	CHECK(ntfsmac_mw_fstype_is_fuse("fusefs"));
	CHECK(!ntfsmac_mw_fstype_is_fuse("apfs"));
	CHECK(!ntfsmac_mw_fstype_is_fuse("ntfs"));
	CHECK(!ntfsmac_mw_fstype_is_fuse(NULL));

	CHECK_EQ_INT(run_bounded(fn_ok, 2000), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(run_bounded(fn_fail, 2000), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(run_bounded(NULL, 2000), NTFSMAC_DMN_E_INVAL);
	t0 = time(NULL);
	CHECK_EQ_INT(run_bounded(fn_hang, 300), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(time(NULL) - t0 <= 3);
	CHECK_EQ_INT(ntfsmac_mw_force_unmount("relative", 100), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_mw_force_unmount(NULL, 100), NTFSMAC_DMN_E_INVAL);
}

/*
 * U-DMN-MW-11 (T-M7-10): a table of 10000 rows of other users and other file system types kills no
 * worker and leaves the check judged (an attach is not refused); the filter keeps only the FUSE
 * mounts of the workers' users and of the baseline.
 */
static void test_big_table(void)
{
	const size_t n = 10000;
	ntfsmac_mw_mount *m = calloc(n, sizeof *m);
	bool *stray = calloc(n, sizeof *stray);
	ntfsmac_mw_worker w[1];
	ntfsmac_mw_watch *s = calloc(1, sizeof *s);
	ntfsmac_mw_step_out o;
	bool kill_w[1];
	size_t i;
	char p[64];

	CHECK(m != NULL && stray != NULL && s != NULL);
	if (m == NULL || stray == NULL || s == NULL)
		goto out;
	for (i = 0; i < n; i++) {
		snprintf(p, sizeof p, "/Volumes/img%zu", i);
		/* half FUSE mounts of another user, half other types of the worker's own user */
		mnt(&m[i], p, (i & 1) ? UID_B : UID_A, (i & 1) != 0, 1000 + i);
	}
	mnt(&m[n - 1], "/Volumes/Data", UID_A, true, 2); /* the worker's own volume */
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	CHECK(ntfsmac_mw_step(s, true, m, n, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && !o.stop_all && !o.base_full);
	CHECK_EQ_INT((int)o.kept, 1);
	CHECK_EQ_INT((int)o.nstray, 0);
	CHECK(!kill_w[0]);
	CHECK_EQ_INT((int)s->fail_streak, 0);

	/* An attach of the other user takes its baseline from the same big table: its 5000 FUSE
	 * mounts are more than can be judged for it, so that attach is refused (fail closed for
	 * that user), and the worker of the first user is not killed for it. */
	for (i = 0; i < n; i++) {
		snprintf(p, sizeof p, "/Volumes/img%zu", i);
		mnt(&m[i], p, (i & 1) ? UID_B : UID_A, (i & 1) != 0, 1000 + i);
	}
	CHECK(!ntfsmac_mw_step(s, true, m, n, w, 1, (long)UID_B, 0, stray, kill_w, &o));
	CHECK(o.judged && o.base_overflow && o.overflow_uids == 1 && !o.stop_all && !kill_w[0]);
	CHECK_EQ_INT((int)s->fail_streak, 0);
	/* With 300 of them they are judged, but do not fit in the baseline: refused as well. */
	for (i = 0; i < n; i++) {
		snprintf(p, sizeof p, "/Volumes/img%zu", i);
		mnt(&m[i], p, (i < 600 && (i & 1)) ? UID_B : UID_A, i < 600 && (i & 1) != 0, 1000 + i);
	}
	CHECK(!ntfsmac_mw_step(s, true, m, n, w, 1, (long)UID_B, 0, stray, kill_w, &o));
	CHECK(o.judged && o.base_full && !kill_w[0]);
	CHECK_EQ_INT((int)s->fail_streak, 0);
out:
	free(m);
	free(stray);
	free(s);
}

/* U-DMN-MW-12 (T-M7-10): the filter keeps FUSE rows of the wanted users and of the baseline, in order. */
static void test_filter(void)
{
	ntfsmac_mw_mount m[6];
	ntfsmac_mw_worker w[1];
	const uint64_t base[] = {50};

	wrk(&w[0], UID_A, "/Volumes/Data", true);
	mnt(&m[0], "/", 0, false, 1);
	mnt(&m[1], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[2], "/Volumes/b", UID_B, true, 3);
	mnt(&m[3], "/Volumes/old", 503, true, 50); /* in the baseline: kept for the prune */
	mnt(&m[4], "/Volumes/a2", UID_A, false, 5);
	mnt(&m[5], "/Volumes/c", 504, true, 6);
	CHECK_EQ_INT((int)ntfsmac_mw_filter(m, 6, w, 1, 504, base, 1), 3);
	CHECK(m[0].id == 2 && m[1].id == 50 && m[2].id == 6);
	CHECK_EQ_INT((int)ntfsmac_mw_filter(NULL, 6, w, 1, -1, NULL, 0), 0);
}

/*
 * U-DMN-MW-13 (T-M7-10): one failed read followed by a good one kills no worker and leaves the
 * baseline as it was; a failure that lasts NTFSMAC_MW_FAIL_CHECKS checks over
 * NTFSMAC_MW_FAIL_MIN_MS stops every live worker (and a dead one stays unmarked). Every failed
 * check refuses a new worker.
 */
static void test_failed_reads(void)
{
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[2];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	bool stray[3], kill_w[2];
	uint64_t t = 1000000;
	unsigned k;

	memset(&s, 0, sizeof s);
	s.base[0] = 77;
	s.nbase = 1;
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	wrk(&w[1], UID_B, "", false);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Users/u/sshfs", UID_A, true, 77);

	/* One failure: nothing killed, the baseline is not emptied, the attach is refused. */
	CHECK(!ntfsmac_mw_step(&s, false, NULL, 0, w, 2, (long)UID_A, t, NULL, kill_w, &o));
	CHECK(!o.judged && !o.stop_all && !kill_w[0] && !kill_w[1]);
	CHECK_EQ_INT((int)s.nbase, 1);
	CHECK(s.base[0] == 77);
	/* A good read next: still nothing killed, the user's earlier mount still known. */
	CHECK(ntfsmac_mw_step(&s, true, m, 2, w, 2, -1, t + 2000, stray, kill_w, &o));
	CHECK(o.judged && o.nstray == 0 && !kill_w[0]);
	CHECK_EQ_INT((int)s.nbase, 1);
	CHECK_EQ_INT((int)s.fail_streak, 0);

	/* A failure that lasts: the checks before the limit kill nothing ... */
	for (k = 0; k + 1 < NTFSMAC_MW_FAIL_CHECKS; k++) {
		CHECK(!ntfsmac_mw_step(&s, false, NULL, 0, w, 2, -1, t + 10000 + k * 2000u, NULL, kill_w, &o));
		CHECK(!o.stop_all && !kill_w[0]);
	}
	/* ... enough checks within less than the minimum time kill nothing either (a burst of events) ... */
	{
		ntfsmac_mw_watch b = s;

		b.fail_streak = 0;
		for (k = 0; k < NTFSMAC_MW_FAIL_CHECKS + 2; k++)
			(void)ntfsmac_mw_step(&b, false, NULL, 0, w, 2, -1, t + 50000 + k, NULL, kill_w, &o);
		CHECK(!o.stop_all && !kill_w[0]);
	}
	/* ... and the check that completes it stops the live worker only. */
	CHECK(!ntfsmac_mw_step(&s, false, NULL, 0, w, 2, -1, t + 10000 + NTFSMAC_MW_FAIL_MIN_MS, NULL,
			       kill_w, &o));
	CHECK(o.stop_all && kill_w[0] && !kill_w[1]);
	CHECK_EQ_INT((int)o.nstray, 1);
	CHECK_EQ_INT((int)s.nbase, 1); /* still untouched */
}

/*
 * U-DMN-MW-14 (T-M7-10, review): more FUSE mounts of a live worker's own uid than can be judged
 * fail closed at once (no tolerance, no window for a new stray mount): that worker is marked,
 * in the same check. A flood by uid B never marks the worker of uid A, and A's own stray mount is
 * still found in the same table.
 */
static void test_too_many_relevant(void)
{
	const size_t n = NTFSMAC_MW_RELEVANT_MAX + 3;
	ntfsmac_mw_mount *m = calloc(n, sizeof *m);
	bool *stray = calloc(n, sizeof *stray);
	ntfsmac_mw_watch *s = calloc(1, sizeof *s);
	ntfsmac_mw_worker w[2];
	ntfsmac_mw_step_out o;
	bool kill_w[2];
	size_t i;

	CHECK(m != NULL && stray != NULL && s != NULL);
	if (m == NULL || stray == NULL || s == NULL)
		goto out;
	/* A floods: its worker is stopped in this check. */
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	for (i = 0; i < n; i++)
		mnt(&m[i], "/Users/u/x", UID_A, true, 10 + i);
	CHECK(ntfsmac_mw_step(s, true, m, n, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && !o.stop_all && o.overflow_uids == 1 && kill_w[0]);
	CHECK_EQ_INT((int)s->fail_streak, 0);

	/* B floods while A has a worker and one stray mount: only A's worker, for its stray mount. */
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	wrk(&w[1], UID_B, "/Volumes/Other", true);
	for (i = 0; i < n; i++)
		mnt(&m[i], "/Users/b/x", UID_B, true, 10 + i);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	CHECK(ntfsmac_mw_step(s, true, m, n, w, 2, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && o.overflow_uids == 1 && !kill_w[0] && kill_w[1]);
	for (i = 0; i < n; i++)
		mnt(&m[i], "/Users/b/x", UID_B, true, 10 + i);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Users/a/evil", UID_A, true, 5);
	w[1].live = false; /* B's worker already gone: B's flood still marks nobody else */
	CHECK(ntfsmac_mw_step(s, true, m, n, w, 2, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && kill_w[0] && !kill_w[1]);
	CHECK_EQ_INT((int)o.kept, 2);
	CHECK(stray[1] && strcmp(m[1].path, "/Users/a/evil") == 0);
out:
	free(m);
	free(stray);
	free(s);
}

/*
 * U-DMN-MW-16 (T-M7-10, review): the teardown's last look fails closed when the check was not
 * judged (a failed read, before the tolerance has run out), as it does when its worker is marked.
 */
static void test_self_found(void)
{
	ntfsmac_mw_step_out o;
	ntfsmac_mw_watch s;
	ntfsmac_mw_worker w[1];
	bool kill_w[1];

	memset(&s, 0, sizeof s);
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	CHECK(!ntfsmac_mw_step(&s, false, NULL, 0, w, 1, -1, 0, NULL, kill_w, &o));
	CHECK(!o.judged && !o.stop_all && !kill_w[0]);
	CHECK(ntfsmac_mw_self_found(&o, false)); /* not judged: found */
	memset(&o, 0, sizeof o);
	o.judged = true;
	CHECK(!ntfsmac_mw_self_found(&o, false));
	CHECK(ntfsmac_mw_self_found(&o, true));
	CHECK(ntfsmac_mw_self_found(NULL, false));
}

/*
 * U-DMN-MW-17 (T-M7-10, re-review): a table larger than NTFSMAC_MW_LIST_ROWS_MAX is no read failure.
 * Given as such (E_RANGE of the lister) or as a read table with more rows, it fails closed in the
 * same check: every live worker of every user is marked, no attach, the teardown's look counts it
 * as found, and the run of read failures and the baseline are left alone. The table is not looked
 * at (a one-row array with a larger count would be read out of bounds otherwise).
 */
static void test_too_big(void)
{
	ntfsmac_mw_watch s;
	ntfsmac_mw_worker w[3];
	ntfsmac_mw_mount m[1];
	ntfsmac_mw_step_out o;
	bool kill_w[3], stray[1];

	memset(&s, 0, sizeof s);
	s.base[0] = 77;
	s.nbase = 1;
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	wrk(&w[1], UID_B, "/Volumes/Other", true);
	wrk(&w[2], UID_B, "/Volumes/Gone", false);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);

	/* the lister said E_RANGE */
	CHECK(!ntfsmac_mw_step(&s, NTFSMAC_MW_READ_TOO_BIG, NULL, 0, w, 3, (long)UID_A, 0, NULL, kill_w, &o));
	CHECK(o.too_big && o.stop_all && !o.judged && kill_w[0] && kill_w[1] && !kill_w[2]);
	CHECK_EQ_INT((int)o.nstray, 2);
	CHECK(ntfsmac_mw_self_found(&o, false));
	CHECK_EQ_INT((int)s.fail_streak, 0);
	CHECK(s.nbase == 1 && s.base[0] == 77);

	/* a read table over the bound (the lister's buffer had headroom): the same, at once */
	CHECK(!ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, (size_t)NTFSMAC_MW_LIST_ROWS_MAX + 1, w, 3, -1, 10,
			       stray, kill_w, &o));
	CHECK(o.too_big && o.stop_all && !o.judged && kill_w[0] && kill_w[1] && !kill_w[2]);
	CHECK(ntfsmac_mw_self_found(&o, false));
	CHECK_EQ_INT((int)s.fail_streak, 0);
	CHECK(s.nbase == 1 && s.base[0] == 77);

	/* a failed read after it still has its tolerance */
	CHECK(!ntfsmac_mw_step(&s, NTFSMAC_MW_READ_FAILED, NULL, 0, w, 3, -1, 20, NULL, kill_w, &o));
	CHECK(!o.too_big && !o.stop_all && !kill_w[0] && !kill_w[1]);
	CHECK_EQ_INT((int)s.fail_streak, 1);
}

/*
 * U-DMN-MW-24 (T-M7-89): a worker is stopped for a stray mount, or because the check could not decide. Only the
 * first is a stray row of its user; the log, the reason and the notice go by that answer. In each case the
 * worker is marked, or the look of the teardown counts as found.
 */
static void test_stray_row(void)
{
	const size_t n = NTFSMAC_MW_RELEVANT_MAX + 3;
	ntfsmac_mw_mount *m = calloc(n, sizeof *m);
	bool *stray = calloc(n, sizeof *stray);
	ntfsmac_mw_watch *s = calloc(1, sizeof *s);
	ntfsmac_mw_worker w[2];
	ntfsmac_mw_step_out o;
	bool kill_w[2];
	unsigned k;
	size_t i;

	CHECK(m != NULL && stray != NULL && s != NULL);
	if (m == NULL || stray == NULL || s == NULL)
		goto out;
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	wrk(&w[1], UID_B, "/Volumes/Other", true);
#define ROW(uid) ntfsmac_mw_stray_row(m, stray, o.judged ? o.kept : 0, (uid))

	/* the last look of a teardown with one failed read, then a failure that lasts */
	CHECK(!ntfsmac_mw_step(s, NTFSMAC_MW_READ_FAILED, NULL, 0, w, 2, -1, 0, NULL, kill_w, &o));
	CHECK(ntfsmac_mw_self_found(&o, kill_w[0]) && !ROW(UID_A) && !ROW(UID_B));
	for (k = 0; k < NTFSMAC_MW_FAIL_CHECKS; k++)
		(void)ntfsmac_mw_step(s, NTFSMAC_MW_READ_FAILED, NULL, 0, w, 2, -1, NTFSMAC_MW_FAIL_MIN_MS + k, NULL,
				      kill_w, &o);
	CHECK(kill_w[0] && kill_w[1] && !ROW(UID_A) && !ROW(UID_B));

	/* a table that is too big: the count of the check is the workers, not mounts */
	CHECK(!ntfsmac_mw_step(s, NTFSMAC_MW_READ_TOO_BIG, NULL, 0, w, 2, -1, 0, NULL, kill_w, &o));
	CHECK(o.nstray == 2 && kill_w[0] && kill_w[1] && !ROW(UID_A) && !ROW(UID_B));

	/* user B has more FUSE mounts than can be judged, and user A has a stray one, in the same check */
	for (i = 0; i < n; i++)
		mnt(&m[i], "/Users/b/x", UID_B, true, 10 + i);
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Users/a/evil", UID_A, true, 5);
	mnt(&m[n - 1], "/Volumes/Other", UID_B, true, 3);
	wrk(&w[1], UID_B, "/Volumes/Other", true);
	CHECK(ntfsmac_mw_step(s, NTFSMAC_MW_READ_OK, m, n, w, 2, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && o.overflow_uids == 1 && kill_w[0] && kill_w[1]);
	CHECK(ROW(UID_A) && !ROW(UID_B));

	/* a table with nothing stray */
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[1], "/Volumes/Other", UID_B, true, 3);
	CHECK(ntfsmac_mw_step(s, NTFSMAC_MW_READ_OK, m, 2, w, 2, -1, 0, stray, kill_w, &o));
	CHECK(!kill_w[0] && !kill_w[1] && !ROW(UID_A) && !ROW(UID_B));
#undef ROW
out:
	free(m);
	free(stray);
	free(s);
}

/*
 * U-DMN-MW-15 (T-M7-10): through the step, a real stray FUSE mount of the worker's uid is still
 * found and stops the worker, and the baseline is pruned of mounts that are gone.
 */
static void test_step_stray(void)
{
	ntfsmac_mw_mount m[4];
	ntfsmac_mw_worker w[1];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	bool stray[4], kill_w[1];

	memset(&s, 0, sizeof s);
	wrk(&w[0], UID_A, "", false);
	mnt(&m[0], "/", 0, false, 1);
	mnt(&m[1], "/Users/u/sshfs", UID_A, true, 77);
	/* Before the worker is live: the baseline of its user takes the earlier mount. */
	CHECK(ntfsmac_mw_step(&s, true, m, 2, w, 0, (long)UID_A, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)s.nbase, 1);
	/* The worker is live and has mounted; then a mount of its user appears elsewhere. */
	wrk(&w[0], UID_A, "/Volumes/Data", true);
	mnt(&m[0], "/", 0, false, 1);
	mnt(&m[1], "/Users/u/sshfs", UID_A, true, 77);
	mnt(&m[2], "/Volumes/Data", UID_A, true, 2);
	mnt(&m[3], "/Users/u/evil", UID_A, true, 99);
	CHECK(ntfsmac_mw_step(&s, true, m, 4, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && o.nstray == 1 && kill_w[0]);
	CHECK_EQ_INT((int)o.kept, 3);
	CHECK(stray[2] && strcmp(m[2].path, "/Users/u/evil") == 0);
	/* The earlier mount went away: it leaves the baseline on the next judged check. */
	mnt(&m[0], "/Volumes/Data", UID_A, true, 2);
	CHECK(ntfsmac_mw_step(&s, true, m, 1, w, 1, -1, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)s.nbase, 0);
}

static void wrk_id(ntfsmac_mw_worker *w, uid_t uid, const char *mp, bool live, uint64_t id)
{
	wrk(w, uid, mp, live);
	w->has_id = true;
	w->id = id;
}

/*
 * U-DMN-MW-18 (T-M7-31): the daemon's own mount is known by identity, not by path. A second FUSE
 * row stacked on a volume's mount point is stray and marks the live workers of its uid; with no
 * id recorded yet (the attach window) a row at the mount point is own only while it is the only
 * FUSE row there. A row at a mount point never enters the baseline. Before T-M7-31 every case
 * below gave 0 stray (any row at a mount point path was exempt).
 */
static void test_identity(void)
{
	ntfsmac_mw_mount m[4];
	ntfsmac_mw_worker w[2];
	bool stray[4], kill_w[2];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	size_t i;

	/* ids recorded: A (10) and B (11); a second row on /Volumes/B (12) */
	wrk_id(&w[0], UID_A, "/Volumes/A", true, 10);
	wrk_id(&w[1], UID_A, "/Volumes/B", true, 11);
	mnt(&m[0], "/Volumes/A", UID_A, true, 10);
	mnt(&m[1], "/Volumes/B", UID_A, true, 11);
	mnt(&m[2], "/Volumes/B", UID_A, true, 12);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 2, NULL, 0, stray, kill_w), 1);
	CHECK(!stray[0] && !stray[1] && stray[2]);
	CHECK(kill_w[0] && kill_w[1]);
	/* the same with the second row on the worker's own /Volumes/A, listed before the own row */
	mnt(&m[0], "/Volumes/A", UID_A, true, 13);
	mnt(&m[1], "/Volumes/A", UID_A, true, 10);
	mnt(&m[2], "/Volumes/B", UID_A, true, 11);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 2, NULL, 0, stray, kill_w), 1);
	CHECK(stray[0] && !stray[1] && !stray[2]);
	CHECK(kill_w[0] && kill_w[1]);
	/* the recorded mount alone at each path: nothing stray */
	CHECK_EQ_INT(ntfsmac_mw_decide(&m[1], 2, w, 2, NULL, 0, stray, kill_w), 0);
	CHECK(!kill_w[0] && !kill_w[1]);
	/* a row with the right path and another id, alone: not the recorded mount, stray */
	mnt(&m[0], "/Volumes/B", UID_A, true, 14);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 1, w, 2, NULL, 0, stray, kill_w), 1);
	CHECK(stray[0] && kill_w[0] && kill_w[1]);

	/* no id recorded yet (attach window), one row at the path: own */
	wrk(&w[1], UID_A, "/Volumes/B", true);
	mnt(&m[0], "/Volumes/B", UID_A, true, 20);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 1, w, 2, NULL, 0, stray, kill_w), 0);
	CHECK(!kill_w[0] && !kill_w[1]);
	/* the same with two FUSE rows at the path: both stray, the workers marked */
	mnt(&m[1], "/Volumes/B", UID_A, true, 21);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 2, NULL, 0, stray, kill_w), 2);
	CHECK(stray[0] && stray[1] && kill_w[0] && kill_w[1]);
	/* a row of another type at the path does not count as a second FUSE row */
	mnt(&m[1], "/Volumes/B", UID_A, false, 22);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, 2, NULL, 0, stray, kill_w), 0);

	/*
	 * The baseline loop uses the same test: before the first worker of the user is live, a foreign
	 * row stacked on a volume's mount point is not taken in as known, so it is stray once the
	 * worker is live. The recorded mount is not taken in either.
	 */
	memset(&s, 0, sizeof s);
	wrk_id(&w[0], UID_A, "/Volumes/B", false, 11);
	mnt(&m[0], "/Volumes/B", UID_A, true, 11);
	mnt(&m[1], "/Volumes/B", UID_A, true, 12);
	mnt(&m[2], "/Users/u/sshfs", UID_A, true, 77);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, 3, w, 1, (long)UID_A, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)s.nbase, 1);
	for (i = 0; i < s.nbase; i++)
		CHECK(s.base[i] == 77);
	w[0].live = true;
	mnt(&m[0], "/Volumes/B", UID_A, true, 11);
	mnt(&m[1], "/Volumes/B", UID_A, true, 12);
	mnt(&m[2], "/Users/u/sshfs", UID_A, true, 77);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 3, w, 1, s.base, s.nbase, stray, kill_w), 1);
	CHECK(!stray[0] && stray[1] && !stray[2] && kill_w[0]);
}

/*
 * U-DMN-MW-19 (T-M7-27): a mount that outlives its volume's teardown must not stop the user's
 * other volumes. A small registry of two volumes of one uid, built into worker rows the way
 * mw_check() in main.c does (a record is listed while it has a mount point or a live worker): A's
 * worker dies and the forced unmount of its teardown leaves the mount (f_fsid 10); B (11) is
 * mounted and live. The teardown of A goes through ntfsmac_volrec_keep_mount(): with the mount
 * present it keeps the mount point and the f_fsid, so A's leftover mount is A's own (not live) and
 * B is not marked. Negative control: the record cleared as main.c did before T-M7-27 gives 1 stray
 * and B's worker marked.
 */
typedef struct reg_vol {
	uid_t uid;
	char mp[64];
	bool live;
	bool has_id;
	uint64_t id;
} reg_vol;

static size_t reg_rows(const reg_vol *r, size_t n, ntfsmac_mw_worker *w)
{
	size_t i, nw = 0;

	for (i = 0; i < n; i++) {
		if (r[i].mp[0] == '\0' && !r[i].live)
			continue;
		memset(&w[nw], 0, sizeof w[nw]);
		w[nw].uid = r[i].uid;
		snprintf(w[nw].mount_point, sizeof w[nw].mount_point, "%s", r[i].mp);
		w[nw].live = r[i].live;
		w[nw].has_id = r[i].has_id;
		w[nw].id = r[i].id;
		nw++;
	}
	return nw;
}

/* The end of a teardown for record `r` (section 4.5 step 7), with `keep` the record rule. */
static void reg_teardown(reg_vol *r, bool still_mounted, bool keep)
{
	r->live = false;
	if (!keep) {
		r->mp[0] = '\0';
		r->has_id = false;
	}
	(void)still_mounted;
}

static void test_kept_mount(void)
{
	reg_vol reg[2];
	ntfsmac_mw_worker w[2];
	ntfsmac_mw_mount m[2];
	bool stray[2], kill_w[2];
	size_t nw;

	memset(reg, 0, sizeof reg);
	reg[0] = (reg_vol){ UID_A, "/Volumes/A", true, true, 10 };
	reg[1] = (reg_vol){ UID_A, "/Volumes/B", true, true, 11 };
	mnt(&m[0], "/Volumes/A", UID_A, true, 10); /* A's mount, left by its teardown */
	mnt(&m[1], "/Volumes/B", UID_A, true, 11);

	/* the teardown of A with the mount still there, through the record rule */
	reg_teardown(&reg[0], true, ntfsmac_volrec_keep_mount(true));
	nw = reg_rows(reg, 2, w);
	CHECK_EQ_INT((int)nw, 2);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, nw, NULL, 0, stray, kill_w), 0);
	CHECK(!stray[0] && !stray[1]);
	CHECK(!kill_w[0] && !kill_w[1]); /* B (w[1]) keeps running */
	/* once the retry unmounted it, the record forgets the mount point: nothing is left to judge */
	reg_teardown(&reg[0], false, ntfsmac_volrec_keep_mount(false));
	nw = reg_rows(reg, 2, w);
	CHECK_EQ_INT((int)nw, 1);
	CHECK_EQ_INT(ntfsmac_mw_decide(&m[1], 1, w, nw, NULL, 0, stray, kill_w), 0);

	/* negative control: the row built as before T-M7-27 (the record cleared with the mount there) */
	reg[0] = (reg_vol){ UID_A, "/Volumes/A", true, true, 10 };
	reg_teardown(&reg[0], true, false);
	nw = reg_rows(reg, 2, w);
	CHECK_EQ_INT((int)nw, 1);
	CHECK_EQ_INT(ntfsmac_mw_decide(m, 2, w, nw, NULL, 0, stray, kill_w), 1);
	CHECK(stray[0] && !stray[1] && kill_w[0]); /* w[0] is B now: B's worker would be killed */
}

/*
 * U-DMN-MW-20 (T-M7-31 review): the attach's decisions around the spawn. Before the spawn
 * (ntfsmac_mw_prespawn_reason): a free path starts the worker; no table is SPAWN; a row whose
 * owner's workers were stopped is STRAY_MOUNT; any other row is MOUNT_POINT. After a mount wait
 * without the worker's mount (ntfsmac_mw_failed_start): the worker ended without S and a FUSE
 * mount is at the path: FOREIGN (a hijacked worker of the same user mounted after the spawn's look;
 * before this rule it was settled as a plain failed start and its owner went free); the wait ran
 * out instead: LOG only; exit 21 is LOG_EXIT21 only (owner decision 2026-12-04: it may be the
 * worker's own dead row); nothing there, an S record, or a mount the wait took: NONE. Right after
 * the wait (ntfsmac_mw_identity_at): a stacked mount is STRAY, a vanished one GONE (no stray notice).
 */
static void test_spawn_decisions(void)
{
	ntfsmac_mw_mount m[3];

	CHECK_EQ_INT(ntfsmac_mw_prespawn_reason(0, 0), NTFSMAC_VREASON_NONE);
	CHECK_EQ_INT(ntfsmac_mw_prespawn_reason(-1, 0), NTFSMAC_VREASON_SPAWN);
	CHECK_EQ_INT(ntfsmac_mw_prespawn_reason(1, 1), NTFSMAC_VREASON_STRAY_MOUNT);
	CHECK_EQ_INT(ntfsmac_mw_prespawn_reason(2, 0), NTFSMAC_VREASON_MOUNT_POINT);

	mnt(&m[0], "/Volumes/B", UID_A, true, 1);
	mnt(&m[1], "/Volumes/B", UID_A, false, 2);
	mnt(&m[2], "/Volumes/BB", UID_A, true, 3);
	CHECK_EQ_INT((int)ntfsmac_mw_fuse_rows_at(m, 3, "/Volumes/B"), 1);
	CHECK_EQ_INT((int)ntfsmac_mw_fuse_rows_at(m, 3, "/Volumes/C"), 0);
	CHECK_EQ_INT((int)ntfsmac_mw_fuse_rows_at(NULL, 3, "/Volumes/B"), 0);

	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, false, 1, false), NTFSMAC_MW_NOS_FOREIGN);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_TIMEOUT, false, false, 1, false), NTFSMAC_MW_NOS_LOG);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, false, 0, false), NTFSMAC_MW_NOS_NONE);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_TIMEOUT, false, false, 0, false), NTFSMAC_MW_NOS_NONE);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, true, 1, false), NTFSMAC_MW_NOS_NONE);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, true, false, 1, false), NTFSMAC_MW_NOS_NONE);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_DENIED, false, false, 1, false), NTFSMAC_MW_NOS_NONE);
	/* owner decision 2026-12-04: exit 21 (mount_fuse() failed) with a row and no S is log only */
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, false, 1, true), NTFSMAC_MW_NOS_LOG_EXIT21);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, false, 0, true), NTFSMAC_MW_NOS_NONE);
	CHECK_EQ_INT(ntfsmac_mw_failed_start(NTFSMAC_DMN_E_IO, false, true, 1, true), NTFSMAC_MW_NOS_NONE);

	/*
	 * Right after the mount wait took the worker's mount (f_fsid 10 of UID_A at /Volumes/B):
	 * alone, OK; a mount stacked on it (12, listed before or after), STRAY; only another row, STRAY;
	 * nothing there, GONE (a failed start, not a stray mount).
	 */
	{
		ntfsmac_mw_mount t[3];
		ntfsmac_mw_worker w2[2];
		bool st2[3], k2[2];
		size_t hit = 99;

		mnt(&t[0], "/Volumes/B", UID_A, true, 10);
		CHECK_EQ_INT(ntfsmac_mw_identity_at(t, 1, "/Volumes/B", UID_A, 10, &hit), NTFSMAC_MW_ID_OK);
		CHECK_EQ_INT((int)hit, 0);
		mnt(&t[1], "/Volumes/B", UID_A, true, 12);
		CHECK_EQ_INT(ntfsmac_mw_identity_at(t, 2, "/Volumes/B", UID_A, 10, NULL), NTFSMAC_MW_ID_STRAY);
		CHECK_EQ_INT(ntfsmac_mw_identity_at(&t[1], 1, "/Volumes/B", UID_A, 10, NULL), NTFSMAC_MW_ID_STRAY);
		CHECK_EQ_INT(ntfsmac_mw_identity_at(t, 2, "/Volumes/C", UID_A, 10, NULL), NTFSMAC_MW_ID_GONE);
		mnt(&t[2], "/Volumes/B", UID_A, false, 13); /* not FUSE: does not count */
		CHECK_EQ_INT(ntfsmac_mw_identity_at(&t[2], 1, "/Volumes/B", UID_A, 10, NULL), NTFSMAC_MW_ID_GONE);
		/*
		 * SF1: the stacked case as the watcher judges it when mw_check() runs before the failed
		 * start is settled: the worker of B is still live with f_fsid 10 recorded, A of the same
		 * user is live elsewhere; the stacked row 12 is stray and marks A (and B), whichever of
		 * the two rows a later forced unmount removes.
		 */
		wrk_id(&w2[0], UID_A, "/Volumes/B", true, 10);
		wrk_id(&w2[1], UID_A, "/Volumes/A", true, 30);
		CHECK_EQ_INT(ntfsmac_mw_decide(t, 2, w2, 2, NULL, 0, st2, k2), 1);
		CHECK(!st2[0] && st2[1] && k2[0] && k2[1]);
		mnt(&t[0], "/Volumes/B", UID_A, true, 12); /* stacked first in the table */
		mnt(&t[1], "/Volumes/B", UID_A, true, 10);
		CHECK_EQ_INT(ntfsmac_mw_decide(t, 2, w2, 2, NULL, 0, st2, k2), 1);
		CHECK(st2[0] && !st2[1] && k2[1]);
	}
}

/*
 * U-DMN-MW-21 (T-M7-78): stray mounts of a worker whose start failed.
 *
 * test_stray_action: the decision (ntfsmac_mw_stray_action) for every state and reason. A mounted
 * volume is torn down, as before; a failed start unmounts the paths, takes the reason STRAY_MOUNT
 * and tells the user once; without a path (a look that could not be judged) it keeps its reason.
 *
 * test_stray_failed_start: the sequence worker live, failed start, baseline of the next attach, next
 * worker, through ntfsmac_mw_step() and the real state machine. The worker mounts on a directory of
 * its user and ends before its own mount. After the failed start the mount is gone and the reason is
 * STRAY_MOUNT; the next baseline holds only the mount that the user had before, and the next worker
 * is judged again. Control (`handled` false): the failed start leaves the mount, as before T-M7-78;
 * the next baseline then takes it as known and it is never judged again.
 */
static void test_stray_action(void)
{
	int s, r;
	size_t n;

	for (s = 0; s < (int)NTFSMAC_VOL_STATE_COUNT_; s++)
		for (r = 0; r < (int)NTFSMAC_VREASON_COUNT_; r++)
			for (n = 0; n <= 2; n++) {
				ntfsmac_mw_stray_act a =
					ntfsmac_mw_stray_action((ntfsmac_vol_state)s, (ntfsmac_vol_reason)r, n);
				bool td = s == NTFSMAC_VOL_MOUNTED || s == NTFSMAC_VOL_UNMOUNTING;
				bool failed = s == NTFSMAC_VOL_FAILED && n > 0;
				bool gone = s == NTFSMAC_VOL_GONE && n > 0;
				bool first = failed && r != NTFSMAC_VREASON_STRAY_MOUNT;

				CHECK(a.teardown == td);
				CHECK(a.unmount == (failed || gone));
				CHECK(a.refail == first);
				CHECK(a.notice == first);
			}
}

/* The rows of `t[0..n)` without the ids that `gone` holds; the count. */
static size_t rows_without(ntfsmac_mw_mount *t, size_t n, const uint64_t *gone, size_t ngone)
{
	size_t i, k, kept = 0;

	for (i = 0; i < n; i++) {
		bool out = false;

		for (k = 0; k < ngone; k++)
			out = out || t[i].id == gone[k];
		if (out)
			continue;
		if (kept != i)
			t[kept] = t[i];
		kept++;
	}
	return kept;
}

static void stray_failed_start(bool handled)
{
	static const ntfsmac_vol_event_arg ro = { NTFSMAC_VMODE_RO, NTFSMAC_VREASON_NONE };
	static const ntfsmac_vol_event_arg spawn = { NTFSMAC_VMODE_NONE, NTFSMAC_VREASON_SPAWN };
	ntfsmac_mw_mount table[3], m[3]; /* `m`: the step filters its table in place */
	ntfsmac_mw_worker w[1];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	ntfsmac_mw_stray_act act;
	ntfsmac_volume v;
	uint64_t found[3];
	bool stray[3], kill_w[1];
	size_t n, i, nfound = 0;

	memset(&s, 0, sizeof s);
	ntfsmac_volume_init(&v);
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_START, NULL), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_PROBE_DONE, NULL), NTFSMAC_VRES_OK);
	mnt(&table[0], "/Users/u/sshfs", UID_A, true, 77);
	n = 1;

	/* the baseline of the attach, before the worker is live */
	memcpy(m, table, sizeof m);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 0, (long)UID_A, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)s.nbase, 1);

	/* Mounting: the worker is live, its own mount is not there yet, and it mounts elsewhere */
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_DECIDED, &ro), NTFSMAC_VRES_OK);
	wrk(&w[0], UID_A, "/Volumes/A", true);
	mnt(&table[1], "/Users/u/Library/LaunchAgents", UID_A, true, 99);
	n = 2;

	/* the worker ended: MOUNT_FAILED, then the last look while it still counts as live */
	CHECK_EQ_INT(ntfsmac_volume_apply(&v, NTFSMAC_VEV_MOUNT_FAILED, &spawn), NTFSMAC_VRES_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_VOL_FAILED);
	memcpy(m, table, sizeof m);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.judged && o.nstray == 1 && kill_w[0]);
	for (i = 0; i < o.kept; i++)
		if (stray[i])
			found[nfound++] = m[i].id;
	CHECK(nfound == 1 && found[0] == 99);
	act = ntfsmac_mw_stray_action(v.state, v.reason, nfound);
	if (handled) {
		CHECK(act.unmount && act.refail && act.notice && !act.teardown);
		if (act.unmount)
			n = rows_without(table, n, found, nfound);
		if (act.refail)
			CHECK_EQ_INT(ntfsmac_volume_refail(&v, NTFSMAC_VREASON_STRAY_MOUNT), NTFSMAC_VRES_OK);
		CHECK_EQ_INT(v.state, NTFSMAC_VOL_FAILED);
		CHECK_EQ_INT(v.reason, NTFSMAC_VREASON_STRAY_MOUNT);
		/* the watcher's own request, queued during the mount wait, runs now: no second notice */
		act = ntfsmac_mw_stray_action(v.state, v.reason, nfound);
		CHECK(act.unmount && !act.refail && !act.notice && !act.teardown);
	}

	/* the next attach: the baseline, then its worker, with the mount as the failed start left it */
	memcpy(m, table, sizeof m);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 0, (long)UID_A, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)s.nbase, handled ? 1 : 2);
	CHECK(s.base[0] == 77);
	memcpy(m, table, sizeof m);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, -1, 0, stray, kill_w, &o));
	CHECK_EQ_INT((int)o.nstray, 0); /* control: the mount of the first worker is there and is not judged */
	CHECK_EQ_INT((int)n, handled ? 1 : 2);

	/* and the next worker that mounts there is found again */
	mnt(&table[n], "/Users/u/Library/LaunchAgents", UID_A, true, 100);
	n++;
	memcpy(m, table, sizeof m);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.nstray == 1 && kill_w[0]);
}

static void test_stray_failed_start(void)
{
	stray_failed_start(true);
	stray_failed_start(false);
}

/*
 * U-DMN-MW-22 (T-M7-78 review): which mount a stray unmount may take (ntfsmac_mw_stray_unmount_ok).
 * The unmount goes by path and takes the upper mount. A stray mount (99) can be at the path of the user's own
 * mount (77), over it or below it: only a listed f_fsid of a known stray mount allows an unmount, and only while
 * no other mount is at the path (T-M7-145). A table that cannot be read allows none.
 * unmount_top() is the kernel: it takes the upper mount at the path.
 *
 * test_stray_second_mount: between the watcher's look (99) and the kill the worker mounts again (100),
 * in the place of 99, over it, or at another path. The watcher's request alone leaves one or both for
 * the next baseline (control); the last look of the teardown knows it, and its request takes it.
 */
static const char g_sshfs[] = "/Users/u/sshfs";

static size_t unmount_top(ntfsmac_mw_mount *t, size_t n, const char *path)
{
	size_t i;

	for (i = n; i-- > 0;)
		if (strcmp(t[i].path, path) == 0) {
			memmove(&t[i], &t[i + 1], (n - i - 1) * sizeof *t);
			return n - 1;
		}
	return n;
}

/* One request with the known stray mounts, as main.c makes it: a look before every unmount. */
static size_t stray_request(ntfsmac_mw_mount *t, size_t n, const char (*paths)[NTFSMAC_MW_PATH_MAX],
			    const uint64_t *ids, size_t known)
{
	size_t i;

	for (i = 0; i < known; i++)
		if (ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, n, UID_A, paths[i], paths, ids, known, NULL) ==
		    NTFSMAC_MW_SU_UNMOUNT)
			n = unmount_top(t, n, paths[i]);
	return n;
}

static void test_stray_unmount_ok(void)
{
	static char paths[3][NTFSMAC_MW_PATH_MAX];
	const char (*p)[NTFSMAC_MW_PATH_MAX] = (const char (*)[NTFSMAC_MW_PATH_MAX])paths;
	uint64_t ids[3] = { 99, 100, 98 };
	ntfsmac_mw_mount t[4];
	const uint64_t own = 50;
	size_t n, k;

	snprintf(paths[0], sizeof paths[0], "%s", g_sshfs);
	snprintf(paths[1], sizeof paths[1], "%s", g_sshfs);
	snprintf(paths[2], sizeof paths[2], "%s", "/Users/u/x");

	/* alone at its path, whatever is mounted elsewhere */
	mnt(&t[0], g_sshfs, UID_A, true, 99);
	mnt(&t[1], "/Users/u/other", UID_A, false, 77);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_UNMOUNT);
	/*
	 * T-M7-145: another mount at the path, in both orders of the table: a FUSE mount of the user (sshfs), a disk
	 * image of the user, a mount of root. Which one is the upper one is not known, so nothing is unmounted.
	 */
	for (n = 0; n < 6; n++) {
		mnt(&t[n % 2], g_sshfs, UID_A, true, 99);
		mnt(&t[1 - n % 2], g_sshfs, n / 2 == 2 ? 0 : UID_A, n / 2 == 0, 77);
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
			     NTFSMAC_MW_SU_NOT_ALONE);
	}
	/* two stray mounts, both known: any order; and with the user's own mount there, none of them */
	for (n = 0; n < 2; n++) {
		mnt(&t[n], g_sshfs, UID_A, true, 99);
		mnt(&t[1 - n], g_sshfs, UID_A, true, 100);
		mnt(&t[2], g_sshfs, UID_A, true, 77);
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 2, NULL),
			     NTFSMAC_MW_SU_UNMOUNT);
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 3, UID_A, g_sshfs, p, ids, 2, NULL),
			     NTFSMAC_MW_SU_NOT_ALONE);
	}
	/* at the mount point of the volume that is being taken down: its own mount goes too, any other stays */
	for (n = 0; n < 2; n++) {
		mnt(&t[n], g_sshfs, UID_A, true, 99);
		mnt(&t[1 - n], g_sshfs, UID_A, true, 50);
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, &own),
			     NTFSMAC_MW_SU_UNMOUNT);
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
			     NTFSMAC_MW_SU_NOT_ALONE);
		mnt(&t[2], g_sshfs, UID_A, false, 50); /* a disk image with a number like that */
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 3, UID_A, g_sshfs, p, ids, 1, &own),
			     NTFSMAC_MW_SU_NOT_ALONE);
		mnt(&t[2], g_sshfs, UID_A, true, 77); /* a FUSE mount of the user */
		CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 3, UID_A, g_sshfs, p, ids, 1, &own),
			     NTFSMAC_MW_SU_NOT_ALONE);
	}
	mnt(&t[0], g_sshfs, UID_A, true, 50); /* only the volume's own is left: not for this unmount */
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 1, UID_A, g_sshfs, p, ids, 1, &own),
		     NTFSMAC_MW_SU_GONE);
	mnt(&t[1], g_sshfs, UID_A, true, 77);
	/* only the user's own mount is left at the path */
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, &t[1], 1, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_GONE);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 0, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_GONE);
	/* the f_fsid at another path, of another user or of another type is not that mount */
	mnt(&t[0], "/Users/u/other", UID_A, true, 99);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_GONE);
	mnt(&t[0], g_sshfs, UID_B, true, 99);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_GONE);
	mnt(&t[0], g_sshfs, UID_A, false, 99);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 2, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_GONE);
	/* an f_fsid known for another path says nothing about this one */
	mnt(&t[0], g_sshfs, UID_A, true, 98);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_OK, t, 1, UID_A, g_sshfs, p, ids, 3, NULL),
		     NTFSMAC_MW_SU_GONE);
	/* a table that was not read, or is too large to be read, allows nothing, whatever the rows say */
	mnt(&t[0], g_sshfs, UID_A, true, 99);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_FAILED, NULL, 0, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_UNREADABLE);
	CHECK_EQ_INT(ntfsmac_mw_stray_unmount_ok(NTFSMAC_MW_READ_TOO_BIG, t, 1, UID_A, g_sshfs, p, ids, 1, NULL),
		     NTFSMAC_MW_SU_UNREADABLE);

	/* the failed start and the queued request of the watcher, one after the other, with a mount of the user
	 * at the same path between them: it stays */
	mnt(&t[0], g_sshfs, UID_A, true, 99);
	CHECK(stray_request(t, 1, p, ids, 1) == 0);
	mnt(&t[0], g_sshfs, UID_A, true, 77);
	n = stray_request(t, 1, p, ids, 1);
	CHECK(n == 1 && t[0].id == 77);
	/* two stray mounts stacked: one request takes both */
	mnt(&t[0], g_sshfs, UID_A, true, 99);
	mnt(&t[1], g_sshfs, UID_A, true, 100);
	CHECK(stray_request(t, 2, p, ids, 2) == 0);
	/* what the user has at the path stays, whatever is asked and whatever the order: sshfs, or a disk image */
	for (k = 0; k < 4; k++) {
		mnt(&t[k % 2], g_sshfs, UID_A, true, 99);
		mnt(&t[1 - k % 2], g_sshfs, UID_A, k < 2, 78);
		n = stray_request(t, 2, p, ids, 1);
		CHECK(n == 2 && t[1 - k % 2].id == 78);
	}
}

static void test_stray_second_mount(void)
{
	static char given[1][NTFSMAC_MW_PATH_MAX], late[2][NTFSMAC_MW_PATH_MAX];
	const uint64_t given_id[1] = { 99 };
	uint64_t late_id[2];
	ntfsmac_mw_mount t[3];
	ntfsmac_mw_worker w[1];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	bool stray[3], kill_w[1];
	size_t n, nlate, i, k;

	snprintf(given[0], sizeof given[0], "%s", g_sshfs);
	for (k = 0; k < 6; k++) {
		bool newer = k < 3; /* the list of the last look; else the control: the watcher's alone */
		/* the control leaves the new one, and with both at one path the known one too */
		int left = newer ? 1 : k % 3 == 1 ? 3 : 2;

		n = nlate = 0;
		mnt(&t[n++], "/Users/u/own", UID_A, true, 77);
		if (k % 3 != 0) /* 0: the worker has unmounted 99 itself */
			mnt(&t[n++], g_sshfs, UID_A, true, 99);
		mnt(&t[n++], k % 3 == 2 ? "/Users/u/x" : g_sshfs, UID_A, true, 100);
		for (i = 1; i < n; i++) { /* the last look, after the kill: all but the user's 77 */
			snprintf(late[nlate], sizeof late[nlate], "%s", t[i].path);
			late_id[nlate++] = t[i].id;
		}
		if (newer)
			n = stray_request(t, n, (const char (*)[NTFSMAC_MW_PATH_MAX])late, late_id, nlate);
		else
			n = stray_request(t, n, (const char (*)[NTFSMAC_MW_PATH_MAX])given, given_id, 1);
		CHECK_EQ_INT((int)n, left);
		CHECK(t[0].id == 77);
		/* what the next attach takes as the user's own */
		memset(&s, 0, sizeof s);
		CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, t, n, w, 0, (long)UID_A, 0, stray, kill_w, &o));
		CHECK_EQ_INT((int)s.nbase, left);
	}

	/* No last look (the daemon stops): the watcher's list takes the known one, and 77 stays. */
	mnt(&t[0], "/Users/u/own", UID_A, true, 77);
	mnt(&t[1], g_sshfs, UID_A, true, 99);
	n = stray_request(t, 2, (const char (*)[NTFSMAC_MW_PATH_MAX])given, given_id, 1);
	CHECK(n == 1 && t[0].id == 77);
}

#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
/*
 * A mount table that grows between the call that counts it and the call that reads it: the count
 * call answers `fk_base` rows (plus what was added so far), then `fk_grow` rows are added before
 * the read, as when a mount appears in between. Rows are macFUSE mounts /Volumes/R<i> of uid 501.
 */
static int fk_base, fk_grow, fk_rows, fk_counts, fk_reads;

static void fk_reset(int base, int grow)
{
	fk_base = base;
	fk_grow = grow;
	fk_rows = base;
	fk_counts = fk_reads = 0;
}

static int fake_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	int cap, i, n;

	(void)flags;
	if (buf == NULL) {
		fk_counts++;
		return fk_rows;
	}
	fk_reads++;
	if (fk_reads == 1)
		fk_rows += fk_grow; /* grown since the count */
	cap = bufsize / (int)sizeof *buf;
	n = fk_rows < cap ? fk_rows : cap; /* getfsstat fills the buffer and says how many it wrote */
	for (i = 0; i < n; i++) {
		memset(&buf[i], 0, sizeof buf[i]);
		snprintf(buf[i].f_mntonname, sizeof buf[i].f_mntonname, "/Volumes/R%d", i);
		snprintf(buf[i].f_fstypename, sizeof buf[i].f_fstypename, "macfuse");
		snprintf(buf[i].f_mntfromname, sizeof buf[i].f_mntfromname, "/dev/disk%d", 100 + i);
		buf[i].f_owner = UID_A;
		buf[i].f_fsid.val[0] = 1000 + i;
	}
	return n;
}

/* Every row /Volumes/R0..R<n-1> is in both listers. */
static void check_all_rows(int want)
{
	ntfsmac_mw_mount *m = NULL;
	ntfsmac_live_mount *lm = NULL;
	size_t n = 0, ln = 0, i;
	char p[64];

	CHECK_EQ_INT(ntfsmac_mw_list(&m, &n), NTFSMAC_DMN_OK);
	CHECK_EQ_INT((int)n, want);
	for (i = 0; i < n && (int)i < want; i++) {
		snprintf(p, sizeof p, "/Volumes/R%zu", i);
		CHECK(strcmp(m[i].path, p) == 0 && m[i].fuse && m[i].owner == UID_A);
	}
	free(m);
	fk_reset(fk_base, fk_grow);
	CHECK_EQ_INT(ntfsmac_reconcile_list_mounts(&lm, &ln), NTFSMAC_DMN_OK);
	CHECK_EQ_INT((int)ln, want);
	for (i = 0; i < ln && (int)i < want; i++) {
		snprintf(p, sizeof p, "/Volumes/R%zu", i);
		CHECK(strcmp(lm[i].mount_point, p) == 0 && !lm[i].read_only && lm[i].owner == UID_A);
	}
	free(lm);
}

static int fail_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	(void)buf;
	(void)bufsize;
	(void)flags;
	errno = EIO;
	return -1;
}

static int huge_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	(void)buf;
	(void)bufsize;
	(void)flags;
	return (int)NTFSMAC_MW_LIST_ROWS_MAX + 1;
}
#endif

/*
 * U-DMN-MW-20 (T-M7-43): one reader of the mount table for the watcher and the restart
 * reconciliation. Behind a fake getfsstat whose table grows between the count and the read, every
 * row is returned by ntfsmac_mw_list() and by ntfsmac_reconcile_list_mounts(): a small growth fits
 * the headroom; a growth past it fills the buffer, which is read again with a larger one. A read
 * that always fails is E_IO and a table over the bound E_RANGE, for both. Before T-M7-43 the
 * reconcile lister sized its buffer from the count and lost the rows added in between.
 */
static void test_shared_reader(void)
{
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_mw_mount *m = NULL;
	ntfsmac_live_mount *lm = NULL;
	struct statfs *fs = NULL;
	size_t n = 0;
	int got = -1;

	ntfsmac_mounts_set_getfsstat(fake_getfsstat);
	fk_reset(3, 2); /* 3 counted, 5 read */
	check_all_rows(5);
	CHECK(fk_counts == 1 && fk_reads == 1);
	fk_reset(3, 40); /* past the headroom (3 + 0 + 16): the full buffer is read again */
	check_all_rows(43);
	CHECK(fk_counts == 2 && fk_reads == 2);
	fk_reset(0, 0); /* an empty table */
	CHECK_EQ_INT(ntfsmac_mounts_read(&fs, &got), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(got, 0);
	free(fs);
	check_all_rows(0);

	ntfsmac_mounts_set_getfsstat(fail_getfsstat);
	CHECK_EQ_INT(ntfsmac_mw_list(&m, &n), NTFSMAC_DMN_E_IO);
	CHECK(m == NULL && n == 0);
	CHECK_EQ_INT(ntfsmac_reconcile_list_mounts(&lm, &n), NTFSMAC_DMN_E_IO);
	CHECK(lm == NULL && n == 0);
	ntfsmac_mounts_set_getfsstat(huge_getfsstat);
	CHECK_EQ_INT(ntfsmac_mw_list(&m, &n), NTFSMAC_DMN_E_RANGE);
	CHECK_EQ_INT(ntfsmac_reconcile_list_mounts(&lm, &n), NTFSMAC_DMN_E_RANGE);
	CHECK_EQ_INT(ntfsmac_mounts_read(NULL, &got), NTFSMAC_DMN_E_INVAL);
	ntfsmac_mounts_set_getfsstat(NULL);
	/* the real table again */
	CHECK_EQ_INT(ntfsmac_mw_list(&m, &n), NTFSMAC_DMN_OK);
	free(m);
#elif !defined(__APPLE__)
	struct statfs *fs = NULL;
	int got = -1;

	CHECK_EQ_INT(ntfsmac_mounts_read(&fs, &got), NTFSMAC_DMN_E_NOTIMPL);
	CHECK(fs == NULL && got == 0);
#else
	fprintf(stderr, "U-DMN-MW-20: NOTE: no test seams in this build; skipped\n");
#endif
}

#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
/* A table with one mount of each macFUSE type name, a mount of another type, and two at one path. */
static const struct {
	const char *path, *type;
	uint32_t flags;
} lk_rows[] = {
	{"/", "apfs", MNT_RDONLY},       {"/Volumes/L1", "macfuse", 0},
	{"/Volumes/L2", "osxfuse", MNT_RDONLY}, {"/Volumes/L3", "fusefs", 0},
	{"/Volumes/L4", "apfs", 0},      {"/Volumes/L", "macfuse", 0}, /* L1 to L5 start with its path */
	{"/Volumes/L5", "apfs", 0},      {"/Volumes/L5", "macfuse", 0},
};
#define LK_ROWS ((int)(sizeof lk_rows / sizeof lk_rows[0]))

static int lookup_getfsstat(struct statfs *buf, int bufsize, int flags)
{
	int i, cap = bufsize / (int)sizeof *buf;

	CHECK_EQ_INT(flags, MNT_NOWAIT);
	if (buf == NULL)
		return LK_ROWS;
	for (i = 0; i < LK_ROWS && i < cap; i++) {
		memset(&buf[i], 0, sizeof buf[i]);
		snprintf(buf[i].f_mntonname, sizeof buf[i].f_mntonname, "%s", lk_rows[i].path);
		snprintf(buf[i].f_fstypename, sizeof buf[i].f_fstypename, "%s", lk_rows[i].type);
		buf[i].f_flags = lk_rows[i].flags;
		buf[i].f_owner = UID_A + (uid_t)i;
		buf[i].f_fsid.val[0] = 2000 + i;
	}
	return i;
}
#endif

/*
 * U-DMN-MW-23 (T-M7-97): the lookup of the mount wait (spawn.c, the default of
 * ntfsmac_spawn_config.mount_lookup) takes its rows from the one reader. Behind the fake getfsstat
 * it finds a mount of each macFUSE type name and gives the row's own fields; it counts every row at
 * the path, also those it has no room for; and a table that cannot be read, or is too large, is an
 * error with no rows, which starts no worker.
 */
static void test_lookup_reader(void)
{
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_spawn_config c;
	ntfsmac_mount_row r[2];
	size_t n = 99;
	int i;

	ntfsmac_spawn_config_default(&c);
	ntfsmac_mounts_set_getfsstat(lookup_getfsstat);
	for (i = 1; i <= 4; i++) {
		memset(r, 0, sizeof r);
		CHECK_EQ_INT(c.mount_lookup(lk_rows[i].path, r, 2, &n), NTFSMAC_DMN_OK);
		CHECK_EQ_INT((int)n, 1);
		CHECK(r[0].fuse == (i != 4) && r[0].read_only == (i == 2));
		CHECK(r[0].owner == UID_A + (uid_t)i && r[0].id == 2000u + (uint64_t)i);
	}
	CHECK_EQ_INT(c.mount_lookup("/Volumes/L5", r, 2, &n), NTFSMAC_DMN_OK);
	CHECK(n == 2 && !r[0].fuse && r[1].fuse && r[0].id == 2006 && r[1].id == 2007);
	memset(r, 0, sizeof r);
	CHECK_EQ_INT(c.mount_lookup("/Volumes/L5", r, 1, &n), NTFSMAC_DMN_OK);
	CHECK(n == 2 && r[0].id == 2006 && r[1].id == 0);
	CHECK_EQ_INT(c.mount_lookup("/Volumes/none", r, 2, &n), NTFSMAC_DMN_OK);
	CHECK_EQ_INT((int)n, 0);

	/* the last row of a table that grew past the headroom of the first buffer */
	ntfsmac_mounts_set_getfsstat(fake_getfsstat);
	fk_reset(3, 40);
	CHECK_EQ_INT(c.mount_lookup("/Volumes/R42", r, 2, &n), NTFSMAC_DMN_OK);
	CHECK(n == 1 && r[0].fuse && r[0].id == 1042);

	n = 99;
	ntfsmac_mounts_set_getfsstat(fail_getfsstat);
	CHECK_EQ_INT(c.mount_lookup("/", r, 2, &n), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT((int)n, 0);
	n = 99;
	ntfsmac_mounts_set_getfsstat(huge_getfsstat);
	CHECK_EQ_INT(c.mount_lookup("/", r, 2, &n), NTFSMAC_DMN_E_RANGE);
	CHECK_EQ_INT((int)n, 0);

	ntfsmac_mounts_set_getfsstat(NULL);
	CHECK_EQ_INT(c.mount_lookup("/", r, 2, &n), NTFSMAC_DMN_OK); /* the real table */
	CHECK(n >= 1 && !r[0].fuse);
#else
	fprintf(stderr, "U-DMN-MW-23: NOTE: no test seams or not macOS; skipped\n");
#endif
}

/*
 * U-DMN-STOP-03 (T-M7-62, M7-F02): the last look before a worker's spawn (ntfsmac_mw_spawn_gate).
 * Once the daemon is stopping the answer is STOPPING whatever the mount point holds, and the look at
 * the mount point is not made (it may mark the workers of other volumes); otherwise the look's
 * answer is the gate's, unchanged, except that a stop that begins during a look that found the path
 * free (NONE) is STOPPING too (the stop is read again after the look). A missing reader or look is
 * SPAWN (an internal fault, no spawn). Before the fix the first spawn read only the look, so an attach
 * whose session began before SIGTERM still started its worker.
 */
static int g_gate_calls;
static ntfsmac_vol_reason g_gate_answer;
static bool g_gate_stop;        /* the stop flag */
static bool g_gate_stop_in_look; /* the look sets the stop flag (SIGTERM during the look) */

static bool gate_stopping(void *ctx)
{
	(void)ctx;
	return g_gate_stop;
}

static ntfsmac_vol_reason gate_check(void *ctx)
{
	(void)ctx;
	g_gate_calls++;
	if (g_gate_stop_in_look)
		g_gate_stop = true;
	return g_gate_answer;
}

static void test_spawn_gate(void)
{
	static const ntfsmac_vol_reason answers[] = {
		NTFSMAC_VREASON_NONE, NTFSMAC_VREASON_SPAWN, NTFSMAC_VREASON_STRAY_MOUNT, NTFSMAC_VREASON_MOUNT_POINT,
	};
	size_t i;

	for (i = 0; i < sizeof answers / sizeof answers[0]; i++) {
		g_gate_answer = answers[i];
		g_gate_stop_in_look = false;
		g_gate_stop = true;
		g_gate_calls = 0;
		CHECK_EQ_INT(ntfsmac_mw_spawn_gate(gate_stopping, gate_check, NULL), NTFSMAC_VREASON_STOPPING);
		CHECK_EQ_INT(g_gate_calls, 0);
		g_gate_stop = false;
		CHECK_EQ_INT(ntfsmac_mw_spawn_gate(gate_stopping, gate_check, NULL), answers[i]);
		CHECK_EQ_INT(g_gate_calls, 1);
		/* the stop begins during the look: a free path becomes STOPPING, a refusal stays */
		g_gate_stop = false;
		g_gate_stop_in_look = true;
		g_gate_calls = 0;
		CHECK_EQ_INT(ntfsmac_mw_spawn_gate(gate_stopping, gate_check, NULL),
			     answers[i] == NTFSMAC_VREASON_NONE ? NTFSMAC_VREASON_STOPPING : answers[i]);
		CHECK_EQ_INT(g_gate_calls, 1);
	}
	g_gate_stop_in_look = false;
	/* no look to make, or no way to read the stop, is no spawn (fail closed) */
	g_gate_stop = false;
	CHECK_EQ_INT(ntfsmac_mw_spawn_gate(gate_stopping, NULL, NULL), NTFSMAC_VREASON_SPAWN);
	g_gate_stop = true;
	CHECK_EQ_INT(ntfsmac_mw_spawn_gate(gate_stopping, NULL, NULL), NTFSMAC_VREASON_SPAWN);
	g_gate_calls = 0;
	CHECK_EQ_INT(ntfsmac_mw_spawn_gate(NULL, gate_check, NULL), NTFSMAC_VREASON_SPAWN);
	CHECK_EQ_INT(g_gate_calls, 0);
}

/*
 * U-DMN-MW-25 (T-M7-92): when the watcher needs its timer. Each input alone keeps it on, so every one of the 16
 * rows but the first is true: a rule that forgot one input would fail in the row that has only that one.
 */
static void test_timer_needed(void)
{
	unsigned row;

	for (row = 0; row < 16; row++) {
		ntfsmac_mw_timer_in in = {
			.live = (row & 1u) != 0,
			.kept = (row & 2u) != 0,
			.unreaped = (row & 4u) != 0,
			.recheck = (row & 8u) != 0,
		};

		if (ntfsmac_mw_timer_needed(&in) != (row != 0)) {
			fprintf(stderr, "U-DMN-MW-25: row %u\n", row);
			CHECK_EQ_INT(ntfsmac_mw_timer_needed(&in), row != 0);
		}
	}
	/* nothing known about the state: the safety net stays */
	CHECK(ntfsmac_mw_timer_needed(NULL));
}

static void rec(ntfsmac_journal_entry *e, const char *label, uid_t owner, uint64_t fsid)
{
	memset(e, 0, sizeof *e);
	snprintf(e->label, sizeof e->label, "%s", label);
	e->marker = NTFSMAC_JOURNAL_MARKER_SET;
	e->has_mount = true;
	e->mount_owner = owner;
	e->mount_fsid = fsid;
	snprintf(e->mount_from, sizeof e->mount_from, "ntfs-3g@macfuse0");
}

static void mnt_from(ntfsmac_mw_mount *m, const char *path, uid_t owner, uint64_t id)
{
	mnt(m, path, owner, true, id);
	snprintf(m->from, sizeof m->from, "ntfs-3g@macfuse0");
}

/*
 * U-DMN-MW-28 (T-M7-145): the mount of an earlier session that comes back after a restart of the daemon. The
 * session of disk A has a journal entry with its mount (f_fsid 10); disk B (11) is mounted by this daemon.
 * Without the list, A's mount is stray and B's worker is stopped (the control below). With it, only the mount
 * that matches the whole record is left out.
 */
static void test_returned_mount(void)
{
	ntfsmac_journal_entry e[2];
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_worker w[2];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	bool stray[3], kill_w[2];
	size_t n, n_e = 2, k;

	rec(&e[0], "C", UID_A, 30);
	rec(&e[1], "A", UID_A, 10);
	wrk_id(&w[0], UID_A, "/Volumes/B", true, 11);

	/* control: the table judged as it is */
	mnt_from(&m[0], "/Volumes/A", UID_A, 10);
	mnt_from(&m[1], "/Volumes/B", UID_A, 11);
	memset(&s, 0, sizeof s);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, 2, w, 1, -1, 0, stray, kill_w, &o));
	CHECK(o.nstray == 1 && kill_w[0]);

	/* not stray, B goes on, and an attach does not take the row as known */
	n = ntfsmac_mw_drop_returned(m, 2, w, 1, e, &n_e, false);
	CHECK_EQ_INT((int)n, 1);
	CHECK_EQ_INT((int)n_e, 2);
	CHECK(strcmp(m[0].path, "/Volumes/B") == 0);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, (long)UID_A, 0, stray, kill_w, &o));
	CHECK(o.nstray == 0 && !kill_w[0]);
	CHECK_EQ_INT((int)s.nbase, 0);

	/* each part of the record counts: another f_fsid, owner, source or name is judged as before */
	for (k = 0; k < 5; k++) {
		mnt_from(&m[0], k == 3 ? "/Volumes/X" : k == 4 ? "/Users/u/A" : "/Volumes/A", k == 1 ? UID_B : UID_A,
			 k == 0 ? 12 : 10);
		if (k == 2)
			snprintf(m[0].from, sizeof m[0].from, "ntfs-3g@macfuse1");
		mnt_from(&m[1], "/Volumes/B", UID_A, 11);
		n = ntfsmac_mw_drop_returned(m, 2, w, 1, e, &n_e, false);
		if (n != 2)
			fprintf(stderr, "U-DMN-MW-28: part %zu\n", k);
		CHECK_EQ_INT((int)n, 2);
		CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, -1, 0, stray, kill_w, &o));
		CHECK(k == 1 || (o.nstray == 1 && kill_w[0])); /* k 1: a mount of another user stops nobody */
	}

	/* it comes back at the path that B has by now: B goes on. B's own row is judged as B's */
	wrk_id(&w[0], UID_A, "/Volumes/A", true, 11);
	mnt_from(&m[0], "/Volumes/A", UID_A, 11);
	mnt_from(&m[1], "/Volumes/A", UID_A, 10);
	n = ntfsmac_mw_drop_returned(m, 2, w, 1, e, &n_e, false);
	CHECK_EQ_INT((int)n, 1);
	CHECK(m[0].id == 11);

	/* the numbers are used again: a mount that this daemon recorded is its own, whatever an old entry says */
	wrk_id(&w[1], UID_A, "/Volumes/A", false, 10);
	mnt_from(&m[0], "/Volumes/A", UID_A, 10);
	n = ntfsmac_mw_drop_returned(m, 1, w, 2, e, &n_e, false);
	CHECK_EQ_INT((int)n, 1);

	/* after the later look the list keeps the entry whose mount is still there, and nothing once it is gone */
	mnt_from(&m[0], "/Volumes/A", UID_A, 10);
	n = ntfsmac_mw_drop_returned(m, 1, w, 1, e, &n_e, true);
	CHECK_EQ_INT((int)n, 0);
	CHECK_EQ_INT((int)n_e, 1);
	CHECK(strcmp(e[0].label, "A") == 0);
	mnt_from(&m[0], "/Volumes/A", UID_A, 12);
	n = ntfsmac_mw_drop_returned(m, 1, w, 1, e, &n_e, true);
	CHECK_EQ_INT((int)n, 1);
	CHECK_EQ_INT((int)n_e, 0);
}

/*
 * U-DMN-MW-29 (T-M7-145): may the mount of an earlier session be unmounted by force? The unmount goes by path. With
 * another mount at the path, of any type and in any order, it could take that one: a disk image of the user would
 * lose data.
 */
static void test_old_unmount_ok(void)
{
	static const char a[] = "/Volumes/A";
	ntfsmac_mw_mount m[3];
	ntfsmac_mw_old_um r;
	size_t k;

	mnt(&m[0], "/", 0, false, 1);
	mnt(&m[1], a, UID_A, true, 10);
	mnt(&m[2], "/Volumes/AA", UID_A, false, 11); /* another path */
	CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_OK, m, 3, a, UID_A, 10, false), NTFSMAC_MW_OLD_UNMOUNT);
	CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_OK, m, 3, a, UID_A, 10, true), NTFSMAC_MW_OLD_VOLUME);
	/* another mount over it or below it: a FUSE one, an APFS disk image of the user, one of root */
	for (k = 0; k < 6; k++) {
		mnt(&m[1 + k % 2], a, UID_A, true, 10);
		mnt(&m[2 - k % 2], a, k / 2 == 2 ? 0 : UID_A, k / 2 == 0, 11);
		CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_OK, m, 3, a, UID_A, 10, false),
			     NTFSMAC_MW_OLD_NOT_ALONE);
	}
	/* it is not there: whatever is at the path is not ours */
	for (k = 0; k < 4; k++) {
		mnt(&m[1], k == 0 ? "/Volumes/B" : a, k == 1 ? UID_B : UID_A, k != 2, k == 3 ? 12 : 10);
		CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_OK, m, 2, a, UID_A, 10, false),
			     NTFSMAC_MW_OLD_GONE);
	}
	/* a table that was not read allows nothing, and the log must not name another reason */
	mnt(&m[1], a, UID_A, true, 10);
	CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_FAILED, NULL, 0, a, UID_A, 10, false),
		     NTFSMAC_MW_OLD_UNREADABLE);
	CHECK_EQ_INT(ntfsmac_mw_old_unmount_ok(NTFSMAC_MW_READ_TOO_BIG, m, 2, a, UID_A, 10, false),
		     NTFSMAC_MW_OLD_UNREADABLE);
	CHECK(strstr(ntfsmac_mw_old_um_text(NTFSMAC_MW_OLD_UNREADABLE), "cannot be read") != NULL);
	for (r = NTFSMAC_MW_OLD_UNMOUNT; r < NTFSMAC_MW_OLD_UNREADABLE; r++)
		CHECK(strstr(ntfsmac_mw_old_um_text(r), "cannot be read") == NULL);
}

/* The two rows at the check of the mount table, with disk B mounted by this daemon: is B's worker stopped? */
static bool back_check(const ntfsmac_mw_back *b, uint64_t now, bool listed, ntfsmac_journal_entry *e, size_t *n_e)
{
	ntfsmac_mw_mount m[2];
	ntfsmac_mw_worker w[1];
	ntfsmac_mw_watch s;
	ntfsmac_mw_step_out o;
	bool stray[2], kill_w[1];
	size_t n = 0;

	wrk_id(&w[0], UID_A, "/Volumes/B", true, 11);
	mnt_from(&m[n++], "/Volumes/B", UID_A, 11);
	if (listed)
		mnt_from(&m[n++], "/Volumes/A", UID_A, 10);
	n = ntfsmac_mw_drop_returned(m, n, w, 1, e, n_e, ntfsmac_mw_back_prune(b, now));
	memset(&s, 0, sizeof s);
	CHECK(ntfsmac_mw_step(&s, NTFSMAC_MW_READ_OK, m, n, w, 1, -1, now, stray, kill_w, &o));
	return kill_w[0];
}

/*
 * U-DMN-MW-30 (T-M7-145): how long the entry of an earlier session is kept. The unmount of a look times out, the
 * mount leaves the table, the watcher looks, and the mount is back: B's worker goes on, and another look follows,
 * which removes the mount. With an unmount that never ends well the looks and the time have a limit.
 */
static void test_back_kept(void)
{
	const uint64_t s90 = (uint64_t)NTFSMAC_MW_BACK_S * 1000u;
	ntfsmac_journal_entry e[1];
	ntfsmac_mw_back b;
	uint64_t t = 1000;
	size_t n_e = 1;
	unsigned k;

	/* nothing came back: one look, and the list is empty after it */
	rec(&e[0], "A", UID_A, 10);
	memset(&b, 0, sizeof b);
	CHECK(!back_check(&b, t, false, e, &n_e) && n_e == 1); /* before the look every entry is kept */
	CHECK(!ntfsmac_mw_back_look_done(&b, t));
	CHECK(!back_check(&b, t, false, e, &n_e) && n_e == 0);
	CHECK(back_check(&b, t, true, e, &n_e)); /* the limit: unknown from then on, so stray */

	/* the look finds it, and its unmount times out: the mount goes out of the table and comes back */
	rec(&e[0], "A", UID_A, 10);
	n_e = 1;
	memset(&b, 0, sizeof b);
	ntfsmac_mw_back_open(&b, t);
	CHECK(ntfsmac_mw_back_look_done(&b, t)); /* another look */
	CHECK(!back_check(&b, t + 2000, false, e, &n_e) && n_e == 1);
	CHECK(!back_check(&b, t + 60000, true, e, &n_e) && n_e == 1);
	/* the next look removes it: done */
	t += s90;
	CHECK(!ntfsmac_mw_back_look_done(&b, t));
	CHECK(!back_check(&b, t, false, e, &n_e) && n_e == 0);

	/* no unmount ends well: three looks, then kept for the time in which it can still come back, and no longer */
	rec(&e[0], "A", UID_A, 10);
	n_e = 1;
	memset(&b, 0, sizeof b);
	for (k = 1; k <= NTFSMAC_MW_BACK_LOOKS; k++) {
		t += s90;
		ntfsmac_mw_back_open(&b, t);
		CHECK_EQ_INT(ntfsmac_mw_back_look_done(&b, t), k < NTFSMAC_MW_BACK_LOOKS);
	}
	CHECK_EQ_INT((int)k - 1, 3);
	CHECK(!back_check(&b, t + s90 - 1, false, e, &n_e) && n_e == 1);
	CHECK(!back_check(&b, t + s90 + 5000, true, e, &n_e) && n_e == 1); /* there: kept as long as it is */
	CHECK(!back_check(&b, t + s90 + 7000, false, e, &n_e) && n_e == 0);
}

/*
 * U-DMN-MW-31 (T-M7-145): what is at the mount point of a volume that attaches. A mount of an earlier session that
 * came back there fails the attach like every other row, but it does not stop the other workers of the user.
 */
static void test_foreign_stops(void)
{
	ntfsmac_journal_entry e[2];
	ntfsmac_mw_mount row;

	rec(&e[0], "C", UID_A, 30);
	rec(&e[1], "A", UID_A, 10);
	mnt_from(&row, "/Volumes/A", UID_A, 10);
	CHECK(!ntfsmac_mw_foreign_stops(&row, e, 2));
	CHECK(ntfsmac_mw_foreign_stops(&row, e, 1)); /* not its entry */
	CHECK(ntfsmac_mw_foreign_stops(&row, NULL, 0));
	row.id = 12;
	CHECK(ntfsmac_mw_foreign_stops(&row, e, 2));
	row.fuse = false;
	CHECK(!ntfsmac_mw_foreign_stops(&row, e, 2));
	CHECK_EQ_INT(ntfsmac_mw_prespawn_reason(1, 0), NTFSMAC_VREASON_MOUNT_POINT);
}

static unsigned g_tracked_calls;

static void tracked_fn(void)
{
	g_tracked_calls++;
}

/*
 * U-DMN-MW-26 (T-M7-92): a child that joins the list of unreaped children wakes the watcher, whose timer may be
 * off. The child ends by itself here, so nothing is signalled.
 */
static void test_unreaped_wakes(void)
{
	pid_t pid;
	int i;

	ntfsmac_mw_on_unreaped(tracked_fn);
	g_tracked_calls = 0;
	pid = fork();
	if (pid == 0)
		_exit(0);
	CHECK(pid > 1);
	if (pid <= 1) {
		ntfsmac_mw_on_unreaped(NULL);
		return;
	}
	CHECK(ntfsmac_mw_track_unreaped(pid));
	CHECK_EQ_INT(g_tracked_calls, 1);
	for (i = 0; i < 500 && ntfsmac_mw_pending_has(pid); i++) {
		struct timespec ts = { 0, 10000000L };

		(void)ntfsmac_mw_reap_pending();
		nanosleep(&ts, NULL);
	}
	CHECK(!ntfsmac_mw_pending_has(pid));
	CHECK_EQ_INT(g_tracked_calls, 1); /* a child that leaves the list wakes nobody */
	ntfsmac_mw_on_unreaped(NULL);
}

int main(void)
{
	test_basic();
	test_owner_and_type();
	test_no_live_worker();
	test_baseline();
	test_order();
	test_unmount_calls();
	test_unmount_same_status();
	test_dead_worker_path();
	test_kill_scope();
	test_path_exact();
	test_misc();
	test_child_fds_and_reap();
	CHECK(g_kill_sent > 0 && g_kill_refused == 0);
	test_big_table();
	test_filter();
	test_failed_reads();
	test_too_many_relevant();
	test_step_stray();
	test_self_found();
	test_too_big();
	test_stray_row();
	test_identity();
	test_kept_mount();
	test_spawn_decisions();
	test_stray_action();
	test_stray_failed_start();
	test_stray_unmount_ok();
	test_stray_second_mount();
	test_spawn_gate();
	test_shared_reader();
	test_lookup_reader();
	test_timer_needed();
	test_unreaped_wakes();
	test_returned_mount();
	test_old_unmount_ok();
	test_back_kept();
	test_foreign_stops();
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
