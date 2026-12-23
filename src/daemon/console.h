/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_CONSOLE_H
#define NTFSMAC_DAEMON_CONSOLE_H

/*
 * The user at the console (T-M7-102): the owner of /dev/console. root owns it when no one is logged in.
 *
 * It always reads the device. The test options --console-uid and --console-uid-file, which only a build with the
 * test seams has, are followed by one caller, console_ids() of main.c (who gets the volume). The two others must
 * see the real user in every build: the check of a request of the control socket (ctl_sys.c), and the banner,
 * which can appear only in a session that exists (notify.c).
 */

#include <stdbool.h>
#include <sys/stat.h>
#include <sys/types.h>

/* False, and `*uid` is not set, when no one is logged in or the device cannot be read. Never cached. */
static inline bool ntfsmac_console_uid(uid_t *uid)
{
	struct stat st;

	if (stat("/dev/console", &st) != 0 || st.st_uid == 0)
		return false;
	*uid = st.st_uid;
	return true;
}

#endif /* NTFSMAC_DAEMON_CONSOLE_H */
