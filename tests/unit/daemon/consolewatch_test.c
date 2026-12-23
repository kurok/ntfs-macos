/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-CW-01, -02 (T-M7-91): the watch for a user at the console (src/daemon/consolewatch.c) with a file in place of
 * /dev/console and with scripted answers about the user and the volumes. A program has one watch, so each case is a
 * start of its own:
 *   source  01: a change of the node wakes the watch, also after another node took its name; without a volume that
 *           waits, and once the daemon stops, nothing is asked and nothing queued. The poll is an hour away.
 *   poll    02: a node that cannot be watched: the poll finds the user; a later look comes after the poll's time.
 * No step depends on a measured time: each waits for what must come, with a limit for a watch that does not.
 * macOS only (libdispatch); elsewhere the test passes with nothing to do.
 */
#include <string.h>

#include "check.h"

#if defined(__APPLE__)
#include <fcntl.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <unistd.h>

#include "../common/mono.h"
#include "consolewatch.h"

#define LIMIT_MS 20000u

static atomic_bool g_stop, g_user, g_waits;
static atomic_uint g_n_stop, g_n_user, g_n_waits, g_n_queued; /* the calls */

static bool stopping(void *ctx)
{
	(void)ctx;
	atomic_fetch_add(&g_n_stop, 1);
	return atomic_load(&g_stop);
}

static bool user(void *ctx)
{
	bool u = atomic_load(&g_user);

	(void)ctx;
	atomic_fetch_add(&g_n_user, 1);
	return u;
}

static bool waiting(void *ctx)
{
	bool w = atomic_load(&g_waits);

	(void)ctx;
	atomic_fetch_add(&g_n_waits, 1);
	return w;
}

static void queue_waiting(void *ctx)
{
	CHECK(ctx == &g_waits);
	atomic_store(&g_waits, false); /* each has an attach queued now */
	atomic_fetch_add(&g_n_queued, 1);
}

static bool reached(atomic_uint *n, unsigned want)
{
	unsigned ms;

	for (ms = 0; atomic_load(n) < want && ms < LIMIT_MS; ms += 5)
		ntfsmac_sleep_ms(5);
	return atomic_load(n) >= want;
}

static void put(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);

	CHECK(fd >= 0 && write(fd, text, strlen(text)) == (ssize_t)strlen(text));
	(void)close(fd);
}

static void start(const char *path, unsigned poll_s)
{
	const ntfsmac_console_watch_ops ops = { &g_waits, path, poll_s, stopping, user, waiting, queue_waiting };

	ntfsmac_console_watch_kick(); /* before the start: nothing */
	ntfsmac_console_watch_kick_later();
	CHECK_EQ_INT(atomic_load(&g_n_stop), 0);
	ntfsmac_console_watch_start(&ops);
	CHECK(reached(&g_n_waits, 1)); /* the first look */
}

static void test_source(const char *path, const char *other)
{
	unsigned n;

	put(path, "0");
	put(other, "0");
	start(path, 3600);

	/* nobody at the console: asked, nothing queued; the node is watched from before the question */
	atomic_store(&g_waits, true);
	ntfsmac_console_watch_kick();
	CHECK(reached(&g_n_user, 1));
	CHECK_EQ_INT(atomic_load(&g_n_user), 1); /* not at the first look: no volume waited */
	CHECK_EQ_INT(atomic_load(&g_n_queued), 0);

	/* a login: the change of the node is enough */
	atomic_store(&g_user, true);
	put(path, "501");
	CHECK(reached(&g_n_queued, 1));

	/* a volume waits again, and another node takes the name: that one is watched then */
	atomic_store(&g_user, false);
	n = atomic_load(&g_n_user);
	atomic_store(&g_waits, true);
	ntfsmac_console_watch_kick();
	CHECK(reached(&g_n_user, n + 1));
	n = atomic_load(&g_n_user);
	CHECK(rename(other, path) == 0);
	CHECK(reached(&g_n_user, n + 1));
	atomic_store(&g_user, true);
	put(path, "501");
	CHECK(reached(&g_n_queued, 2));

	/* the daemon stops while a volume waits: the next event asks and queues nothing */
	atomic_store(&g_user, false);
	n = atomic_load(&g_n_user);
	atomic_store(&g_waits, true);
	ntfsmac_console_watch_kick();
	CHECK(reached(&g_n_user, n + 1));
	atomic_store(&g_stop, true);
	atomic_store(&g_user, true);
	n = atomic_load(&g_n_stop);
	put(path, "502");
	CHECK(reached(&g_n_stop, n + 1));
	CHECK_EQ_INT(atomic_load(&g_n_queued), 2);
}

static void test_poll(const char *missing)
{
	uint64_t t;

	start(missing, 1);
	atomic_store(&g_waits, true);
	ntfsmac_console_watch_kick();
	CHECK(reached(&g_n_user, 3)); /* the kick, then the poll */
	CHECK_EQ_INT(atomic_load(&g_n_queued), 0);
	atomic_store(&g_user, true);
	CHECK(reached(&g_n_queued, 1));

	atomic_store(&g_waits, true);
	t = ntfsmac_mono_ms();
	ntfsmac_console_watch_kick_later();
	CHECK(reached(&g_n_queued, 2));
	CHECK(ntfsmac_mono_ms() - t >= 900); /* not at once */
}

int main(int argc, char **argv)
{
	const char *tmp = getenv("TMPDIR");
	char dir[512], path[600], other[600];

	CHECK(argc == 2);
	snprintf(dir, sizeof dir, "%s/consolewatch.XXXXXX", tmp != NULL ? tmp : "/tmp");
	if (argc != 2 || mkdtemp(dir) == NULL)
		return 2;
	snprintf(path, sizeof path, "%s/console", dir);
	snprintf(other, sizeof other, "%s/other", dir);
	if (strcmp(argv[1], "source") == 0)
		test_source(path, other);
	else
		test_poll(path);
	(void)unlink(path);
	(void)unlink(other);
	(void)rmdir(dir);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
#else
int main(void)
{
	return 0;
}
#endif
