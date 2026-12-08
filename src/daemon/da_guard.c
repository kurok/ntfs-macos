/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The counted hold of the Disk Arbitration object (da_guard.h, T-M7-28). The guard's mutex is
 * held only for the count and the flag, never across a call into the object.
 */
#include "da_guard.h"

#include <errno.h>
#include <stddef.h>
#include <time.h>

void ntfsmac_da_guard_set(ntfsmac_da_guard *g, void *obj)
{
	pthread_mutex_lock(&g->mu);
	g->obj = obj;
	pthread_mutex_unlock(&g->mu);
}

void *ntfsmac_da_guard_hold(ntfsmac_da_guard *g)
{
	void *obj = NULL;

	pthread_mutex_lock(&g->mu);
	if (!g->closed && g->obj != NULL) {
		obj = g->obj;
		g->users++;
	}
	pthread_mutex_unlock(&g->mu);
	return obj;
}

void ntfsmac_da_guard_drop(ntfsmac_da_guard *g, void *obj)
{
	if (obj == NULL)
		return;
	pthread_mutex_lock(&g->mu);
	if (g->users > 0 && --g->users == 0)
		pthread_cond_broadcast(&g->cv);
	pthread_mutex_unlock(&g->mu);
}

ntfsmac_da_guard_end ntfsmac_da_guard_close(ntfsmac_da_guard *g, bool settled, unsigned wait_ms,
					    const ntfsmac_da_guard_ops *ops)
{
	struct timespec until;
	void *obj;
	bool busy;

	clock_gettime(CLOCK_REALTIME, &until);
	until.tv_sec += (time_t)(wait_ms / 1000u);
	until.tv_nsec += (long)(wait_ms % 1000u) * 1000000L;
	if (until.tv_nsec >= 1000000000L) {
		until.tv_sec++;
		until.tv_nsec -= 1000000000L;
	}
	pthread_mutex_lock(&g->mu);
	g->closed = true;
	while (g->users > 0) {
		int rc = pthread_cond_timedwait(&g->cv, &g->mu, &until);

		if (rc == ETIMEDOUT)
			break;
	}
	busy = g->users > 0;
	obj = g->obj;
	pthread_mutex_unlock(&g->mu);
	if (obj == NULL)
		return NTFSMAC_DAG_NO_OBJECT;
	if (settled && !busy) {
		ops->free_obj(ops->ctx, obj);
		return NTFSMAC_DAG_FREED;
	}
	ops->quiesce_obj(ops->ctx, obj);
	return settled ? NTFSMAC_DAG_KEPT_BUSY : NTFSMAC_DAG_KEPT_UNSETTLED;
}
