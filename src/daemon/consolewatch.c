/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The watch for a user at the console (consolewatch.h). Two sources wake the check:
 * a vnode source on /dev/console (its owner changes at login), opened again when the node is
 * deleted, renamed or revoked, and a slow poll that runs while at least one volume waits, in case
 * the source cannot be made or an event is missed. Both exist only while a volume waits, so the
 * daemon holds nothing of the console otherwise. Everything here runs on g_console_q.
 */
#include "../common/posix.h"

#include "consolewatch.h"

#if defined(__APPLE__)

#include <dispatch/dispatch.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <string.h>
#include <unistd.h>

#include "ntfsmac/log.h"

#define CONSOLE_VNODE_MASK                                                                         \
	(DISPATCH_VNODE_ATTRIB | DISPATCH_VNODE_WRITE | DISPATCH_VNODE_EXTEND | DISPATCH_VNODE_DELETE | \
	 DISPATCH_VNODE_RENAME | DISPATCH_VNODE_REVOKE)
#define CONSOLE_VNODE_GONE (DISPATCH_VNODE_DELETE | DISPATCH_VNODE_RENAME | DISPATCH_VNODE_REVOKE)

static ntfsmac_console_watch_ops g_ops; /* set once, before the queue */
static dispatch_queue_t g_console_q;
static dispatch_source_t g_console_src;   /* the vnode source; NULL while there is none */
static dispatch_source_t g_console_timer; /* the poll; armed while a volume waits */
static bool g_console_polling;
static bool g_console_src_warned;

static void console_check_fn(void *p);

/* The watch sees the volume again after poll_s, not at once (no spin without memory). */
void ntfsmac_console_watch_kick_later(void)
{
	if (g_console_q != NULL && !g_ops.stopping(g_ops.ctx))
		dispatch_after_f(dispatch_time(DISPATCH_TIME_NOW, (int64_t)g_ops.poll_s * NSEC_PER_SEC),
				 g_console_q, NULL, console_check_fn);
}

static void console_poll_set(bool on)
{
	if (g_console_timer == NULL || on == g_console_polling)
		return;
	g_console_polling = on;
	if (on)
		dispatch_source_set_timer(g_console_timer,
					  dispatch_time(DISPATCH_TIME_NOW, (int64_t)g_ops.poll_s * NSEC_PER_SEC),
					  (uint64_t)g_ops.poll_s * NSEC_PER_SEC, NSEC_PER_SEC / 2);
	else
		dispatch_source_set_timer(g_console_timer, DISPATCH_TIME_FOREVER, 0, 0);
}

static void console_src_cancel_fn(void *ctx)
{
	(void)close((int)(intptr_t)ctx);
}

static void console_check(void);

static void console_src_disarm(void)
{
	if (g_console_src != NULL) {
		dispatch_source_cancel(g_console_src); /* the cancel handler closes the descriptor */
		dispatch_release(g_console_src);
		g_console_src = NULL;
	}
}

static void console_src_fn(void *ctx)
{
	(void)ctx;
	if (g_console_src == NULL)
		return;
	if ((dispatch_source_get_data(g_console_src) & CONSOLE_VNODE_GONE) != 0) {
		/* another node has the name now, or none: console_check() opens the path again */
		console_src_disarm();
	}
	console_check();
}

/* The vnode source on the console node, made again when it is gone. O_EVTONLY: no read access. */
static void console_src_arm(void)
{
	dispatch_source_t s;
	int fd;

	if (g_console_src != NULL)
		return;
	fd = open(g_ops.path, O_EVTONLY | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
	s = fd >= 0 ? dispatch_source_create(DISPATCH_SOURCE_TYPE_VNODE, (uintptr_t)fd, CONSOLE_VNODE_MASK,
					      g_console_q)
		    : NULL;
	if (s == NULL) {
		if (fd >= 0)
			(void)close(fd);
		if (!g_console_src_warned)
			NTFSMAC_LOGW("%s cannot be watched (%s): a volume that waits for a user is polled every %u s",
				     g_ops.path, fd < 0 ? strerror(errno) : "no source", g_ops.poll_s);
		g_console_src_warned = true;
		return;
	}
	dispatch_set_context(s, (void *)(intptr_t)fd);
	dispatch_source_set_event_handler_f(s, console_src_fn);
	dispatch_source_set_cancel_handler_f(s, console_src_cancel_fn);
	dispatch_resume(s);
	g_console_src = s;
}

/*
 * Queue the attach of every volume that waits, when a user is at the console. The source and the
 * poll exist only while a volume waits, and the source is armed before the console is read, so a
 * login between the two is not missed.
 */
static void console_check(void)
{
	if (g_ops.stopping(g_ops.ctx) || !g_ops.waiting(g_ops.ctx)) {
		console_src_disarm();
		console_poll_set(false);
		return;
	}
	console_src_arm();
	if (!g_ops.user(g_ops.ctx)) {
		console_poll_set(true);
		return;
	}
	g_ops.queue_waiting(g_ops.ctx);
	/* an attach that finds no user again kicks the watch once more (attach_run) */
	console_src_disarm();
	console_poll_set(false);
}

static void console_check_fn(void *p)
{
	(void)p;
	console_check();
}

/* A volume began to wait (or the daemon started): look now, and keep polling while one waits. */
void ntfsmac_console_watch_kick(void)
{
	if (g_console_q != NULL && !g_ops.stopping(g_ops.ctx))
		dispatch_async_f(g_console_q, NULL, console_check_fn);
}

void ntfsmac_console_watch_start(const ntfsmac_console_watch_ops *ops)
{
	g_ops = *ops;
	g_console_q = dispatch_queue_create("org.ntfs-macos.console", DISPATCH_QUEUE_SERIAL);
	if (g_console_q == NULL) {
		NTFSMAC_LOGE("the console watch did not start: a disk attached before login is attached by "
			     "`ntfsmac mount` or when it is attached again");
		return;
	}
	g_console_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, g_console_q);
	if (g_console_timer != NULL) {
		dispatch_source_set_timer(g_console_timer, DISPATCH_TIME_FOREVER, 0, 0);
		dispatch_source_set_event_handler_f(g_console_timer, console_check_fn);
		dispatch_resume(g_console_timer);
	}
	ntfsmac_console_watch_kick();
}

#else

/* No libdispatch: nothing to build (the daemon is macOS only). */
typedef int ntfsmac_consolewatch_unused;

#endif
