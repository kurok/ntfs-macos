/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The list of unreaped children (unreaped.h): children that got SIGKILL and were not reaped within
 * their bound (stuck inside a file system call or a device write, in the kernel, where the signal
 * waits): a bounded run of the mount-table watcher (mountwatch.c), a volmark (T-M7-30) and a
 * worker (ntfsmac_child_abandon(), T-M7-33). Each is reaped later by pid with waitpid(WNOHANG):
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
#include <sys/wait.h>

#define MW_PENDING_MAX 64

static pthread_mutex_t g_pend_mu = PTHREAD_MUTEX_INITIALIZER;
static pid_t g_pend[MW_PENDING_MAX];
static unsigned g_npend;
static void (*g_on_unreaped)(void); /* under g_pend_mu; called outside it */
static _Thread_local pid_t t_handed; /* ntfsmac_mw_take_handed_over() */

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

		if (r == 0 || (r < 0 && errno == EINTR)) {
			i++;
			continue;
		}
		/* Reaped, or not our child (any more): drop it. */
		g_pend[i] = g_pend[--g_npend];
	}
	left = g_npend;
	pthread_mutex_unlock(&g_pend_mu);
	return left;
}
