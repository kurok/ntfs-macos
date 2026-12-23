/* SPDX-License-Identifier: GPL-2.0-or-later */
#if defined(__APPLE__)
#if !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#elif !defined(_GNU_SOURCE)
#define _GNU_SOURCE 1 /* RTLD_NEXT */
#endif
#include "kill_guard.h"

#include <dlfcn.h>
#include <errno.h>
#include <limits.h>
#include <pthread.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <libproc.h>
#include <sys/sysctl.h>
#else
#include <dirent.h>
#endif

unsigned g_kill_sent, g_kill_refused;
const char *g_kill_guard_exe;
const char *g_kill_guard_file;

typedef struct look {
	pid_t ppid;
	uint64_t start; /* when the process started, in a unit of the system */
	bool zombie;
} look;

/* Descendants that were seen as such: a later kill can come when their parents have ended. */
#define KNOWN_MAX 256
static struct {
	pid_t pid;
	uint64_t start;
} g_known[KNOWN_MAX];
static unsigned g_nknown;
static pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;

/* Set the function pointer at `fn` to the system's function `name`, which this program hides. */
static void next(const char *name, void *fn)
{
	void *p = dlsym(RTLD_NEXT, name);

	if (p == NULL) {
		fprintf(stderr, "kill_guard: no %s\n", name);
		abort();
	}
	memcpy(fn, &p, sizeof(p));
}

#if defined(__APPLE__)

static bool look_at(pid_t pid, look *l)
{
	int mib[4] = { CTL_KERN, KERN_PROC, KERN_PROC_PID, (int)pid };
	struct kinfo_proc kp;
	size_t len = sizeof kp;

	if (sysctl(mib, 4, &kp, &len, NULL, 0) != 0 || len != sizeof kp)
		return false;
	l->ppid = kp.kp_eproc.e_ppid;
	l->start = (uint64_t)kp.kp_proc.p_starttime.tv_sec * 1000000u + (uint64_t)kp.kp_proc.p_starttime.tv_usec;
	l->zombie = kp.kp_proc.p_stat == SZOMB;
	return true;
}

static bool exe_of(pid_t pid, char *buf, size_t cap)
{
	int (*real)(int, void *, uint32_t); /* not the one of proc_hook.c, which may answer with a failure */

	next("proc_pidpath", &real);
	return real(pid, buf, (uint32_t)cap) > 0;
}

static bool holds(pid_t pid, const struct stat *want)
{
	int (*list)(int, int, uint64_t, void *, int);
	int (*info)(int, int, int, void *, int);
	struct proc_fdinfo fds[256];
	int i, n;

	next("proc_pidinfo", &list);
	next("proc_pidfdinfo", &info);
	n = list(pid, PROC_PIDLISTFDS, 0, fds, (int)sizeof fds) / (int)sizeof fds[0];
	for (i = 0; i < n; i++) {
		struct vnode_fdinfo v;

		if (fds[i].proc_fdtype == PROX_FDTYPE_VNODE &&
		    info(pid, fds[i].proc_fd, PROC_PIDFDVNODEINFO, &v, (int)sizeof v) == (int)sizeof v &&
		    v.pvi.vi_stat.vst_dev == (uint32_t)want->st_dev && v.pvi.vi_stat.vst_ino == want->st_ino)
			return true;
	}
	return false;
}

#else

static bool look_at(pid_t pid, look *l)
{
	char path[64], line[1024];
	const char *p;
	unsigned long long start;
	char state;
	int ppid;
	FILE *f;

	snprintf(path, sizeof path, "/proc/%d/stat", (int)pid);
	f = fopen(path, "r");
	if (f == NULL)
		return false;
	p = fgets(line, sizeof line, f);
	fclose(f);
	if (p == NULL || (p = strrchr(line, ')')) == NULL)
		return false;
	/* after the name: the state, the parent, 17 other numbers, the start */
	if (sscanf(p + 1, " %c %d %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %*s %llu", &state,
		   &ppid, &start) != 3)
		return false;
	l->ppid = (pid_t)ppid;
	l->start = (uint64_t)start;
	l->zombie = state == 'Z';
	return true;
}

static bool exe_of(pid_t pid, char *buf, size_t cap)
{
	char link[64];
	ssize_t n;

	snprintf(link, sizeof link, "/proc/%d/exe", (int)pid);
	n = readlink(link, buf, cap - 1u);
	if (n <= 0)
		return false;
	buf[n] = '\0';
	return true;
}

static bool holds(pid_t pid, const struct stat *want)
{
	char path[320];
	struct dirent *e;
	struct stat st;
	bool found = false;
	DIR *d;

	snprintf(path, sizeof path, "/proc/%d/fd", (int)pid);
	d = opendir(path);
	if (d == NULL)
		return false;
	while (!found && (e = readdir(d)) != NULL) {
		snprintf(path, sizeof path, "/proc/%d/fd/%s", (int)pid, e->d_name);
		found = e->d_name[0] != '.' && stat(path, &st) == 0 && st.st_dev == want->st_dev &&
			st.st_ino == want->st_ino;
	}
	closedir(d);
	return found;
}

#endif

/* A child of this process that is not reaped yet: nobody else can have its pid or its group id. */
static bool own_child(pid_t pid)
{
	int (*real)(idtype_t, id_t, siginfo_t *, int); /* not the one of wait_hook.c, which can hide a child */
	siginfo_t si;

	next("waitid", &real);
	return pid > 1 && real(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0;
}

static bool runs_stand_in(pid_t pid)
{
	char exe[PATH_MAX];
	struct stat a, b;

	return g_kill_guard_exe != NULL && exe_of(pid, exe, sizeof exe) && stat(exe, &a) == 0 &&
	       stat(g_kill_guard_exe, &b) == 0 && a.st_dev == b.st_dev && a.st_ino == b.st_ino;
}

static bool holds_test_file(pid_t pid)
{
	struct stat st;

	return g_kill_guard_file != NULL && stat(g_kill_guard_file, &st) == 0 && holds(pid, &st);
}

/* Did this test start `pid`, itself or through a child? `l` is what the system says about it now. */
static bool own_process(pid_t pid, const look *l)
{
	look self, up = *l;
	bool own;
	unsigned i;

	for (i = 0; i < g_nknown; i++)
		if (g_known[i].pid == pid && g_known[i].start == l->start)
			return true;
	own = own_child(pid);
	for (i = 0; i < 64u && !own && up.ppid > 1; i++) { /* up the chain of the parents */
		own = up.ppid == getpid();
		if (!own && !look_at(up.ppid, &up))
			break;
	}
	if (!own)
		own = look_at(getpid(), &self) && l->start >= self.start &&
		      (runs_stand_in(pid) || holds_test_file(pid));
	if (own && g_nknown < KNOWN_MAX) {
		g_known[g_nknown].pid = pid;
		g_known[g_nknown++].start = l->start;
	}
	return own;
}

/* The test itself, for kill_guard_mine(): in a child that the code under test has forked getpid() is another. */
static pid_t g_test;
static uint64_t g_test_start;

__attribute__((constructor)) static void remember_the_test(void)
{
	look l;

	g_test = getpid();
	g_test_start = look_at(g_test, &l) ? l.start : UINT64_MAX;
}

bool kill_guard_mine(pid_t pid)
{
	look l, up;
	unsigned i;

	if (pid <= 1 || !look_at(pid, &l) || l.start < g_test_start)
		return false;
	up = l;
	for (i = 0; i < 64u && up.ppid > 1; i++) { /* up the chain of the parents */
		if (up.ppid == g_test)
			return true;
		if (!look_at(up.ppid, &up))
			break;
	}
	return runs_stand_in(pid) || holds_test_file(pid);
}

static int refuse(const char *what, long id, int sig)
{
	fprintf(stderr, "FAIL kill_guard: signal %d to %s %ld is not sent: the test did not start it\n", sig, what, id);
	g_kill_refused++;
	errno = EPERM;
	return -1;
}

static int guarded(pid_t pid, int sig)
{
	int (*real)(pid_t, int);
	look l;

	next("kill", &real);
	if (pid <= 0) {
		if (pid >= -1 || !own_child(-pid)) /* 0: our own group with ctest in it; -1: every process */
			return refuse(pid == -1 ? "every process:" : "group", (long)-pid, sig);
	} else if (pid == 1) {
		return refuse("process", 1, sig);
	} else if (sig != 0) { /* signal 0 only asks */
		if (!look_at(pid, &l)) {
			errno = ESRCH;
			return -1;
		}
		if (!own_process(pid, &l)) {
			if (l.zombie)
				return 0; /* it has ended: a signal would do nothing */
			return refuse("process", (long)pid, sig);
		}
	}
	if (sig != 0)
		g_kill_sent++;
	return real(pid, sig);
}

int kill(pid_t pid, int sig) /* kill-ok: the definition of the guard */
{
	int r, e;

	pthread_mutex_lock(&g_mu);
	r = guarded(pid, sig);
	e = errno;
	pthread_mutex_unlock(&g_mu);
	errno = e;
	return r;
}

int killpg(pid_t pgrp, int sig) /* kill-ok: the definition of the guard */
{
	return kill(pgrp > 0 ? -pgrp : 0, sig); /* kill-ok: the guard above */
}
