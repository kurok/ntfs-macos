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

/*
 * The number of this protocol, in the reply to `version` (section 3.4, T-M7-167). A daemon that is older than
 * that request answers it with `unknown_command`.
 */
#define NTFSMAC_CTL_PROTOCOL 1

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

/* Smallest reply buffer ntfsmac_ctl_handle_line_env() accepts. */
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
	X(VERSION, "version")              \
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
 * (src/daemon/main.c, volume.c, ctl_journal.c, ctl_repair_mirror.c; T-M7-38, T-M7-105). Each is
 * fixed text, and the daemon and the CLI use these macros, never a copy of the word. The words of
 * the gates, of the warnings and of a reply that was done are further down. The reasons of a volume in `list` and `status`,
 * which a failed mount gives too, are in the table of src/daemon/reason_text.c.
 *   no_volume     status, mount, unmount; journal_clear and repair (with "error":"denied"): the
 *                 daemon does not know the BSD name
 *   stopping      mount, unmount: the daemon is stopping (T-M7-28, T-M7-148); it unmounts every volume itself
 *   not_ntfs      mount: the disk is not NTFS (T-M7-11)
 *   wrong_state   mount: the volume is not Appeared or Failed; unmount: not mounted by ntfsmac
 *   unmount_running  mount, unmount: the volume is Unmounting, an unmount of it is still running
 *                 (T-M7-60); also the `reason` of a volume in `list` and `status` while it is
 *                 Unmounting
 *   disk_changed  mount, unmount with the field `serial` (T-M7-174): the disk that has the name now is not
 *                 the one with that serial number, or the daemon does not know its number
 *   passive_mode  mount (with "error":"denied"): another NTFS driver is installed (section 8.4)
 *   device_busy   repair (with "error":"denied"): a process may still hold the device (a volmark
 *                 killed and not reaped, or a device not proven free: a program has it open, the
 *                 last mount is not gone, a killed worker was not reaped), also after one more
 *                 check at this request (M7-D02); nothing was probed or written (M7-F06)
 *   probe_failed  journal_clear, repair (with "error":"denied"): the fresh check could not be made
 *   entry_changed journal_clear (with "error":"denied"): the journal entry is not the checked one
 *   journal       journal_clear: the journal entry could not be moved, or a sync after the move failed
 *                 (then the entry is gone unless a power cut brings it back)
 *   volmark_refused  repair (with "error":"denied"): volmark wrote nothing
 *   binding       repair (with "error":"denied"): not the device that was checked; nothing written
 *   volmark_failed   repair: volmark ended after it was allowed to write
 *   busy          unmount, in the member `status`, with `busy_pid` (0 when no holder was found)
 * `probe_failed`, `binding` and `journal` are also reasons of a volume, with another text.
 */
#define NTFSMAC_CTL_REASON_NO_VOLUME "no_volume"
#define NTFSMAC_CTL_REASON_STOPPING "stopping"
#define NTFSMAC_CTL_REASON_NOT_NTFS "not_ntfs"
#define NTFSMAC_CTL_REASON_WRONG_STATE "wrong_state"
#define NTFSMAC_CTL_REASON_UNMOUNT_RUNNING "unmount_running"
#define NTFSMAC_CTL_REASON_DISK_CHANGED "disk_changed"
#define NTFSMAC_CTL_REASON_PASSIVE_MODE "passive_mode"
#define NTFSMAC_CTL_REASON_DEVICE_BUSY "device_busy"
#define NTFSMAC_CTL_REASON_PROBE_FAILED "probe_failed"
#define NTFSMAC_CTL_REASON_ENTRY_CHANGED "entry_changed"
#define NTFSMAC_CTL_REASON_JOURNAL "journal"
#define NTFSMAC_CTL_REASON_VOLMARK_REFUSED "volmark_refused"
#define NTFSMAC_CTL_REASON_BINDING "binding"
#define NTFSMAC_CTL_REASON_VOLMARK_FAILED "volmark_failed"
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
	X(REASON, NTFSMAC_CTL_REASON_STOPPING, UNMOUNT)           \
	X(REASON, NTFSMAC_CTL_REASON_NOT_NTFS, MOUNT)             \
	X(REASON, NTFSMAC_CTL_REASON_WRONG_STATE, MOUNT)          \
	X(REASON, NTFSMAC_CTL_REASON_WRONG_STATE, UNMOUNT)        \
	X(REASON, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING, MOUNT)      \
	X(REASON, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING, UNMOUNT)    \
	X(REASON, NTFSMAC_CTL_REASON_DISK_CHANGED, MOUNT)         \
	X(REASON, NTFSMAC_CTL_REASON_DISK_CHANGED, UNMOUNT)       \
	X(REASON, NTFSMAC_CTL_REASON_PASSIVE_MODE, MOUNT)         \
	X(REASON, NTFSMAC_CTL_REASON_DEVICE_BUSY, REPAIR)         \
	X(REASON, NTFSMAC_CTL_REASON_PROBE_FAILED, JOURNAL_CLEAR) \
	X(REASON, NTFSMAC_CTL_REASON_PROBE_FAILED, REPAIR)        \
	X(REASON, NTFSMAC_CTL_REASON_ENTRY_CHANGED, JOURNAL_CLEAR) \
	X(REASON, NTFSMAC_CTL_REASON_JOURNAL, JOURNAL_CLEAR)      \
	X(REASON, NTFSMAC_CTL_REASON_VOLMARK_REFUSED, REPAIR)     \
	X(REASON, NTFSMAC_CTL_REASON_BINDING, REPAIR)             \
	X(REASON, NTFSMAC_CTL_REASON_VOLMARK_FAILED, REPAIR)      \
	X(STATUS, NTFSMAC_CTL_STATUS_BUSY, UNMOUNT)

/*
 * The member `status` of a failed reply (T-M7-171): X(ID, word), ID the suffix of NTFSMAC_DMN_E_* in the
 * daemon's internal.h. A status that is missing here does not compile in status.c. `busy` of an `unmount` has
 * a meaning of its own, see above. NTFSMAC_CTL_STATUS_UNKNOWN stands for a number that is no status: a fault.
 */
#define NTFSMAC_CTL_STATUS_LIST(X)          \
	X(NOTIMPL, "not_implemented")       \
	X(INVAL, "invalid_argument")        \
	X(STATE, "wrong_state")             \
	X(BUSY, NTFSMAC_CTL_STATUS_BUSY)    \
	X(IO, "io_error")                   \
	X(TIMEOUT, "timeout")               \
	X(DENIED, "denied")                 \
	X(RANGE, "over_limit")
#define NTFSMAC_CTL_STATUS_UNKNOWN "unknown"

/* A reason of a volume that the CLI looks for too: nobody is logged in, the attach waits (T-M7-23). */
#define NTFSMAC_CTL_REASON_NO_CONSOLE_USER "no_console_user"

/*
 * The gate of a journal_clear or a repair that said no (docs/ARCHITECTURE.md section 3.2), as the
 * `reason` with "error":"denied": X(ID, word), ID the suffix of NTFSMAC_GATE_* in policy.h. A gate
 * has one meaning for every command. A gate of the policy that is missing here does not compile in
 * ctl_journal.c; one without a text in the CLI fails U-CTL-CLI-01.
 */
#define NTFSMAC_CTL_GATE_INVALID_INPUT "invalid_input"
#define NTFSMAC_CTL_GATE_NO_ENTRY "no_entry"
#define NTFSMAC_CTL_GATE_PROBE_NOT_CLEAN "probe_not_clean"
#define NTFSMAC_CTL_GATE_MOUNTED_RW "mounted_rw"
#define NTFSMAC_CTL_GATE_LIVE_SESSION "live_session"
#define NTFSMAC_CTL_GATE_PROBE_NOT_DIRTY_FLAG "probe_not_dirty_flag"
#define NTFSMAC_CTL_GATE_LOG_NOT_CLEAN "log_not_clean"
#define NTFSMAC_CTL_GATE_HIBERFILE "hiberfile"
#define NTFSMAC_CTL_GATE_FLAGS "flags"
#define NTFSMAC_CTL_GATE_MOUNTED "mounted"
#define NTFSMAC_CTL_GATE_PEER "peer"
#define NTFSMAC_CTL_GATE_CONFIRMATION "confirmation"
#define NTFSMAC_CTL_GATE_PROBE_NOT_MIRROR_SPLIT "probe_not_mirror_split"
#define NTFSMAC_CTL_GATE_EARLIER_FINDING "earlier_finding"
#define NTFSMAC_CTL_GATE_LIST(X)                                          \
	X(INVALID_INPUT, NTFSMAC_CTL_GATE_INVALID_INPUT)                  \
	X(NO_ENTRY, NTFSMAC_CTL_GATE_NO_ENTRY)                            \
	X(PROBE_NOT_CLEAN, NTFSMAC_CTL_GATE_PROBE_NOT_CLEAN)              \
	X(MOUNTED_RW, NTFSMAC_CTL_GATE_MOUNTED_RW)                        \
	X(LIVE_SESSION, NTFSMAC_CTL_GATE_LIVE_SESSION)                    \
	X(PROBE_NOT_DIRTY_FLAG, NTFSMAC_CTL_GATE_PROBE_NOT_DIRTY_FLAG)    \
	X(LOG_NOT_CLEAN, NTFSMAC_CTL_GATE_LOG_NOT_CLEAN)                  \
	X(HIBERFILE, NTFSMAC_CTL_GATE_HIBERFILE)                          \
	X(FLAGS, NTFSMAC_CTL_GATE_FLAGS)                                  \
	X(MOUNTED, NTFSMAC_CTL_GATE_MOUNTED)                              \
	X(PEER, NTFSMAC_CTL_GATE_PEER)                                    \
	X(CONFIRMATION, NTFSMAC_CTL_GATE_CONFIRMATION)                    \
	X(PROBE_NOT_MIRROR_SPLIT, NTFSMAC_CTL_GATE_PROBE_NOT_MIRROR_SPLIT) \
	X(EARLIER_FINDING, NTFSMAC_CTL_GATE_EARLIER_FINDING)

/*
 * The member `warning` of a journal_clear or a `repair --clear-dirty` that was done, and of the
 * `journal` object in `status` (section 3.5, ADR-017): X(word). The CLI has one text for each.
 * NTFSMAC_CTL_WARNING_NONE has no text, so it is not in the list.
 *   write_error    the session that left the entry ended with a write error
 *   lost_flush     the marker is gone, but nothing shows that the volume was checked
 *   journal_entry  repair: this Mac had left the volume open
 *   unreadable     `status`: there is an entry, but it is corrupt or could not be read (T-M7-103)
 */
#define NTFSMAC_CTL_WARNING_NONE "none"
#define NTFSMAC_CTL_WARNING_WRITE_ERROR "write_error"
#define NTFSMAC_CTL_WARNING_LOST_FLUSH "lost_flush"
#define NTFSMAC_CTL_WARNING_JOURNAL_ENTRY "journal_entry"
#define NTFSMAC_CTL_WARNING_UNREADABLE "unreadable"
#define NTFSMAC_CTL_WARNING_LIST(X)          \
	X(NTFSMAC_CTL_WARNING_WRITE_ERROR)   \
	X(NTFSMAC_CTL_WARNING_LOST_FLUSH)    \
	X(NTFSMAC_CTL_WARNING_JOURNAL_ENTRY) \
	X(NTFSMAC_CTL_WARNING_UNREADABLE)

/* The member `name_check` of a repair that was done: the check of the names ran out of time (T-M7-81). */
#define NTFSMAC_CTL_NAME_CHECK_TIMED_OUT "timed_out"

/*
 * The other words of a journal_clear or a repair that was done: `result`, and `journal_entry` of a
 * repair, what became of the journal entry of the volume (sync_mirror never touches it): `kept` when it is
 * still there, `removed` also when only a sync after the removal failed (the log then says so). The `state`
 * of a sync_mirror is the name of a probe state.
 */
#define NTFSMAC_CTL_RESULT_CLEARED "cleared"
#define NTFSMAC_CTL_RESULT_REPAIRED "repaired"
#define NTFSMAC_CTL_ENTRY_NONE "none"
#define NTFSMAC_CTL_ENTRY_REMOVED "removed"
#define NTFSMAC_CTL_ENTRY_KEPT "kept"
#define NTFSMAC_CTL_ENTRY_UNTOUCHED "untouched"

/*
 * The members `marker`, `state` and `left_open` of the `journal` object in `status` (section 3.5).
 * X(ID, word), ID the suffix of NTFSMAC_JOURNAL_MARKER_* in journal.h; a marker that is missing here
 * does not compile in ctl_journal.c. `left_open` is a time, or this word when it cannot be written.
 * The state `unreadable` comes without a marker and a time: nobody could read them (T-M7-103).
 */
#define NTFSMAC_CTL_JOURNAL_MARKER_LIST(X) \
	X(PENDING, "pending")              \
	X(SET, "set")                      \
	X(FAILED, "failed")                \
	X(NONE, "none")
#define NTFSMAC_CTL_JOURNAL_STATE_OPEN "open"
#define NTFSMAC_CTL_JOURNAL_STATE_WRITE_ERROR "write_error"
#define NTFSMAC_CTL_JOURNAL_STATE_UNREADABLE "unreadable"
#define NTFSMAC_CTL_JOURNAL_LEFT_OPEN_UNKNOWN "unknown"

/* The `mode` of a mount request. Without it the mode is `auto`. */
#define NTFSMAC_CTL_MODE_RO "ro"
#define NTFSMAC_CTL_MODE_AUTO "auto"

/*
 * The `result` of a mount or an unmount that was accepted.
 *   started     mount, unmount: it still runs, or waits; `list` shows how it ends
 *   mounted     mount: the volume is mounted
 *   unmounting  unmount: the request was made; `list` shows the end
 */
#define NTFSMAC_CTL_RESULT_STARTED "started"
#define NTFSMAC_CTL_RESULT_MOUNTED "mounted"
#define NTFSMAC_CTL_RESULT_UNMOUNTING "unmounting"

/*
 * The `action` of a repair request: X(IDENTIFIER, "wire name"). Only the request builder of the CLI and
 * the parser of the daemon use the word; everything else passes ntfsmac_ctl_repair_action.
 */
#define NTFSMAC_CTL_REPAIR_ACTION_LIST(X)  \
	X(CLEAR_DIRTY, "clear_dirty")      \
	X(SYNC_MIRROR, "sync_mirror")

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

typedef enum ntfsmac_ctl_repair_action {
	NTFSMAC_CTL_REPAIR_NONE = 0, /* not a repair */
#define X(id, str) NTFSMAC_CTL_REPAIR_##id,
	NTFSMAC_CTL_REPAIR_ACTION_LIST(X)
#undef X
	NTFSMAC_CTL_REPAIR_COUNT_
} ntfsmac_ctl_repair_action;

/* Fixed wire names; "?" for a value out of range (for an action also NONE). Never NULL. */
const char *ntfsmac_ctl_cmd_name(ntfsmac_ctl_cmd c);
const char *ntfsmac_ctl_error_name(ntfsmac_ctl_error e);
const char *ntfsmac_ctl_refusal_name(ntfsmac_ctl_refusal r);
const char *ntfsmac_ctl_repair_action_name(ntfsmac_ctl_repair_action a);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_CTL_PROTO_H */
