/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_OPTIONS_H
#define NTFSMAC_DAEMON_OPTIONS_H

/*
 * The options of ntfsmacd (options.c, T-M7-91). main() reads them once, before anything else.
 */

#include <stdbool.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Only what narrows or locates. There is no option and no file that changes check 4 of ADR-019
 * (env.authz comes from ntfsmac_ctl_default_authz() alone), and nothing here turns a refusal of
 * the policy into a mount.
 */
typedef struct ntfsmac_options {
	bool automount_ro;       /* --automount-mode=ro: attaches are read-only (section 3.6) */
	bool automount_given;    /* --automount-mode= was given: the file of section 3.6 is not read */
#if defined(NTFSMAC_TEST_SEAMS)
	const char *socket_path; /* --socket PATH */
	const char *journal_dir; /* --journal-dir DIR */
	const char *child_log;   /* --child-log FILE: stderr of the probe, volmark and worker */
	bool marker_disabled;    /* --no-marker */
	bool has_console_uid;    /* --console-uid UID: when no one is logged in at the console */
	uid_t console_uid;
	const char *console_uid_file; /* --console-uid-file PATH: the console uid, read at every look
				       * and watched like /dev/console (T-M7-23); empty, missing or
				       * 0 is "no user" */
	const char *fail_fu_file; /* --fail-forced-unmount-file PATH: read at every forced unmount of a
				   * volume's mount point; when it holds that volume's BSD name, the
				   * forced unmount reports a failure and unmounts nothing (T-M7-27,
				   * I-DMN-30) */
	unsigned worker_delay_s;  /* --worker-mount-delay SECONDS (1..60): each worker's program starts
				   * this late, so its mount appears late (T-M7-43, I-DMN-15 c) */
	const char *stall_pu_file; /* --stall-plain-unmount-file PATH: read at every plain unmount of a
				    * volume's mount point; when it holds that volume's BSD name, a plain
				    * unmount that worked is reported as a time-out, as after heavy writes
				    * on macFUSE 5.5.0 (the mount is gone, the call did not answer in time;
				    * T-M7-60, I-DMN-34) */
	unsigned prespawn_delay_s; /* --prespawn-delay SECONDS (1..60): an attach whose session began
				    * waits this long before its last look and the worker's spawn
				    * (T-M7-62, I-DMN-35) */
	unsigned decided_delay_s; /* --decided-delay SECONDS (1..60): an attach whose session began waits
				   * this long before it applies DECIDED (M7-D03, I-DMN-36) */
	const char *fail_ml_file; /* --fail-mount-look-file PATH: read at every look of mount_look()
				   * and force_unmount_look(); when it holds that volume's BSD name, the
				   * look reports a mount table that cannot be read (-1); the mount-table
				   * watcher still reads the real table (T-M7-67, I-DMN-30b) */
#endif
} ntfsmac_options;

/*
 * Read the arguments into `*o`, which the caller sets to zero first. False: an unknown option, or one without its
 * value or with a wrong one; `*o` is then not to be used. The texts in `*o` point into `argv`.
 */
bool ntfsmac_options_parse(ntfsmac_options *o, int argc, char **argv);

/* The usage line, on stderr. */
void ntfsmac_options_usage(void);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_OPTIONS_H */
