/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_SPAWN_CONFIG_H
#define NTFSMAC_DAEMON_SPAWN_CONFIG_H

/*
 * Settings of the spawn module (T-M4-01). The calls themselves are declared
 * in internal.h; this header holds what the daemon sets once at start and
 * what tests replace.
 *
 * Status of the calls in internal.h, as spawn.c gives them:
 *
 *   ntfsmac_spawn_probe
 *     OK         verdict parsed; `verdict` holds it.
 *     INVAL      bad argument; `verdict` is still set to `unknown`.
 *     DENIED     this process may not start a child as the configured user.
 *     TIMEOUT    the probe ran past `timeout_s`; it was killed.
 *     IO         could not start, non-zero exit, killed by a signal, output
 *                over 64 KiB, or output that the strict parser refused.
 *     In every status other than OK `verdict` is the fail-closed `unknown`.
 *
 * Sandbox (T-M4-06): on macOS every child starts through /usr/bin/sandbox-exec
 * with the profile `NTFSMAC_PATH_SANDBOX_DIR/probe.sb`, `volmark.sb` or
 * `worker.sb`. The module opens the profile without following a link, checks
 * with fstat on that descriptor that it is a regular file owned by root that
 * no one else can write, reads it and gives sandbox-exec the text (`-p`), so
 * the file cannot change between the check and the use. If the check fails the
 * call returns DENIED (IO for the worker, whose DENIED says that its arguments
 * were refused) and nothing starts. A profile that does not load makes
 * sandbox-exec exit before the program runs, so the program never runs
 * unsandboxed. The profiles are in integration/sandbox/; the parameters they
 * take are listed there. Elsewhere (Linux, for tests of the portable parts)
 * there is no sandbox.
 *
 * The test seams (the sandbox directory, the tool, the owner of the profiles,
 * the hook after `argv_check()`) exist only if NTFSMAC_TEST_SEAMS is defined.
 * CMake defines it unless the option of that name is OFF (preset `product`),
 * so a product build cannot start a child without the sandbox or with another
 * tool or profile directory.
 *
 *   ntfsmac_spawn_volmark
 *     OK         exit code 0.
 *     INVAL      bad argument.
 *     DENIED     as for the probe.
 *     IO         could not start (`*exit_code` is -3: nothing of volmark ran,
 *                the fork failed or its copy of the daemon reported a failed
 *                exec and was reaped), or the exit code was not 0 (`*exit_code`
 *                holds it; 128 + n for a death by signal n after the go byte,
 *                -1 for one before it: nothing was written).
 *     TIMEOUT    killed. `*exit_code` is -1 if the daemon never sent the go
 *                byte (no write was started) and -2 if it did (a write may be
 *                cut). The go handshake (M7-F08, ARCHITECTURE.md section 3.6):
 *                volmark gets `--go-fd N`, prints `w` and writes nothing until
 *                it has read the byte `g` from N; the daemon sends it when it
 *                reads `w` with time left, and closes the pipe before any
 *                SIGKILL. Also -1 when the start itself timed out (M7-F05):
 *                volmark may have run, but without the go byte it wrote
 *                nothing; the child was killed and reaped. IO after the
 *                start (a failed read or reap) gives -1 or -2 the same way.
 *     BUSY       killed but not reaped within the bound (`*exit_code` is -4): the
 *                child may still hold the device. Its pid is handed to the list
 *                of unreaped children (ntfsmac_mw_track_unreaped()), which reaps
 *                it later (T-M7-30). Also for a child killed during its start
 *                and not reaped (M7-F05).
 *     -3 is never given for a child that may have run, so a caller may take
 *     it as "nothing was written".
 *
 * Every child killed during its start (no exec status within 10 s, or a
 * failed exec), and every probe killed after its start, that is not reaped
 * within 5 s is handed to the list of unreaped children too, never dropped
 * (M7-F05, T-M7-65). The probe and the worker keep the statuses listed here.
 *
 *   ntfsmac_spawn_worker
 *     OK         the worker's mount appeared (T-M7-31): exactly one row has the mount point,
 *                it is a FUSE mount owned by the worker's user and its f_fsid was not at the
 *                mount point before the spawn; with a session channel to read (`run->ew`), the
 *                worker has also written its `S` record. `child` is live, `*mounted_ro` is set
 *                and `child->mount_id` is the f_fsid of that row.
 *     INVAL      bad argument.
 *     DENIED     the option builder or `argv_check()` refused. Nothing was
 *                started. (A `usermapping` file the daemon does not accept is not
 *                a refusal: the worker is started without the option.)
 *     IO         could not start, or the worker exited before the mount
 *                appeared. The process group was killed and reaped and
 *                `child->pid` is -1.
 *     TIMEOUT    the mount did not appear (or was not confirmed by the `S`
 *                record) within `mount_wait_s`. The process group got SIGKILL.
 *                `child->pid` is -1 once the leader is reaped; if it could not
 *                be reaped in 5 s it stays set, and the caller, after its own
 *                bounded wait, hands the worker to the list of unreaped
 *                children with ntfsmac_child_abandon() (T-M7-33), which reaps
 *                it later; it never just drops the pid.
 *     BUSY       T-M7-31: a mount at the mount point is not the worker's: more
 *                than one row has the path, a row is not FUSE or is owned by
 *                another user, or its f_fsid was there before the spawn. The
 *                process group got SIGKILL, and `child->pid` is as for TIMEOUT.
 *                The caller fails the attach closed.
 *
 * Teardown of a worker (audit M1): every kill of a worker (the failures above,
 * ntfsmac_child_kill_group()) also kills its descendants that left the process
 * group, found by walking the process tree; and when the worker is gone
 * (ntfsmac_child_poll() reports the exit, or a spawn fails) one look, without a
 * wait, kills each leftover of the worker that still holds the device. The daemon
 * asks once more with ntfsmac_child_device_check(), which waits for at most
 * NTFSMAC_DEVICE_CHECK_WAIT_MS, before it reports a volume detached.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "internal.h"
#include "ntfsmac/options.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Default paths of the install manifest (ARCHITECTURE.md section 10). */
#define NTFSMAC_PATH_PROBE "/usr/local/libexec/ntfs-macos/ntfsmac-probe"
#define NTFSMAC_PATH_VOLMARK "/usr/local/libexec/ntfs-macos/ntfsmac-volmark"
#define NTFSMAC_PATH_WORKER "/usr/local/libexec/ntfs-macos/ntfsmac-worker"
/*
 * The one other program the worker's sandbox lets it exec (process-exec in
 * integration/sandbox/worker.sb; a test keeps the two equal). A leftover of it is a leftover of
 * the worker for the device sweep.
 */
#define NTFSMAC_PATH_MACFUSE_HELPER \
	"/Library/Filesystems/macfuse.fs/Contents/Resources/macfuse.app/Contents/MacOS/macfuse"

/* Sandbox profiles and the tool that applies them (ARCHITECTURE.md section 6). */
#define NTFSMAC_PATH_SANDBOX_DIR "/Library/Application Support/ntfs-macos/sandbox"
#define NTFSMAC_PATH_SANDBOX_EXEC "/usr/bin/sandbox-exec"

/* Further wait for volmark after the go byte (ARCHITECTURE.md section 3.6). */
#define NTFSMAC_VOLMARK_WRITE_WAIT_S 120u

/* One row of the mount table at a mount point, as the mount wait judges it (T-M7-31). */
typedef struct ntfsmac_mount_row {
	bool fuse;      /* f_fstypename is a macFUSE type (the list of ntfsmac_mw_fstype_is_fuse) */
	uid_t owner;    /* f_owner: the user that made the mount */
	uint64_t id;    /* f_fsid */
	bool read_only; /* MNT_RDONLY */
} ntfsmac_mount_row;

/* The rows the mount wait keeps of one path; more rows at the path are counted, not kept. */
#define NTFSMAC_MOUNT_ROWS_MAX 4u

/*
 * The rows of the mount table whose mount point is `mount_point`: `*n` is their number (also when
 * it is larger than `cap`) and `rows[0..min(*n, cap))` the first of them in table order. The
 * default asks getfsstat(MNT_NOWAIT) on macOS, which does not call into the file system; the
 * source name (f_mntfromname) is not reported, because it cannot tell the worker's mount from
 * another libfuse mount of the same user (ARCHITECTURE.md section 6). Tests replace it.
 */
typedef ntfsmac_dmn_status (*ntfsmac_mount_lookup_fn)(const char *mount_point, ntfsmac_mount_row *rows,
						       size_t cap, size_t *n);

/* Test seam (NTFSMAC_TEST_SEAMS): called after `argv_check()` accepted the vector, may change it. */
typedef void (*ntfsmac_vector_hook_fn)(ntfsmac_worker_argv *av);

/*
 * Test seam (NTFSMAC_TEST_SEAMS): told each step of the end of a child that exited by itself, in
 * the order they happen: 'p' its exit was seen without reaping it, 'k' its process group got
 * SIGKILL, 'r' it was reaped. Called on the thread of the spawn call.
 */
typedef void (*ntfsmac_reap_trace_fn)(pid_t pid, char step);

/*
 * Test seam (NTFSMAC_TEST_SEAMS, T-M7-33): replaces the bounded reap of a worker or volmark that
 * got SIGKILL (5 s). True when `pid` was reaped (`*status` is its wait status), false when it was
 * not reaped in time; a test answers false to make a child that is stuck after SIGKILL.
 */
typedef bool (*ntfsmac_reap_fn)(pid_t pid, int *status, unsigned ms);

/*
 * The strings are not copied and must outlive the calls. The daemon sets this
 * once before its first spawn; a call to ntfsmac_spawn_config_set() while a
 * spawn runs on another thread is not supported.
 */
typedef struct ntfsmac_spawn_config {
	const char *probe_path;
	const char *volmark_path;
	const char *worker_path;
#if defined(NTFSMAC_TEST_SEAMS)
	const char *sandbox_dir;       /* NULL: no sandbox */
	const char *sandbox_exec_path; /* NULL: NTFSMAC_PATH_SANDBOX_EXEC */
	uid_t sandbox_owner;           /* owner the profiles must have: 0 (root) */
	/*
	 * The file the daemon reads and checks for `usermapping=`, and the owner it must have; NULL is
	 * NTFSMAC_USERMAPPING_PATH and 0 (root) is the owner when the path is NULL. Only the file that
	 * is read changes: the option in the vector and the sandbox parameters keep the product path
	 * (`argv_check()` rule 3 requires it).
	 */
	const char *usermapping_path;
	uid_t usermapping_owner;       /* used only if `usermapping_path` is not NULL */
#endif
	uid_t unpriv_uid;          /* probe and volmark run as this user ("nobody") */
	gid_t unpriv_gid;
	int child_stderr_fd;       /* stderr of every child; -1 is /dev/null */
	bool hide_hid_files;       /* opt-ins of section 3.3, from the configuration */
	bool permissions;
	bool usermapping;
	unsigned mount_poll_ms;    /* 0 means 50 */
	unsigned volmark_write_wait_s; /* 0 means NTFSMAC_VOLMARK_WRITE_WAIT_S */
	ntfsmac_mount_lookup_fn mount_lookup;      /* NULL: the system table */
#if defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_vector_hook_fn after_check_hook;   /* NULL: none */
	ntfsmac_reap_trace_fn reap_trace;          /* NULL: none */
	ntfsmac_reap_fn reap;                      /* NULL: the real bounded reap */
	/*
	 * T-M7-43, I-DMN-15 c: the worker's program is started this many seconds late (1..60; 0: at
	 * once), so its mount appears late. The `--exec-as` step sleeps before it starts the program;
	 * the worker process and its descriptors exist from the spawn on.
	 */
	unsigned worker_delay_s;
	/*
	 * M7-F05, U-SPN-44: the wait for the exec status of a start, in ms (0: 10 s), and a delay in
	 * the forked child before it execs (0: none), so that a test can make the start time out.
	 */
	unsigned exec_wait_ms;
	unsigned exec_hold_ms;
	/*
	 * M7-F08, U-SPN-45: the volmark read loop starts this many ms late (0: at once), so that `w`
	 * can wait unread in the pipe until the first limit has run out.
	 */
	unsigned volmark_read_hold_ms;
#endif
} ntfsmac_spawn_config;

#if defined(NTFSMAC_TEST_SEAMS)
/* The environment variable that carries `worker_delay_s` to the `--exec-as` step. */
#define NTFSMAC_TEST_WORKER_DELAY_ENV "NTFSMAC_TEST_WORKER_DELAY_S"
#define NTFSMAC_TEST_WORKER_DELAY_MAX 60u
#endif

/*
 * Manifest paths, the user `nobody`, no opt-ins, no seams. On macOS the sandbox
 * is on (with seams, `sandbox_dir` is the install directory); elsewhere there is none.
 */
void ntfsmac_spawn_config_default(ntfsmac_spawn_config *cfg);
void ntfsmac_spawn_config_set(const ntfsmac_spawn_config *cfg);

/*
 * The two parts of the worker's start that need no root and no process, here for a host test
 * (startup_test.c). Both are used by spawn.c only.
 *
 * The command that starts `path` with `argv` (argv[0] is `path` itself) in the session of the user:
 * `launchctl asuser UID SELF --exec-as UID GID path argv[1]...`, where SELF is this program. `w`
 * holds the strings it adds; the others are not copied. False when the vector does not fit, and off
 * macOS.
 */
#define NTFSMAC_SESSION_ARGV_MAX 48
typedef struct ntfsmac_session_wrap {
	char *argv[NTFSMAC_SESSION_ARGV_MAX];
	char uid[24];
	char gid[24];
	char self[1024]; /* PATH_MAX of macOS */
} ntfsmac_session_wrap;
bool ntfsmac_spawn_session_wrap(uid_t uid, gid_t gid, const char *path, char *const *argv,
				ntfsmac_session_wrap *w);

/*
 * The whole environment of the program that the `--exec-as` step starts, as the daemon built it:
 * the fixed PATH, and the first NTFSMAC_ERRFD of `old` whose value is a number of 1 to 4 digits.
 * Everything else in `old` is dropped, because launchctl may have added variables of its own. The
 * strings are not copied; the array ends with NULL.
 */
#define NTFSMAC_EXEC_AS_ENV_MAX 3
void ntfsmac_spawn_exec_as_env(char *const *old, char *env[NTFSMAC_EXEC_AS_ENV_MAX]);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_SPAWN_CONFIG_H */
