/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_CONSOLEWATCH_H
#define NTFSMAC_DAEMON_CONSOLEWATCH_H

/*
 * When a user is at the console again, volumes that wait for one are attached (consolewatch.c, T-M7-23, T-M7-91). This
 * is the "when"; which volumes wait, and their attach, are questions to the caller. macOS only (libdispatch).
 */

#include <stdbool.h>

#if defined(__APPLE__)
#ifdef __cplusplus
extern "C" {
#endif

/* Every function is called on the queue of the watch; `stopping` also on that of the caller. None may be NULL. */
typedef struct ntfsmac_console_watch_ops {
	void *ctx;
	const char *path; /* what is watched: /dev/console. The text must stay. */
	unsigned poll_s;  /* between two looks of the poll, and the delay of _kick_later() */
	bool (*stopping)(void *ctx);
	bool (*user)(void *ctx);          /* is a user at the console? */
	bool (*waiting)(void *ctx);       /* does a volume wait for one, with no attach queued for it? */
	void (*queue_waiting)(void *ctx); /* queue the attach of each such volume */
} ntfsmac_console_watch_ops;

/* Start the one watch of the program, with a first look. */
void ntfsmac_console_watch_start(const ntfsmac_console_watch_ops *ops);
/* A volume began to wait: look now, or in `poll_s`. Nothing before the start and once the daemon stops. */
void ntfsmac_console_watch_kick(void);
void ntfsmac_console_watch_kick_later(void);

#ifdef __cplusplus
}
#endif
#endif /* __APPLE__ */

#endif /* NTFSMAC_DAEMON_CONSOLEWATCH_H */
