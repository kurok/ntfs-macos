/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The one code that reaps a child of the daemon (unreaped.h, T-M7-96), and the list of unreaped children:
 * children that got SIGKILL and were not reaped within
 * their bound (stuck inside a file system call or a device write, in the kernel, where the signal
 * waits): a bounded run of the mount-table watcher (mountwatch.c), a volmark (T-M7-30), a
 * worker (ntfsmac_child_abandon(), T-M7-33) and a helper (helper.c). Each is reaped later by pid with waitpid(WNOHANG):
 * at the next bounded run, and from the mount-table check. Nothing in the daemon waits for -1, so
 * these pids cannot be taken by another reaper and the daemon's other waitpid() calls name their
 * own pid. Kept apart from mountwatch.c so that the spawn module needs nothing else of the watcher.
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

#include "unreaped.h"
#include "ntfsmac/log.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#if defined(__APPLE__)
#include <libproc.h>
#endif

#define MW_PENDING_MAX 64
#define REAP_LOOK_MS 5 /* between two looks at a child */

static pthread_mutex_t g_pend_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_pend[MW_PENDING_MAX];
static unsigned g_npend;
static void (*g_on_unreaped)(void); /* under g_pend_mu; called outside it */
static _Thread_local pid_t t_handed; /* ntfsmac_mw_take_handed_over() */

static uint64_t reap_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void reap_pause(void)
{
	struct timespec ts = {0, REAP_LOOK_MS * 1000000L};

	nanosleep(&ts, NULL);
}

/* A wait call for `pid` has failed (errno): see ntfsmac_reap. */
static ntfsmac_reap not_waited(pid_t pid)
{
	if (errno == EINTR)
		return NTFSMAC_REAP_RUNNING;
	if (pid <= 1)
		return NTFSMAC_REAP_LOST; /* never a child of the daemon */
	return kill(pid, 0) != 0 && errno == ESRCH ? NTFSMAC_REAP_LOST : NTFSMAC_REAP_RUNNING;
}

uint64_t ntfsmac_proc_born(pid_t pid)
{
#if defined(__APPLE__)
	struct proc_bsdinfo b;

	if (proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &b, (int)sizeof b) != (int)sizeof b)
		return 0;
	return b.pbi_start_tvsec * 1000000u + b.pbi_start_tvusec;
#else
	(void)pid; /* Linux is for tests only: a child that the wait calls do not know then gets no signal */
	return 0;
#endif
}

bool ntfsmac_reap_ours(pid_t pid, uint64_t born)
{
	siginfo_t si;
	int r;

	if (pid <= 1)
		return false;
	do
		r = waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT);
	while (r != 0 && errno == EINTR);
	return r == 0 || (born != 0 && ntfsmac_proc_born(pid) == born);
}

/*
 * Has `pid` ended? Looks without reaping: DONE leaves a zombie, whose pid and group id stay reserved. A stopped
 * child has not ended: macOS reports it here too (CLD_STOPPED), although WSTOPPED is not asked for (T-M7-138).
 */
static ntfsmac_reap look(pid_t pid)
{
	siginfo_t si;

	memset(&si, 0, sizeof(si));
	if (waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) != 0)
		return not_waited(pid);
	return si.si_pid == pid && (si.si_code == CLD_EXITED || si.si_code == CLD_KILLED || si.si_code == CLD_DUMPED)
		       ? NTFSMAC_REAP_DONE
		       : NTFSMAC_REAP_RUNNING;
}

ntfsmac_reap ntfsmac_reap_exited(pid_t pid, unsigned ms, int *status, ntfsmac_reap_step_fn step)
{
	uint64_t end = reap_now_ms() + ms;
	ntfsmac_reap r;
	pid_t w;

	if (pid <= 1)
		return NTFSMAC_REAP_LOST;
	while ((r = look(pid)) == NTFSMAC_REAP_RUNNING && reap_now_ms() < end)
		reap_pause();
	if (r != NTFSMAC_REAP_DONE)
		return r;
	if (step != NULL)
		step(pid, 'p');
	(void)kill(-pid, SIGKILL);
	if (step != NULL)
		step(pid, 'k');
	do
		w = waitpid(pid, status, 0); /* a zombie: this returns at once */
	while (w < 0 && errno == EINTR);
	if (step != NULL)
		step(pid, 'r');
	return w == pid ? NTFSMAC_REAP_DONE : NTFSMAC_REAP_LOST;
}

#if defined(NTFSMAC_TEST_SEAMS)
static ntfsmac_reap_fn g_test_reap;

void ntfsmac_test_reap_set(ntfsmac_reap_fn fn)
{
	g_test_reap = fn;
}
#endif

ntfsmac_reap ntfsmac_reap_within(pid_t pid, unsigned ms, int *status, bool (*stop)(void))
{
	uint64_t end = reap_now_ms() + ms;

	if (pid <= 1)
		return NTFSMAC_REAP_LOST; /* waitpid(-1) would take any child */
#if defined(NTFSMAC_TEST_SEAMS)
	if (g_test_reap != NULL)
		return g_test_reap(pid, ms, status);
#endif
	for (;;) {
		pid_t w = waitpid(pid, status, WNOHANG);

		if (w == pid)
			return NTFSMAC_REAP_DONE;
		if (w < 0 && not_waited(pid) == NTFSMAC_REAP_LOST)
			return NTFSMAC_REAP_LOST;
		if (reap_now_ms() >= end || (stop != NULL && stop()))
			return NTFSMAC_REAP_RUNNING;
		reap_pause();
	}
}

void ntfsmac_mw_on_unreaped(void (*fn)(void))
{
	pthread_mutex_lock(&g_pend_mu);
	g_on_unreaped = fn;
	pthread_mutex_unlock(&g_pend_mu);
}

bool ntfsmac_mw_track_unreaped(pid_t pid)
{
	void (*told)(void);
	bool taken;

	pthread_mutex_lock(&g_pend_mu);
	taken = g_npend < MW_PENDING_MAX;
	if (taken)
		g_pend[g_npend++] = pid;
	told = g_on_unreaped;
	pthread_mutex_unlock(&g_pend_mu);
	if (taken && told != NULL)
		told();
	t_handed = taken ? pid : -1;
	/* A full list means 64 children stuck at once: the 65th stays unreaped, the daemon goes on. */
	if (!taken)
		NTFSMAC_LOGW("the list of unreaped children is full (%u): pid %d stays unreaped", MW_PENDING_MAX,
			     (int)pid);
	return taken;
}

pid_t ntfsmac_mw_take_handed_over(void)
{
	pid_t pid = t_handed;

	t_handed = 0;
	return pid;
}

bool ntfsmac_mw_pending_has(pid_t pid)
{
	unsigned i;
	bool found = false;

	pthread_mutex_lock(&g_pend_mu);
	for (i = 0; i < g_npend && !found; i++)
		found = g_pend[i] == pid;
	pthread_mutex_unlock(&g_pend_mu);
	return found;
}

unsigned ntfsmac_mw_reap_pending(void)
{
	unsigned i = 0, left;
	int st;

	pthread_mutex_lock(&g_pend_mu);
	while (i < g_npend) {
		pid_t r = waitpid(g_pend[i], &st, WNOHANG);

		if (r == 0 || (r < 0 && not_waited(g_pend[i]) == NTFSMAC_REAP_RUNNING)) {
			i++;
			continue;
		}
		/* Reaped, or gone: drop it. */
		g_pend[i] = g_pend[--g_npend];
	}
	left = g_npend;
	pthread_mutex_unlock(&g_pend_mu);
	return left;
}
