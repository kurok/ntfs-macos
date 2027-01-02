/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_CLI_H
#define NTFSMAC_CLI_H

/*
 * The `ntfsmac` command line tool (T-M4-04, docs/ARCHITECTURE.md section 3.4).
 * It talks to the daemon over the control socket and shows the reply. It
 * never opens a device and never prints a string that came from a disk other
 * than the sanitised label the daemon sends (every string it prints passes
 * ntfsmac_cli_print_safe()).
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "ntfsmac/ctl_proto.h"
#include "setup_check.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NTFSMAC_CLI_EXIT_OK 0
#define NTFSMAC_CLI_EXIT_FAILED 1      /* the daemon refused or failed the request */
#define NTFSMAC_CLI_EXIT_USAGE 2       /* bad command line */
#define NTFSMAC_CLI_EXIT_UNAVAILABLE 3 /* no daemon, no answer, not implemented */

/*
 * What the privileged commands (journal-clear, repair) and the setup conditions need from the outside, so
 * that tests can stand in for the system dialog, the XPC service, the terminal and the Mac. NULL members mean
 * the real thing. The real `ntfsmac` never sets them.
 */
typedef struct ntfsmac_cli_authz ntfsmac_cli_authz;
typedef struct ntfsmac_cli_priv_hooks {
	int (*authz_acquire)(const char *prompt, char hex[2 * NTFSMAC_CTL_AUTH_FORM_BYTES + 1],
			     ntfsmac_cli_authz **out, char *err_text, size_t err_cap);
	void (*authz_release)(ntfsmac_cli_authz *h);
	int (*exchange)(const char *service, const char *line, int timeout_ms, char *reply,
			size_t cap, char *err_text, size_t err_cap);
	int (*is_root)(void);
	/* the read-only `status` request on the socket that precedes the confirmation (NULL: real) */
	int (*sock_exchange)(const char *socket_path, const char *line, int timeout_ms, char *reply,
			     size_t cap, char *err_text, size_t err_cap);
	FILE *in; /* where the typed confirmation is read from; NULL: stdin */
	/* nonzero: the daemon accepts only a root caller (check 4 of ADR-019, strategy ROOT_PEER);
	 * NULL: the choice of this build, ntfsmac_cli_root_only() */
	int (*root_only)(void);
	/* `doctor` and `setup-check`: where the setup conditions are looked at (NULL: this Mac) */
	const ntfsmac_setup_env *setup_env;
	/* `automount`: the directory of the setting (NULL: /var/db/ntfs-macos), which the caller owns in a test, and
	 * the new start of the service */
	const char *state_dir;
	int (*restart)(void);
} ntfsmac_cli_priv_hooks;

typedef struct ntfsmac_cli_ctx {
	const char *socket_path;
	FILE *out;
	FILE *err;
	const ntfsmac_cli_priv_hooks *hooks; /* NULL in the real program */
	/* `doctor`: the setup conditions, NTFSMAC_SETUP_COUNT of them, shown after the findings; else NULL */
	const ntfsmac_setup_result *setup;
} ntfsmac_cli_ctx;

/* ------------------------------------------------------------------ */
/* Request builder (req.c)                                             */
/* ------------------------------------------------------------------ */

typedef struct ntfsmac_cli_req {
	char buf[NTFSMAC_CTL_LINE_MAX + 1];
	size_t len;
	bool overflow;
} ntfsmac_cli_req;

/* `{"cmd":"<cmd>"`; then any number of fields; then end. */
void ntfsmac_cli_req_begin(ntfsmac_cli_req *r, ntfsmac_ctl_cmd cmd);
void ntfsmac_cli_req_str(ntfsmac_cli_req *r, const char *key, const char *value);
void ntfsmac_cli_req_bool(ntfsmac_cli_req *r, const char *key, bool value);
/* Closes the object. 0 if the whole request fit, -1 if it did not (nothing must be sent). */
int ntfsmac_cli_req_end(ntfsmac_cli_req *r);

/* ------------------------------------------------------------------ */
/* Text tables (reasons.c)                                             */
/* ------------------------------------------------------------------ */

/* Text for a probe reason code such as "FLAG_DIRTY", or NULL if the code is unknown. */
const char *ntfsmac_cli_reason_text(const char *code);
/* Text for a refusal id such as "not_admin", or NULL. */
const char *ntfsmac_cli_refusal_text(const char *id);
/* The word of row `i` of the gate texts, NULL after the last one: for the test that compares docs/REASONS.md. */
const char *ntfsmac_cli_gate_word(size_t i);

/* Text for the reason of a refused journal_clear or repair ("probe_not_clean"), or NULL. */
const char *ntfsmac_cli_gate_text(const char *id);
/*
 * The same for the reason of a failed reply of `cmd`: `wrong_state` has one text for `mount` and
 * one for `unmount` (NULL for another command); every other id is ntfsmac_cli_gate_text().
 */
const char *ntfsmac_cli_gate_text_cmd(ntfsmac_ctl_cmd cmd, const char *id);
/* Room for any text that the two functions below write into `buf`. */
#define NTFSMAC_CLI_TEXT_MAX 512
/*
 * First line of a `mount` that failed with the reason `token`: the text that `mount` has of its own
 * ("no_console_user": nothing is wrong, the attach waits for a login, T-M7-37; "wrong_state",
 * "unmount_running", "probe_failed"), else that of the volume reason, else the gate text; NULL if
 * there is none. `buf` is used for a volume reason.
 */
const char *ntfsmac_cli_mount_failed_text(const char *token, char *buf, size_t cap);
/* Text for the `status` word of a failed reply of `cmd` ("busy" of `unmount`), or NULL. */
const char *ntfsmac_cli_status_text(ntfsmac_ctl_cmd cmd, const char *status);
/*
 * The reason of a volume as a sentence, written to `buf`, from the table that the notifications use
 * (src/daemon/reason_text.h, T-M7-77), or NULL if the token has no text. `list` prints it only for
 * a reason with a note (ntfsmac_report_reason_noted(), "no_console_user", T-M7-23).
 */
const char *ntfsmac_cli_vreason_text(const char *token, char *buf, size_t cap);
/*
 * The warning of a reply (NTFSMAC_CTL_WARNING_LIST: `warning` of a journal-clear or a repair that was
 * done, and of the `journal` object in `status`) as a sentence for the user (section 3.5, ADR-017);
 * NULL for "none", for NULL and for a word that this program does not know.
 */
const char *ntfsmac_cli_warning_text(const char *word);
/* Text for an error code such as "bad_json", or NULL. */
const char *ntfsmac_cli_error_text(const char *code);
/*
 * The codes of `doctor` findings as the daemon sends them, and the oldest macFUSE it accepts.
 * They are the values of ntfsmac_doctor_code and NTFSMAC_MACFUSE_MIN_* in src/daemon/internal.h;
 * tests/unit/ctl/ctl_cli.c asserts at compile time that the two agree.
 */
enum {
	NTFSMAC_CLI_DOCTOR_MACFUSE_INSTALLED = 1,
	NTFSMAC_CLI_DOCTOR_MACFUSE_VERSION,
	NTFSMAC_CLI_DOCTOR_MACFUSE_EXTENSION,
	NTFSMAC_CLI_DOCTOR_CONFLICT_NONE,
	NTFSMAC_CLI_DOCTOR_CONFLICT_PARAGON,
	NTFSMAC_CLI_DOCTOR_CONFLICT_TUXERA,
	NTFSMAC_CLI_DOCTOR_CONFLICT_OTHER,
	NTFSMAC_CLI_DOCTOR_CONFLICT_UNREADABLE,
	NTFSMAC_CLI_DOCTOR_JOURNAL_ENTRIES,
	NTFSMAC_CLI_DOCTOR_JOURNAL_CORRUPT,
	NTFSMAC_CLI_DOCTOR_JOURNAL_CLEARED,
	NTFSMAC_CLI_DOCTOR_JOURNAL_UNREADABLE,
	NTFSMAC_CLI_DOCTOR_NOTIFY_DELIVERY, /* value = state * 1000 + exit status, see ntfsmac_banner_value() */
	NTFSMAC_CLI_DOCTOR_JOURNAL_LARGE,   /* value = entries in the journal directory */
	NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED, /* value = writable mounts a restart left mounted (#9) */
	NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY, /* value = what failed (ntfsmac_lib_fail), 0 when ok (T-M7-50) */
	NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE, /* value = journal entries skipped at the restart, 0 for a
						  * failed run (T-M7-43) */
	NTFSMAC_CLI_DOCTOR_DISK_ACCESS,       /* value = ntfsmac_disk_access (T-M7-162) */
	NTFSMAC_CLI_DOCTOR_EXT_NOT_APPROVED = 2, /* the `value` of EXTENSION: ntfsmac_doctor_ext_state */
	NTFSMAC_CLI_DOCTOR_EXT_NOT_FOUND = 3,
	NTFSMAC_CLI_DOCTOR_ACCESS_REFUSED = 2, /* the `value` of DISK_ACCESS */
	NTFSMAC_CLI_DOCTOR_ACCESS_UNKNOWN = 3
};
#define NTFSMAC_CLI_BANNER_APP_OFF 11 /* NTFSMAC_BANNER_APP_OFF, asserted in the same place */
#define NTFSMAC_CLI_BANNER_APP_NO_ANSWER 13 /* NTFSMAC_BANNER_APP_NO_ANSWER, the same */
#define NTFSMAC_CLI_BANNER_WAIT_S 10 /* NTFSMAC_BANNER_WAIT_MS / 1000, asserted in tests/unit/ctl/ctl_cli.c */
#define NTFSMAC_CLI_MACFUSE_MIN_MAJOR 5
#define NTFSMAC_CLI_MACFUSE_MIN_MINOR 5

/*
 * Text for one `doctor` finding (the code numbers of ntfsmac_doctor_code in src/daemon/internal.h),
 * or NULL for a code this CLI does not know. `buf` takes the texts that carry a number.
 */
const char *ntfsmac_cli_doctor_text(int code, bool ok, long value, char *buf, size_t cap);
/*
 * The sentence of `doctor` for a setup condition that no finding of the daemon's reply has shown, or NULL when
 * there is nothing to add: the part of a macFUSE that is not installed. `buf` as above.
 */
const char *ntfsmac_cli_setup_text(ntfsmac_setup_cond c, const ntfsmac_setup_result *r, char *buf, size_t cap);

/* ------------------------------------------------------------------ */
/* Output (render.c)                                                   */
/* ------------------------------------------------------------------ */

/*
 * Print `s` with every byte that could act on a terminal written as \xNN:
 * control bytes, DEL, the C1 range, bidirectional controls and invisible
 * format characters (see risky_sequence() in render.c). Valid UTF-8
 * text passes unchanged; invalid bytes are escaped. Returns the number of
 * display columns written (code points, not bytes).
 */
size_t ntfsmac_cli_print_safe(FILE *f, const char *s);

/*
 * Show one reply line. Returns NTFSMAC_CLI_EXIT_OK for {"ok":true,...},
 * NTFSMAC_CLI_EXIT_FAILED for {"ok":false,...}, NTFSMAC_CLI_EXIT_UNAVAILABLE
 * for text that is not a reply.
 */
int ntfsmac_cli_render(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd, const char *reply);
/* The same, without the member `skip` of a reply that is ok (NULL: every member is shown). */
int ntfsmac_cli_render_skip(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd, const char *reply, const char *skip);
/* `doctor`: a line for each setup condition that did not come from the daemon. */
void ntfsmac_cli_print_setup(FILE *f, const ntfsmac_setup_result *setup);

/* ------------------------------------------------------------------ */
/* Socket client (client.c)                                            */
/* ------------------------------------------------------------------ */

/*
 * The time for one exchange on the socket, from the connect to the reply; every caller uses this one
 * (T-M7-104). A live daemon answers or closes a connection within NTFSMAC_CTL_CONN_HOLD_MAX_MS (10 s)
 * of its accept, and before that a busy one can refuse the connect for as long as it is tried again.
 * The rest is a margin, also for an `unmount` that ends some seconds after its bound. A daemon that
 * hangs is given up after this time. tests/unit/ctl/ctl_cli.c asserts at compile time that it is
 * longer than the two together.
 */
#define NTFSMAC_CLI_CONNECT_RETRY_MS 2000
#define NTFSMAC_CLI_SOCKET_TIMEOUT_MS 20000

/*
 * Send one request line and read one reply line into `reply` (NUL
 * terminated, no newline). `timeout_ms` bounds the whole exchange.
 * Returns 0, or -1 with a text for the user in `err_text`. A connect that is
 * refused while a socket file is at the path (a busy daemon whose accept
 * queue is full) is tried again every 100 ms for 2 s within `timeout_ms`,
 * then fails with "busy or not running" (T-M7-34); no file fails at once.
 */
int ntfsmac_cli_exchange(const char *socket_path, const char *line, int timeout_ms, char *reply,
			 size_t cap, char *err_text, size_t err_cap);

/*
 * The same with a check of who answers (T-M7-36): after the connect and before anything is sent,
 * the uid of the server (LOCAL_PEERCRED) must be `server_uid`; on a mismatch, or when it cannot
 * be read, nothing is sent and the call fails with "the socket is not the ntfsmac daemon's".
 * NTFSMAC_CLI_SERVER_ANY checks nothing. ntfsmac_cli_exchange() is this call with 0 (root) for
 * the built-in path NTFSMAC_CTL_SOCKET_PATH and NTFSMAC_CLI_SERVER_ANY for any other path (a
 * socket given with --socket, for tests and development).
 */
#define NTFSMAC_CLI_SERVER_ANY (-1L)
int ntfsmac_cli_exchange_uid(const char *socket_path, long server_uid, const char *line,
			     int timeout_ms, char *reply, size_t cap, char *err_text, size_t err_cap);

/* ------------------------------------------------------------------ */
/* Administrator authorization (authz.c)                               */
/* ------------------------------------------------------------------ */

/*
 * Ask the system for the right org.ntfs-macos.journal-modify (shows the
 * password prompt) and return the external form as 64 hex digits plus NUL.
 * Keep the handle until the daemon has answered, then release it, which
 * destroys the right. Returns 0 on success, -1 with text in `err_text`.
 */
int ntfsmac_cli_authz_acquire(const char *prompt, char hex[2 * NTFSMAC_CTL_AUTH_FORM_BYTES + 1],
			      ntfsmac_cli_authz **out, char *err_text, size_t err_cap);
/*
 * The prompt call of Authorization Services does not fail without a GUI session: it waits (U17,
 * finding 2). ntfsmac_cli_authz_acquire() therefore gives up after NTFSMAC_CLI_PROMPT_TIMEOUT_S
 * seconds. The timeout is applied by this helper, which runs `fn(arg)` on its own thread and
 * waits at most `timeout_ms`: true if `fn` returned in time. A thread that is still blocked is
 * left behind (the program exits soon after). Portable; tested on every host.
 */
#define NTFSMAC_CLI_PROMPT_TIMEOUT_S 120
bool ntfsmac_cli_run_with_timeout(void (*fn)(void *), void *arg, unsigned timeout_ms);
void ntfsmac_cli_authz_release(ntfsmac_cli_authz *h);

/* ------------------------------------------------------------------ */
/* Commands (cli.c, cmd_journal.c, cmd_repair.c, cmd_setup.c)          */
/* ------------------------------------------------------------------ */

/* Send `req` (already ended), render the reply. */
int ntfsmac_cli_run_request(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd,
			    const ntfsmac_cli_req *req);

/*
 * `ntfsmac doctor` (cmd_setup.c, T-M7-180): the daemon's findings, then the setup conditions that it has no finding
 * for. Without an answer of the daemon: what can be seen without it, and NTFSMAC_CLI_EXIT_UNAVAILABLE as before.
 */
int ntfsmac_cli_cmd_doctor(const ntfsmac_cli_ctx *ctx);
/*
 * `ntfsmac setup-check` (cmd_setup.c): one line for each setup condition, "<name> <answer>" or
 * "<name> <answer> <cause>", for a script. NTFSMAC_CLI_EXIT_OK when every answer is "yes", else
 * NTFSMAC_CLI_EXIT_FAILED.
 */
int ntfsmac_cli_cmd_setup_check(const ntfsmac_cli_ctx *ctx);

/* `ntfsmac [--socket PATH] <command> ...`; argv[0] is the program name. */
int ntfsmac_cli_main(int argc, char **argv, FILE *out, FILE *err);

/*
 * `ntfsmac automount [auto | ro]` (cmd_automount.c, ADR-033): without an argument the setting as one word, for a script;
 * with one, write it (root only, refused while a volume is in use) and start the daemon again.
 */
int ntfsmac_cli_cmd_automount(const ntfsmac_cli_ctx *ctx, int argc, char **argv);
/* `ntfsmac journal-clear [--label TEXT --serial HEX8] <bsd>` (cmd_journal.c). */
int ntfsmac_cli_cmd_journal_clear(const ntfsmac_cli_ctx *ctx, int argc, char **argv);
/* `ntfsmac repair --clear-dirty [--label TEXT --serial HEX8] <bsd>` (cmd_repair.c). */
int ntfsmac_cli_cmd_repair(const ntfsmac_cli_ctx *ctx, int argc, char **argv);

/*
 * Same as ntfsmac_cli_main() with the hooks of the privileged commands (tests). `hooks` may be
 * NULL.
 */
int ntfsmac_cli_main_hooks(int argc, char **argv, FILE *out, FILE *err,
			   const ntfsmac_cli_priv_hooks *hooks);

/* ------------------------------------------------------------------ */
/* Privileged requests (priv.c, xpc_client.c)                          */
/* ------------------------------------------------------------------ */

/*
 * One request to the XPC service `service` (NTFSMAC_CTL_XPC_SERVICE for the real program) and
 * its reply line, within `timeout_ms`. 0, or -1 with text in `err_text`. macOS only.
 */
int ntfsmac_cli_privileged_exchange(const char *service, const char *line, int timeout_ms,
				    char *reply, size_t cap, char *err_text, size_t err_cap);

/*
 * Nonzero when this build's daemon accepts journal-clear and repair only from a root caller:
 * U17 showed on macOS 27.2 that a password grant of the CLI does not satisfy the daemon's
 * check, so the product is built with NTFSMAC_AUTHZ_FALLBACK_ROOT (ARCHITECTURE section 3.4).
 */
int ntfsmac_cli_root_only(void);
/* The same for one run: the hook of a test (ntfsmac_cli_priv_hooks.root_only) comes first. */
bool ntfsmac_cli_ctx_root_only(const ntfsmac_cli_ctx *ctx);

/*
 * The flow of journal-clear and repair (ADR-017, ADR-019): print what the action does and does
 * not do, collect the typed label and serial, get the administrator authorization (a system
 * password dialog; a root caller has none and sends no form), send the request on the XPC
 * service, release the authorization, show the reply. `action` is the action of repair
 * and NTFSMAC_CTL_REPAIR_NONE for journal-clear. The authorization form only ever goes to NTFSMAC_CTL_XPC_SERVICE.
 */
int ntfsmac_cli_priv_run(const ntfsmac_cli_ctx *ctx, ntfsmac_ctl_cmd cmd,
			 ntfsmac_ctl_repair_action action, int argc, char **argv);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_CLI_H */
