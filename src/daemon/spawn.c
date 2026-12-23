/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Spawn and supervision of the probe, volmark and the worker (T-M4-01).
 * ARCHITECTURE.md sections 3.1, 3.3, 3.6, 4.1 (steps 4, 7, 8), 5 and 6.
 *
 * Plain POSIX plus small macOS parts (the mount table, the spawn flag
 * POSIX_SPAWN_CLOEXEC_DEFAULT and libproc for the process tree and the open
 * descriptors of a process; /proc on Linux). No Disk Arbitration and no
 * CoreFoundation.
 *
 * How a child starts: the daemon forks, the child drops to the target user,
 * becomes the leader of its own process group, and then replaces itself with
 * the program. On macOS the replacement is posix_spawn with
 * POSIX_SPAWN_SETEXEC and POSIX_SPAWN_CLOEXEC_DEFAULT, so that only the
 * descriptors 0 to 2 and the ones named by the caller survive. Elsewhere
 * (Linux, for tests) the child closes every other descriptor itself. A
 * pipe that is closed by a successful exec tells the daemon whether the
 * start worked, so a missing program is an error and not an exit code.
 *
 * On macOS the program is not started directly but through sandbox-exec,
 * which applies a profile of integration/sandbox/ and then starts the program
 * (T-M4-06; section "Sandbox" below).
 *
 * A fork in a thread-safe daemon races with the creation of descriptors in
 * other threads, so the descriptor creation and the fork are one critical
 * section.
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

#include "mounts.h"
#include "spawn_config.h"
#include "spawn_holder.h"
#include "unreaped.h"
#include "usermap_file.h"
#include "ntfsmac/log.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <pthread.h>
#include <pwd.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <mach-o/dyld.h>
#include <sys/mount.h>
#include <sys/proc_info.h>
#include <sys/resource.h>
#endif
#include <grp.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "ntfsmac/ctl_proto.h"
#include "ntfsmac/options.h"
#include "ntfsmac/probe.h"

extern char **environ;

#define EXEC_STATUS_WAIT_MS 10000u /* time for fork and exec to report */
#define REAP_WAIT_MS 5000u         /* time for a SIGKILLed child to be reaped */
#define DEFAULT_POLL_MS 50u
#define MAX_FD 1023
#define SPAWN_FD_MAX 65536

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static ntfsmac_spawn_config g_cfg;
static bool g_cfg_set;

/* ------------------------------------------------------------------ */
/* Configuration                                                       */
/* ------------------------------------------------------------------ */

static ntfsmac_dmn_status mount_lookup_system(const char *mount_point, ntfsmac_mount_row *rows,
					      size_t cap, size_t *n);

void ntfsmac_spawn_config_default(ntfsmac_spawn_config *cfg)
{
	struct passwd *pw;

	memset(cfg, 0, sizeof(*cfg));
	cfg->probe_path = NTFSMAC_PATH_PROBE;
	cfg->volmark_path = NTFSMAC_PATH_VOLMARK;
	cfg->worker_path = NTFSMAC_PATH_WORKER;
	/* The user `nobody` is -2 on macOS; the fallback is the same number. */
	cfg->unpriv_uid = (uid_t)-2;
	cfg->unpriv_gid = (gid_t)-2;
	pw = getpwnam("nobody");
	if (pw != NULL) {
		cfg->unpriv_uid = pw->pw_uid;
		cfg->unpriv_gid = pw->pw_gid;
	}
#if defined(NTFSMAC_TEST_SEAMS) && defined(__APPLE__)
	cfg->sandbox_dir = NTFSMAC_PATH_SANDBOX_DIR;
#endif
	cfg->child_stderr_fd = -1;
	cfg->mount_poll_ms = DEFAULT_POLL_MS;
	cfg->volmark_write_wait_s = NTFSMAC_VOLMARK_WRITE_WAIT_S;
	cfg->mount_lookup = mount_lookup_system;
}

void ntfsmac_spawn_config_set(const ntfsmac_spawn_config *cfg)
{
	pthread_mutex_lock(&g_lock);
	g_cfg = *cfg;
	g_cfg_set = true;
	pthread_mutex_unlock(&g_lock);
}

/* A private copy of the settings, with the defaults filled in. */
static void config_get(ntfsmac_spawn_config *out)
{
	pthread_mutex_lock(&g_lock);
	if (!g_cfg_set) {
		ntfsmac_spawn_config_default(&g_cfg);
		g_cfg_set = true;
	}
	*out = g_cfg;
	pthread_mutex_unlock(&g_lock);
	if (out->mount_poll_ms == 0)
		out->mount_poll_ms = DEFAULT_POLL_MS;
	if (out->volmark_write_wait_s == 0)
		out->volmark_write_wait_s = NTFSMAC_VOLMARK_WRITE_WAIT_S;
	if (out->mount_lookup == NULL)
		out->mount_lookup = mount_lookup_system;
#if defined(NTFSMAC_TEST_SEAMS)
	if (out->sandbox_exec_path == NULL)
		out->sandbox_exec_path = NTFSMAC_PATH_SANDBOX_EXEC;
#endif
}

/* ------------------------------------------------------------------ */
/* Small helpers                                                       */
/* ------------------------------------------------------------------ */

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void sleep_ms(unsigned ms)
{
	struct timespec ts;

	ts.tv_sec = (time_t)(ms / 1000u);
	ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
	nanosleep(&ts, NULL);
}

static void close_fd(int *fd)
{
	if (*fd >= 0) {
		int err = errno; /* error paths report errno: a close must not replace it */

		close(*fd);
		*fd = -1;
		errno = err;
	}
}

/* Move a descriptor to 3 or above, so that it is never a standard stream. */
static int fd_high(int fd)
{
	int n;

	if (fd < 0 || fd >= 3)
		return fd;
	n = fcntl(fd, F_DUPFD_CLOEXEC, 3);
	if (n < 0) {
		int err = errno;

		close(fd);
		errno = err; /* the caller reports errno: a close must not replace it */
		return -1;
	}
	close(fd);
	return n;
}

/* Called with g_lock held, so that no fork sees a pipe without FD_CLOEXEC. */
static int pipe_cloexec(int p[2])
{
	if (pipe(p) != 0)
		return -1;
	if (fcntl(p[0], F_SETFD, FD_CLOEXEC) != 0 || fcntl(p[1], F_SETFD, FD_CLOEXEC) != 0) {
		int err = errno;

		close(p[0]);
		close(p[1]);
		errno = err;
		return -1;
	}
	p[0] = fd_high(p[0]);
	p[1] = fd_high(p[1]);
	if (p[0] < 0 || p[1] < 0) {
		close_fd(&p[0]);
		close_fd(&p[1]);
		return -1;
	}
	return 0;
}

/* Wait for `fd` to be readable or hung up for at most `ms`. 1 ready, 0 timeout, -1 error. */
static int wait_readable(int fd, uint64_t ms)
{
	struct pollfd p;
	int r;

	p.fd = fd;
	p.events = POLLIN;
	p.revents = 0;
	if (ms > 1000u)
		ms = 1000u; /* callers loop; keeps a deadline check at least every second */
	r = poll(&p, 1, (int)ms);
	if (r < 0 && errno == EINTR)
		return 0;
	return r;
}

/*
 * Wait until `deadline` (now_ms()) for the exit of a child that ends by itself; a deadline that has passed is one
 * look. Its group is killed before the reap (ntfsmac_reap_exited()), so nothing of it is left.
 */
static ntfsmac_reap reap_exit(const ntfsmac_spawn_config *cfg, pid_t pid, uint64_t deadline, int *status)
{
	uint64_t now = now_ms();
	ntfsmac_reap_step_fn step = NULL;

#if defined(NTFSMAC_TEST_SEAMS)
	step = cfg->reap_trace;
#else
	(void)cfg;
#endif
	return ntfsmac_reap_exited(pid, deadline > now ? (unsigned)(deadline - now) : 0, status, step);
}

/* ------------------------------------------------------------------ */
/* Process tree and open descriptors (T-M4-06, audit M1)               */
/* ------------------------------------------------------------------ */

#define TREE_MAX 256    /* descendants of one child that are tracked */
#define TREE_ROUNDS 16  /* rounds of the search for new descendants */

/* Number of the device, as the descriptor the child was given shows it. */
typedef struct dev_ident {
	dev_t dev;
	ino_t ino;
} dev_ident;

/* Does a process hold the device? UNKNOWN: the system did not say, so it may. */
typedef enum hold_state {
	HOLD_NO = 0,
	HOLD_YES,
	HOLD_UNKNOWN
} hold_state;

#if defined(__APPLE__)

/*
 * libproc: a call that fails gives 0 and sets errno; it does not give -1. For a list, 0 is also the
 * number of an empty one, so errno is cleared before the call and decides (T-M7-79).
 */

/* Pids whose parent is `ppid`: the number found (at most `cap`), or -1. */
static int proc_children(pid_t ppid, pid_t *out, int cap)
{
	int n;

	errno = 0;
	n = proc_listchildpids(ppid, out, cap * (int)sizeof(pid_t));
	if (n < 0 || (n == 0 && errno != 0))
		return -1;
	return n > cap ? cap : n;
}

/* The parent pid of `pid`, or -1. */
static pid_t proc_parent_of(pid_t pid)
{
	struct proc_bsdinfo bi;

	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &bi, (int)sizeof(bi)) != (int)sizeof(bi))
		return -1;
	return (pid_t)bi.pbi_ppid;
}

/* The executable path of `pid` into `buf`; false if it cannot be read. */
static bool proc_exe_of(pid_t pid, char *buf, size_t cap)
{
	return cap > 0 && proc_pidpath(pid, buf, (uint32_t)cap) > 0;
}

/* The pids of the processes owned by `uid`, in a malloc'd array; NULL (and errno) on error. */
static pid_t *proc_pids_of_uid(uid_t uid, int *count)
{
	pid_t *pids;
	int cap, bytes;

	*count = 0;
	errno = 0;
	/* the size for all processes of the system, whatever the user: never 0 unless the call failed */
	cap = proc_listpids(PROC_UID_ONLY, (uint32_t)uid, NULL, 0);
	if (cap <= 0)
		return NULL;
	cap += 64 * (int)sizeof(pid_t); /* room for processes that start meanwhile */
	pids = malloc((size_t)cap);
	if (pids == NULL)
		return NULL;
	errno = 0;
	bytes = proc_listpids(PROC_UID_ONLY, (uint32_t)uid, pids, cap);
	/* a full buffer: the list may have been cut */
	if (bytes < 0 || (bytes == 0 && errno != 0) || bytes >= cap) {
		const int e = errno;

		free(pids);
		errno = e;
		return NULL;
	}
	*count = bytes / (int)sizeof(pid_t); /* 0: no process of that user */
	return pids;
}

/*
 * Does `pid` have a file descriptor on the vnode `id`? A process that is gone (ESRCH) holds nothing;
 * one whose list cannot be read is UNKNOWN.
 *
 * For one descriptor the kernel asks the file system of the open file, and an ordinary process has
 * files that refuse: EPERM for files in protected folders (64 of the 97000 descriptors of one
 * logged-in user, macOS 27.2). A file system whose server is gone, such as the volume of a worker
 * that died, can answer with another error. Such a file is not the device: the node of a device is in
 * devfs, and the daemon got the numbers of the node with fstat() when it started the worker. A
 * descriptor closed meanwhile is not the device either. Only a lack of memory, or a failure without
 * a reason, says nothing about the file.
 *
 * In the child of a look (look_run()): the question about a file of a volume whose unmount macOS has not
 * ended waits in the kernel until it has (T-M7-149). mmap(), because malloc() is not safe there.
 */
static hold_state proc_holds_device(pid_t pid, const dev_ident *id)
{
	struct proc_fdinfo *fds;
	hold_state st = HOLD_NO;
	int cap, bytes, n, i;

	errno = 0;
	cap = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0); /* never 0 unless the call failed */
	if (cap <= 0)
		return errno == ESRCH ? HOLD_NO : HOLD_UNKNOWN;
	cap += 16 * (int)sizeof(*fds);
	fds = mmap(NULL, (size_t)cap, PROT_READ | PROT_WRITE, MAP_ANON | MAP_PRIVATE, -1, 0);
	if (fds == MAP_FAILED)
		return HOLD_UNKNOWN;
	errno = 0;
	bytes = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, cap);
	if (bytes < 0 || (bytes == 0 && errno != 0)) {
		st = errno == ESRCH ? HOLD_NO : HOLD_UNKNOWN;
		bytes = 0;
	} else if (bytes >= cap) {
		st = HOLD_UNKNOWN; /* full: the list may have been cut */
	}
	n = bytes / (int)sizeof(*fds);
	for (i = 0; i < n && st != HOLD_YES; i++) {
		struct vnode_fdinfo vi;

		if (fds[i].proc_fdtype != PROX_FDTYPE_VNODE)
			continue;
		errno = 0;
		if (proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDVNODEINFO, &vi, (int)sizeof(vi))
		    != (int)sizeof(vi)) {
			if (errno == 0 || errno == ENOMEM)
				st = HOLD_UNKNOWN;
			continue;
		}
		if (vi.pvi.vi_stat.vst_dev == (uint32_t)id->dev && vi.pvi.vi_stat.vst_ino == (uint64_t)id->ino)
			st = HOLD_YES;
	}
	(void)munmap(fds, (size_t)cap);
	return st;
}

#else /* Linux: /proc, for tests */

static bool proc_numeric(const char *name)
{
	const char *c;

	for (c = name; *c != '\0'; c++)
		if (*c < '0' || *c > '9')
			return false;
	return name[0] != '\0';
}

/* The parent pid in /proc/<pid>/stat: "pid (comm) S ppid ..."; the name may hold ')' and spaces. */
static pid_t proc_parent_of(pid_t pid)
{
	char path[64], line[512];
	FILE *f;
	const char *p;
	long ppid;

	snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
	f = fopen(path, "r");
	if (f == NULL)
		return -1;
	p = fgets(line, sizeof(line), f);
	fclose(f);
	if (p == NULL || (p = strrchr(line, ')')) == NULL)
		return -1;
	if (sscanf(p + 1, " %*c %ld", &ppid) != 1)
		return -1;
	return (pid_t)ppid;
}

/* The executable path of `pid` into `buf`; false if it cannot be read. */
static bool proc_exe_of(pid_t pid, char *buf, size_t cap)
{
	char link[64];
	ssize_t n;

	snprintf(link, sizeof(link), "/proc/%d/exe", (int)pid);
	n = cap > 1 ? readlink(link, buf, cap - 1) : -1;
	if (n <= 0)
		return false;
	buf[n] = '\0';
	return true;
}

static int proc_children(pid_t ppid, pid_t *out, int cap)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	int n = 0;

	if (d == NULL)
		return -1;
	while (n < cap && (e = readdir(d)) != NULL) {
		if (proc_numeric(e->d_name) && proc_parent_of((pid_t)atoi(e->d_name)) == ppid)
			out[n++] = (pid_t)atoi(e->d_name);
	}
	closedir(d);
	return n;
}

static pid_t *proc_pids_of_uid(uid_t uid, int *count)
{
	DIR *d = opendir("/proc");
	struct dirent *e;
	pid_t *pids = NULL;
	int n = 0, cap = 0;

	*count = 0;
	if (d == NULL)
		return NULL;
	while ((e = readdir(d)) != NULL) {
		char path[64];
		struct stat st;

		if (!proc_numeric(e->d_name))
			continue;
		if (snprintf(path, sizeof(path), "/proc/%s", e->d_name) >= (int)sizeof(path))
			continue; /* not a pid: too long for one */
		if (stat(path, &st) != 0 || st.st_uid != uid)
			continue;
		if (n == cap) {
			pid_t *g = realloc(pids, (size_t)(cap + 64) * sizeof(*pids));

			if (g == NULL) {
				free(pids);
				closedir(d);
				return NULL;
			}
			pids = g;
			cap += 64;
		}
		pids[n++] = (pid_t)atoi(e->d_name);
	}
	closedir(d);
	if (pids == NULL) /* none: an empty list is not an error */
		pids = malloc(sizeof(*pids));
	*count = n;
	return pids;
}

static hold_state proc_holds_device(pid_t pid, const dev_ident *id)
{
	char dir[64], path[128];
	DIR *d;
	struct dirent *e;
	bool held = false;

	snprintf(dir, sizeof(dir), "/proc/%d/fd", (int)pid);
	d = opendir(dir);
	if (d == NULL) /* a process that is gone holds nothing */
		return errno == ENOENT || errno == ESRCH ? HOLD_NO : HOLD_UNKNOWN;
	while (!held && (e = readdir(d)) != NULL) {
		struct stat st;

		if (!proc_numeric(e->d_name))
			continue;
		if (snprintf(path, sizeof(path), "%s/%s", dir, e->d_name) >= (int)sizeof(path))
			continue; /* not a descriptor number: too long for one */
		held = stat(path, &st) == 0 && st.st_dev == id->dev && st.st_ino == id->ino;
	}
	closedir(d);
	return held ? HOLD_YES : HOLD_NO;
}

#endif

static bool pid_listed(const pid_t *list, unsigned n, pid_t pid)
{
	unsigned i;

	for (i = 0; i < n; i++)
		if (list[i] == pid)
			return true;
	return false;
}

/*
 * SIGKILL to `root`, its process group and all its descendants, whatever their group. The
 * descendants are found by walking the tree from `root` with proc_listchildpids(). Each process
 * is stopped when it is found, so it cannot fork again before the kill, and the walk repeats
 * until a round finds nobody new (or TREE_ROUNDS rounds). A round in which a list of children could
 * not be read proves nothing, so another one follows. A descendant whose parent already died is
 * not in the tree any more; for those see device_free() below.
 */
static void kill_tree(pid_t root)
{
	pid_t seen[TREE_MAX];
	unsigned nseen = 0, round, i;

	(void)kill(root, SIGSTOP);
	for (round = 0; round < TREE_ROUNDS; round++) {
		unsigned before = nseen, parent;
		bool failed = false;

		for (parent = 0; parent <= before; parent++) {
			pid_t kids[TREE_MAX];
			int nk = proc_children(parent == 0 ? root : seen[parent - 1], kids, TREE_MAX), k;

			failed = failed || nk < 0;
			for (k = 0; k < nk; k++) {
				if (kids[k] <= 1 || kids[k] == getpid() || pid_listed(seen, nseen, kids[k])
				    || nseen >= TREE_MAX)
					continue;
				seen[nseen++] = kids[k];
				(void)kill(kids[k], SIGSTOP);
			}
		}
		if (nseen == before && !failed)
			break;
	}
	(void)kill(-root, SIGKILL);
	(void)kill(root, SIGKILL);
	for (i = 0; i < nseen; i++)
		(void)kill(seen[i], SIGKILL);
}

/*
 * SIGKILL to the whole group of `pid` (the child is the group leader) and to
 * the child itself, in case the group could not be set up, and to every descendant of the child
 * (kill_tree). Never kills pid 0 or 1, nor a negative number: `kill(-1)` would hit every process.
 * Nothing is sent, and the answer is false, when `pid` is not certainly the child that was started at `born`
 * (ntfsmac_reap_ours()): its pid and its group id can belong to others then (T-M7-96).
 */
static bool kill_group_of(pid_t pid, uint64_t born)
{
	if (pid <= 1)
		return false;
	if (!ntfsmac_reap_ours(pid, born)) {
		NTFSMAC_LOGW("no signal to pid %d: it is not known to be the child of the daemon", (int)pid);
		return false;
	}
	kill_tree(pid);
	return true;
}

/*
 * Fill `h` for `pid`: its parent chain and its executable path (stored in `exe`). What cannot be read
 * is left out, so the holder matches less and is not killed; it counts as a holder all the same.
 */
static void holder_describe(pid_t pid, ntfsmac_holder *h, char *exe, size_t exe_cap)
{
	pid_t p = pid;

	memset(h, 0, sizeof(*h));
	h->pid = pid;
	while (h->nancestors < NTFSMAC_HOLDER_ANC_MAX) {
		p = proc_parent_of(p);
		if (p <= 1)
			break;
		h->ancestors[h->nancestors++] = p;
	}
	h->exe = proc_exe_of(pid, exe, exe_cap) ? exe : NULL;
	if (h->exe != NULL) {
		struct stat st;

		if (stat(h->exe, &st) == 0) {
			h->exe_known = true;
			h->exe_id.dev = st.st_dev;
			h->exe_id.ino = st.st_ino;
		}
	}
}

/* Add the identity of the file `path` to `ids`, if it can be stat'ed. */
static void exe_id_add(ntfsmac_exe_id *ids, unsigned *n, const char *path)
{
	struct stat st;

	if (path != NULL && stat(path, &st) == 0) {
		ids[*n].dev = st.st_dev;
		ids[*n].ino = st.st_ino;
		(*n)++;
	}
}

#define LOOK_HOLDERS_MAX 32 /* holders that one look describes; any more are only counted */
#if defined(__APPLE__)
#define HAVE_BORN 1
#else
#define HAVE_BORN 0 /* Linux, for tests: ntfsmac_proc_born() does not know it */
#endif

typedef struct found_holder {
	ntfsmac_holder h;
	uint64_t born; /* ntfsmac_proc_born(), asked before the rest */
	char exe[PATH_MAX];
} found_holder;

/* One look at the device: what its child is given, and its answer. In memory that both have. */
typedef struct dev_look {
	dev_ident id;
	const pid_t *pids; /* the processes of the worker's user */
	int npids;
	pid_t daemon;
	volatile pid_t asking; /* the process that it asks about now: it stays when a question does not return */
	/* the answer */
	pid_t unread; /* a process whose descriptors could not be read, or 0 */
	unsigned nheld;
	found_holder held[LOOK_HOLDERS_MAX];
	bool done; /* set last: without it the answer is not whole */
} dev_look;

/* In the child of a look. It only looks: the daemon decides about each holder and sends the signals. */
static int look_run(void *arg)
{
	dev_look *l = arg;
	int i;

	for (i = 0; i < l->npids; i++) {
		hold_state hs;
		uint64_t born;

		if (l->pids[i] <= 1 || l->pids[i] == l->daemon || l->pids[i] == getpid())
			continue;
		l->asking = l->pids[i];
		born = ntfsmac_proc_born(l->pids[i]);
		hs = proc_holds_device(l->pids[i], &l->id);
		if (hs == HOLD_UNKNOWN)
			l->unread = l->pids[i];
		if (hs != HOLD_YES)
			continue;
		if (l->nheld < LOOK_HOLDERS_MAX) {
			found_holder *f = &l->held[l->nheld];

			f->born = born;
			holder_describe(l->pids[i], &f->h, f->exe, sizeof(f->exe));
		}
		l->nheld++;
	}
	l->done = true;
	return 0;
}

/* The name of a process as the process table has it: no file is asked for it. */
static const char *name_of(pid_t pid, char *buf, uint32_t cap)
{
#if defined(__APPLE__)
	if (pid > 0 && proc_name(pid, buf, cap) > 0)
		return buf;
#else
	(void)pid;
#endif
	snprintf(buf, cap, "unknown");
	return buf;
}

/*
 * One look in a child, for at most `ms`. False: no answer in time, or the child crashed. What it was asked can
 * wait in the kernel for as long as macOS is busy with an unmount, and then the child cannot be killed either:
 * it goes to the list of unreaped children, and the handle keeps its pid. The log names the process that the
 * question was about: it can have a file of the busy volume open.
 */
static bool look_answers(ntfsmac_child *child, dev_look *l, const pid_t *pids, int n, unsigned ms)
{
	ntfsmac_dmn_status st;
	char name[64];
	pid_t left;
	int code;

	memset(l, 0, sizeof(*l));
	l->id.dev = child->dev_dev;
	l->id.ino = child->dev_ino;
	l->pids = pids;
	l->npids = n;
	l->daemon = getpid();
	(void)ntfsmac_mw_take_handed_over(); /* forget an older one of this thread */
	st = ntfsmac_mw_run_child(look_run, l, ms, NTFSMAC_DEVICE_LOOK_END_MS, NULL, &code);
	left = ntfsmac_mw_take_handed_over();
	child->look_pid = left > 1 ? left : 0;
	if (st == NTFSMAC_DMN_OK && l->done)
		return true;
	NTFSMAC_LOGW("the device is not proven free: the look at the open files %s: pid %d, name %s",
		     st == NTFSMAC_DMN_E_TIMEOUT ? "got no answer in its time (macOS can be busy with an unmount)"
						 : "ended too early",
		     (int)l->asking, name_of(l->asking, name, sizeof(name)));
	return false;
}

/* In the daemon: kill the holder `f` that a look has found, if it is a leftover of the worker, and log it. */
static void holder_judge(ntfsmac_child *child, found_holder *f, pid_t worker_pid, const ntfsmac_exe_id *known,
			 unsigned nknown, unsigned *killed)
{
	ntfsmac_holder *h = &f->h;
	uint64_t born;

	h->exe = f->exe[0] != '\0' ? f->exe : NULL;
	if (!ntfsmac_holder_is_worker_leftover(h, worker_pid, known, nknown)) {
		if (!h->exe_known)
			child->look_unknown = true;
		if (ntfsmac_holder_note(child, h, false))
			NTFSMAC_LOGW("device holder not killed (not the worker or its leftover): pid %d, "
				     "executable %s", (int)h->pid, h->exe != NULL ? h->exe : "(unreadable)");
		return;
	}
	born = ntfsmac_proc_born(h->pid);
	if (h->pid <= 1 || born != f->born || (HAVE_BORN && born == 0)) {
		/* It has ended since the look, and its pid can be a stranger's. But it had the device open. */
		child->look_unknown = true;
		return;
	}
	(void)kill(h->pid, SIGKILL);
	if (ntfsmac_holder_note(child, h, true)) {
		(*killed)++;
		NTFSMAC_LOGW("device holder killed (the worker or its leftover): pid %d, executable %s", (int)h->pid,
			     h->exe != NULL ? h->exe : "(unreadable)");
	}
}

/*
 * No process of the worker's user may hold the worker's device after the worker is gone, and only
 * leftovers of the worker are killed. A holder is killed only if ntfsmac_holder_is_worker_leftover()
 * says so: its executable file (device and inode of stat(proc_pidpath), not the name) is the worker
 * binary cfg.worker_path or the macFUSE helper the sandbox lets the worker exec; or, while the
 * worker is alive (`worker_pid` > 1; callers pass -1 once it is reaped, its descendants are
 * reparented and the pid could be reused), the worker or a descendant of it. The match of the device
 * is only the vnode's number and libproc has no access mode of a descriptor, so every other holder
 * (an lsof, diskutil or backup agent that merely opened the device, or a process whose executable
 * cannot be read) is NOT killed. Both kinds are logged at warning level with pid and executable
 * path, each process once for each worker (ntfsmac_holder_note()); a killed one is added to
 * `*killed`.
 *
 * One that is not killed still counts as holding the device: the sweep cannot show that it is no
 * leftover. Without `wait` there is one look: it kills and does not wait for the end of what it
 * killed. With `wait` the table is read again, NTFSMAC_HOLDER_GAP_MS later, until a look finds no holder
 * (so a reader that exits meanwhile is fine) or the time of ntfsmac_holder_look_again() is over. A
 * holder at the last look gives NTFSMAC_DMN_E_BUSY. The caller must then not report the session
 * clean, so the next attach is read-only. A worker binary replaced by an upgrade while a leftover
 * of the old one runs no longer matches by inode: the leftover is kept, warned about and gives BUSY
 * (fail closed). The daemon itself is never touched, and only the processes of that user are
 * looked at.
 *
 * Each look runs in a child with a time limit (T-M7-149, ntfsmac_holder_look_ms()). A look without an
 * answer gives NTFSMAC_DMN_E_TIMEOUT at once: the device is not proven free. While its child is still in
 * the kernel no other look is made, it would only wait there too.
 *
 * A look that found no holder but could not read the list of processes, or the descriptors of one of
 * them, gives NTFSMAC_DMN_E_IO at once: the device is not proven free. Such a look, one without an
 * answer, and a holder whose program could not be read (it may be a leftover), also set `look_unknown`
 * in the handle for ntfsmac_spawn_retry_device_ok(), because the process can be gone at the next look.
 */
static ntfsmac_dmn_status device_free(ntfsmac_child *child, pid_t worker_pid, bool wait, unsigned *killed)
{
	const uint64_t start = now_ms(), before = wait ? child->looked_ms : 0u;
	unsigned looks = 0, nknown = 0;
	ntfsmac_dmn_status st;
	ntfsmac_exe_id known[2];
	ntfsmac_spawn_config cfg;
	dev_look *l;

	(void)ntfsmac_mw_reap_pending();
	if (child->look_pid > 1 && ntfsmac_mw_pending_has(child->look_pid)) {
		child->look_unknown = true;
		NTFSMAC_LOGI("the device is not proven free: the last look at the open files (pid %d) still waits "
			     "in the kernel", (int)child->look_pid);
		return NTFSMAC_DMN_E_TIMEOUT;
	}
	l = mmap(NULL, sizeof(*l), PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	if (l == MAP_FAILED) {
		child->look_unknown = true;
		NTFSMAC_LOGW("the device is not proven free: no memory for a look: %s", strerror(errno));
		return NTFSMAC_DMN_E_IO;
	}
	config_get(&cfg);
	exe_id_add(known, &nknown, cfg.worker_path);
	exe_id_add(known, &nknown, NTFSMAC_PATH_MACFUSE_HELPER);
	for (;;) {
		unsigned ms = ntfsmac_holder_look_ms(wait, looks, before + now_ms() - start);
		int n;
		pid_t *pids = proc_pids_of_uid(child->owner, &n);
		bool answered;
		unsigned i;

		if (pids == NULL) {
			child->look_unknown = true;
			NTFSMAC_LOGW("the device is not proven free: no list of processes: %s", strerror(errno));
			st = NTFSMAC_DMN_E_IO;
			break;
		}
#if defined(NTFSMAC_TEST_SEAMS)
		if (cfg.look_ms != 0)
			ms = cfg.look_ms;
#endif
		answered = look_answers(child, l, pids, n, ms);
		free(pids);
		if (!answered) {
			child->look_unknown = true;
			st = NTFSMAC_DMN_E_TIMEOUT;
			break;
		}
		if (l->unread != 0)
			child->look_unknown = true;
		for (i = 0; i < l->nheld && i < LOOK_HOLDERS_MAX; i++)
			holder_judge(child, &l->held[i], worker_pid, known, nknown, killed);
		if (l->nheld == 0 && l->unread != 0) {
			NTFSMAC_LOGW("the device is not proven free: the descriptors of pid %d cannot be read",
				     (int)l->unread);
			st = NTFSMAC_DMN_E_IO;
			break;
		}
		if (l->nheld == 0) {
			st = NTFSMAC_DMN_OK;
			break;
		}
		looks++;
		if (!wait || !ntfsmac_holder_look_again(looks, before + now_ms() - start)) {
			st = NTFSMAC_DMN_E_BUSY;
			break;
		}
		sleep_ms(NTFSMAC_HOLDER_GAP_MS);
	}
	(void)munmap(l, sizeof(*l));
	child->looked_ms = wait ? 0u : (unsigned)(now_ms() - start);
	return st;
}

static int exit_code_of(int status)
{
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 255;
}

/* ------------------------------------------------------------------ */
/* Child start                                                         */
/* ------------------------------------------------------------------ */

typedef struct launch_spec {
	const char *path;
	char *const *argv;
	char *const *envp;
	const int *keep;   /* descriptors (3 or above) inherited at their own number */
	size_t nkeep;
	bool capture;      /* stdout goes to a pipe; its read end is returned */
	int err_fd;        /* stderr; -1 is /dev/null */
	bool drop;         /* change to `uid` and `gid` before the exec */
	uid_t uid;
	gid_t gid;
	bool user_session; /* with `drop`: start it in the session of `uid` (see ntfsmac_spawn_session_wrap) */
} launch_spec;

int ntfsmac_spawn_drop_privileges(uid_t uid, gid_t gid)
{
	gid_t groups[1];

	groups[0] = gid;
	if (setgroups(1, groups) != 0)
		return -1;
	if (setgid(gid) != 0 || setuid(uid) != 0)
		return -1;
	if (getuid() != uid || geteuid() != uid || getgid() != gid || getegid() != gid)
		return -1;
	if (uid != 0 && setuid(0) == 0)
		return -1;
	return 0;
}

/*
 * Disk I/O of this process becomes passive (macOS only; elsewhere a no-op that returns 0). Called
 * by the daemon's main() before any thread starts, so the daemon's own I/O and every child it
 * starts inherit it, and again in each child of launch() and in the --exec-as step.
 *
 * The daemon runs as an Interactive launchd job (I/O tier 0), and its children inherit that tier.
 * A tier-0 I/O to a disk image node counted as activity that throttled diskimages-helper, which
 * serves the image with tier-1 passive I/O on the disk that holds the image file: in the
 * measurement the helper then served one request every 5.5 to 6 ms, and the worker's writes and
 * reads on the image node were 28 to 89 times slower than the node itself (docs/spikes/M5-perf.md).
 * A passive I/O keeps its own tier but is not counted as activity, so it delays no one, the helper
 * included. Nothing else changes: the order and the completion of the I/O, fsync and the device
 * flush of ADR-022 are the same. One system call, safe between fork and exec.
 * Returns 0, or -1 with errno set.
 */
int ntfsmac_spawn_io_passive(void)
{
#if defined(__APPLE__)
	return setiopolicy_np(IOPOL_TYPE_DISK, IOPOL_SCOPE_PROCESS, IOPOL_PASSIVE);
#else
	return 0;
#endif
}

/* In the child: signals back to their defaults and an empty mask. */
static void reset_signals(void)
{
	sigset_t none;
	int s;

	for (s = 1; s < 32; s++) {
		if (s != SIGKILL && s != SIGSTOP)
			(void)signal(s, SIG_DFL);
	}
	sigemptyset(&none);
	(void)sigprocmask(SIG_SETMASK, &none, NULL);
}

/*
 * Does this process have the right to start a child as `uid`/`gid`? Root does
 * anything; others only the user they already are (tests, a daemon run by
 * hand). `drop` is set when a change of user is needed.
 */
static bool privileges_ok(uid_t uid, gid_t gid, bool *drop)
{
	if (geteuid() == 0) {
		*drop = !(uid == 0 && gid == 0 && getuid() == 0 && getgid() == 0);
		return true;
	}
	if (uid == geteuid() && uid == getuid() && gid == getegid() && gid == getgid()) {
		*drop = false;
		return true;
	}
	return false;
}

/* ------------------------------------------------------------------ */
/* Sandbox                                                             */
/* ------------------------------------------------------------------ */

#define SANDBOX_ARGV_MAX 40
#define SANDBOX_STR_MAX 1100
#define SANDBOX_PARAM_MAX 6
#define SANDBOX_PROFILE_MAX 32768 /* the profiles are about 6 KiB; a larger file is refused */

/*
 * The command line of a sandboxed child (T-M4-06):
 *
 *   sandbox-exec -p <profile text> -D KEY=VALUE ... <program> <its arguments>
 *
 * sandbox-exec applies the profile to itself and then replaces itself with the
 * program, so the program and everything it starts stay inside the profile
 * and cannot leave it. The parameters carry the two names that are defined
 * once in ntfsmac/ctl_proto.h (the control socket and the privileged XPC
 * service) and the path of the program, so no profile repeats them. The control
 * socket is given twice, as written and with the symbolic links of its directory
 * resolved (/var/run is /private/var/run): the sandbox compares the path a process
 * connects to with the rule as spelled, so a spelling that the rule does not
 * have would not match (checked in the guest, audit M3). Applying the profile in the forked
 * child instead would call into libsandbox, which allocates memory, in a child
 * of a multi-threaded daemon.
 */
typedef struct sandbox_cmd {
	const char *path; /* what to exec: sandbox-exec, or the program itself */
	char *argv[SANDBOX_ARGV_MAX];
	char text[SANDBOX_PROFILE_MAX];
	char param[SANDBOX_PARAM_MAX][SANDBOX_STR_MAX];
} sandbox_cmd;

/*
 * Read a profile that is trusted: the file is opened without following a link, and the checks are
 * made on the open descriptor, so the file that was checked is the file that was read and nothing
 * can be swapped in between. It must be a regular file owned by `owner` that no one else can
 * write, and not larger than the buffer. The text is NUL-terminated.
 */
static bool profile_read(const char *path, uid_t owner, char *buf, size_t cap)
{
	struct stat st;
	size_t len = 0;
	bool ok = false;
	int fd = open(path, O_RDONLY | O_NOFOLLOW | O_CLOEXEC);

	if (fd < 0)
		return false;
	if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == owner
	    && (st.st_mode & (S_IWGRP | S_IWOTH)) == 0 && st.st_size > 0
	    && (uint64_t)st.st_size < cap) {
		for (;;) {
			ssize_t n = read(fd, buf + len, cap - 1u - len);

			if (n < 0 && errno == EINTR)
				continue;
			if (n <= 0) {
				ok = n == 0 && len == (size_t)st.st_size;
				break;
			}
			len += (size_t)n;
			if (len >= cap - 1u)
				break; /* the file grew: refuse it */
		}
	}
	close(fd);
	if (ok)
		buf[len] = '\0';
	return ok && memchr(buf, '\0', len) == NULL;
}

/* Where the profiles are, the tool, and who must own the profiles; NULL `*dir` means no sandbox. */
static void sandbox_settings(const ntfsmac_spawn_config *cfg, const char **dir, const char **tool,
			     uid_t *owner)
{
#if defined(NTFSMAC_TEST_SEAMS)
	*dir = cfg->sandbox_dir;
	*tool = cfg->sandbox_exec_path != NULL ? cfg->sandbox_exec_path : NTFSMAC_PATH_SANDBOX_EXEC;
	*owner = cfg->sandbox_owner;
#else
	(void)cfg;
#  if defined(__APPLE__)
	*dir = NTFSMAC_PATH_SANDBOX_DIR;
#  else
	*dir = NULL; /* no sandbox on this platform: the portable parts only */
#  endif
	*tool = NTFSMAC_PATH_SANDBOX_EXEC;
	*owner = 0;
#endif
}

/*
 * The control socket path with the links of its directories resolved; false if that cannot be
 * done. The socket's own directory (/var/run/ntfs-macos, T-M7-36) is made by the daemon at start,
 * so it exists when a child is started; where it does not (a host test), the deepest directory
 * that exists is resolved and the rest of the path is appended as written.
 */
static bool ctl_socket_real(char *out, size_t cap)
{
	const char *path = NTFSMAC_CTL_SOCKET_PATH;
	char dir[PATH_MAX], real[PATH_MAX];
	const char *rest;
	size_t dlen = strlen(path);
	int w;

	if (path[0] != '/' || dlen >= sizeof(dir))
		return false;
	memcpy(dir, path, dlen + 1);
	for (;;) {
		char *slash = strrchr(dir, '/');

		if (slash == NULL)
			return false;
		if (slash == dir) {
			snprintf(real, sizeof(real), "/");
			dlen = 0;
			break;
		}
		*slash = '\0';
		dlen = (size_t)(slash - dir);
		if (realpath(dir, real) != NULL)
			break;
		if (errno != ENOENT)
			return false;
	}
	rest = path + dlen + 1; /* the components below the resolved directory */
	w = snprintf(out, cap, "CTL_SOCKET_REAL=%s%s%s", real, strcmp(real, "/") == 0 ? "" : "/", rest);
	return w > 0 && (size_t)w < cap;
}

/*
 * `argv` is the program's own vector (argv[0] is its absolute path). Where there is no sandbox
 * the result is that vector unchanged. `worker` adds the parameters that only the worker profile
 * uses.
 */
static ntfsmac_dmn_status sandbox_wrap(const ntfsmac_spawn_config *cfg, const char *name,
				       bool worker, char *const *argv, sandbox_cmd *out)
{
	size_t n = 0, np = 0, i;
	char real[PATH_MAX], file[SANDBOX_STR_MAX];
	const char *dir, *tool;
	uid_t owner;
	int w;

	sandbox_settings(cfg, &dir, &tool, &owner);
	if (dir == NULL) {
		out->path = argv[0];
		for (i = 0; argv[i] != NULL; i++) {
			if (i >= SANDBOX_ARGV_MAX - 1u)
				return NTFSMAC_DMN_E_INVAL;
			out->argv[i] = argv[i];
		}
		out->argv[i] = NULL;
		return NTFSMAC_DMN_OK;
	}
	w = snprintf(file, sizeof(file), "%s/%s.sb", dir, name);
	if (w < 0 || (size_t)w >= sizeof(file) || !profile_read(file, owner, out->text, sizeof(out->text)))
		return NTFSMAC_DMN_E_DENIED;

	/* The profile names the program by the path the kernel resolves, so follow symlinks here. */
	if (realpath(argv[0], real) == NULL)
		return NTFSMAC_DMN_E_DENIED;
	w = snprintf(out->param[np++], SANDBOX_STR_MAX, "EXEC_PATH=%s", real);
	if (w < 0 || (size_t)w >= SANDBOX_STR_MAX)
		return NTFSMAC_DMN_E_DENIED;
	(void)snprintf(out->param[np++], SANDBOX_STR_MAX, "CTL_SOCKET=%s", NTFSMAC_CTL_SOCKET_PATH);
	if (!ctl_socket_real(out->param[np++], SANDBOX_STR_MAX))
		return NTFSMAC_DMN_E_DENIED;
	(void)snprintf(out->param[np++], SANDBOX_STR_MAX, "XPC_SERVICE=%s", NTFSMAC_CTL_XPC_SERVICE);
	if (worker) {
		(void)snprintf(out->param[np++], SANDBOX_STR_MAX, "USERMAPPING_PATH=%s",
			       NTFSMAC_USERMAPPING_PATH);
		(void)snprintf(out->param[np++], SANDBOX_STR_MAX, "USERMAPPING=%s",
			       cfg->usermapping ? "yes" : "no");
	}

	out->path = tool;
	out->argv[n++] = (char *)tool;
	out->argv[n++] = (char *)"-p";
	out->argv[n++] = out->text;
	for (i = 0; i < np; i++) {
		out->argv[n++] = (char *)"-D";
		out->argv[n++] = out->param[i];
	}
	for (i = 0; argv[i] != NULL; i++) {
		if (n >= SANDBOX_ARGV_MAX - 1u)
			return NTFSMAC_DMN_E_INVAL;
		out->argv[n++] = argv[i];
	}
	out->argv[n] = NULL;
	return NTFSMAC_DMN_OK;
}

/*
 * U6, found by the first run of the wired daemon (T-M4-08): a FUSE server started by a launchd
 * daemon lives in the system bootstrap domain, and the macFUSE mount service answers it
 * "unsatisfiedPeerCodeSigningRequirement" and mounts nothing. The same worker started by a root
 * process that sits in the user's session mounts (T-M4-01 ran that way). So the worker is started
 * through `launchctl asuser UID`, which adopts the bootstrap namespace of the user and leaves the
 * credentials alone, and a second step of this same program (`ntfsmacd --exec-as UID GID PROGRAM
 * ARGS`, ntfsmac_spawn_exec_as) drops from root to the console user the way ntfsmac_spawn_drop_privileges() does,
 * with the same descriptors, and starts the program. Nothing but launchctl and this program run
 * as root in the chain, before the sandbox is applied.
 */
#define LAUNCHCTL_PATH "/bin/launchctl"
_Static_assert(NTFSMAC_SESSION_ARGV_MAX == SANDBOX_ARGV_MAX + 8, "room for the sandbox command after 8 words");

bool ntfsmac_spawn_session_wrap(uid_t uid, gid_t gid, const char *path, char *const *argv,
				ntfsmac_session_wrap *w)
{
	size_t n = 0, i;
#if defined(__APPLE__)
	uint32_t size = (uint32_t)sizeof w->self;

	if (_NSGetExecutablePath(w->self, &size) != 0)
		return false;
#else
	return false;
#endif
	if (snprintf(w->uid, sizeof w->uid, "%lu", (unsigned long)uid) >= (int)sizeof w->uid ||
	    snprintf(w->gid, sizeof w->gid, "%lu", (unsigned long)gid) >= (int)sizeof w->gid)
		return false;
	w->argv[n++] = (char *)LAUNCHCTL_PATH;
	w->argv[n++] = (char *)"asuser";
	w->argv[n++] = w->uid;
	w->argv[n++] = w->self;
	w->argv[n++] = (char *)NTFSMAC_EXEC_AS_FLAG;
	w->argv[n++] = w->uid;
	w->argv[n++] = w->gid;
	w->argv[n++] = (char *)path;
	for (i = 1; argv[i] != NULL; i++) { /* argv[0] is `path` itself */
		if (n >= NTFSMAC_SESSION_ARGV_MAX - 1u)
			return false;
		w->argv[n++] = argv[i];
	}
	w->argv[n] = NULL;
	return true;
}

void ntfsmac_spawn_exec_as_env(char *const *old, char *env[NTFSMAC_EXEC_AS_ENV_MAX])
{
	static const char errfd[] = "NTFSMAC_ERRFD=";
	size_t ne = 0, k;

	env[ne++] = (char *)"PATH=/usr/bin:/bin";
	for (k = 0; old != NULL && old[k] != NULL; k++) {
		const char *e = old[k];
		size_t d;

		if (strncmp(e, errfd, sizeof errfd - 1u) != 0)
			continue;
		for (d = sizeof errfd - 1u; e[d] >= '0' && e[d] <= '9'; d++)
			;
		if (d > sizeof errfd - 1u && e[d] == '\0' && d - (sizeof errfd - 1u) <= 4u) {
			env[ne++] = old[k];
			break;
		}
	}
	env[ne] = NULL;
}

/*
 * `ntfsmacd --exec-as UID GID PROGRAM [ARG...]`: the second step of the chain above. Returns
 * only on failure (an exit code for main). Root only, and never to uid 0.
 */
int ntfsmac_spawn_exec_as(int argc, char **argv)
{
	char *end, *env[NTFSMAC_EXEC_AS_ENV_MAX];
	unsigned long u, g;

	if (argc < 5 || argv[1] == NULL || strcmp(argv[1], NTFSMAC_EXEC_AS_FLAG) != 0)
		return 2;
	errno = 0;
	u = strtoul(argv[2], &end, 10);
	if (errno != 0 || argv[2][0] == '\0' || *end != '\0' || u == 0 || u > 0xFFFFFFFEu)
		return 2;
	g = strtoul(argv[3], &end, 10);
	if (errno != 0 || argv[3][0] == '\0' || *end != '\0' || g == 0 || g > 0xFFFFFFFEu)
		return 2;
	if (argv[4][0] != '/')
		return 2;
	if (geteuid() != 0)
		return 126;
	if (ntfsmac_spawn_drop_privileges((uid_t)u, (gid_t)g) != 0)
		return 126;
	/* Defensive: launchctl asuser was not observed to reset the policy inherited from the daemon. */
	if (ntfsmac_spawn_io_passive() != 0)
		fprintf(stderr, "ntfsmacd --exec-as: passive disk I/O not set: %s\n", strerror(errno));
#if defined(NTFSMAC_TEST_SEAMS)
	/* T-M7-43 test seam (--worker-mount-delay): the program starts late, so its mount does too */
	{
		const char *dl = getenv(NTFSMAC_TEST_WORKER_DELAY_ENV);
		unsigned long ds;

		if (dl != NULL && dl[0] >= '1' && dl[0] <= '9') {
			errno = 0;
			ds = strtoul(dl, &end, 10);
			if (errno == 0 && *end == '\0' && ds <= NTFSMAC_TEST_WORKER_DELAY_MAX) {
				fprintf(stderr, "ntfsmacd --exec-as: test seam: the program starts in %lu s\n", ds);
				sleep((unsigned)ds);
			}
		}
	}
#endif
	ntfsmac_spawn_exec_as_env(environ, env);
	execve(argv[4], &argv[4], env);
	return 127;
}

/*
 * A child killed during its start or after it: SIGKILL to its group, then the bounded reap. A child
 * that is not reaped in time is handed to the list of unreaped children, never dropped (M7-F05,
 * T-M7-65). 0 when it has ended; else its pid, or -1 when the list was full and did not take it.
 */
static pid_t kill_and_reap(pid_t pid, uint64_t born)
{
	int st;

	(void)kill_group_of(pid, born);
	if (ntfsmac_reap_within(pid, REAP_WAIT_MS, &st, NULL) != NTFSMAC_REAP_RUNNING)
		return 0;
	return ntfsmac_mw_track_unreaped(pid) ? pid : -1;
}

/*
 * Start the child of `s`. OK: it became its program. E_IO: nothing ran (the fork failed, or its
 * copy of the daemon reported a failed exec and was killed). E_TIMEOUT: the exec status did not
 * come within the wait, or could not be read, so the program may have run; the child was killed.
 * `*unreaped` is not 0 when a killed child could not be reaped in time: its pid, handed to the list
 * of unreaped children (M7-F05), or -1 when that list was full.
 */
static ntfsmac_dmn_status launch(const launch_spec *s, const ntfsmac_spawn_config *cfg,
				 pid_t *pid_out, int *capture_rd, pid_t *unreaped)
{
	int devnull = -1, outp[2] = { -1, -1 }, stp[2] = { -1, -1 };
	int err_fd = -1;
	uint64_t born;
	pid_t pid;
	size_t i;
	int e = 0;
	ssize_t n;
	uint64_t end;
	const char *path = s->path;
	char *const *argv = s->argv;
	bool drop = s->drop;
	ntfsmac_session_wrap wrap;
#if defined(__APPLE__)
	posix_spawnattr_t attr;
	posix_spawn_file_actions_t fa;
	bool attr_ok = false, fa_ok = false;
#else
	int max_fd;
#endif

	(void)cfg; /* read by the test seams only */
	*pid_out = -1;
	*unreaped = 0;
	if (capture_rd != NULL)
		*capture_rd = -1;
	if (s->drop && s->user_session) {
		if (!ntfsmac_spawn_session_wrap(s->uid, s->gid, s->path, s->argv, &wrap))
			return NTFSMAC_DMN_E_INVAL;
		path = LAUNCHCTL_PATH;
		argv = wrap.argv;
		drop = false; /* root until the --exec-as step */
	}
#if !defined(__APPLE__)
	{
		long m = sysconf(_SC_OPEN_MAX);

		max_fd = (m < 0 || m > SPAWN_FD_MAX) ? SPAWN_FD_MAX : (int)m;
	}
#endif

	pthread_mutex_lock(&g_lock);
	devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
	devnull = fd_high(devnull);
	if (devnull < 0 || pipe_cloexec(stp) != 0 || (s->capture && pipe_cloexec(outp) != 0)) {
		e = errno ? errno : EMFILE;
		goto fail_locked;
	}
	if (s->err_fd >= 0) {
		err_fd = s->err_fd;
	} else {
		err_fd = devnull;
	}
#if defined(__APPLE__)
	if (posix_spawnattr_init(&attr) != 0) {
		e = ENOMEM;
		goto fail_locked;
	}
	attr_ok = true;
	if (posix_spawn_file_actions_init(&fa) != 0) {
		e = ENOMEM;
		goto fail_locked;
	}
	fa_ok = true;
	e = posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETEXEC | POSIX_SPAWN_CLOEXEC_DEFAULT);
	for (i = 0; e == 0 && i < 3; i++)
		e = posix_spawn_file_actions_addinherit_np(&fa, (int)i);
	for (i = 0; e == 0 && i < s->nkeep; i++)
		e = posix_spawn_file_actions_addinherit_np(&fa, s->keep[i]);
	if (e != 0)
		goto fail_locked;
#endif
	pid = fork();
	if (pid < 0) {
		e = errno;
		goto fail_locked;
	}
	if (pid == 0) {
		/* Child. Only calls that are safe after fork until the exec. */
		int dummy;

		(void)setpgid(0, 0);
		reset_signals();
		(void)ntfsmac_spawn_io_passive();
		if (dup2(devnull, 0) < 0 || dup2(s->capture ? outp[1] : devnull, 1) < 0
		    || dup2(err_fd, 2) < 0) {
			dummy = errno;
			goto child_fail;
		}
		if (drop && ntfsmac_spawn_drop_privileges(s->uid, s->gid) != 0) {
			dummy = EPERM;
			goto child_fail;
		}
		for (i = 0; i < s->nkeep; i++) {
			if (fcntl(s->keep[i], F_SETFD, 0) != 0) {
				dummy = errno;
				goto child_fail;
			}
		}
#if defined(NTFSMAC_TEST_SEAMS)
		if (cfg->exec_hold_ms != 0)
			(void)poll(NULL, 0, (int)cfg->exec_hold_ms); /* U-SPN-44: the exec status comes late */
#endif
#if defined(__APPLE__)
		dummy = posix_spawn(NULL, path, &fa, &attr, argv, s->envp);
#else
		{
			int fd;

			for (fd = 3; fd < max_fd; fd++) {
				bool keep = (fd == stp[1]);

				for (i = 0; i < s->nkeep; i++)
					if (s->keep[i] == fd)
						keep = true;
				if (!keep)
					(void)close(fd);
			}
			execve(path, argv, s->envp);
			dummy = errno;
		}
#endif
child_fail:
		/* The exec failed (or an earlier step did): report errno and stop. */
		if (write(stp[1], &dummy, sizeof(dummy)) < 0) {
			/* nothing more can be done */
		}
		_exit(127);
	}
	/* Parent. */
#if defined(__APPLE__)
	posix_spawn_file_actions_destroy(&fa);
	posix_spawnattr_destroy(&attr);
#endif
	close_fd(&devnull);
	close_fd(&stp[1]);
	close_fd(&outp[1]);
	pthread_mutex_unlock(&g_lock);

	/* The child set the group itself; do it here too so that it exists at once. */
	(void)setpgid(pid, pid);
	born = ntfsmac_proc_born(pid);

	/* The pipe closes at a good exec; a number arrives when anything failed. */
	{
		uint64_t wait_ms = EXEC_STATUS_WAIT_MS;

#if defined(NTFSMAC_TEST_SEAMS)
		if (cfg->exec_wait_ms != 0)
			wait_ms = cfg->exec_wait_ms;
#endif
		end = now_ms() + wait_ms;
	}
	for (;;) {
		uint64_t now = now_ms();

		if (now >= end) {
			/*
			 * No status in time: the exec may have happened (a copy of the write end that
			 * another spawn took, or the bound itself), so the program may have run.
			 */
			*unreaped = kill_and_reap(pid, born);
			close_fd(&stp[0]);
			close_fd(&outp[0]);
			return NTFSMAC_DMN_E_TIMEOUT;
		}
		if (wait_readable(stp[0], end - now) > 0)
			break;
	}
	do {
		n = read(stp[0], &e, sizeof(e));
	} while (n < 0 && errno == EINTR);
	close_fd(&stp[0]);
	if (n != 0) {
		/*
		 * A number: the child did not become the program, nothing ran. A read error: as for
		 * no status, the program may have run.
		 */
		*unreaped = kill_and_reap(pid, born);
		close_fd(&outp[0]);
		return n > 0 ? NTFSMAC_DMN_E_IO : NTFSMAC_DMN_E_TIMEOUT;
	}
	*pid_out = pid;
	if (capture_rd != NULL)
		*capture_rd = outp[0];
	else
		close_fd(&outp[0]);
	return NTFSMAC_DMN_OK;

fail_locked:
#if defined(__APPLE__)
	if (fa_ok)
		posix_spawn_file_actions_destroy(&fa);
	if (attr_ok)
		posix_spawnattr_destroy(&attr);
#endif
	close_fd(&devnull);
	close_fd(&stp[0]);
	close_fd(&stp[1]);
	close_fd(&outp[0]);
	close_fd(&outp[1]);
	pthread_mutex_unlock(&g_lock);
	return NTFSMAC_DMN_E_IO;
}

/* ------------------------------------------------------------------ */
/* Probe                                                               */
/* ------------------------------------------------------------------ */

static char *const g_env_min[] = { (char *)"PATH=/usr/bin:/bin", NULL };

/*
 * Read the child's stdout until end of file, `cap` bytes or the deadline.
 * Returns 0 for end of file, 1 on overflow, 2 on the deadline, -1 on error.
 * For volmark `progress` is non-NULL: it is told each byte read.
 */
static int read_output(int fd, char *buf, size_t cap, size_t *len, uint64_t *deadline,
		       void (*progress)(char c, uint64_t *deadline, void *arg), void *arg)
{
	*len = 0;
	for (;;) {
		uint64_t now = now_ms();
		int r;

		if (now >= *deadline)
			return 2;
		r = wait_readable(fd, *deadline - now);
		if (r < 0)
			return -1;
		if (r == 0)
			continue;
		{
			char tmp[256];
			ssize_t n = read(fd, tmp, sizeof(tmp));
			ssize_t k;

			if (n < 0) {
				if (errno == EINTR || errno == EAGAIN)
					continue;
				return -1;
			}
			if (n == 0)
				return 0;
			for (k = 0; k < n; k++) {
				if (progress != NULL)
					progress(tmp[k], deadline, arg);
				if (buf != NULL) {
					if (*len >= cap)
						return 1;
					buf[(*len)++] = tmp[k];
				}
			}
		}
	}
}

ntfsmac_dmn_status ntfsmac_spawn_probe(const ntfsmac_probe_run *run,
				       ntfsmac_probe_verdict *verdict)
{
	ntfsmac_spawn_config cfg;
	ntfsmac_dmn_status st;
	launch_spec ls;
	sandbox_cmd sb;
	char fdarg[16];
	char *argv[4];
	int keep[1];
	uint64_t born;
	pid_t pid;
	int rfd, rc, wst = 0;
	bool drop = false;
	ntfsmac_reap r;
	pid_t unreaped;
	uint64_t deadline;
	size_t len;
	char *buf;

	if (verdict == NULL)
		return NTFSMAC_DMN_E_INVAL;
	ntfsmac_probe_verdict_unknown(verdict);
	if (run == NULL || run->device_fd < 3 || run->device_fd > MAX_FD || run->timeout_s == 0)
		return NTFSMAC_DMN_E_INVAL;
	config_get(&cfg);
	if (!privileges_ok(cfg.unpriv_uid, cfg.unpriv_gid, &drop))
		return NTFSMAC_DMN_E_DENIED;

	snprintf(fdarg, sizeof(fdarg), "%d", run->device_fd);
	argv[0] = (char *)cfg.probe_path;
	argv[1] = (char *)"--fd";
	argv[2] = fdarg;
	argv[3] = NULL;
	keep[0] = run->device_fd;
	st = sandbox_wrap(&cfg, "probe", false, argv, &sb);
	if (st != NTFSMAC_DMN_OK)
		return st;
	memset(&ls, 0, sizeof(ls));
	ls.path = sb.path;
	ls.argv = sb.argv;
	ls.envp = g_env_min;
	ls.keep = keep;
	ls.nkeep = 1;
	ls.capture = true;
	ls.err_fd = cfg.child_stderr_fd;
	ls.drop = drop;
	ls.uid = cfg.unpriv_uid;
	ls.gid = cfg.unpriv_gid;

	st = launch(&ls, &cfg, &pid, &rfd, &unreaped);
	if (st != NTFSMAC_DMN_OK)
		return st; /* a killed child that is not reaped is in the list (M7-F05) */
	born = ntfsmac_proc_born(pid);

	buf = malloc(NTFSMAC_PROBE_MAX_JSON_BYTES);
	if (buf == NULL) {
		(void)kill_and_reap(pid, born);
		close(rfd);
		return NTFSMAC_DMN_E_IO;
	}
	deadline = now_ms() + (uint64_t)run->timeout_s * 1000u;
	rc = read_output(rfd, buf, NTFSMAC_PROBE_MAX_JSON_BYTES, &len, &deadline, NULL, NULL);
	close(rfd);
	if (rc == 2) {
		(void)kill_and_reap(pid, born);
		free(buf);
		return NTFSMAC_DMN_E_TIMEOUT;
	}
	if (rc != 0) { /* overflow or read error */
		(void)kill_and_reap(pid, born);
		free(buf);
		return NTFSMAC_DMN_E_IO;
	}
	/* End of output: the probe is about to exit. Wait for it within the deadline. */
	r = reap_exit(&cfg, pid, deadline, &wst);
	if (r == NTFSMAC_REAP_RUNNING) {
		(void)kill_and_reap(pid, born);
		free(buf);
		return NTFSMAC_DMN_E_TIMEOUT;
	}
	if (r == NTFSMAC_REAP_LOST || !WIFEXITED(wst) || WEXITSTATUS(wst) != 0) {
		free(buf);
		return NTFSMAC_DMN_E_IO;
	}
	if (ntfsmac_probe_parse(buf, len, verdict) != NTFSMAC_PROBE_OK) {
		free(buf);
		return NTFSMAC_DMN_E_IO; /* the parser left `verdict` as `unknown` */
	}
	free(buf);
	return NTFSMAC_DMN_OK;
}

/* ------------------------------------------------------------------ */
/* Volmark                                                             */
/* ------------------------------------------------------------------ */

/*
 * The go handshake (M7-F08, ARCHITECTURE.md section 3.6). Volmark prints `w`, then reads one byte
 * from the go pipe and starts its write only if that byte is `g`. The daemon sends the byte from
 * the thread that reads `w`, and only while the first limit has not run out; from then on the
 * further limit applies and a kill may cut a write (`go_sent`). When the first limit runs out the
 * daemon closes the pipe before it sends SIGKILL, so volmark reads end of file and writes nothing.
 * The kill and the decision whether a write may have begun are made on this one thread, after the
 * read loop: they cannot disagree.
 */
typedef struct volmark_watch {
	bool saw_w;
	bool go_sent; /* the go byte is in the pipe: volmark may have begun to write */
	bool saw_d;
	unsigned write_wait_s;
	int go_fd;    /* write end of the go pipe; -1 once closed */
} volmark_watch;

static void volmark_progress(char c, uint64_t *deadline, void *arg)
{
	volmark_watch *w = arg;

	if (c == 'w' && !w->saw_w) {
		uint64_t now = now_ms();
		ssize_t n;

		w->saw_w = true;
		if (now >= *deadline)
			return; /* no time left: no go byte; the read loop ends at the deadline */
		do {
			n = write(w->go_fd, "g", 1);
		} while (n < 0 && errno == EINTR);
		if (n != 1) {
			/* Not delivered (volmark is gone): it reads end of file and writes nothing. */
			close_fd(&w->go_fd);
			return;
		}
		/* From the go byte on the write may begin: a new, longer limit. */
		w->go_sent = true;
		*deadline = now + (uint64_t)w->write_wait_s * 1000u;
	} else if (c == 'd') {
		w->saw_d = true;
	}
}

ntfsmac_volmark_effect ntfsmac_volmark_classify(int exit_code)
{
	switch (exit_code) {
	case -1: /* stopped before the go byte */
	case -3: /* not run */
	case 2:  /* usage */
	case 3:  /* the descriptor, no memory, or no go byte */
	case 10: /* the volume was refused */
	case 11: /* flags, `set` */
	case 13: /* flags, the other commands */
		return NTFSMAC_VOLMARK_WROTE_NOTHING;
	case NTFSMAC_VOLMARK_EXIT_BINDING:
		return NTFSMAC_VOLMARK_WRONG_DEVICE;
	default: /* also a code that nobody knows: in doubt it may have written */
		return NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN;
	}
}

int ntfsmac_volmark_result(int code, bool go_sent)
{
	if (code == 0 || code == 12 || code == 14) /* volmark's own codes for a run that got to its write */
		return code;
	if (ntfsmac_volmark_classify(code) == NTFSMAC_VOLMARK_MAY_HAVE_WRITTEN)
		return go_sent ? code : -1; /* not a code of volmark: only the go byte decides */
	return go_sent ? -2 : code;
}

ntfsmac_dmn_status ntfsmac_spawn_volmark_op(const ntfsmac_volmark_run *run,
					    ntfsmac_volmark_op op, int *exit_code)
{
	ntfsmac_spawn_config cfg;
	ntfsmac_dmn_status st;
	launch_spec ls;
	sandbox_cmd sb;
	volmark_watch w;
	char fdarg[16], gofdarg[16], serial[24], sectors[24];
	char *argv[11];
	int keep[2], gop[2] = { -1, -1 };
	uint64_t born;
	pid_t pid;
	int rfd, rc, wst = 0;
	bool drop = false;
	ntfsmac_reap r;
	pid_t unreaped;
	uint64_t deadline;
	size_t len;

	if (exit_code == NULL)
		return NTFSMAC_DMN_E_INVAL;
	*exit_code = -3;
	if (op != NTFSMAC_VOLMARK_SET && op != NTFSMAC_VOLMARK_CLEAR && op != NTFSMAC_VOLMARK_CLEAR_REPAIR &&
	    op != NTFSMAC_VOLMARK_SYNC_MIRROR)
		return NTFSMAC_DMN_E_INVAL;
	if (run == NULL || run->device_fd < 3 || run->device_fd > MAX_FD || run->timeout_s == 0
	    || run->total_sectors == 0 || run->total_sectors > UINT64_C(0x7fffffffffffffff))
		return NTFSMAC_DMN_E_INVAL;
	config_get(&cfg);
	if (!privileges_ok(cfg.unpriv_uid, cfg.unpriv_gid, &drop))
		return NTFSMAC_DMN_E_DENIED;

	/* The go pipe (M7-F08): volmark gets the read end, the write end stays here. */
	pthread_mutex_lock(&g_lock);
	rc = pipe_cloexec(gop);
	pthread_mutex_unlock(&g_lock);
	if (rc != 0)
		return NTFSMAC_DMN_E_IO; /* nothing ran: -3 */
	if (gop[0] > MAX_FD) {
		close_fd(&gop[0]);
		close_fd(&gop[1]);
		return NTFSMAC_DMN_E_IO;
	}

	/* Both numbers are formatted here from integers (ARCHITECTURE.md section 3.6). */
	snprintf(fdarg, sizeof(fdarg), "%d", run->device_fd);
	snprintf(gofdarg, sizeof(gofdarg), "%d", gop[0]);
	snprintf(serial, sizeof(serial), "%016" PRIX64, run->serial);
	snprintf(sectors, sizeof(sectors), "%" PRIu64, run->total_sectors);
	argv[0] = (char *)cfg.volmark_path;
	argv[1] = (char *)(op == NTFSMAC_VOLMARK_SET		? "set"
			   : op == NTFSMAC_VOLMARK_CLEAR	? "clear"
			   : op == NTFSMAC_VOLMARK_SYNC_MIRROR ? "sync-mirror"
								: "clear-repair");
	argv[2] = (char *)"--fd";
	argv[3] = fdarg;
	argv[4] = (char *)"--expect-serial";
	argv[5] = serial;
	argv[6] = (char *)"--expect-sectors";
	argv[7] = sectors;
	argv[8] = (char *)"--go-fd";
	argv[9] = gofdarg;
	argv[10] = NULL;
	keep[0] = run->device_fd;
	keep[1] = gop[0];
	st = sandbox_wrap(&cfg, "volmark", false, argv, &sb);
	if (st != NTFSMAC_DMN_OK) {
		close_fd(&gop[0]);
		close_fd(&gop[1]);
		return st;
	}
	memset(&ls, 0, sizeof(ls));
	ls.path = sb.path;
	ls.argv = sb.argv;
	ls.envp = g_env_min;
	ls.keep = keep;
	ls.nkeep = 2;
	ls.capture = true;
	ls.err_fd = cfg.child_stderr_fd;
	ls.drop = drop;
	ls.uid = cfg.unpriv_uid;
	ls.gid = cfg.unpriv_gid;

	st = launch(&ls, &cfg, &pid, &rfd, &unreaped);
	close_fd(&gop[0]);
	if (st != NTFSMAC_DMN_OK)
		close_fd(&gop[1]); /* before anything else: a volmark that runs reads end of file */
	if (unreaped != 0) {
		/* Killed during its start and not reaped: it may still hold the device (M7-F05). */
		*exit_code = -4;
		return NTFSMAC_DMN_E_BUSY;
	}
	if (st == NTFSMAC_DMN_E_TIMEOUT) {
		/*
		 * The exec status did not come: volmark may have run, but no go byte was sent, so it
		 * wrote nothing (M7-F05, M7-F08).
		 */
		*exit_code = -1;
		return st;
	}
	if (st != NTFSMAC_DMN_OK)
		return st; /* nothing ran: -3 */
	born = ntfsmac_proc_born(pid);

	memset(&w, 0, sizeof(w));
	w.write_wait_s = cfg.volmark_write_wait_s;
	w.go_fd = gop[1];
	deadline = now_ms() + (uint64_t)run->timeout_s * 1000u;
#if defined(NTFSMAC_TEST_SEAMS)
	if (cfg.volmark_read_hold_ms != 0)
		sleep_ms(cfg.volmark_read_hold_ms); /* U-SPN-45: `w` waits unread in the pipe */
#endif
	/* Until the go byte, the time limit is `timeout_s` and a kill cannot cut a write. */
	rc = read_output(rfd, NULL, 0, &len, &deadline, volmark_progress, &w);
	close(rfd);
	if (rc == 0) {
		/* End of output: wait for the exit within the same deadline. */
		r = reap_exit(&cfg, pid, deadline, &wst);
		if (r == NTFSMAC_REAP_DONE) {
			close_fd(&w.go_fd);
			/* The log keeps the real code: the result may be -1 or -2 in its place. */
			*exit_code = ntfsmac_volmark_result(exit_code_of(wst), w.go_sent);
			if (WIFSIGNALED(wst))
				NTFSMAC_LOGW("volmark died by signal %d %s the go byte", WTERMSIG(wst),
					     w.go_sent ? "after" : "before");
			else if (*exit_code != 0)
				NTFSMAC_LOGW("volmark exited with status %d %s the go byte", WEXITSTATUS(wst),
					     w.go_sent ? "after" : "before");
			return *exit_code == 0 ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_IO;
		}
		if (r == NTFSMAC_REAP_LOST) {
			close_fd(&w.go_fd);
			*exit_code = w.go_sent ? -2 : -1;
			return NTFSMAC_DMN_E_IO;
		}
		rc = 2; /* the deadline has passed */
	}
	/* No go byte after this point: a volmark that waits for it reads end of file, then the kill. */
	close_fd(&w.go_fd);
	(void)kill_group_of(pid, born);
	if (ntfsmac_reap_within(pid, REAP_WAIT_MS, &wst, NULL) == NTFSMAC_REAP_RUNNING) {
		/*
		 * Still not gone after SIGKILL: a process that may yet write to the device. It is reaped
		 * later from the list of unreaped children (T-M7-30), so that it does not stay a zombie.
		 */
		ntfsmac_mw_track_unreaped(pid);
		*exit_code = -4;
		return NTFSMAC_DMN_E_BUSY;
	}
	/* Killed: a write may have been cut only if the go byte was sent. */
	*exit_code = w.go_sent ? -2 : -1;
	return rc == 2 ? NTFSMAC_DMN_E_TIMEOUT : NTFSMAC_DMN_E_IO;
}

ntfsmac_dmn_status ntfsmac_spawn_volmark(const ntfsmac_volmark_run *run, bool set,
					 int *exit_code)
{
	return ntfsmac_spawn_volmark_op(run, set ? NTFSMAC_VOLMARK_SET : NTFSMAC_VOLMARK_CLEAR,
					exit_code);
}

/* ------------------------------------------------------------------ */
/* Mount table                                                         */
/* ------------------------------------------------------------------ */

#if defined(__APPLE__)

/* The rows of the one reader (mounts.h) whose mount point is `mount_point`; no call into a file system. */
static ntfsmac_dmn_status mount_lookup_system(const char *mount_point, ntfsmac_mount_row *rows,
					      size_t cap, size_t *nrows)
{
	struct statfs *fs = NULL;
	ntfsmac_dmn_status st;
	int n = 0, i;

	*nrows = 0;
	st = ntfsmac_mounts_read(&fs, &n);
	if (st != NTFSMAC_DMN_OK)
		return st;
	for (i = 0; i < n; i++) {
		if (strcmp(fs[i].f_mntonname, mount_point) != 0)
			continue;
		if (*nrows < cap) {
			ntfsmac_mount_row *r = &rows[*nrows];

			r->fuse = ntfsmac_mw_fstype_is_fuse(fs[i].f_fstypename);
			r->owner = fs[i].f_owner;
			memcpy(&r->id, &fs[i].f_fsid, sizeof r->id);
			r->read_only = (fs[i].f_flags & MNT_RDONLY) != 0;
		}
		(*nrows)++;
	}
	free(fs);
	return NTFSMAC_DMN_OK;
}

#else /* Linux: /proc/self/mountinfo, for tests */

/* mountinfo writes a space as \040 and similar; undo the octal escapes. */
static void unescape_octal(char *s)
{
	char *o = s;

	while (*s != '\0') {
		if (s[0] == '\\' && s[1] >= '0' && s[1] <= '3' && s[2] >= '0' && s[2] <= '7'
		    && s[3] >= '0' && s[3] <= '7') {
			*o++ = (char)(((s[1] - '0') << 6) | ((s[2] - '0') << 3) | (s[3] - '0'));
			s += 4;
		} else {
			*o++ = *s++;
		}
	}
	*o = '\0';
}

/*
 * mountinfo names no owner: the rows have owner (uid_t)-1, which is never a worker's user, so no
 * mount is taken here; the Linux build only serves tests of the portable parts, with a fake.
 */
static ntfsmac_dmn_status mount_lookup_system(const char *mount_point, ntfsmac_mount_row *rows,
					      size_t cap, size_t *nrows)
{
	FILE *f = fopen("/proc/self/mountinfo", "r");
	char line[4096];

	*nrows = 0;
	if (f == NULL)
		return NTFSMAC_DMN_E_IO;
	while (fgets(line, sizeof(line), f) != NULL) {
		char *p = line, *field[6];
		int i;

		for (i = 0; i < 6; i++) {
			field[i] = strsep(&p, " ");
			if (field[i] == NULL)
				break;
		}
		if (i < 6)
			continue;
		unescape_octal(field[4]);
		if (strcmp(field[4], mount_point) == 0) {
			char *opts = field[5], *tok;
			bool ro = false;

			while ((tok = strsep(&opts, ",")) != NULL) {
				if (strcmp(tok, "ro") == 0)
					ro = true;
			}
			if (*nrows < cap) {
				memset(&rows[*nrows], 0, sizeof rows[*nrows]);
				rows[*nrows].owner = (uid_t)-1;
				rows[*nrows].read_only = ro;
				rows[*nrows].id = (uint64_t)strtoull(field[0], NULL, 10);
			}
			(*nrows)++;
		}
	}
	fclose(f);
	return NTFSMAC_DMN_OK;
}

#endif

/* ------------------------------------------------------------------ */
/* Worker                                                              */
/* ------------------------------------------------------------------ */

/*
 * The check of ARCHITECTURE.md section 3.3 for `usermapping=`: the daemon opens the file itself,
 * checks the descriptor, reads and parses it. True only for a file it accepted (`um->fd` is then
 * open); otherwise the reason is logged, with the line number for a content refusal, and the mount
 * goes ahead without the option.
 */
static void usermapping_target(const ntfsmac_spawn_config *cfg, const char **path, uid_t *owner)
{
	*path = NTFSMAC_USERMAPPING_PATH;
	*owner = 0;
#if defined(NTFSMAC_TEST_SEAMS)
	if (cfg->usermapping_path != NULL) {
		*path = cfg->usermapping_path;
		*owner = cfg->usermapping_owner;
	}
#else
	(void)cfg;
#endif
}

static bool usermapping_accept(const ntfsmac_spawn_config *cfg, ntfsmac_usermap_file *um)
{
	const char *path;
	uid_t owner;
	unsigned line = 0;
	ntfsmac_usermap_parse p = NTFSMAC_USERMAP_P_OK;
	ntfsmac_usermap_verdict v;

	usermapping_target(cfg, &path, &owner);
	v = ntfsmac_usermap_file_open(path, owner, um, &line, &p);
	if (v == NTFSMAC_USERMAP_V_ENABLE)
		return true;
	if (v == NTFSMAC_USERMAP_V_PARSE && line != 0)
		NTFSMAC_LOGW("usermapping= not used: %s line %u: %s", path, line,
			     ntfsmac_usermap_parse_str(p));
	else if (v == NTFSMAC_USERMAP_V_PARSE)
		NTFSMAC_LOGW("usermapping= not used: %s: %s", path, ntfsmac_usermap_parse_str(p));
	else
		NTFSMAC_LOGW("usermapping= not used: %s: %s", path, ntfsmac_usermap_verdict_str(v));
	return false;
}

static void child_note_exit(ntfsmac_child *child, int wst)
{
	if (WIFEXITED(wst)) {
		child->exit_kind = NTFSMAC_CHILD_EXIT_CODE;
		child->exit_code = WEXITSTATUS(wst);
	} else if (WIFSIGNALED(wst)) {
		child->exit_kind = NTFSMAC_CHILD_EXIT_SIGNAL;
		child->exit_code = WTERMSIG(wst);
	}
}

void ntfsmac_child_exit_text(const ntfsmac_child *child, char *buf, size_t cap)
{
	if (buf == NULL || cap == 0)
		return;
	if (child != NULL && child->exit_kind == NTFSMAC_CHILD_EXIT_CODE)
		snprintf(buf, cap, "exited with status %d", child->exit_code);
	else if (child != NULL && child->exit_kind == NTFSMAC_CHILD_EXIT_SIGNAL)
		snprintf(buf, cap, "was killed by signal %d", child->exit_code);
	else
		snprintf(buf, cap, "ended with an unknown status");
}

bool ntfsmac_spawn_retry_wanted(ntfsmac_dmn_status st, const ntfsmac_child *child)
{
	return st == NTFSMAC_DMN_E_IO && child != NULL && child->pid <= 1
	       && child->exit_kind == NTFSMAC_CHILD_EXIT_CODE
	       && child->exit_code == NTFSMAC_WORKER_EXIT_FUSE_REFUSED;
}

bool ntfsmac_spawn_retry_device_ok(ntfsmac_child *child)
{
	unsigned killed = 0;

	if (child == NULL || child->leftovers_killed != 0 || child->look_unknown)
		return false;
	/* the check can set `look_unknown` too, and still end with a free device */
	return ntfsmac_child_device_check(child, &killed) == NTFSMAC_DMN_OK && killed == 0
	       && !child->look_unknown;
}

/*
 * The worker is gone: its leftovers may not keep the device. One look, no wait: only the check
 * before the volume is reported detached waits, and its status says whether the device is free.
 * What that check cannot see any more stays in the handle: the number of killed leftovers, and
 * whether this look could not tell if there was one (`look_unknown`, set by device_free()).
 */
static void worker_gone(ntfsmac_child *child, pid_t worker_pid)
{
	if (child->dev_known)
		(void)device_free(child, worker_pid, false, &child->leftovers_killed);
}

/* The checks of a worker run that need no process: the fields, then the mount point's leaf. */
static bool worker_run_ok(const ntfsmac_worker_run *run, const char **leaf)
{
	if (run == NULL || run->mount_point == NULL || run->mount_wait_s == 0
	    || run->device_fd < NTFSMAC_WORKER_FD_MIN || run->device_fd > NTFSMAC_WORKER_FD_MAX
	    || run->errfd_write == run->device_fd || run->errfd_write < -1
	    || (run->errfd_write >= 0 && (run->errfd_write < 3 || run->errfd_write > MAX_FD)))
		return false;
	/* T-M7-31: the confirmation reads the other end of the worker's own channel */
	if (run->ew != NULL && (run->errfd_write < 0 || run->errfd_read < 3 || run->errfd_read > MAX_FD ||
				run->errfd_read == run->errfd_write || run->errfd_read == run->device_fd))
		return false;
	if (strncmp(run->mount_point, NTFSMAC_VOLUMES_PREFIX, sizeof(NTFSMAC_VOLUMES_PREFIX) - 1u) != 0)
		return false;
	*leaf = run->mount_point + (sizeof(NTFSMAC_VOLUMES_PREFIX) - 1u);
	return true;
}

/*
 * Build the worker vector into `av` and pass it through argv_check(). E_DENIED when either refuses, and only
 * then: the log names the rule, never a value of the vector (the mount point has the volume's label in it).
 * `text_only` checks the text rules only (ntfsmac_argv_check_text()), not the access mode of the
 * descriptor: the check before the session holds the read-only probe descriptor, and the session
 * opens the read/write one later. The spawn always runs the full check on the descriptor it passes.
 */
static ntfsmac_dmn_status worker_vector(const ntfsmac_spawn_config *cfg, const ntfsmac_worker_run *run,
					const char *leaf, bool usermapping, bool text_only,
					ntfsmac_worker_argv *av)
{
	ntfsmac_options_input in;
	ntfsmac_argv_expect expect;
	ntfsmac_policy_decision decision = run->read_only ? NTFSMAC_POLICY_RO : NTFSMAC_POLICY_RW;
	ntfsmac_options_status ost;
	ntfsmac_argv_status ast;

	memset(&in, 0, sizeof(in));
	in.worker_path = cfg->worker_path;
	in.device_fd = run->device_fd;
	in.leaf = leaf;
	in.decision = decision;
	in.console_uid = (uint32_t)run->console_uid;
	in.console_gid = (uint32_t)run->console_gid;
	in.hide_hid_files = cfg->hide_hid_files;
	in.permissions = cfg->permissions;
	in.usermapping = usermapping;
	ost = ntfsmac_options_build(&in, av);
	if (ost != NTFSMAC_OPTIONS_OK) {
		NTFSMAC_LOGE("the arguments of the worker are refused: option builder, status %d", (int)ost);
		return NTFSMAC_DMN_E_DENIED;
	}

	memset(&expect, 0, sizeof(expect));
	expect.worker_path = cfg->worker_path;
	expect.leaf = leaf;
	expect.decision = decision;
	expect.console_uid = (uint32_t)run->console_uid;
	expect.console_gid = (uint32_t)run->console_gid;
	ast = text_only ? ntfsmac_argv_check_text(av->argv, NTFSMAC_WORKER_ARGC, &expect)
			: ntfsmac_argv_check(av->argv, NTFSMAC_WORKER_ARGC, &expect);
	if (ast != NTFSMAC_ARGV_OK) {
		const char *rule = ntfsmac_argv_status_name(ast);

		NTFSMAC_LOGE("the arguments of the worker are refused: rule %s", rule != NULL ? rule : "unknown");
		return NTFSMAC_DMN_E_DENIED;
	}
	return NTFSMAC_DMN_OK;
}

/*
 * The rights and the sandbox profile for a worker. A refusal is E_IO, logged here, in the check before the
 * session and at the start: E_DENIED would say that the arguments are wrong (reason `argv_rejected`).
 */
static bool worker_privileges_ok(const ntfsmac_worker_run *run, bool *drop)
{
	if (privileges_ok(run->console_uid, run->console_gid, drop))
		return true;
	NTFSMAC_LOGE("the worker cannot be started as uid %u: missing rights", (unsigned)run->console_uid);
	return false;
}

static ntfsmac_dmn_status worker_sandbox(const ntfsmac_spawn_config *cfg, char *const *argv, sandbox_cmd *sb)
{
	ntfsmac_dmn_status st = sandbox_wrap(cfg, "worker", true, argv, sb);

	if (st == NTFSMAC_DMN_OK)
		return NTFSMAC_DMN_OK;
	NTFSMAC_LOGE("the worker cannot be put in its sandbox (%s)", ntfsmac_dmn_status_name(st));
	return NTFSMAC_DMN_E_IO;
}

ntfsmac_dmn_status ntfsmac_spawn_worker_check(const ntfsmac_worker_run *run)
{
	ntfsmac_spawn_config cfg;
	ntfsmac_worker_argv av;
	ntfsmac_dmn_status st;
	sandbox_cmd *sb;
	char *argv[NTFSMAC_WORKER_ARGC + 1];
	const char *leaf = NULL;
	bool drop = false;
	size_t i;

	if (!worker_run_ok(run, &leaf))
		return NTFSMAC_DMN_E_INVAL;
	config_get(&cfg);
	if (!worker_privileges_ok(run, &drop))
		return NTFSMAC_DMN_E_IO;
	cfg.usermapping = false;
	st = worker_vector(&cfg, run, leaf, false, true, &av);
	if (st != NTFSMAC_DMN_OK)
		return st;
	/* the program and its profile, as the spawn takes them; nothing starts */
	if (access(cfg.worker_path, X_OK) != 0)
		return NTFSMAC_DMN_E_IO;
	for (i = 0; i < NTFSMAC_WORKER_ARGC; i++)
		argv[i] = (char *)av.argv[i];
	argv[NTFSMAC_WORKER_ARGC] = NULL;
	sb = malloc(sizeof *sb);
	if (sb == NULL)
		return NTFSMAC_DMN_E_IO;
	st = worker_sandbox(&cfg, argv, sb);
	free(sb);
	return st;
}

/*
 * T-M7-31: is the mount at the mount point the worker's? Exactly one row, a FUSE mount, owned by
 * the worker's user, and an f_fsid that was not at the path before the spawn (`before`). A mount
 * that another libfuse program of the same user made has the same type and owner (and source
 * name), so the f_fsid taken before the spawn, the caller's check that nothing is mounted there
 * at all, and the worker's own `S` record are what tell them apart.
 */
static bool mount_is_workers(const ntfsmac_mount_row *rows, size_t n, uid_t uid, const uint64_t *before,
			     size_t nbefore)
{
	size_t i;

	if (n != 1 || !rows[0].fuse || rows[0].owner != uid)
		return false;
	for (i = 0; i < nbefore; i++)
		if (before[i] == rows[0].id)
			return false;
	return true;
}

/* The worker's `S` record has been read from its channel (always true without `run->ew`). */
static bool worker_confirmed(const ntfsmac_worker_run *run)
{
	if (run->ew == NULL)
		return true;
	(void)ntfsmac_errwatch_pump(run->ew, run->errfd_read);
	return (run->ew->flags & (NTFSMAC_EW_SAW_S_RW | NTFSMAC_EW_SAW_S_RO)) != 0u;
}

ntfsmac_dmn_status ntfsmac_spawn_worker(const ntfsmac_worker_run *run,
					ntfsmac_child *child, bool *mounted_ro)
{
	ntfsmac_spawn_config cfg;
	ntfsmac_worker_argv av;
	ntfsmac_dmn_status st;
	launch_spec ls;
	sandbox_cmd sb;
	char errenv[40];
	char *envp[4];
#if defined(NTFSMAC_TEST_SEAMS)
	char delayenv[48];
#endif
	char *argv[NTFSMAC_WORKER_ARGC + 1];
	int keep[2];
	size_t nkeep = 0, i;
	const char *leaf = NULL;
	pid_t pid;
	ntfsmac_reap r;
	int wst = 0;
	bool drop = false;
	pid_t unreaped;
	uint64_t deadline;
	ntfsmac_usermap_file um;
	bool use_um;
	ntfsmac_mount_row rows[NTFSMAC_MOUNT_ROWS_MAX];
	uint64_t before[NTFSMAC_MOUNT_ROWS_MAX];
	size_t nrows = 0, nbefore = 0;

	if (child == NULL || mounted_ro == NULL)
		return NTFSMAC_DMN_E_INVAL;
	ntfsmac_usermap_file_init(&um);
	child->pid = -1;
	child->owner = 0;
	child->dev_dev = 0;
	child->dev_ino = 0;
	child->dev_known = false;
	child->exit_kind = NTFSMAC_CHILD_EXIT_UNKNOWN;
	child->exit_code = 0;
	child->ran = false;
	child->mount_known = false;
	child->start_unreaped = false;
	child->start_unreaped_pid = -1;
	child->leftovers_killed = 0;
	child->look_unknown = false;
	child->ntold = 0;
	child->mount_id = 0;
	*mounted_ro = false;
	if (!worker_run_ok(run, &leaf))
		return NTFSMAC_DMN_E_INVAL;

	config_get(&cfg);
	if (!worker_privileges_ok(run, &drop))
		return NTFSMAC_DMN_E_IO;
	/* What ntfsmac_child_device_check() looks for once the worker is gone. */
	{
		struct stat dst;

		if (fstat(run->device_fd, &dst) == 0) {
			child->owner = run->console_uid;
			child->dev_dev = dst.st_dev;
			child->dev_ino = dst.st_ino;
			child->dev_known = true;
		}
	}

	/*
	 * `usermapping=` is enabled only for a file the daemon opened, checked on the descriptor, read
	 * and parsed itself. A file it does not accept is not an error: the mount is built as without
	 * the option (never a guess, never a failed mount because of it).
	 */
	use_um = cfg.usermapping && usermapping_accept(&cfg, &um);
rebuild:
	cfg.usermapping = use_um;
	if (worker_vector(&cfg, run, leaf, use_um, false, &av) != NTFSMAC_DMN_OK) {
		ntfsmac_usermap_file_close(&um);
		return NTFSMAC_DMN_E_DENIED;
	}
#if defined(NTFSMAC_TEST_SEAMS)
	if (cfg.after_check_hook != NULL)
		cfg.after_check_hook(&av);
#endif

	for (i = 0; i < NTFSMAC_WORKER_ARGC; i++)
		argv[i] = (char *)av.argv[i];
	argv[NTFSMAC_WORKER_ARGC] = NULL;
	/* A fixed, small environment: nothing of the daemon's own reaches the worker. */
	envp[0] = (char *)"PATH=/usr/bin:/bin";
	envp[1] = NULL;
	envp[2] = NULL;
	envp[3] = NULL;
	nkeep = 0;
	keep[nkeep++] = run->device_fd;
	if (run->errfd_write >= 0) {
		snprintf(errenv, sizeof(errenv), "NTFSMAC_ERRFD=%d", run->errfd_write);
		envp[1] = errenv;
		keep[nkeep++] = run->errfd_write;
	}
#if defined(NTFSMAC_TEST_SEAMS)
	/* for the --exec-as step only; the program it starts gets an environment of its own */
	if (cfg.worker_delay_s != 0 && cfg.worker_delay_s <= NTFSMAC_TEST_WORKER_DELAY_MAX) {
		snprintf(delayenv, sizeof(delayenv), NTFSMAC_TEST_WORKER_DELAY_ENV "=%u", cfg.worker_delay_s);
		envp[envp[1] != NULL ? 2 : 1] = delayenv;
	}
#endif

	st = worker_sandbox(&cfg, argv, &sb);
	if (st != NTFSMAC_DMN_OK) {
		ntfsmac_usermap_file_close(&um);
		return st;
	}
	/*
	 * The check/use gap (audit M4 F-03): the worker opens the file by path, inside the sandbox, so
	 * the daemon compares the path with the descriptor it read (device, inode, type, owner, mode,
	 * size, mtime; the name must not be a link) as the last step before the spawn. A mismatch
	 * refuses the option and the worker vector is built again without it. What stays is the time
	 * from this check to the worker's own open (the sandbox-exec start-up); see section 3.3.
	 */
	if (use_um) {
		const char *um_path;
		uid_t um_owner;
		ntfsmac_usermap_verdict uv;

		usermapping_target(&cfg, &um_path, &um_owner);
		uv = ntfsmac_usermap_file_reverify(um_path, um_owner, &um);

		ntfsmac_usermap_file_close(&um);
		if (uv != NTFSMAC_USERMAP_V_ENABLE) {
			NTFSMAC_LOGW("usermapping= not used: %s: %s", um_path, ntfsmac_usermap_verdict_str(uv));
			use_um = false;
			goto rebuild;
		}
	}
	/*
	 * T-M7-31: the mounts at the mount point now, the last step before the start: none of them
	 * can be the worker's. The caller has checked that there is none at all (the daemon refuses
	 * the attach otherwise); a table that cannot be read, or more rows than can be kept, starts
	 * nothing.
	 */
	if (cfg.mount_lookup(run->mount_point, rows, NTFSMAC_MOUNT_ROWS_MAX, &nrows) != NTFSMAC_DMN_OK)
		return NTFSMAC_DMN_E_IO;
	if (nrows > NTFSMAC_MOUNT_ROWS_MAX)
		return NTFSMAC_DMN_E_BUSY;
	for (nbefore = 0; nbefore < nrows; nbefore++)
		before[nbefore] = rows[nbefore].id;

	memset(&ls, 0, sizeof(ls));
	ls.path = sb.path;
	ls.argv = sb.argv;
	ls.envp = envp;
	ls.keep = keep;
	ls.nkeep = nkeep;
	ls.capture = false;
	ls.err_fd = cfg.child_stderr_fd;
	ls.drop = drop;
	ls.uid = run->console_uid;
	ls.gid = run->console_gid;
	ls.user_session = true; /* only the worker: it talks to the mount service of the user's session */

	st = launch(&ls, &cfg, &pid, NULL, &unreaped);
	/*
	 * E_IO and E_INVAL: no program ran (the fork failed, or its copy of the daemon reported a
	 * failed exec and was killed). E_TIMEOUT: the exec status did not come, so it may have. A
	 * killed start that was not reaped is already in the list of unreaped children (M7-F05).
	 */
	child->ran = st == NTFSMAC_DMN_OK || st == NTFSMAC_DMN_E_TIMEOUT;
	child->start_unreaped = unreaped != 0; /* the caller must not count the device free */
	child->start_unreaped_pid = unreaped != 0 ? unreaped : -1;
	if (st != NTFSMAC_DMN_OK)
		return st;
	child->born = ntfsmac_proc_born(pid);

	/*
	 * Wait for the mount. The worker runs in the foreground and does not
	 * return when the mount appears, so the wait polls the table and the
	 * worker's state with a deadline of its own, and never blocks on a call
	 * into the worker-served file system.
	 */
	deadline = now_ms() + (uint64_t)run->mount_wait_s * 1000u;
	for (;;) {
		bool confirmed = worker_confirmed(run);

		nrows = 0;
		if (cfg.mount_lookup(run->mount_point, rows, NTFSMAC_MOUNT_ROWS_MAX, &nrows) == NTFSMAC_DMN_OK &&
		    nrows > 0) {
			if (!mount_is_workers(rows, nrows, run->console_uid, before, nbefore)) {
				NTFSMAC_LOGE("%s: %zu mount(s) at the mount point, not one new FUSE mount of uid %u: "
					     "the worker is stopped", run->mount_point, nrows, (unsigned)run->console_uid);
				(void)kill_group_of(pid, child->born);
				if (ntfsmac_reap_within(pid, REAP_WAIT_MS, &wst, NULL) == NTFSMAC_REAP_RUNNING)
					child->pid = pid; /* stuck: the caller hands it to the unreaped list */
				else
					worker_gone(child, -1);
				return NTFSMAC_DMN_E_BUSY;
			}
			if (confirmed) {
				child->pid = pid;
				child->mount_known = true;
				child->mount_id = rows[0].id;
				*mounted_ro = rows[0].read_only;
				return NTFSMAC_DMN_OK;
			}
		}
		/*
		 * Has the worker exited? One look. LOST: it is gone, but nobody knows how it ended, and no
		 * signal goes to its pid (T-M7-96). A worker that a debugger has is RUNNING, and the wait goes
		 * on. E_IO leaves no pid in the handle.
		 */
		r = reap_exit(&cfg, pid, 0, &wst);
		if (r != NTFSMAC_REAP_RUNNING) {
			worker_gone(child, -1);
			if (r == NTFSMAC_REAP_DONE)
				child_note_exit(child, wst);
			return NTFSMAC_DMN_E_IO;
		}
		if (now_ms() >= deadline) {
			(void)kill_group_of(pid, child->born);
			if (ntfsmac_reap_within(pid, REAP_WAIT_MS, &wst, NULL) == NTFSMAC_REAP_RUNNING)
				child->pid = pid; /* stuck: the caller hands it to the unreaped list (T-M7-33) */
			else
				worker_gone(child, -1); /* its pid may be reused */
			return NTFSMAC_DMN_E_TIMEOUT;
		}
		sleep_ms(cfg.mount_poll_ms);
	}
}

/* ------------------------------------------------------------------ */
/* Supervision                                                         */
/* ------------------------------------------------------------------ */

ntfsmac_dmn_status ntfsmac_child_poll(ntfsmac_child *child, bool *exited, int *exit_status)
{
	ntfsmac_spawn_config cfg;
	int wst = 0;

	if (child == NULL || exited == NULL || exit_status == NULL)
		return NTFSMAC_DMN_E_INVAL;
	*exited = false;
	if (child->pid <= 1)
		return NTFSMAC_DMN_E_STATE;
	/*
	 * When the leader has exited its group is cleared, then the leader reaped. A descendant that
	 * left the group is an orphan now and cannot be found through the tree; it is found by the
	 * descriptor it still holds on the device.
	 */
	config_get(&cfg);
	switch (reap_exit(&cfg, child->pid, 0, &wst)) {
	case NTFSMAC_REAP_RUNNING:
		return NTFSMAC_DMN_OK; /* or stopped, or a debugger has it: it can still have data to write */
	case NTFSMAC_REAP_LOST:
		return NTFSMAC_DMN_E_IO; /* gone, and its pid can be given to another: no signal, no list (T-M7-96) */
	case NTFSMAC_REAP_DONE:
		break;
	}
	*exited = true;
	*exit_status = exit_code_of(wst);
	child->pid = -1;
	worker_gone(child, -1); /* reaped: its pid may be reused */
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status ntfsmac_child_kill_group(ntfsmac_child *child)
{
	if (child == NULL)
		return NTFSMAC_DMN_E_INVAL;
	/* One look and one round of signals: after it the pid and the group id can be free (T-M7-96). */
	return kill_group_of(child->pid, child->born) ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_STATE;
}

bool ntfsmac_child_abandon(ntfsmac_child *child)
{
	bool taken = false;

	if (child == NULL)
		return false;
	if (child->pid > 1)
		taken = ntfsmac_mw_track_unreaped(child->pid);
	child->pid = -1;
	return taken;
}

ntfsmac_dmn_status ntfsmac_child_device_check(ntfsmac_child *child, unsigned *killed)
{
	unsigned n = 0;

	if (killed == NULL)
		killed = &n;
	*killed = 0;
	if (child == NULL)
		return NTFSMAC_DMN_E_INVAL;
	if (!child->dev_known)
		return NTFSMAC_DMN_E_STATE;
	return device_free(child, child->pid, true, killed);
}
