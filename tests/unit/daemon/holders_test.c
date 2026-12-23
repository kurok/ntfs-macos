/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-HOLD-01: the search for the processes that hold a volume (ntfsmac_unmount_holders() in
 * src/daemon/unmount.c) with real processes. A temporary directory stands for the volume: the
 * search only compares paths, so no mount and no root are needed. Each case starts a child that
 * holds the directory in one way only, and the child's pid must be in the result, or must not be.
 * U-DMN-HOLD-02 (T-M7-80): a process with more memory regions than the old limit of 4096 before its mapped
 * file. U-DMN-HOLD-03 (T-M7-80): a kernel that does not know the value that returns only the regions with a file.
 * U-DMN-HOLD-04 (T-M7-80): a slow search is logged with its time.
 * U-DMN-HOLD-05 (T-M7-140): a look at a process that fails is not "does not hold the volume". U-DMN-HOLD-06
 * (T-M7-140): the same for the list of the processes. U-DMN-HOLD-07 to -09 (T-M7-149): a search without an answer.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#if !defined(__APPLE__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1
#endif

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <time.h>
#endif

#include "check.h"
#include "internal.h"
#include "kill_guard.h"
#include "ntfsmac/log.h"
#include "proc_hook.h"
#include "unmount_impl.h"
#include "unreaped.h"

static char g_dir[PATH_MAX];  /* the "volume" */
static char g_near[PATH_MAX]; /* a directory beside it whose name starts with the same letters */

#if defined(__APPLE__)

#define FILE_BYTES 16384

/* A child that made its hold and now waits. It ends when it is killed, or when this test ends. */
typedef struct kid {
	pid_t pid;
	int hold; /* the write end of the pipe the child waits on */
} kid;

/* Start a child that runs `hold(dir)` and then waits. False: it could not make its hold. */
static bool kid_start(kid *k, int (*hold)(const char *dir), const char *dir)
{
	int ready[2], stay[2];
	char c = 'n';
	ssize_t r;

	if (pipe(ready) != 0)
		return false;
	if (pipe(stay) != 0) {
		close(ready[0]);
		close(ready[1]);
		return false;
	}
	k->pid = fork();
	if (k->pid == 0) {
		close(ready[0]);
		close(stay[1]);
		c = hold(dir) == 0 ? 'y' : 'n';
		if (write(ready[1], &c, 1) != 1)
			_exit(1);
		do {
			r = read(stay[0], &c, 1);
		} while (r < 0 && errno == EINTR);
		_exit(0);
	}
	close(ready[1]);
	close(stay[0]);
	k->hold = stay[1];
	do {
		r = k->pid > 0 ? read(ready[0], &c, 1) : 0;
	} while (r < 0 && errno == EINTR);
	close(ready[0]);
	return r == 1 && c == 'y';
}

static void kid_stop(kid *k)
{
	if (k->pid > 0) {
		(void)test_kill(k->pid, SIGKILL);
		while (waitpid(k->pid, NULL, 0) < 0 && errno == EINTR)
			;
	}
	close(k->hold);
}

static int open_data(const char *dir)
{
	char p[PATH_MAX];

	if (snprintf(p, sizeof p, "%s/data", dir) >= (int)sizeof p)
		return -1;
	return open(p, O_RDONLY | O_CLOEXEC);
}

static int hold_nothing(const char *dir)
{
	(void)dir;
	return 0;
}

static int hold_cwd(const char *dir)
{
	return chdir(dir);
}

static int hold_open(const char *dir)
{
	return open_data(dir) >= 0 ? 0 : -1; /* stays open until the child ends */
}

/* Only the mapping stays: the descriptor is closed. */
static int hold_map(const char *dir)
{
	int fd = open_data(dir);
	void *m;

	if (fd < 0)
		return -1;
	m = mmap(NULL, FILE_BYTES, PROT_READ, MAP_SHARED, fd, 0);
	close(fd);
	return m != MAP_FAILED ? 0 : -1;
}

static int hold_all(const char *dir)
{
	return hold_cwd(dir) == 0 && hold_open(dir) == 0 && hold_map(dir) == 0 ? 0 : -1;
}

#define FAR_REGIONS 5000

/*
 * Only a mapped file, after FAR_REGIONS regions without a file: anonymous pages with two kinds of access
 * in turn, which the kernel cannot join. Fails when the kernel shows fewer regions than that before the file.
 */
static int hold_map_far(const char *dir)
{
	size_t page = (size_t)getpagesize(), i, n = 0;
	int fd = open_data(dir);
	char *m = mmap(NULL, FAR_REGIONS * page + FILE_BYTES, PROT_READ, MAP_ANON | MAP_PRIVATE, -1, 0);
	uint64_t addr;
	void *f;

	if (fd < 0 || m == MAP_FAILED)
		return -1;
	for (i = 0; i < FAR_REGIONS; i += 2) {
		if (mprotect(m + i * page, page, PROT_READ | PROT_WRITE) != 0)
			return -1;
	}
	f = mmap(m + FAR_REGIONS * page, FILE_BYTES, PROT_READ, MAP_SHARED | MAP_FIXED, fd, 0);
	close(fd);
	if (f == MAP_FAILED)
		return -1;
	for (addr = (uint64_t)(uintptr_t)m; addr < (uint64_t)(uintptr_t)f; n++) {
		struct proc_regioninfo ri;

		if (proc_pidinfo(getpid(), PROC_PIDREGIONINFO, addr, &ri, sizeof ri) != (int)sizeof ri ||
		    ri.pri_size == 0)
			return -1;
		addr = ri.pri_address + ri.pri_size;
	}
	return n >= FAR_REGIONS ? 0 : -1;
}

/* Is `pid` in the result of a search for `path`? */
static bool found(const char *path, pid_t pid)
{
	pid_t pids[64];
	size_t n = ntfsmac_unmount_holders(path, pids, sizeof pids / sizeof pids[0], NULL);
	size_t i;

	for (i = 0; i < n; i++) {
		if (pids[i] == pid)
			return true;
	}
	return false;
}

static void test_holders(void)
{
	static const struct {
		const char *what;
		int (*hold)(const char *dir);
		bool near; /* the hold is in the directory beside the "volume" */
		bool want;
	} t[] = {
		{ "working directory", hold_cwd, false, true },
		{ "open file", hold_open, false, true },
		{ "mapped file, descriptor closed", hold_map, false, true },
		{ "all three beside it, same first letters", hold_all, true, false },
		{ "nothing", hold_nothing, false, false },
	};
	size_t i;

	kid k;

	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		bool ok = kid_start(&k, t[i].hold, t[i].near ? g_near : g_dir);

		if (!ok || found(g_dir, k.pid) != t[i].want) {
			fprintf(stderr, "FAIL U-DMN-HOLD-01: %s: %s\n", t[i].what,
				!ok ? "the child could not start" : t[i].want ? "not found" : "found");
			g_failures++;
		}
		kid_stop(&k);
	}
}

/* U-DMN-HOLD-02: the mapped file is found after 5000 regions without a file. */
static void test_many_regions(void)
{
	kid k;

	CHECK(kid_start(&k, hold_map_far, g_dir));
	CHECK(found(g_dir, k.pid));
	kid_stop(&k);
}

#if defined(NTFSMAC_TEST_SEAMS)

#define ALL_REGIONS PROC_PIDREGIONPATHINFO /* the value of the SDK */
#define FILE_REGIONS 22                    /* PROC_PIDREGIONPATHINFO2 */

static int fk_errno;          /* what a call with FILE_REGIONS fails with; 0: it goes to the kernel */
static pid_t fk_only;         /* the only other process that the search can read, so that it is short */
/* The search runs in a child of the test (T-M7-149): what a stand-in counts is in memory that both have. */
static struct counts {
	volatile unsigned self;       /* calls with FILE_REGIONS for this process: the tests of the value */
	volatile unsigned files, all; /* calls for `fk_only` with each value */
	volatile unsigned mute;       /* searches that a mute stand-in has stopped */
	volatile unsigned in_daemon;  /* ... that were not in a child */
} *g_n;
static pid_t g_test_pid;
static unsigned fk_slow_ms;   /* how long the next call takes; then 0 again */

static int fake_pidinfo(int pid, int flavor, uint64_t arg, void *buf, int size)
{
	if (fk_slow_ms != 0) {
		struct timespec ts = { (time_t)(fk_slow_ms / 1000u), (long)(fk_slow_ms % 1000u) * 1000000L };

		fk_slow_ms = 0;
		while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
			;
	}
	if (flavor == FILE_REGIONS && pid == getpid())
		g_n->self++;
	else if (flavor == FILE_REGIONS && pid == fk_only)
		g_n->files++;
	else if (flavor == ALL_REGIONS && pid == fk_only)
		g_n->all++;
	if (pid != getpid() && pid != fk_only) {
		errno = EPERM;
		return 0;
	}
	if (flavor == FILE_REGIONS && fk_errno != 0) {
		errno = fk_errno;
		return 0;
	}
	return proc_pidinfo(pid, flavor, arg, buf, size);
}

static void fk_reset(int err)
{
	fk_errno = err;
	g_n->self = g_n->files = g_n->all = 0;
	ntfsmac_unmount_set_pidinfo(fake_pidinfo);
}

/*
 * U-DMN-HOLD-03: the value for "only regions with a file" is tested once, on this process. A kernel that
 * does not know it (EINVAL) gets the value of the SDK for good, and the holders are found all the same,
 * also after more than 4096 regions. Another error says nothing about the value: it is tested again.
 */
static void test_unknown_value(void)
{
	kid k;

	CHECK(kid_start(&k, hold_map_far, g_dir));
	fk_only = k.pid;

	fk_reset(0); /* the kernel of this host */
	CHECK(found(g_dir, k.pid) && found(g_dir, k.pid));
	CHECK_EQ_INT(g_n->self, 1);
	CHECK(g_n->files > 0 && g_n->all == 0);

	fk_reset(EINVAL); /* a kernel without the value */
	CHECK(found(g_dir, k.pid) && found(g_dir, k.pid));
	CHECK_EQ_INT(g_n->self, 1);
	CHECK(g_n->files == 0 && g_n->all > FAR_REGIONS);

	fk_reset(ENOMEM); /* no answer about the value */
	CHECK(found(g_dir, k.pid));
	CHECK(g_n->self == 1 && g_n->files == 0 && g_n->all > FAR_REGIONS);
	fk_errno = 0;
	g_n->all = 0;
	CHECK(found(g_dir, k.pid));
	CHECK(g_n->self == 2 && g_n->files > 0 && g_n->all == 0);

	ntfsmac_unmount_set_pidinfo(NULL);
	kid_stop(&k);
}

static unsigned g_lines; /* log lines about the time of a search */
static char g_line[512];

static void log_sink(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)level;
	(void)ctx;
	if (strstr(msg, "the search for the processes that hold") != NULL && strstr(msg, " took ") != NULL) {
		g_lines++;
		snprintf(g_line, sizeof g_line, "%s", msg);
	}
}

/* U-DMN-HOLD-04: a search of more than 1 s leaves one log line with the path and its time; a short one none. */
static void test_slow_search(void)
{
	pid_t one[1];
	const char *took;
	long ms = 0;

	ntfsmac_log_set_sink(log_sink, NULL);
	fk_only = 0; /* no other process can be read: the search is short */
	fk_reset(0);
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, one, 1, NULL), 0);
	CHECK_EQ_INT(g_lines, 0);
	fk_slow_ms = NTFSMAC_UNMOUNT_SEARCH_LOG_MS + 100u;
	fk_reset(0);
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, one, 1, NULL), 0);
	CHECK_EQ_INT(g_lines, 1);
	CHECK(strstr(g_line, g_dir) != NULL);
	took = strstr(g_line, " took ");
	if (took != NULL)
		ms = strtol(took + strlen(" took "), NULL, 10);
	CHECK(ms >= (long)NTFSMAC_UNMOUNT_SEARCH_LOG_MS + 100);
	ntfsmac_unmount_set_pidinfo(NULL);
	ntfsmac_log_set_sink(NULL, NULL);
}

/* ---- U-DMN-HOLD-05 and -06: looks that fail ---- */

/* The questions of the search about one process, in their order. */
typedef enum ask {
	ASK_NONE = 0,
	ASK_DIRS,   /* working directory and root */
	ASK_NFILES, /* how long is the list of the open files */
	ASK_FILES,  /* that list */
	ASK_FULL,   /* the same, but it answers with a full buffer: the list may have been cut */
	ASK_FILE,   /* one open file */
	ASK_MAPS,   /* the first region with a file */
	ASK_MAPS_2, /* the second one: the walk has started */
	ASK_ENDLESS /* there is always one more region, without the file */
} ask;

static ask ls_ask;       /* the question about `ls_other` that fails */
static int ls_errno;     /* ... with this error */
static pid_t ls_indexer; /* a process that holds the volume and counts as an indexer */
static pid_t ls_other;   /* the other process of a case */
static unsigned ls_maps; /* questions about the regions of `ls_other` */
static unsigned ls_queued;
static size_t ls_unknown;
static unsigned ls_lines; /* log lines about looks that failed */
static char ls_line[512];

/* proc_pidinfo() on a system that has only the two processes and this one; the others have just ended. */
static int looks_pidinfo(int pid, int flavor, uint64_t arg, void *buf, int size)
{
	ask q = ASK_NONE;

	if (pid != getpid() && pid != ls_indexer && pid != ls_other) {
		errno = ESRCH;
		return 0;
	}
	if (pid == ls_other) {
		if (flavor == PROC_PIDVNODEPATHINFO)
			q = ASK_DIRS;
		else if (flavor == PROC_PIDLISTFDS)
			q = buf == NULL ? ASK_NFILES : ls_ask == ASK_FULL ? ASK_FULL : ASK_FILES;
		else if (flavor == FILE_REGIONS || flavor == ALL_REGIONS)
			q = ls_maps++ == 0 ? ASK_MAPS : ASK_MAPS_2;
	}
	if (q == ASK_FULL) {
		memset(buf, 0, (size_t)size); /* no entry is a file */
		return size;
	}
	if ((q == ASK_MAPS || q == ASK_MAPS_2) && ls_ask == ASK_ENDLESS) {
		struct proc_regionwithpathinfo r;

		memset(&r, 0, sizeof r);
		r.prp_prinfo.pri_address = arg;
		r.prp_prinfo.pri_size = 0x4000;
		if (size < (int)sizeof r)
			return 0;
		memcpy(buf, &r, sizeof r);
		return (int)sizeof r;
	}
	if (q != ASK_NONE && q == ls_ask) {
		errno = ls_errno;
		return 0;
	}
	return proc_pidinfo(pid, flavor, arg, buf, size);
}

static int looks_hook(proc_ask what, pid_t pid)
{
	return what == PROC_ASK_FD && pid == ls_other && ls_ask == ASK_FILE ? ls_errno : 0;
}

static void looks_sink(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)level;
	(void)ctx;
	if (strstr(msg, "could not be looked at") != NULL || strstr(msg, "no list of the processes") != NULL ||
	    strstr(msg, "gave no answer") != NULL) {
		ls_lines++;
		snprintf(ls_line, sizeof ls_line, "%s", msg);
	}
}

static size_t looks_holders(void *ctx, pid_t *pids, size_t cap, size_t *unknown)
{
	size_t n = ntfsmac_unmount_holders(ctx, pids, cap, unknown);

	ls_unknown = *unknown;
	return n;
}

static bool looks_is_indexer(void *ctx, pid_t pid)
{
	(void)ctx;
	return pid == ls_indexer;
}

static uint64_t looks_now(void *ctx)
{
	(void)ctx;
	return 1000;
}

static bool looks_stopping(void *ctx)
{
	(void)ctx;
	return false;
}

static void looks_schedule(void *ctx, unsigned gen)
{
	(void)ctx;
	(void)gen;
	ls_queued++;
}

static const ntfsmac_umwait_ops looks_ops = { looks_holders, looks_is_indexer, looks_now, looks_stopping,
					      looks_schedule, 60000u, g_dir };

/* The first look of a refused unmount with the real search: true when the daemon waits (answer "started"). */
static bool waits(ask q, int err, pid_t *report)
{
	ntfsmac_umwait w;

	memset(&w, 0, sizeof w);
	ls_ask = q;
	ls_errno = err;
	ls_maps = ls_queued = ls_lines = 0;
	ls_unknown = 99;
	ls_line[0] = '\0';
	return ntfsmac_umwait_start(&w, &looks_ops, report);
}

/*
 * U-DMN-HOLD-05: an indexer holds the volume, and so does (or does not) another process. When a look at the
 * other one fails, the daemon does not wait for the indexer: it answers busy, names the holder it knows, and
 * logs once that a look failed. A process that has ended, and a file that is on no mounted volume, are no
 * failed looks.
 */
static void test_failed_looks(void)
{
	enum { WAITS, BUSY_OTHER, BUSY_FAILED }; /* BUSY_FAILED: because a look failed */
	static const struct {
		const char *what;
		int (*hold)(const char *dir); /* how the other process holds the volume */
		ask q;
		int err;
		int want;
	} t[] = {
		{ "no failure, the other holds nothing", hold_nothing, ASK_NONE, 0, WAITS },
		{ "no failure, the other holds it", hold_open, ASK_NONE, 0, BUSY_OTHER },
		{ "its directories", hold_cwd, ASK_DIRS, ENOMEM, BUSY_FAILED },
		{ "its directories, not permitted", hold_cwd, ASK_DIRS, EPERM, BUSY_FAILED },
		{ "the length of its file list", hold_open, ASK_NFILES, EPERM, BUSY_FAILED },
		{ "its file list", hold_open, ASK_FILES, ENOMEM, BUSY_FAILED },
		{ "its file list may have been cut", hold_open, ASK_FULL, 0, BUSY_FAILED },
		{ "one open file", hold_open, ASK_FILE, EIO, BUSY_FAILED },
		{ "its first mapped file", hold_map, ASK_MAPS, ENOMEM, BUSY_FAILED },
		{ "a later mapped file", hold_map, ASK_MAPS_2, EPERM, BUSY_FAILED },
		{ "its regions do not end", hold_map, ASK_ENDLESS, 0, BUSY_FAILED },
		/* found in one way: a look that fails after it or before it changes nothing */
		{ "its mapped files, but it is found by its directory", hold_cwd, ASK_MAPS, ENOMEM, BUSY_OTHER },
		{ "its directories, but it is found by a mapped file", hold_map, ASK_DIRS, ENOMEM, BUSY_OTHER },
		/* the process has ended */
		{ "ended: directories", hold_cwd, ASK_DIRS, ESRCH, WAITS },
		{ "ended: length of the file list", hold_open, ASK_NFILES, ESRCH, WAITS },
		{ "ended: file list", hold_open, ASK_FILES, ESRCH, WAITS },
		{ "ended: one open file", hold_open, ASK_FILE, ESRCH, WAITS },
		{ "ended: first mapped file", hold_map, ASK_MAPS, ESRCH, WAITS },
		{ "ended: a later mapped file", hold_map, ASK_MAPS_2, ESRCH, WAITS },
		/* no failed look: the end of the regions, a file closed meanwhile or of a volume removed by force,
		 * and a file in a protected folder (every user has some, so no wait would ever start) */
		{ "no mapped file (any more)", hold_nothing, ASK_MAPS, EINVAL, WAITS },
		{ "a directory of a volume that is gone", hold_nothing, ASK_DIRS, ENOENT, WAITS },
		{ "a file closed meanwhile", hold_open, ASK_FILE, EBADF, WAITS },
		{ "a file of a volume that is gone", hold_open, ASK_FILE, ENOENT, WAITS },
		{ "a file in a protected folder", hold_open, ASK_FILE, EPERM, WAITS },
	};
	size_t i;
	kid mds, k;

	CHECK(kid_start(&mds, hold_open, g_dir));
	ls_indexer = mds.pid;
	ntfsmac_log_set_sink(looks_sink, NULL);
	g_proc_hook = looks_hook;
	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		bool ok = kid_start(&k, t[i].hold, g_dir), w;
		pid_t rep = -1;
		char num[32];

		ls_other = k.pid;
		ntfsmac_unmount_set_pidinfo(looks_pidinfo);
		w = waits(t[i].q, t[i].err, &rep);
		snprintf(num, sizeof num, "first is pid %d)", (int)k.pid);
		ok = ok && w == (t[i].want == WAITS) && ls_queued == (w ? 1u : 0u) &&
		     rep == (t[i].want == BUSY_OTHER ? k.pid : mds.pid) &&
		     ls_unknown == (t[i].want == BUSY_FAILED ? 1u : 0u) && ls_lines == ls_unknown &&
		     (ls_lines == 0 || (strstr(ls_line, ": 1 of ") != NULL && strstr(ls_line, num) != NULL &&
					strstr(ls_line, g_dir) != NULL));
		if (!ok) {
			fprintf(stderr, "FAIL U-DMN-HOLD-05: %s: %s, names %d (indexer %d, other %d), failed looks "
				"%zu, log lines %u \"%s\"\n", t[i].what, w ? "waits" : "busy", (int)rep,
				(int)mds.pid, (int)k.pid, ls_unknown, ls_lines, ls_line);
			g_failures++;
		}
		ntfsmac_unmount_set_pidinfo(NULL);
		kid_stop(&k);
	}
	g_proc_hook = NULL;
	ntfsmac_log_set_sink(NULL, NULL);
	kid_stop(&mds);
}

/* How a search fails to answer: at its first question about `ls_other`. */
typedef enum mute {
	MUTE_HANGS, /* the call does not return, as for a file of a volume whose unmount macOS has not ended */
	MUTE_CRASHES,
	MUTE_SHORT  /* the child ends as if all was well, but has not said everything */
} mute;
static mute g_mute;

static int mute_pidinfo(int pid, int flavor, uint64_t arg, void *buf, int size)
{
	if (pid != ls_other)
		return looks_pidinfo(pid, flavor, arg, buf, size);
	g_n->mute++;
	if (getpid() == g_test_pid) { /* no child: a call that does not return would hold the daemon */
		g_n->in_daemon++;
		return looks_pidinfo(pid, flavor, arg, buf, size);
	}
	(void)alarm(60); /* if nobody kills it */
	while (g_mute == MUTE_HANGS)
		(void)pause();
	if (g_mute == MUTE_CRASHES)
		(void)raise(SIGKILL);
	_exit(0);
}

/*
 * U-DMN-HOLD-07 (T-M7-149): the search gives no answer. The daemon does not wait in it; nobody is named, also
 * not the holder that the search had found before, and one process counts as not looked at, so the answer is
 * busy and there is no wait for an indexer. One log line. The next search answers again.
 */
static void test_mute_search(void)
{
	static const mute how[] = { MUTE_HANGS, MUTE_CRASHES, MUTE_SHORT };
	size_t i;
	kid mds, k;

	CHECK(kid_start(&mds, hold_open, g_dir));
	CHECK(kid_start(&k, hold_open, g_dir));
	ls_indexer = mds.pid;
	ls_other = k.pid;
	ntfsmac_log_set_sink(looks_sink, NULL);
	for (i = 0; i < sizeof how / sizeof how[0]; i++) {
		pid_t rep = -1;

		g_mute = how[i];
		g_n->mute = g_n->in_daemon = 0;
		ntfsmac_unmount_set_pidinfo(mute_pidinfo);
		CHECK(!waits(ASK_NONE, 0, &rep));
		CHECK_EQ_INT(rep, 0);
		CHECK_EQ_INT(g_n->mute, 1);
		CHECK_EQ_INT(g_n->in_daemon, 0);
		CHECK_EQ_INT(ls_unknown, 1);
		CHECK_EQ_INT(ls_queued, 0);
		CHECK_EQ_INT(ls_lines, 1);
		CHECK(strstr(ls_line, "gave no answer") != NULL && strstr(ls_line, g_dir) != NULL);
		CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0); /* its child is reaped */

		ntfsmac_unmount_set_pidinfo(looks_pidinfo);
		CHECK(!waits(ASK_NONE, 0, &rep));
		CHECK_EQ_INT(rep, k.pid);
		CHECK_EQ_INT(ls_unknown, 0);
		ntfsmac_unmount_set_pidinfo(NULL);
	}
	ntfsmac_log_set_sink(NULL, NULL);
	kid_stop(&k);
	kid_stop(&mds);
}

static ntfsmac_reap reap_never(pid_t pid, unsigned ms, int *status)
{
	(void)pid;
	(void)ms;
	(void)status;
	return NTFSMAC_REAP_RUNNING;
}

/*
 * U-DMN-HOLD-08 (T-M7-149): the child of a search is held in the kernel. It is on the list of unreaped children,
 * but it is not told to the caller, who asks after its unmount call for the child that this call left (T-M7-147).
 */
static void test_stuck_search(void)
{
	size_t unknown = 0;
	pid_t pids[4];
	int i;

	(void)ntfsmac_mw_take_handed_over();
	ntfsmac_test_reap_set(reap_never);
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, pids, 4, &unknown), 0);
	ntfsmac_test_reap_set(NULL);
	CHECK_EQ_INT(unknown, 1);
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);
	for (i = 0; i < 1000 && ntfsmac_mw_reap_pending() > 0; i++)
		usleep(10000);
	CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 0);
}

static unsigned st_asked;

static bool stop_now(void)
{
	st_asked++;
	return true;
}

/*
 * U-DMN-HOLD-09 (T-M7-149): the daemon stops while a search has no answer. The search asks for the stop, and the
 * first yes ends it: it does not wait for its limit.
 */
static void test_search_stop(void)
{
	size_t unknown = 0;
	pid_t pids[4];
	kid k;

	CHECK(kid_start(&k, hold_open, g_dir));
	ls_indexer = -1;
	ls_other = k.pid;
	g_mute = MUTE_HANGS;
	st_asked = 0;
	ntfsmac_unmount_set_pidinfo(mute_pidinfo);
	ntfsmac_unmount_search_stop(stop_now);
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, pids, 4, &unknown), 0);
	ntfsmac_unmount_search_stop(NULL);
	ntfsmac_unmount_set_pidinfo(NULL);
	CHECK_EQ_INT(st_asked, 1);
	CHECK_EQ_INT(unknown, 1);
	kid_stop(&k);
}

static proc_ask np_ask;

static int no_list_hook(proc_ask what, pid_t pid)
{
	(void)pid;
	return what == np_ask ? ENOMEM : 0;
}

/* U-DMN-HOLD-06: without the list of the processes nobody is found, and one failed look is reported. */
static void test_no_process_list(void)
{
	static const proc_ask asks[] = { PROC_ASK_PIDS_SIZE, PROC_ASK_PIDS };
	size_t i;

	ls_indexer = ls_other = 0;
	ntfsmac_log_set_sink(looks_sink, NULL);
	g_proc_hook = no_list_hook;
	for (i = 0; i < sizeof asks / sizeof asks[0]; i++) {
		pid_t rep = -1;

		np_ask = asks[i];
		CHECK(!waits(ASK_NONE, 0, &rep));
		CHECK_EQ_INT(rep, 0);
		CHECK_EQ_INT(ls_unknown, 1);
		CHECK_EQ_INT(ls_lines, 1);
		CHECK(strstr(ls_line, "no list of the processes") != NULL && strstr(ls_line, g_dir) != NULL);
	}
	g_proc_hook = NULL;
	ntfsmac_log_set_sink(NULL, NULL);
}

#endif

/* Not a check (the time depends on the host and its load): how long one search takes here. */
static void note_time(void)
{
	struct timespec a, b;
	pid_t none[1];
	int n = proc_listpids(PROC_ALL_PIDS, 0, NULL, 0);

	clock_gettime(CLOCK_MONOTONIC, &a);
	(void)ntfsmac_unmount_holders("/ntfsmac-nobody-holds-this", none, 1, NULL);
	clock_gettime(CLOCK_MONOTONIC, &b);
	printf("NOTE: a search that finds nobody took %ld ms (a list of about %d processes)\n",
	       (long)((b.tv_sec - a.tv_sec) * 1000 + (b.tv_nsec - a.tv_nsec) / 1000000),
	       n / (int)sizeof(pid_t));
}

/* A slash at the end of the path changes nothing; `cap` is kept; the hold ends with the process. */
static void test_path_and_cap(void)
{
	char slash[PATH_MAX + 1];
	pid_t one[2] = { 0, 0 };
	kid k;

	CHECK(kid_start(&k, hold_cwd, g_dir));
	snprintf(slash, sizeof slash, "%s/", g_dir);
	CHECK(found(slash, k.pid));
	CHECK_EQ_INT(ntfsmac_unmount_holders(g_dir, one, 1, NULL), 1);
	CHECK(one[0] > 0 && one[1] == 0);
	kid_stop(&k);
	CHECK(!found(g_dir, k.pid));
}

#endif

static bool make_file(const char *dir, bool make)
{
	char p[PATH_MAX];
	int fd;
	bool ok;

	if (snprintf(p, sizeof p, "%s/data", dir) >= (int)sizeof p)
		return false;
	if (!make)
		return unlink(p) == 0;
	fd = open(p, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	ok = ftruncate(fd, 16384) == 0;
	close(fd);
	return ok;
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	char templ[PATH_MAX], none[PATH_MAX + 8];
	pid_t pids[4];
#if !defined(__APPLE__)
	size_t unknown = 9;
#endif

	if (tmp == NULL || tmp[0] != '/')
		tmp = "/tmp";
	if (snprintf(templ, sizeof templ, "%s/ntfsmac-holders.XXXXXX", tmp) >= (int)sizeof templ ||
	    mkdtemp(templ) == NULL || realpath(templ, g_dir) == NULL) { /* the kernel gives real paths */
		perror("mkdtemp");
		return 1;
	}
	if (snprintf(g_near, sizeof g_near, "%s2", g_dir) >= (int)sizeof g_near || mkdir(g_near, 0700) != 0 ||
	    !make_file(g_dir, true) || !make_file(g_near, true)) {
		perror("setup");
		return 1;
	}

#if defined(__APPLE__)
#if defined(NTFSMAC_TEST_SEAMS)
	g_test_pid = getpid();
	g_n = mmap(NULL, sizeof *g_n, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	REQUIRE(g_n != MAP_FAILED);
#endif
	test_holders();
	test_path_and_cap();
	test_many_regions();
#if defined(NTFSMAC_TEST_SEAMS)
	test_unknown_value();
	test_slow_search();
	test_failed_looks();
	test_no_process_list();
	test_mute_search();
	test_stuck_search();
	test_search_stop();
#else
	fprintf(stderr, "U-DMN-HOLD-03 to -09: NOTE: no test seams in this build; skipped\n");
#endif
	note_time();
#endif
	/* a path that does not exist has no holder; off macOS no holder is ever known */
	snprintf(none, sizeof none, "%s/none", g_dir);
	CHECK_EQ_INT(ntfsmac_unmount_holders(none, pids, 4, NULL), 0);
#if !defined(__APPLE__)
	CHECK_EQ_INT(ntfsmac_unmount_holders("/", pids, 4, &unknown), 0);
	CHECK_EQ_INT(unknown, 0);
#endif

	(void)make_file(g_dir, false);
	(void)make_file(g_near, false);
	CHECK_EQ_INT(rmdir(g_near), 0);
	CHECK_EQ_INT(rmdir(g_dir), 0);
	CHECK_EQ_INT(g_kill_refused, 0);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
