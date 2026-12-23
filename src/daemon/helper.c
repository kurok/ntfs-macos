/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The one code that starts, limits and ends a helper of the console user (helper.h, T-M7-96).
 *
 * M7-F04 (T-M7-64): a helper runs while other volumes attach, and some descriptors of the daemon get
 * FD_CLOEXEC only after pipe() or accept() returned. So it is started with POSIX_SPAWN_CLOEXEC_DEFAULT: it gets
 * 0 to 2 and no other descriptor, whatever another thread opens meanwhile (ARCHITECTURE.md section 5). It has a
 * process group of its own (POSIX_SPAWN_SETPGROUP), and every end of a run kills that group before the leader is
 * reaped, so that a process the helper started (sudo's child) does not outlive it.
 */
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "helper.h"

#if defined(__APPLE__)

#include "unreaped.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define EXIT_WAIT_MS 1000u /* from the end of the output to the exit */
#define KILL_WAIT_MS 1000u /* from SIGKILL to the reap */
#define TOOL_ARGC_MAX 16u

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

/* Start argv[0] with stdout on `out_fd`, or on /dev/null when that is -1. Its pid, or -1. */
static pid_t start(char *const argv[], int out_fd)
{
	char *envp[] = {(char *)"PATH=/usr/bin:/bin:/usr/sbin:/sbin", NULL};
	posix_spawn_file_actions_t fa;
	posix_spawnattr_t at;
	pid_t pid = -1;

	if (posix_spawn_file_actions_init(&fa) != 0)
		return -1;
	if (posix_spawnattr_init(&at) != 0) {
		posix_spawn_file_actions_destroy(&fa);
		return -1;
	}
	/* Every step must hold: without them the helper would start with the daemon's descriptors. */
	if (posix_spawnattr_setpgroup(&at, 0) != 0 ||
	    posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP) != 0 ||
	    posix_spawn_file_actions_addopen(&fa, 0, "/dev/null", O_RDONLY, 0) != 0 ||
	    (out_fd >= 0 ? posix_spawn_file_actions_adddup2(&fa, out_fd, 1)
			 : posix_spawn_file_actions_addopen(&fa, 1, "/dev/null", O_WRONLY, 0)) != 0 ||
	    posix_spawn_file_actions_addopen(&fa, 2, "/dev/null", O_WRONLY, 0) != 0 ||
	    posix_spawn(&pid, argv[0], &fa, &at, argv, envp) != 0)
		pid = -1;
	posix_spawnattr_destroy(&at);
	posix_spawn_file_actions_destroy(&fa);
	return pid;
}

/* Read `fd` to its end. False when that does not come before `deadline` (then *late), or it is too much. */
static bool read_output(int fd, char *out, size_t cap, uint64_t deadline, size_t *len, bool *late)
{
	for (;;) {
		struct pollfd pf = {fd, POLLIN, 0};
		uint64_t now = now_ms();
		char more;
		ssize_t r;
		int n;

		if (now >= deadline) {
			*late = true;
			return false;
		}
		n = poll(&pf, 1, (int)(deadline - now));
		if (n == 0 || (n < 0 && errno == EINTR))
			continue; /* the deadline is looked at above */
		if (n < 0)
			return false;
		/* when `out` is full, one more byte is too much */
		r = *len < cap ? read(fd, out + *len, cap - *len) : read(fd, &more, 1);
		if (r == 0)
			return true;
		if (r < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			return false;
		}
		if (*len >= cap)
			return false;
		*len += (size_t)r;
	}
}

void ntfsmac_helper_run(char *const argv[], unsigned wait_ms, char *out, size_t cap, ntfsmac_helper_end *end)
{
	uint64_t deadline = now_ms() + wait_ms;
	unsigned exit_ms = wait_ms;
	bool late = out == NULL;
	int p[2] = {-1, -1};
	ntfsmac_reap r;
	uint64_t born;
	pid_t pid;

	memset(end, 0, sizeof *end);
	if (out != NULL) {
		if (pipe(p) != 0)
			return;
		(void)fcntl(p[0], F_SETFD, FD_CLOEXEC);
		(void)fcntl(p[1], F_SETFD, FD_CLOEXEC);
		(void)fcntl(p[0], F_SETFL, O_NONBLOCK);
	}
	pid = start(argv, p[1]);
	if (p[1] >= 0)
		close(p[1]);
	end->started = pid > 1;
	born = end->started ? ntfsmac_proc_born(pid) : 0;
	if (end->started && out != NULL) {
		end->output_ok = read_output(p[0], out, cap, deadline, &end->len, &late);
		/* the exit follows the end of the output at once; without the end there is nothing to wait for */
		exit_ms = end->output_ok ? EXIT_WAIT_MS : 0;
		late = late || end->output_ok;
	}
	if (p[0] >= 0)
		close(p[0]);
	if (!end->started)
		return;

	r = ntfsmac_reap_exited(pid, exit_ms, &end->wst, NULL);
	if (r == NTFSMAC_REAP_RUNNING) {
		/* The group first, while the leader is not reaped and keeps the group id. */
		if (ntfsmac_reap_ours(pid, born)) {
			(void)killpg(pid, SIGKILL);
			(void)kill(pid, SIGKILL);
		}
		r = ntfsmac_reap_within(pid, KILL_WAIT_MS, &end->wst, NULL);
		if (r == NTFSMAC_REAP_RUNNING)
			(void)ntfsmac_mw_track_unreaped(pid);
		/* it can have ended by itself just before the signal: then it keeps its status */
		end->timed_out = late && (r == NTFSMAC_REAP_RUNNING ||
					  (r == NTFSMAC_REAP_DONE && WIFSIGNALED(end->wst) && WTERMSIG(end->wst) == SIGKILL));
	}
	end->reaped = r == NTFSMAC_REAP_DONE;
}

void ntfsmac_helper_run_as(uid_t uid, char *const tool[], unsigned wait_ms, char *out, size_t cap,
			   ntfsmac_helper_end *end)
{
	char uidtxt[16], who[24];
	char *argv[7 + TOOL_ARGC_MAX + 1] = {(char *)"/bin/launchctl", (char *)"asuser", uidtxt,
					     (char *)"/usr/bin/sudo", (char *)"-n", (char *)"-u", who};
	size_t n;

	memset(end, 0, sizeof *end);
	for (n = 0; tool[n] != NULL; n++) {
		if (n >= TOOL_ARGC_MAX)
			return;
		argv[7 + n] = tool[n];
	}
	if (uid == 0 || n == 0)
		return;
	snprintf(uidtxt, sizeof uidtxt, "%u", (unsigned)uid);
	snprintf(who, sizeof who, "#%u", (unsigned)uid);
	ntfsmac_helper_run(argv, wait_ms, out, cap, end);
}

#endif
