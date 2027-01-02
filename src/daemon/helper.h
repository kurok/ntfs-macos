/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_HELPER_H
#define NTFSMAC_DAEMON_HELPER_H

/*
 * A helper of the console user (T-M7-96): a short program of macOS, or the Mac app, that must run in that user's session, for
 * the notification banner (notify.c) and for the state of the macFUSE extension (main.c). macOS only.
 */

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__APPLE__)

/* How a run of a helper ended. All zero when it was not started. */
typedef struct ntfsmac_helper_end {
	bool started;
	/* Out of time: our SIGKILL ended it, or it is still there after it (then it is on the list of unreaped
	 * children). Not set for a helper that died of another signal. */
	bool timed_out;
	bool reaped;    /* `wst` is its wait status; false: how it ended is not known */
	int wst;
	bool output_ok; /* the output ended in time and is not longer than `cap` */
	size_t len;     /* bytes in `out` */
} ntfsmac_helper_end;

/*
 * Run argv[0], an absolute path, and wait for it at most `wait_ms`; then its process group gets SIGKILL. No
 * shell, a fixed environment, a process group of its own, and no descriptor of the daemon but 0 to 2, which are
 * /dev/null. With `out`, its stdout and stderr are read into `out`, which has room for `cap` bytes: then `wait_ms` is the
 * limit for the end of the output, and the exit must follow within 1 s. A killed helper that is not gone after 1 s
 * goes on the list of unreaped children (unreaped.h): the call never waits without a limit.
 */
void ntfsmac_helper_run(char *const argv[], unsigned wait_ms, char *out, size_t cap, ntfsmac_helper_end *end);

/*
 * The same for `tool` (its path and arguments, NULL at the end) in the session of the user `uid`:
 * `launchctl asuser UID sudo -n -u #UID TOOL...`. Not started for uid 0 or a `tool` that is too long.
 */
void ntfsmac_helper_run_as(uid_t uid, char *const tool[], unsigned wait_ms, char *out, size_t cap,
			   ntfsmac_helper_end *end);

#endif

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_HELPER_H */
