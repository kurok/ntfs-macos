/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_CLI_SETUP_CHECK_H
#define NTFSMAC_CLI_SETUP_CHECK_H

/*
 * The setup conditions (T-M7-180, ADR-031): what must hold on a Mac before an NTFS disk can be used, each answered
 * with yes, no or unknown. One module for `ntfsmac doctor`, for `ntfsmac setup-check` (the setup script) and for the
 * Mac app. It works before ntfs-macos is installed: then it looks itself. When the daemon has answered `doctor`, the
 * daemon's findings count, because some facts only the daemon can see.
 *
 * It only reads. It needs no root, asks for no password, loads nothing from a network and changes nothing.
 *
 * This header needs no other header of the project, so that the app can import it.
 */

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* UNKNOWN is 0: a result that nobody filled in is never a good one. */
typedef enum ntfsmac_setup_answer {
	NTFSMAC_SETUP_UNKNOWN = 0,
	NTFSMAC_SETUP_YES, /* the condition holds */
	NTFSMAC_SETUP_NO   /* it does not: something has to be done */
} ntfsmac_setup_answer;

/* The conditions, in the order of a setup. ntfsmac_setup_name() gives each its fixed name. */
typedef enum ntfsmac_setup_cond {
	NTFSMAC_SETUP_MACOS_VERSION = 0,
	NTFSMAC_SETUP_APPLE_SILICON,
	NTFSMAC_SETUP_CONFLICT_NONE,
	NTFSMAC_SETUP_MACFUSE_INSTALLED,
	NTFSMAC_SETUP_MACFUSE_VERSION,
	NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY,
	NTFSMAC_SETUP_SERVICE_INSTALLED,
	NTFSMAC_SETUP_SERVICE_RUNNING,
	NTFSMAC_SETUP_MACFUSE_EXTENSION,
	NTFSMAC_SETUP_DISK_ACCESS,
	NTFSMAC_SETUP_COUNT
} ntfsmac_setup_cond;

/* The oldest macOS: the same as in packaging/scripts/preinstall and distribution.xml (U-CTL-SET-06). */
#define NTFSMAC_SETUP_MACOS_MIN_MAJOR 27

#define NTFSMAC_SETUP_CAUSE_MAX 32

typedef struct ntfsmac_setup_result {
	ntfsmac_setup_answer answer;
	/* A word of docs/REASONS.md, "Setup conditions", or "". Only [a-z0-9_], also when the daemon sent it. */
	char cause[NTFSMAC_SETUP_CAUSE_MAX];
	bool from_daemon; /* the answer is the daemon's finding */
	/* For the sentence of `ntfsmac doctor` only: the finding that a look on this Mac gave, code 0 for none. */
	int code;
	long value;
} ntfsmac_setup_result;

/* Where the module looks. Everything NULL or 0: this Mac. Tests put stand-ins here. */
typedef struct ntfsmac_setup_env {
	int (*macos_version)(char *buf, size_t cap); /* 0, or an errno */
	int (*apple_silicon)(bool *yes);             /* 0, or an errno */
	int (*ext_state)(void);                      /* an ntfsmac_doctor_ext_state of src/daemon/internal.h */
	const char *fs_dir;      /* /Library/Filesystems */
	const char *kext_dir;    /* /Library/Extensions */
	const char *lib_path;    /* macFUSE's library */
	uid_t lib_owner;         /* an owner of it accepted besides root */
	const char *daemon_path; /* the program of the service */
	const char *plist_path;  /* its launchd property list */
	const char *socket_path; /* the control socket */
} ntfsmac_setup_env;

/* The fixed name of a condition: that of the `doctor` finding with the same fact, where there is one. Never NULL. */
const char *ntfsmac_setup_name(ntfsmac_setup_cond c);
/* "yes", "no" or "unknown". */
const char *ntfsmac_setup_answer_name(ntfsmac_setup_answer a);

/*
 * Answer every condition into out[NTFSMAC_SETUP_COUNT]. `reply`: the line that the daemon sent to `doctor`, or NULL
 * when none came. The caller makes the request, as it must do for every other command, and checks who answers.
 * `env` NULL: this Mac. Without a finding for the macFUSE extension in `reply`, mount(8) is asked for it, which can
 * take 3 seconds.
 */
void ntfsmac_setup_check(const ntfsmac_setup_env *env, const char *reply,
			 ntfsmac_setup_result out[NTFSMAC_SETUP_COUNT]);

/*
 * If this process may ask for the macFUSE extension itself (pure; for the tests): `console`: somebody is logged in, as
 * `console_uid`; `uid`, `euid`: this process; `graphic`: it runs in the session of the screen.
 */
bool ntfsmac_setup_may_ask_ext(bool console, uid_t console_uid, uid_t uid, uid_t euid, bool graphic);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_CLI_SETUP_CHECK_H */
