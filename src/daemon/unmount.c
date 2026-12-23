/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Unmount of a mount point (ARCHITECTURE.md section 4.5 step 1).
 *
 * A plain unmount(2) is retried a few times on EBUSY, because T-M2-04 saw a
 * transient EBUSY in 2 of 4 runs. If it still fails, the result is E_BUSY and
 * the name of one process that holds the volume. MNT_FORCE is used only when
 * the caller says so (`opts->force`: an explicit forced eject, or the worker
 * or device is already gone). It is never `diskutil unmount force` and never
 * a forced Disk Arbitration unmount.
 *
 * The path is only passed to unmount(2) and to the process lookup. This
 * module never stats, opens or reads a path inside the volume.
 *
 * ntfsmac_unmount_run() is the only loop around unmount(2). The daemon runs it in a child with a time
 * bound (ntfsmac_mw_unmount_bounded_ex() in mountwatch.c), and searches for the holder itself.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "unmount_impl.h"
#include "unreaped.h"
#include "ntfsmac/log.h"

#include <errno.h>
#include <string.h>
#include <sys/mount.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/proc_info.h>
#endif

/* ------------------------------------------------------------------ */
/* System hooks                                                        */
/* ------------------------------------------------------------------ */

static int sys_unmount(void *ctx, const char *path, bool force)
{
	(void)ctx;
#if defined(__APPLE__)
	return unmount(path, force ? MNT_FORCE : 0);
#else
	return umount2(path, force ? MNT_FORCE : 0);
#endif
}

static void sys_sleep_ms(void *ctx, unsigned ms)
{
	struct timespec ts;

	(void)ctx;
	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
	while (nanosleep(&ts, &ts) != 0 && errno == EINTR)
		;
}

#if defined(__APPLE__)

/* True if `p` is `mp` itself or lies below it. */
static bool path_in_mount(const char *p, const char *mp, size_t mplen)
{
	return strncmp(p, mp, mplen) == 0 && (p[mplen] == '\0' || p[mplen] == '/');
}

/*
 * The search asks the kernel, for each process, for its working directory and root, its open files and
 * its mapped files. For the mapped files it uses a value of proc_pidinfo() that returns only the regions
 * with a file. PROC_PIDREGIONPATHINFO, the value in the SDK, returns every region; a process can have many
 * thousands of them without a file, and they took almost all the time of a search.
 *
 * REGION_FILES (PROC_PIDREGIONPATHINFO2 in the kernel's source) is not in the SDK's sys/proc_info.h. It
 * fills the same structure. A kernel that does not know a value answers 0 with EINVAL, which is also the
 * answer after the last region, so the value is tested once on this process, which always has a mapped
 * file (its own program). When it is not supported, the search uses PROC_PIDREGIONPATHINFO (ADR-028,
 * amendment of 2026-12-22).
 */
#define REGION_FILES 22
/* Only stops an endless loop. The most regions with a file that a process had was 671 (macOS 27.2). */
#define REGIONS_MAX (1u << 20)
/* A step past a region of which the kernel says that it has no size: one page. */
#define REGION_STEP 0x4000u

static ntfsmac_pidinfo_fn g_pidinfo = proc_pidinfo;
static _Atomic int g_region_value; /* the value to use; 0: not tested yet (several queues may test at once) */

#if defined(NTFSMAC_TEST_SEAMS)
void ntfsmac_unmount_set_pidinfo(ntfsmac_pidinfo_fn fn)
{
	g_pidinfo = fn != NULL ? fn : proc_pidinfo;
	atomic_store(&g_region_value, 0);
}
#endif

static int region_value(void)
{
	struct proc_regionwithpathinfo rpi;
	int v = atomic_load(&g_region_value);

	if (v != 0)
		return v;
	errno = 0;
	if (g_pidinfo(getpid(), REGION_FILES, 0, &rpi, sizeof rpi) == (int)sizeof rpi &&
	    rpi.prp_vip.vip_path[0] == '/')
		v = REGION_FILES;
	else if (errno == EINVAL)
		v = PROC_PIDREGIONPATHINFO;
	else
		return PROC_PIDREGIONPATHINFO; /* says nothing about the value: test it again at the next search */
	atomic_store(&g_region_value, v);
	return v;
}

/*
 * Does a process hold the volume? UNKNOWN: the system did not say, so it may (T-M7-140). A call that fails
 * gives 0 and sets errno. A process that has ended (ESRCH, also a zombie) holds nothing.
 */
typedef enum look {
	LOOK_NO = 0,
	LOOK_YES,
	LOOK_UNKNOWN
} look;

/* Mapped files: the case that makes a plain unmount fail (I-MMAP-04). */
static look pid_maps(pid_t pid, const char *path, size_t mplen, int value)
{
	struct proc_regionwithpathinfo rpi;
	uint64_t addr = 0;
	unsigned i;

	for (i = 0; i < REGIONS_MAX; i++) {
		uint64_t next;

		errno = 0;
		if (g_pidinfo(pid, value, addr, &rpi, sizeof rpi) != (int)sizeof rpi)
			return errno == EINVAL || errno == ESRCH ? LOOK_NO : LOOK_UNKNOWN; /* EINVAL: no more regions */
		if (path_in_mount(rpi.prp_vip.vip_path, path, mplen))
			return LOOK_YES;
		/* a region can have the size 0 (seen in processes of the graphics system); it is not the last one */
		next = rpi.prp_prinfo.pri_address +
		       (rpi.prp_prinfo.pri_size != 0 ? rpi.prp_prinfo.pri_size : REGION_STEP);
		if (next <= addr)
			return LOOK_NO;
		addr = next;
	}
	return LOOK_UNKNOWN; /* the walk was stopped before its end */
}

/*
 * The open files of a process. EBADF: the file was closed meanwhile. ENOENT: its volume was removed by force,
 * so it is on no volume that is mounted now. The file system could also give ENOENT for a file that was deleted
 * while it is open; on a macFUSE volume that was not seen, the process was still found (I-DMN-40 a). EPERM is
 * no answer, but it is not counted as one that is missing: a caller that is not root gets it for files in
 * protected folders all the time (64 of the 136000 open files of one logged-in user, macOS 27.2), and would
 * then never wait for an indexer. What the daemon, as root, is refused on a Mac with System Integrity
 * Protection is not known: in the test guest, where that is off, it was refused nothing (ADR-028, amendment of
 * 2026-12-23). Any other error can come from the volume itself.
 */
static look pid_files(pid_t pid, const char *path, size_t mplen)
{
	struct proc_fdinfo *fds;
	look l = LOOK_NO;
	int cap, bytes, j;

	errno = 0;
	cap = g_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0); /* never 0 unless the call failed */
	if (cap <= 0)
		return errno == ESRCH ? LOOK_NO : LOOK_UNKNOWN;
	cap += 16 * (int)sizeof *fds; /* room for files that are opened meanwhile */
	fds = mmap(NULL, (size_t)cap, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0); /* see search_run() */
	if (fds == MAP_FAILED)
		return LOOK_UNKNOWN;
	errno = 0;
	bytes = g_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, cap);
	if (bytes <= 0) {
		if (errno != 0 && errno != ESRCH)
			l = LOOK_UNKNOWN;
		bytes = 0;
	} else if (bytes >= cap) {
		l = LOOK_UNKNOWN; /* full: the list may have been cut */
	}
	for (j = 0; j < bytes / (int)sizeof *fds && l != LOOK_YES; j++) {
		struct vnode_fdinfowithpath vfi;

		if (fds[j].proc_fdtype != PROX_FDTYPE_VNODE)
			continue;
		errno = 0;
		if (proc_pidfdinfo(pid, fds[j].proc_fd, PROC_PIDFDVNODEPATHINFO, &vfi, sizeof vfi) != (int)sizeof vfi) {
			if (errno != EBADF && errno != ENOENT && errno != EPERM && errno != ESRCH)
				l = LOOK_UNKNOWN;
		} else if (path_in_mount(vfi.pvip.vip_path, path, mplen)) {
			l = LOOK_YES;
		}
	}
	(void)munmap(fds, (size_t)cap);
	return l;
}

/*
 * Does process `pid` have the volume as cwd or root, an open file, or a mapped file? One look that finds the
 * volume is enough. Without one, a look that failed makes the answer UNKNOWN.
 */
static look pid_holds(pid_t pid, const char *path, size_t mplen, int value)
{
	struct proc_vnodepathinfo vpi;
	bool unknown = false;
	look l;

	errno = 0;
	if (g_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0, &vpi, sizeof vpi) == (int)sizeof vpi) {
		if (path_in_mount(vpi.pvi_cdir.vip_path, path, mplen) ||
		    path_in_mount(vpi.pvi_rdir.vip_path, path, mplen))
			return LOOK_YES;
	} else if (errno == ESRCH) {
		return LOOK_NO;
	} else if (errno != ENOENT) { /* ENOENT: the volume of the directory was removed by force */
		unknown = true;
	}
	l = pid_files(pid, path, mplen);
	if (l == LOOK_YES)
		return l;
	unknown = unknown || l == LOOK_UNKNOWN;
	l = pid_maps(pid, path, mplen, value);
	return l == LOOK_NO && unknown ? LOOK_UNKNOWN : l;
}

static uint64_t search_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* The ids of all processes in a malloc'd array, or NULL when the system does not give the whole list. */
static pid_t *all_pids(int *count)
{
	pid_t *all;
	int cap, bytes;

	*count = 0;
	cap = proc_listpids(PROC_ALL_PIDS, 0, NULL, 0);
	if (cap <= 0)
		return NULL;
	cap += 64 * (int)sizeof(pid_t); /* room for processes that start meanwhile */
	all = malloc((size_t)cap);
	if (all == NULL)
		return NULL;
	bytes = proc_listpids(PROC_ALL_PIDS, 0, all, cap);
	if (bytes <= 0 || bytes >= cap) { /* full: the list may have been cut */
		free(all);
		return NULL;
	}
	*count = bytes / (int)sizeof(pid_t);
	return all;
}

#define SEARCH_MAX 64 /* the most holders that one search names */

/* A search: what its child is given, and its answer. In memory that both have. */
typedef struct search {
	const char *path;
	size_t mplen;
	const pid_t *all;
	int count;
	size_t cap;
	pid_t daemon;
	int value;
	volatile pid_t asking; /* the process that it asks about now: it stays when a question does not return */
	/* the answer */
	pid_t pids[SEARCH_MAX];
	size_t n, nunknown;
	pid_t first; /* the first process that could not be looked at */
	bool done;   /* set last: without it the answer is not whole */
} search;

/* In the child of a search. A fork of a process with threads: no malloc(), no log. */
static int search_run(void *arg)
{
	search *s = arg;
	int i;

	for (i = 0; i < s->count && s->n < s->cap; i++) {
		look l;

		if (s->all[i] <= 0 || s->all[i] == s->daemon || s->all[i] == getpid())
			continue;
		s->asking = s->all[i];
		l = pid_holds(s->all[i], s->path, s->mplen, s->value);
		if (l == LOOK_YES)
			s->pids[s->n++] = s->all[i];
		else if (l == LOOK_UNKNOWN && s->nunknown++ == 0)
			s->first = s->all[i];
	}
	s->done = true;
	return 0;
}

/*
 * Every process that has the volume as working directory or root, an open file, or a mapped file (up to
 * `cap`), not only the first. The kernel takes the path from its name cache, but the structures also
 * carry the attributes of the file (size, mode, times), and a file on a local disk had its new size and
 * mode at each call. So a call can ask the file system for them. In the VM it did not wait for a stopped
 * worker: with the worker held by SIGSTOP and an lstat() of a new name blocked, the search returned in
 * 34 to 71 ms and found the process, for a working directory, an open file and a mapped file (I-DMN-38 a,
 * 2026-12-22, macFUSE 5.5.0).
 *
 * But while macOS is busy with the forced unmount of a volume, the question about an open file of that volume
 * waits until the unmount ends, for 30 s in the test guest (I-DMN-38 h, 2026-12-23). The search asks about the
 * files of every process, so the busy volume can be another one than `path`, which a program holds as usual.
 * It can also be `path` itself, when somebody else unmounts it by force after our call was refused. So the search
 * runs in a child with a time limit (T-M7-149). Without an answer nobody is named and one process counts as not
 * looked at, so no unmount waits for an indexer on the strength of it.
 */
static bool (*g_search_stop)(void); /* set once, at the start of the daemon */

void ntfsmac_unmount_search_stop(bool (*stop)(void))
{
	g_search_stop = stop;
}

size_t ntfsmac_unmount_holders(const char *path, pid_t *pids, size_t cap, size_t *unknown)
{
	size_t mplen = strlen(path);
	bool answered = false;
	pid_t self = getpid();
	pid_t *all;
	pid_t first = 0, asking = 0;
	char name[64] = "unknown";
	size_t n = 0, nunknown = 0;
	uint64_t t0 = search_now_ms(), took;
	int count, code;
	search *s;

	while (mplen > 1 && path[mplen - 1] == '/')
		mplen--;
	all = all_pids(&count);
	s = mmap(NULL, sizeof *s, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	if (all != NULL && s != MAP_FAILED) {
		s->path = path;
		s->mplen = mplen;
		s->all = all;
		s->count = count;
		s->cap = cap < SEARCH_MAX ? cap : SEARCH_MAX;
		s->daemon = self;
		s->value = region_value(); /* here, so that it is tested once and not in every child */
		answered = ntfsmac_mw_run_child(search_run, s, NTFSMAC_UNMOUNT_SEARCH_MS,
						NTFSMAC_UNMOUNT_SEARCH_END_MS, g_search_stop, &code) == NTFSMAC_DMN_OK &&
			   s->done;
		asking = s->asking;
		/* A caller asks for the child that its unmount call left (T-M7-147). This child is not that one. */
		(void)ntfsmac_mw_take_handed_over();
	}
	if (answered) {
		n = s->n;
		memcpy(pids, s->pids, n * sizeof *pids);
		nunknown = s->nunknown;
		first = s->first;
	}
	if (s != MAP_FAILED)
		(void)munmap(s, sizeof *s);
	if (all == NULL) {
		nunknown = 1; /* it can be any process */
		NTFSMAC_LOGW("the search for the processes that hold %s failed: no list of the processes", path);
	} else if (!answered) {
		nunknown = 1;
		(void)proc_name(asking, name, sizeof name); /* from the process table: no file is asked for it */
		NTFSMAC_LOGW("the search for the processes that hold %s gave no answer in its time (macOS can be busy "
			     "with an unmount): pid %d, name %s", path, (int)asking, name);
	} else if (nunknown > 0) {
		NTFSMAC_LOGW("the search for the processes that hold %s: %zu of %d processes could not be looked at "
			     "(the first is pid %d)", path, nunknown, count, (int)first);
	}
	free(all);
	if (unknown != NULL)
		*unknown = nunknown;
	/* not part of the duration that the caller logs for its unmount call */
	took = search_now_ms() - t0;
	if (took > NTFSMAC_UNMOUNT_SEARCH_LOG_MS)
		NTFSMAC_LOGI("the search for the processes that hold %s took %llu ms (%d processes)", path,
			     (unsigned long long)took, count);
	return n;
}

static pid_t sys_find_busy(void *ctx, const char *path)
{
	pid_t first[1];

	(void)ctx;
	return ntfsmac_unmount_holders(path, first, 1, NULL) == 1 ? first[0] : 0;
}

#else

void ntfsmac_unmount_search_stop(bool (*stop)(void))
{
	(void)stop;
}

/* No process lookup on other systems (Environment A): the holders are unknown. */
size_t ntfsmac_unmount_holders(const char *path, pid_t *pids, size_t cap, size_t *unknown)
{
	(void)path;
	(void)pids;
	(void)cap;
	if (unknown != NULL)
		*unknown = 0;
	return 0;
}

static pid_t sys_find_busy(void *ctx, const char *path)
{
	(void)ctx;
	(void)path;
	return 0;
}

#endif

const ntfsmac_unmount_hooks ntfsmac_unmount_system_hooks = {
	sys_unmount, sys_find_busy, sys_sleep_ms, NULL
};

/* ------------------------------------------------------------------ */
/* The retry logic                                                     */
/* ------------------------------------------------------------------ */

/*
 * Absolute, no NUL (by construction of a C string), and no `.` or `..` component unless `any`: the path of a stray
 * mount is what the user gave to the mount call, and refusing it would leave that mount in place.
 */
static bool path_ok(const char *p, bool any)
{
	const char *c;

	if (p == NULL || p[0] != '/' || strlen(p) >= 1024)
		return false;
	if (any)
		return true;
	for (c = p + 1;; ) {
		const char *e = strchr(c, '/');
		size_t n = e != NULL ? (size_t)(e - c) : strlen(c);

		if ((n == 1 && c[0] == '.') || (n == 2 && c[0] == '.' && c[1] == '.'))
			return false;
		if (e == NULL)
			break;
		c = e + 1;
	}
	return true;
}

bool ntfsmac_unmount_holder_is_indexer(const char *name)
{
	if (name == NULL)
		return false;
	return strcmp(name, "mds") == 0 || strncmp(name, "mds_", 4) == 0 || strncmp(name, "mdworker", 8) == 0 ||
	       strncmp(name, "QuickLook", 9) == 0 || strncmp(name, "quicklook", 9) == 0;
}

bool ntfsmac_unmount_pid_is_indexer(pid_t pid)
{
#if defined(__APPLE__)
	char name[64];

	if (pid <= 0 || proc_name(pid, name, sizeof name) <= 0)
		return false;
	return ntfsmac_unmount_holder_is_indexer(name);
#else
	(void)pid;
	return false;
#endif
}

ntfsmac_umw_action ntfsmac_unmount_wait_decide(const ntfsmac_umw_in *in)
{
	/* A daemon that stops ends the wait, whoever holds the volume. */
	if (in->stopping)
		return NTFSMAC_UMW_ABORT;
	/* At least one holder that is not an indexer: that one is reported at once. */
	if (in->nindexers < in->nholders)
		return NTFSMAC_UMW_BUSY;
	/* A process that could not be looked at may be such a holder: no promise that the unmount will come. */
	if (in->nunknown > 0)
		return NTFSMAC_UMW_BUSY;
	/* No holder found: busy at the first look. In a running wait the indexer is gone since the call was
	 * refused, so the next try may work. */
	if (in->nholders == 0 && !in->running)
		return NTFSMAC_UMW_BUSY;
	/* The bound is wall clock (a monotonic deadline), not a sum of sleeps. */
	if (in->now_ms >= in->deadline_ms)
		return NTFSMAC_UMW_BUSY;
	return NTFSMAC_UMW_WAIT;
}

size_t ntfsmac_unmount_classify(const pid_t *pids, size_t n, bool (*is_indexer)(void *ctx, pid_t pid), void *ctx,
				pid_t *report, size_t *nindexers)
{
	size_t i, ind = 0;

	*report = n > 0 ? pids[0] : 0;
	for (i = 0; i < n; i++) {
		if (is_indexer(ctx, pids[i]))
			ind++;
	}
	/* The process to name: the first that is not an indexer, else the first holder. */
	for (i = 0; i < n; i++) {
		if (!is_indexer(ctx, pids[i])) {
			*report = pids[i];
			break;
		}
	}
	*nindexers = ind;
	return n;
}

/* One look, with the only search of this step: does the wait go on, and if not, why? Fills *report. */
static ntfsmac_umw_action umwait_look(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, bool starting, pid_t *report)
{
	pid_t pids[64];
	size_t n, ind = 0, unknown = 0;
	ntfsmac_umw_in in;

	n = o->holders(o->ctx, pids, sizeof pids / sizeof pids[0], &unknown);
	if (n >= sizeof pids / sizeof pids[0]) {
		/* the search ended when the array was full: it did not look at the other processes */
		unknown++;
		NTFSMAC_LOGW("the search for the processes that hold the volume ended early, after %zu", n);
	}
	(void)ntfsmac_unmount_classify(pids, n, o->is_indexer, o->ctx, report, &ind);
	memset(&in, 0, sizeof in);
	in.stopping = o->stopping(o->ctx);
	in.running = !starting;
	in.nholders = n;
	in.nindexers = ind;
	in.nunknown = unknown;
	in.now_ms = o->now_ms(o->ctx);
	if (starting)
		w->deadline_ms = in.now_ms + o->wait_ms;
	in.deadline_ms = w->deadline_ms;
	return ntfsmac_unmount_wait_decide(&in);
}

bool ntfsmac_umwait_start(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, pid_t *report)
{
	if (umwait_look(w, o, true, report) != NTFSMAC_UMW_WAIT)
		return false;
	w->waiting = true;
	w->gen++;
	o->schedule(o->ctx, w->gen);
	return true;
}

void ntfsmac_umwait_cancel(ntfsmac_umwait *w)
{
	if (w->waiting)
		w->gen++;
	w->waiting = false;
}

ntfsmac_umw_retry ntfsmac_umwait_retry(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, unsigned gen,
				       bool volume_ok)
{
	if (!w->waiting || gen != w->gen)
		return NTFSMAC_UMR_STALE;
	if (o->stopping(o->ctx) || !volume_ok) {
		ntfsmac_umwait_cancel(w);
		return NTFSMAC_UMR_STOP;
	}
	return NTFSMAC_UMR_TRY;
}

ntfsmac_umw_after ntfsmac_umwait_after(ntfsmac_umwait *w, const ntfsmac_umwait_ops *o, ntfsmac_dmn_status st,
				       pid_t *report)
{
	ntfsmac_umw_action act;

	*report = 0;
	if (!w->waiting)
		return NTFSMAC_UMA_DONE; /* cancelled while the unmount call ran */
	if (st == NTFSMAC_DMN_OK) {
		w->waiting = false;
		return NTFSMAC_UMA_DONE;
	}
	if (st != NTFSMAC_DMN_E_BUSY) {
		w->waiting = false;
		return NTFSMAC_UMA_FAILED;
	}
	act = umwait_look(w, o, false, report);
	if (act == NTFSMAC_UMW_WAIT) {
		o->schedule(o->ctx, w->gen);
		return NTFSMAC_UMA_AGAIN;
	}
	w->waiting = false;
	return act == NTFSMAC_UMW_ABORT ? NTFSMAC_UMA_STOPPING : NTFSMAC_UMA_BUSY;
}

ntfsmac_um_request ntfsmac_unmount_request_decide(bool stopping, ntfsmac_vol_state state, bool waiting, bool force,
						  bool mounted_here)
{
	if (stopping)
		return NTFSMAC_UMRQ_STOPPING;
	if (state == NTFSMAC_VOL_UNMOUNTING) {
		if (!waiting)
			return NTFSMAC_UMRQ_RUNNING;
		return force ? NTFSMAC_UMRQ_FORCE_WAITING : NTFSMAC_UMRQ_WAITING;
	}
	return state == NTFSMAC_VOL_MOUNTED && mounted_here ? NTFSMAC_UMRQ_CALL : NTFSMAC_UMRQ_WRONG_STATE;
}

ntfsmac_ume_step ntfsmac_unmount_error_decide(const ntfsmac_ume_in *in)
{
	if (in->tries < NTFSMAC_UME_PLAIN_TRIES)
		return NTFSMAC_UME_PLAIN;
	if (in->tries == NTFSMAC_UME_PLAIN_TRIES)
		return NTFSMAC_UME_FORCE;
	if (in->mount_seen == 0)
		return NTFSMAC_UME_WAIT; /* nothing is left to unmount: the end of the worker comes next */
	if (in->tries > NTFSMAC_UME_PLAIN_TRIES + NTFSMAC_UME_FORCE_AGAIN)
		return NTFSMAC_UME_STOP;
	if (in->child_left || in->since_ms < NTFSMAC_UME_FORCE_PAUSE_MS)
		return NTFSMAC_UME_WAIT;
	return NTFSMAC_UME_FORCE;
}

bool ntfsmac_unmount_seen(bool mount_gone, bool daemon_requested, bool da_volume_gone)
{
	return mount_gone && (daemon_requested || da_volume_gone);
}

ntfsmac_dmn_status ntfsmac_unmount_run(const char *mount_point, const ntfsmac_unmount_opts *opts,
				       pid_t *busy_pid, const ntfsmac_unmount_hooks *hooks)
{
	unsigned retries;
	unsigned attempt;

	if (busy_pid != NULL)
		*busy_pid = 0;
	if (opts == NULL || !path_ok(mount_point, opts->any_path) || hooks == NULL || hooks->unmount == NULL)
		return NTFSMAC_DMN_E_INVAL;
	retries = opts->retries > NTFSMAC_UNMOUNT_RETRIES_MAX ? NTFSMAC_UNMOUNT_RETRIES_MAX
							       : opts->retries;

	for (attempt = 0;; attempt++) {
		int e;

		if (hooks->unmount(hooks->ctx, mount_point, opts->force) == 0)
			return NTFSMAC_DMN_OK;
		e = errno;
		if (e == EINTR && attempt < retries) {
			continue;
		}
		if (e != EBUSY) {
			errno = e;
			switch (e) {
			case EINVAL: /* not a mount point (any more) */
			case ENOENT:
				return NTFSMAC_DMN_E_STATE;
			case EPERM:
			case EACCES:
				return NTFSMAC_DMN_E_DENIED;
			default:
				return NTFSMAC_DMN_E_IO;
			}
		}
		if (attempt >= retries)
			break;
		if (hooks->sleep_ms != NULL)
			hooks->sleep_ms(hooks->ctx, NTFSMAC_UNMOUNT_RETRY_DELAY_MS);
	}
	if (busy_pid != NULL && hooks->find_busy != NULL)
		*busy_pid = hooks->find_busy(hooks->ctx, mount_point);
	errno = EBUSY;
	return NTFSMAC_DMN_E_BUSY;
}
