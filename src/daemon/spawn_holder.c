/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "spawn_holder.h"

#include <stddef.h>

bool ntfsmac_holder_is_worker_leftover(const ntfsmac_holder *h, pid_t worker_pid,
				       const ntfsmac_exe_id *known, unsigned nknown)
{
	unsigned i;

	if (h == NULL)
		return false;
	if (worker_pid > 1) {
		if (h->pid == worker_pid)
			return true;
		for (i = 0; i < h->nancestors && i < NTFSMAC_HOLDER_ANC_MAX; i++)
			if (h->ancestors[i] == worker_pid)
				return true;
	}
	if (!h->exe_known || known == NULL)
		return false;
	for (i = 0; i < nknown; i++)
		if (known[i].dev == h->exe_id.dev && known[i].ino == h->exe_id.ino)
			return true;
	return false;
}

bool ntfsmac_holder_note(ntfsmac_child *child, const ntfsmac_holder *h, bool killed)
{
	const dev_t dev = h->exe_known ? h->exe_id.dev : 0;
	const ino_t ino = h->exe_known ? h->exe_id.ino : 0;
	ntfsmac_holder_told *t;
	unsigned i;

	for (i = 0; i < child->ntold; i++) {
		t = &child->told[i];
		if (t->pid != h->pid)
			continue;
		if (t->killed && !h->exe_known)
			return false; /* killed, and on its way out */
		if (t->killed == killed && t->exe_dev == dev && t->exe_ino == ino)
			return false;
	}
	if (child->ntold >= NTFSMAC_HOLDERS_TOLD_MAX)
		return killed;
	t = &child->told[child->ntold++];
	t->pid = h->pid;
	t->killed = killed;
	t->exe_dev = dev;
	t->exe_ino = ino;
	return true;
}

/* All that one more look can need: the pause before it, the look, and the end of its child. */
#define LOOK_ROOM_MS (NTFSMAC_HOLDER_GAP_MS + NTFSMAC_DEVICE_LOOK_MS + NTFSMAC_DEVICE_LOOK_END_MS)

unsigned ntfsmac_holder_look_ms(bool wait, unsigned looks, uint64_t waited_ms)
{
	const unsigned keep = NTFSMAC_DEVICE_LOOK_END_MS + (looks == 0 ? LOOK_ROOM_MS : 0u);
	const unsigned left = wait && waited_ms < NTFSMAC_DEVICE_CHECK_WAIT_MS
				      ? NTFSMAC_DEVICE_CHECK_WAIT_MS - (unsigned)waited_ms : 0u;

	return left > keep + NTFSMAC_DEVICE_LOOK_MS ? left - keep : NTFSMAC_DEVICE_LOOK_MS;
}

bool ntfsmac_holder_look_again(unsigned looks, uint64_t waited_ms)
{
	return looks < 2 || waited_ms <= NTFSMAC_DEVICE_CHECK_WAIT_MS - LOOK_ROOM_MS;
}
