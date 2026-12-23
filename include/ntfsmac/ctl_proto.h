/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_CTL_PROTO_H
#define NTFSMAC_CTL_PROTO_H

/*
 * Wire names of the daemon control protocol (docs/ARCHITECTURE.md section
 * 3.4), shared by the daemon (src/daemon/ctl*.c) and the CLI (src/cli/).
 * Every string here is fixed text: a reply never echoes bytes taken from a
 * request or from a disk. The name functions live in src/daemon/ctl_parse.c.
 */

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Default socket path (section 3.4), in a directory of its own (T-M7-36): /var/run itself is
 * writable by group daemon. The daemon makes the directory at every start (/var/run is emptied at
 * boot) and refuses to start unless it is a real directory owned by root with no group or other
 * write bit. The CLI checks that the peer on this path runs as root.
 */
#define NTFSMAC_CTL_SOCKET_DIR "/var/run/ntfs-macos"
#define NTFSMAC_CTL_SOCKET_PATH NTFSMAC_CTL_SOCKET_DIR "/ntfsmacd.sock"

/*
 * Mach service of the privileged requests (journal_clear, repair; ADR-019,
 * amendment 2026-11-16). T-M4-14 adds the listener (src/daemon/ctl_xpc.c) and T-M4-08 the
 * MachServices entry of the launchd plist. A request is one message: a dictionary with the
 * string NTFSMAC_CTL_XPC_KEY_REQUEST (the same JSON line as on the socket); the reply is a
 * dictionary with the string NTFSMAC_CTL_XPC_KEY_REPLY (the same reply line). The Unix socket
 * answers `journal_clear` and `repair` with `denied`, reason `wrong_channel`, and this service
 * answers every other command the same way. The worker and volmark sandbox
 * profiles (integration/sandbox/) deny looking it up; the spawn module hands
 * this name to them as the parameter XPC_SERVICE, so it is defined only here.
 */
#define NTFSMAC_CTL_XPC_SERVICE "org.ntfs-macos.ctl.privileged"
#define NTFSMAC_CTL_XPC_KEY_REQUEST "request"
#define NTFSMAC_CTL_XPC_KEY_REPLY "reply"

/* One request line: at most 4096 bytes without the newline. */
#define NTFSMAC_CTL_LINE_MAX 4096u

/* The reply buffer the daemon hands to every operation. */
#define NTFSMAC_CTL_REPLY_MAX (64u * 1024u)

/*
 * The one rule for the name of a disk (T-M7-106): "disk" and a number, optionally "s" and a number,
 * each of at most NTFSMAC_CTL_BSD_DIGITS_MAX digits. Never a path. The CLI asks it before it sends a
 * request, the daemon asks it again for each request and each session, and Disk Arbitration for each
 * disk it reports (ntfsmac_da_bsd_name_valid()), so the daemon never has a disk with a longer number.
 * No real disk has one. The longest name has 17 bytes. Defined in src/daemon/ctl_parse.c.
 */
#define NTFSMAC_CTL_BSD_DIGITS_MAX 6u
bool ntfsmac_ctl_bsd_valid(const char *s);

/* Smallest reply buffer ntfsmac_ctl_handle_line() accepts. */
#define NTFSMAC_CTL_REPLY_MIN 256u

/* Authorization Services right of ADR-019, check 4. */
#define NTFSMAC_CTL_RIGHT_NAME "org.ntfs-macos.journal-modify"

/* An AuthorizationExternalForm is 32 bytes; on the wire it is 64 hex digits. */
#define NTFSMAC_CTL_AUTH_FORM_BYTES 32u

/* Request commands: X(IDENTIFIER, "wire name"). */
#define NTFSMAC_CTL_CMD_LIST(X)            \
	X(LIST, "list")                    \
	X(STATUS, "status")                \
	X(MOUNT, "mount")                  \
	X(UNMOUNT, "unmount")              \
	X(DOCTOR, "doctor")                \
	X(JOURNAL_CLEAR, "journal_clear")  \
	X(REPAIR, "repair")

/* Error codes of a failed reply: {"ok":false,"error":"<code>",...}. */
#define NTFSMAC_CTL_ERROR_LIST(X)              \
	X(BAD_JSON, "bad_json")                \
	X(LINE_TOO_LONG, "line_too_long")      \
	X(UNKNOWN_COMMAND, "unknown_command")  \
	X(BAD_FIELD, "bad_field")              \
	X(DENIED, "denied")                    \
	X(NOT_IMPLEMENTED, "not_implemented")  \
	X(FAILED, "failed")                    \
	X(INTERNAL, "internal")

/* Why a request was refused: {"ok":false,"error":"denied","reason":"<id>"}. */
#define NTFSMAC_CTL_REFUSAL_LIST(X)                          \
	X(PEER_NOT_ALLOWED, "peer_not_allowed")              \
	X(NOT_ADMIN, "not_admin")                            \
	X(SPAWNED_PROCESS, "spawned_process")                \
	X(CLIENT_NOT_SIGNED, "client_not_signed")            \
	X(NO_AUTHORIZATION, "no_authorization")              \
	X(AUTHORIZATION_REPLAYED, "authorization_replayed")  \
	X(AUTHORIZATION_DENIED, "authorization_denied")      \
	X(AUTHORIZATION_RIGHT_INVALID, "authorization_right_invalid") \
	X(CHECK_UNAVAILABLE, "check_unavailable")            \
	X(WRONG_CHANNEL, "wrong_channel")

/*
 * Reason of {"ok":false,"error":"failed","reason":"journal_busy"}: `status` could not read the
 * session journal within its bound because a long job (a repair, a mount) holds the journal (the
 * control socket answers within a fixed time, section 3.4; T-M7-14). Nothing was changed.
 */
#define NTFSMAC_CTL_REASON_JOURNAL_BUSY "journal_busy"

/*
 * The other words of a failed reply that the operations of the daemon write themselves
 * (src/daemon/main.c, volume.c, ctl_journal.c, ctl_repair_mirror.c; T-M7-38). Each is fixed
 * text, and the daemon and the CLI use these macros, never a copy of the word.
 *   no_volume     status, mount, unmount; journal_clear and repair (with "error":"denied"): the
 *                 daemon does not know the BSD name
 *   stopping      mount: the daemon is stopping (T-M7-28)
 *   not_ntfs      mount: the disk is not NTFS (T-M7-11)
 *   wrong_state   mount: the volume is not Appeared or Failed; unmount: not mounted by ntfsmac
 *   unmount_running  mount, unmount: the volume is Unmounting, an unmount of it is still running
 *                 (T-M7-60); also the `reason` of a volume in `list` and `status` while it is
 *                 Unmounting
 *   passive_mode  mount (with "error":"denied"): another NTFS driver is installed (section 8.4)
 *   device_busy   repair (with "error":"denied"): a process may still hold the device (a volmark
 *                 killed and not reaped, or a device not proven free: a program has it open, the
 *                 last mount is not gone, a killed worker was not reaped), also after one more
 *                 check at this request (M7-D02); nothing was probed or written (M7-F06)
 *   busy          unmount, in the member `status`, with `busy_pid` (0 when no holder was found)
 */
#define NTFSMAC_CTL_REASON_NO_VOLUME "no_volume"
#define NTFSMAC_CTL_REASON_STOPPING "stopping"
#define NTFSMAC_CTL_REASON_NOT_NTFS "not_ntfs"
#define NTFSMAC_CTL_REASON_WRONG_STATE "wrong_state"
#define NTFSMAC_CTL_REASON_UNMOUNT_RUNNING "unmount_running"
#define NTFSMAC_CTL_REASON_PASSIVE_MODE "passive_mode"
#define NTFSMAC_CTL_REASON_DEVICE_BUSY "device_busy"
#define NTFSMAC_CTL_STATUS_BUSY "busy"

/*
 * Every word above with the member that carries it (REASON: `reason`, STATUS: `status`) and
 * each command that can get it: X(MEMBER, word, CMD), CMD the suffix of NTFSMAC_CTL_CMD_*.
 * The CLI has a text for each pair; U-CTL-CLI-01 walks this list.
 */
#define NTFSMAC_CTL_OP_WORD_LIST(X)                               \
	X(REASON, NTFSMAC_CTL_REASON_NO_VOLUME, STATUS)           \
	X(REASON, NTFSMAC_CTL_REASON_NO_VOLUME, MOUNT)            \
	X(REASON, NTFSMAC_CTL_REASON_NO_VOLUME, UNMOUNT)          \
	X(REASON, NTFSMAC_CTL_REASON_NO_VOLUME, JOURNAL_CLEAR)    \
	X(REASON, NTFSMAC_CTL_REASON_NO_VOLUME, REPAIR)           \
	X(REASON, NTFSMAC_CTL_REASON_JOURNAL_BUSY, STATUS)        \
	X(REASON, NTFSMAC_CTL_REASON_STOPPING, MOUNT)             \
	X(REASON, NTFSMAC_CTL_REASON_NOT_NTFS, MOUNT)             \
	X(REASON, NTFSMAC_CTL_REASON_WRONG_STATE, MOUNT)          \
	X(REASON, NTFSMAC_CTL_REASON_WRONG_STATE, UNMOUNT)        \
	X(REASON, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING, MOUNT)      \
	X(REASON, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING, UNMOUNT)    \
	X(REASON, NTFSMAC_CTL_REASON_PASSIVE_MODE, MOUNT)         \
	X(REASON, NTFSMAC_CTL_REASON_DEVICE_BUSY, REPAIR)         \
	X(STATUS, NTFSMAC_CTL_STATUS_BUSY, UNMOUNT)

typedef enum ntfsmac_ctl_cmd {
#define X(id, str) NTFSMAC_CTL_CMD_##id,
	NTFSMAC_CTL_CMD_LIST(X)
#undef X
	NTFSMAC_CTL_CMD_COUNT_
} ntfsmac_ctl_cmd;

typedef enum ntfsmac_ctl_error {
#define X(id, str) NTFSMAC_CTL_ERR_##id,
	NTFSMAC_CTL_ERROR_LIST(X)
#undef X
	NTFSMAC_CTL_ERR_COUNT_
} ntfsmac_ctl_error;

typedef enum ntfsmac_ctl_refusal {
#define X(id, str) NTFSMAC_CTL_REFUSE_##id,
	NTFSMAC_CTL_REFUSAL_LIST(X)
#undef X
	NTFSMAC_CTL_REFUSE_COUNT_
} ntfsmac_ctl_refusal;

/* Fixed wire names; "?" for a value out of range. Never NULL. */
const char *ntfsmac_ctl_cmd_name(ntfsmac_ctl_cmd c);
const char *ntfsmac_ctl_error_name(ntfsmac_ctl_error e);
const char *ntfsmac_ctl_refusal_name(ntfsmac_ctl_refusal r);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_CTL_PROTO_H */
