/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Text tables of the CLI (T-M4-04; ADR-016: reason codes only, text is ours).
 * Each table is indexed by the enum of its X-macro list, so a code added to
 * the list without a text shows up as a NULL entry, which the test
 * U-CTL-CLI-01 reports.
 */
#include <ctype.h>
#include <stdio.h>
#include <string.h>

#include "cli.h"
#include "ntfsmac/probe.h"
#include "reason_text.h"

static const char *const reason_text[NTFSMAC_PROBE_REASON_COUNT_] = {
	[NTFSMAC_PROBE_REASON_NOT_NTFS] = "The volume is not NTFS.",
	[NTFSMAC_PROBE_REASON_BITLOCKER] = "The volume is encrypted with BitLocker.",
	[NTFSMAC_PROBE_REASON_MOUNT_FAILED] = "The safety check could not open the volume.",
	[NTFSMAC_PROBE_REASON_FLAG_DIRTY] =
		"The volume is marked dirty: it was not unmounted cleanly.",
	[NTFSMAC_PROBE_REASON_FLAG_CHKDSK_UNDERWAY] =
		"A disk check was still running when the volume was last used.",
	[NTFSMAC_PROBE_REASON_FLAG_PENDING_WORK] =
		"The volume has work pending (for example a resize or an upgrade).",
	[NTFSMAC_PROBE_REASON_FLAG_UNKNOWN_BITS] =
		"The volume has flag bits that this version does not know.",
	[NTFSMAC_PROBE_REASON_LOG_UNCLEAN] =
		"The NTFS journal shows that the volume was not shut down cleanly.",
	[NTFSMAC_PROBE_REASON_LOG_V2] =
		"The NTFS journal is in the Windows fast-startup format.",
	[NTFSMAC_PROBE_REASON_LOG_UNREADABLE] = "The NTFS journal could not be read.",
	[NTFSMAC_PROBE_REASON_HIBER_SIGNATURE] =
		"Windows hibernation data is present on the volume.",
	[NTFSMAC_PROBE_REASON_HIBER_WAKE] =
		"The Windows hibernation file carries a wake signature.",
	[NTFSMAC_PROBE_REASON_HIBER_SHORT] =
		"The Windows hibernation file is too short to check.",
	[NTFSMAC_PROBE_REASON_HIBER_UNREADABLE] =
		"The Windows hibernation file could not be read.",
	[NTFSMAC_PROBE_REASON_VERSION_UNKNOWN] = "The NTFS version is not supported.",
	[NTFSMAC_PROBE_REASON_CHECK_FAILED] = "A safety check could not finish.",
	[NTFSMAC_PROBE_REASON_MFTMIRR_STALE] =
		("The backup copy of the master file table does not match the original. "
		 "A write was probably interrupted."),
	[NTFSMAC_PROBE_REASON_NAMES_NOT_NFC] =
		("Some file names are not in Unicode NFC form, or hold characters this version "
		 "does not know."),
	[NTFSMAC_PROBE_REASON_NAMES_TIMED_OUT] =
		("The check of the file names did not finish in its time. No check that was made "
		 "failed. Directories that were not listed yet were checked in their record only; "
		 "damage in the rest cannot be ruled out."),
};

static const char *const refusal_text[NTFSMAC_CTL_REFUSE_COUNT_] = {
	[NTFSMAC_CTL_REFUSE_PEER_NOT_ALLOWED] =
		"Only the user at the console or an administrator may use ntfsmac.",
	[NTFSMAC_CTL_REFUSE_NOT_ADMIN] = "This action needs an administrator account.",
	[NTFSMAC_CTL_REFUSE_SPAWNED_PROCESS] =
		"The request came from a process that the NTFS daemon started, so it was refused.",
	[NTFSMAC_CTL_REFUSE_CLIENT_NOT_SIGNED] =
		"This ntfsmac is not the signed, installed copy, so the request was refused.",
	[NTFSMAC_CTL_REFUSE_NO_AUTHORIZATION] =
		"The request carried no administrator authorization.",
	[NTFSMAC_CTL_REFUSE_AUTHORIZATION_REPLAYED] = "That authorization was already used.",
	[NTFSMAC_CTL_REFUSE_AUTHORIZATION_DENIED] =
		"The administrator authorization was not accepted.",
	[NTFSMAC_CTL_REFUSE_AUTHORIZATION_RIGHT_INVALID] =
		("The administrator right of ntfsmac is missing or not set up as intended, "
		 "so the request was refused. Reinstall the package."),
	[NTFSMAC_CTL_REFUSE_CHECK_UNAVAILABLE] =
		"The daemon could not verify the request and refused it.",
	[NTFSMAC_CTL_REFUSE_WRONG_CHANNEL] =
		"This request is not served on this connection. Use the ntfsmac command for it.",
};

static const char *const error_text[NTFSMAC_CTL_ERR_COUNT_] = {
	[NTFSMAC_CTL_ERR_BAD_JSON] = "The daemon could not read the request.",
	[NTFSMAC_CTL_ERR_LINE_TOO_LONG] = "The request was too long.",
	[NTFSMAC_CTL_ERR_UNKNOWN_COMMAND] = "The daemon does not know this command.",
	[NTFSMAC_CTL_ERR_BAD_FIELD] = "A field of the request is missing or not valid.",
	[NTFSMAC_CTL_ERR_DENIED] = "The request was refused.",
	[NTFSMAC_CTL_ERR_NOT_IMPLEMENTED] = "The daemon does not implement this command yet.",
	[NTFSMAC_CTL_ERR_FAILED] = "The request failed.",
	[NTFSMAC_CTL_ERR_INTERNAL] = "The daemon had an internal error.",
};

const char *ntfsmac_cli_reason_text(const char *code)
{
	static const char *const names[] = {
#define X(id, str) str,
		NTFSMAC_PROBE_REASON_LIST(X)
#undef X
	};
	size_t i;

	if (code == NULL)
		return NULL;
	for (i = 0; i < NTFSMAC_PROBE_REASON_COUNT_; i++)
		if (strcmp(code, names[i]) == 0)
			return reason_text[i];
	return NULL;
}

const char *ntfsmac_cli_refusal_text(const char *id)
{
	unsigned i;

	if (id == NULL)
		return NULL;
	for (i = 0; i < NTFSMAC_CTL_REFUSE_COUNT_; i++)
		if (strcmp(id, ntfsmac_ctl_refusal_name((ntfsmac_ctl_refusal)i)) == 0)
			return refusal_text[i];
	return NULL;
}

const char *ntfsmac_cli_error_text(const char *code)
{
	unsigned i;

	if (code == NULL)
		return NULL;
	for (i = 0; i < NTFSMAC_CTL_ERR_COUNT_; i++)
		if (strcmp(code, ntfsmac_ctl_error_name((ntfsmac_ctl_error)i)) == 0)
			return error_text[i];
	return NULL;
}

/*
 * The text itself is in the daemon's table, which the notifications use too (T-M7-77). There it is a
 * part of a sentence; here it stands alone, so it gets a full stop and a capital letter, but not
 * when the first word is a name with a capital letter inside (macFUSE).
 */
const char *ntfsmac_cli_vreason_text(const char *token, char *buf, size_t cap)
{
	const char *t = ntfsmac_report_reason_text(token);
	size_t i = 0;

	if (t[0] == '\0' || cap == 0)
		return NULL;
	snprintf(buf, cap, "%s.", t);
	while (islower((unsigned char)buf[i]))
		i++;
	if (!isupper((unsigned char)buf[i]))
		buf[0] = (char)toupper((unsigned char)buf[0]);
	return buf;
}

/*
 * Text for the reason of a refused journal_clear or repair: the gate of docs/ARCHITECTURE.md
 * section 3.2 that failed (NTFSMAC_CTL_GATE_LIST), or a step before or after it
 * (NTFSMAC_CTL_OP_WORD_LIST).
 * `probe_failed`, `binding` and `journal` are also reasons of a volume, with another text in the
 * daemon's table: here they are about the command that was refused.
 */
static const struct {
	const char *id;
	const char *text;
} gate_text[] = {
	{NTFSMAC_CTL_REASON_NO_VOLUME, "The daemon does not know this volume. Check the name with `ntfsmac list`."},
	{NTFSMAC_CTL_REASON_DISK_CHANGED,
	 "The disk that has this name now is not the one that was asked for, or the daemon could not tell. The "
	 "request was not carried out. See `ntfsmac list`."},
	{NTFSMAC_CTL_REASON_JOURNAL_BUSY,
	 "The daemon is busy with the session journal (a repair or a mount is running). Try again in a "
	 "moment."},
	{NTFSMAC_CTL_REASON_PROBE_FAILED, "The volume could not be checked just now (is it mounted by another driver?)."},
	{NTFSMAC_CTL_GATE_INVALID_INPUT, "The request was not valid."},
	{NTFSMAC_CTL_GATE_NO_ENTRY, "There is no session journal entry for this volume, so there is nothing to clear."},
	{NTFSMAC_CTL_GATE_PROBE_NOT_CLEAN,
	 "The volume is not clean. A journal entry can be cleared only on a volume that a fresh check "
	 "finds clean. Run Windows chkdsk."},
	{NTFSMAC_CTL_GATE_MOUNTED_RW, "The volume is mounted read/write. Unmount it first."},
	{NTFSMAC_CTL_GATE_LIVE_SESSION,
	 "A mounted volume with the same serial (a clone, for example) owns this entry, so it was "
	 "not touched."},
	{NTFSMAC_CTL_GATE_PROBE_NOT_DIRTY_FLAG,
	 "The volume does not show only the dirty flag. Only that state can be repaired here; run "
	 "Windows chkdsk."},
	{NTFSMAC_CTL_GATE_PROBE_NOT_MIRROR_SPLIT,
	 "The volume does not show only the interrupted $MFT and $MFTMirr update that this tool can "
	 "repair (another finding is present, or it was already repaired). Nothing was changed. Run "
	 "Windows chkdsk, or shut Windows down fully."},
	{NTFSMAC_CTL_GATE_EARLIER_FINDING,
	 "An earlier check of this volume, since the disk was attached, found a problem that cannot be "
	 "repaired here, or could not be made. The check just now ran out of time before it had read "
	 "everything, so it does not show that the problem is gone. Nothing was changed. Run Windows "
	 "chkdsk. When the disk is unplugged and attached again, this Mac no longer knows the earlier "
	 "check; that does not repair the volume."},
	{NTFSMAC_CTL_GATE_LOG_NOT_CLEAN, "The log of the volume is not clean. Run Windows chkdsk."},
	{NTFSMAC_CTL_GATE_HIBERFILE, "The volume holds an active Windows hibernation file. Shut Windows down fully."},
	{NTFSMAC_CTL_GATE_FLAGS,
	 "The volume has flags besides the dirty flag that this tool will not clear. Run Windows "
	 "chkdsk."},
	{NTFSMAC_CTL_GATE_MOUNTED,
	 "The volume is mounted or is being mounted. Unmount it first, or try again in a minute."},
	{NTFSMAC_CTL_GATE_PEER, "The request did not pass the checks for who may send it."},
	{NTFSMAC_CTL_GATE_CONFIRMATION, "The label or the serial you typed does not match the volume."},
	{NTFSMAC_CTL_REASON_VOLMARK_REFUSED,
	 "The repair tool wrote nothing: it did not start, it was stopped before it could write, or it "
	 "refused the volume (which does not show exactly the damage it can repair, or changed since the "
	 "check). Nothing was changed."},
	{NTFSMAC_CTL_REASON_VOLMARK_FAILED,
	 "The repair tool was interrupted or failed after it was allowed to write, so its change may be "
	 "partly written and the volume may not mount. Run Windows chkdsk before you use the volume "
	 "again. To see its state on this Mac, eject the disk and attach it again, then run "
	 "`ntfsmac status`."},
	{NTFSMAC_CTL_REASON_JOURNAL,
	 "The journal entry could not be moved, or this Mac could not confirm that the move was saved. Nothing "
	 "else was changed. Try again: if the volume has no entry then, it was moved."},
	{NTFSMAC_CTL_REASON_ENTRY_CHANGED, "The journal entry changed while the request was handled (another session started), so it was not touched."},
	{NTFSMAC_CTL_REASON_BINDING, "The device is not the volume that was checked (or another driver has it mounted)."},
	{NTFSMAC_CTL_REASON_DEVICE_BUSY,
	 "The disk may still be in use after an earlier session or repair: a program has it open, its "
	 "last mount is not gone yet, or a process of ntfsmac has not ended. Nothing was repaired. "
	 "Close the programs that use the disk and try again in a minute. If it is still refused, eject "
	 "and unplug the disk, attach it again, then try again."},
};

const char *ntfsmac_cli_gate_word(size_t i)
{
	return i < sizeof gate_text / sizeof gate_text[0] ? gate_text[i].id : NULL;
}

const char *ntfsmac_cli_gate_text(const char *id)
{
	size_t i;

	if (id == NULL)
		return NULL;
	for (i = 0; i < sizeof gate_text / sizeof gate_text[0]; i++)
		if (strcmp(id, gate_text[i].id) == 0)
			return gate_text[i].text;
	return NULL;
}

/* wrong_state (T-M7-38) and unmount_running (T-M7-60) depend on the command; every other word has one text. */
const char *ntfsmac_cli_gate_text_cmd(ntfsmac_ctl_cmd cmd, const char *id)
{
	if (id != NULL && strcmp(id, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING) == 0) {
		if (cmd == NTFSMAC_CTL_CMD_MOUNT)
			return "An unmount of this volume is still running, so it cannot be mounted now. Try "
			       "again when `ntfsmac list` no longer shows it as Unmounting. Do not unplug the "
			       "disk now.";
		if (cmd == NTFSMAC_CTL_CMD_UNMOUNT)
			return "The volume is already unmounting. Its data may still be being written to the "
			       "disk: do not unplug the disk while `ntfsmac list` shows any volume on it as "
			       "Unmounting or with a mount point, or while another volume on it is mounted.";
		return NULL;
	}
	if (id != NULL && strcmp(id, NTFSMAC_CTL_REASON_WRONG_STATE) == 0) {
		if (cmd == NTFSMAC_CTL_CMD_MOUNT)
			return "The volume is already mounted or is being mounted or unmounted. See "
			       "`ntfsmac list`.";
		if (cmd == NTFSMAC_CTL_CMD_UNMOUNT)
			return "The volume is not mounted by ntfsmac. See `ntfsmac list`.";
		return NULL;
	}
	return ntfsmac_cli_gate_text(id);
}

const char *ntfsmac_cli_mount_failed_text(const char *token, char *buf, size_t cap)
{
	const char *text;

	if (token == NULL)
		return NULL;
	if (strcmp(token, NTFSMAC_CTL_REASON_NO_CONSOLE_USER) == 0)
		return "Nobody is logged in at the console, so the volume was not mounted now; it is "
		       "attached when a user logs in.";
	/* the words with a text written for `mount`, and probe_failed, whose gate text names a likely cause */
	if (strcmp(token, NTFSMAC_CTL_REASON_WRONG_STATE) == 0 ||
	    strcmp(token, NTFSMAC_CTL_REASON_UNMOUNT_RUNNING) == 0 ||
	    strcmp(token, NTFSMAC_CTL_REASON_PROBE_FAILED) == 0)
		return ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_MOUNT, token);
	/* before the gates: their `binding` and `journal` are about a repair and journal-clear */
	text = ntfsmac_cli_vreason_text(token, buf, cap);
	return text != NULL ? text : ntfsmac_cli_gate_text_cmd(NTFSMAC_CTL_CMD_MOUNT, token);
}

const char *ntfsmac_cli_status_text(ntfsmac_ctl_cmd cmd, const char *status)
{
	if (cmd == NTFSMAC_CTL_CMD_UNMOUNT && status != NULL &&
	    strcmp(status, NTFSMAC_CTL_STATUS_BUSY) == 0)
		return "The volume is in use, so it was not unmounted.";
	return NULL;
}

/* The warnings of section 3.5 (path 3 and path 4) and ADR-017: before the confirmation and after the work. */
const char *ntfsmac_cli_warning_text(const char *word)
{
	static const struct {
		const char *word;
		const char *text;
	} warning_text[] = {
		{NTFSMAC_CTL_WARNING_WRITE_ERROR,
		 "Warning: the session that left this entry ended with a write error. Files written "
		 "in it may be damaged. Run Windows chkdsk before you rely on this volume."},
		{NTFSMAC_CTL_WARNING_LOST_FLUSH,
		 "Warning: the dirty marker is gone, but nothing shows that this volume was checked "
		 "since this Mac used it. A drive can lose a write when it is unplugged. Windows "
		 "chkdsk is strongly preferred."},
		{NTFSMAC_CTL_WARNING_JOURNAL_ENTRY,
		 "Warning: this Mac left the volume open earlier; files written in that session may be "
		 "incomplete or damaged. Windows chkdsk is strongly preferred."},
		{NTFSMAC_CTL_WARNING_UNREADABLE,
		 "Warning: the session journal entry for this volume could not be read, so it is not known "
		 "when this Mac left the volume open and how that session ended. Files written in it may be "
		 "damaged. Run Windows chkdsk before you rely on this volume."},
	};
	size_t i;

	if (word == NULL)
		return NULL;
	for (i = 0; i < sizeof warning_text / sizeof warning_text[0]; i++)
		if (strcmp(word, warning_text[i].word) == 0)
			return warning_text[i].text;
	return NULL;
}

#define EXT_SETTINGS "System Settings > General > Login Items & Extensions > File System Extensions"
#define ACCESS_HELP                                                                                      \
	"Add /usr/local/libexec/ntfs-macos/ntfsmacd in System Settings > Privacy & Security > Full Disk " \
	"Access and turn it on. If it is in the list already, for example after an upgrade, remove it with " \
	"the minus button and add it again. Then run setup.sh of the release, which starts the service " \
	"again, or restart the Mac."

/*
 * Text of one `doctor` finding. The codes are those of ntfsmac_doctor_code in
 * src/daemon/internal.h, which the daemon sends as numbers (no disk-derived string is ever in a
 * finding). I-DMN-17 wants `doctor` to name a conflicting bundle, so a code is not left for the
 * reader to look up. `buf` is used for the texts that carry a number.
 */
const char *ntfsmac_cli_doctor_text(int code, bool ok, long value, char *buf, size_t cap)
{
	if (value < 0)
		value = 0; /* a count or a version cannot be negative: shown as nothing found */
	switch (code) {
	case NTFSMAC_CLI_DOCTOR_MACFUSE_INSTALLED:
		snprintf(buf, cap, ok ? "macFUSE is installed."
				      : "macFUSE is not installed. Install macFUSE %d.%d or newer.",
			 NTFSMAC_CLI_MACFUSE_MIN_MAJOR, NTFSMAC_CLI_MACFUSE_MIN_MINOR);
		return buf;
	case NTFSMAC_CLI_DOCTOR_MACFUSE_VERSION:
		if (!ok && value == 0)
			return "The macFUSE version could not be read.";
		snprintf(buf, cap,
			 ok ? "macFUSE version %ld.%ld.%ld is supported."
			    : "macFUSE version %ld.%ld.%ld is not supported; install %d.%d or newer.",
			 value / 10000, (value / 100) % 100, value % 100, NTFSMAC_CLI_MACFUSE_MIN_MAJOR,
			 NTFSMAC_CLI_MACFUSE_MIN_MINOR);
		return buf;
	case NTFSMAC_CLI_DOCTOR_MACFUSE_EXTENSION:
		if (ok)
			return "The macFUSE file system extension is enabled.";
		if (value == NTFSMAC_CLI_DOCTOR_EXT_NOT_APPROVED)
			return "The macFUSE file system extension is not approved, so no NTFS volume is mounted. Turn "
			       "on macFUSE and macFUSE (local) in " EXT_SETTINGS ".";
		if (value == NTFSMAC_CLI_DOCTOR_EXT_NOT_FOUND)
			return "macOS does not know the macFUSE file system extension, so no NTFS volume is mounted. "
			       "Restart the Mac, then turn on macFUSE and macFUSE (local) in " EXT_SETTINGS ". If they are "
			       "not there, see INSTALL.md, \"Problems\".";
		return "It could not be determined if the macFUSE file system extension is on. If volumes do not "
		       "mount, look at macFUSE (local) in " EXT_SETTINGS ".";
	case NTFSMAC_CLI_DOCTOR_CONFLICT_NONE:
		return "No other NTFS driver is installed.";
	case NTFSMAC_CLI_DOCTOR_CONFLICT_PARAGON:
		return "Paragon NTFS (ufsd_NTFS.fs) is installed. ntfsmac is passive: it mounts nothing and "
		       "does not stop the other driver from mounting.";
	case NTFSMAC_CLI_DOCTOR_CONFLICT_TUXERA:
		return "Tuxera NTFS (tuxera_ntfs.fs) is installed. ntfsmac is passive: it mounts nothing and "
		       "does not stop the other driver from mounting.";
	case NTFSMAC_CLI_DOCTOR_CONFLICT_OTHER:
		return "Another NTFS driver (a bundle with ntfs in its name in /Library/Filesystems) is "
		       "installed. ntfsmac is passive: it mounts nothing.";
	case NTFSMAC_CLI_DOCTOR_CONFLICT_UNREADABLE:
		return "The folder of file system drivers could not be read, so ntfsmac stays passive.";
	case NTFSMAC_CLI_DOCTOR_JOURNAL_ENTRIES:
		if (ok)
			return "No volume was left open by this Mac.";
		snprintf(buf, cap,
			 "%ld volume(s) were left open by this Mac: the next mount of each is read-only until "
			 "Windows chkdsk /f has run and, after it, `sudo ntfsmac journal-clear` on this Mac.",
			 value);
		return buf;
	case NTFSMAC_CLI_DOCTOR_JOURNAL_CORRUPT:
		if (ok)
			return "No unreadable journal entries.";
		snprintf(buf, cap,
			 "%ld journal entries could not be read: the volumes they belong to are mounted read-only.",
			 value);
		return buf;
	case NTFSMAC_CLI_DOCTOR_JOURNAL_CLEARED:
		snprintf(buf, cap, "%ld cleared journal entries are kept as tombstones.", value);
		return buf;
	case NTFSMAC_CLI_DOCTOR_JOURNAL_UNREADABLE:
		return "The session journal could not be opened.";
	case NTFSMAC_CLI_DOCTOR_JOURNAL_LARGE:
		snprintf(buf, cap,
			 "The session journal holds %ld entries, more than expected. Entries are never removed "
			 "on their own; for each volume that Windows chkdsk has checked, run `sudo ntfsmac "
			 "journal-clear`.",
			 value);
		return buf;
	case NTFSMAC_CLI_DOCTOR_NOTIFY_DELIVERY:
		/* value = state * 1000 + exit status (ntfsmac_banner_value() in src/daemon/internal.h):
		 * 0 none yet, 1 delivered, 2 not started, 3 sudo refused, 4 timeout, 5 non-zero exit. */
		switch (value / 1000) {
		case 0:
			return "No notification banner has been sent since the daemon started, so banner "
			       "delivery is unknown.";
		case 1:
			return "The last notification banner was delivered.";
		case 2:
			return "The last notification banner was not shown: its helper could not be started.";
		case 3:
			return "The last notification banner was not shown: sudo refused it. Check that sudoers "
			       "lets root run commands as the console user (sudo -n -u).";
		case 4:
			snprintf(buf, cap,
				 "The last notification banner was not shown: its helper timed out after %d "
				 "seconds.",
				 NTFSMAC_CLI_BANNER_WAIT_S);
			return buf;
		case 5:
			if (value % 1000 == NTFSMAC_CLI_BANNER_APP_OFF)
				return "The last notification was not shown: the notifications of ntfs-macos are "
				       "turned off in System Settings.";
			if (value % 1000 == NTFSMAC_CLI_BANNER_APP_NO_ANSWER)
				return "macOS did not confirm the last notification, so it may not have been shown.";
			snprintf(buf, cap,
				 "The last notification banner was not shown: the helper exited with status "
				 "%ld.",
				 value % 1000);
			return buf;
		default:
			return "The state of the last notification banner is not known to this program.";
		}
	case NTFSMAC_CLI_DOCTOR_RECONCILE_LEFT_MOUNTED:
		/* #9, owner decision 2026-11-26 */
		if (ok)
			return "No read/write volume was left mounted since the last daemon start.";
		snprintf(buf, cap,
			 "%ld read/write volume(s) were left mounted since the last daemon start: each has the "
			 "name of a volume left open by this Mac, but may not be it. Eject it before you "
			 "unplug its disk.",
			 value);
		return buf;
	case NTFSMAC_CLI_DOCTOR_LIBFUSE_ROOT_ONLY:
		/* T-M7-50; the path is the fixed one the worker loads, never a string from the daemon */
		if (ok)
			return "Only root can replace the macFUSE library /usr/local/lib/libfuse.2.dylib that "
			       "the NTFS worker loads.";
		/* the values of ntfsmac_lib_fail in src/daemon/internal.h (asserted in ctl_cli.c) */
		if (value == 8 || value == 4) /* NOT_FILE; NOT_DIR: a file where a folder should be */
			return "The macFUSE library /usr/local/lib/libfuse.2.dylib is missing (or is not a "
			       "file). The NTFS worker loads it, so no NTFS volume is mounted. Reinstall "
			       "macFUSE.";
		if (value == 1 || value == 2 || value == 3 || value == 6 || value == 7)
			/* BAD_PATH, UNREADABLE, DIR_LINK, LINK_RELATIVE, LINK_TO_LINK */
			return "The path of the macFUSE library /usr/local/lib/libfuse.2.dylib has a symbolic "
			       "link that ntfsmac does not follow (a folder that is a link, a link to a link, "
			       "or a relative link that leaves its folder), or a part of it could not be read. "
			       "The NTFS worker loads this library for every NTFS volume, so no NTFS volume is "
			       "mounted. Replace the link by the real folder or file, or reinstall macFUSE.";
		return "The macFUSE library /usr/local/lib/libfuse.2.dylib, or a folder on its path, can be "
		       "replaced by a user other than root. The NTFS worker loads this library for every "
		       "NTFS volume, so no NTFS volume is mounted. Homebrew is a common cause: when it "
		       "installs or updates macFUSE it makes you the owner of /usr/local/lib. Give the folder "
		       "to root and remove the write permission of group and others; the command is in "
		       "INSTALL.md, \"If the installer refuses\".";
	case NTFSMAC_CLI_DOCTOR_RECONCILE_INCOMPLETE:
		/* T-M7-43 */
		if (ok)
			return "The last daemon start read the session journal and the list of mounted volumes without an error.";
		if (value > 0) {
			snprintf(buf, cap,
				 "%ld session journal file(s) could not be read at the last daemon start, so their "
				 "volumes were not checked: a read/write volume may be mounted without a warning. "
				 "Eject any NTFS volume you did not mount before you unplug its disk.",
				 value);
			return buf;
		}
		return "The last daemon start could not read the session journal or the list of mounted "
		       "volumes, so it did not check the volumes left open by this Mac: a read/write volume "
		       "may be mounted without a warning. Eject any NTFS volume you did not mount before you "
		       "unplug its disk.";
	case NTFSMAC_CLI_DOCTOR_DISK_ACCESS:
		/* T-M7-162; the path is the fixed one of packaging/manifest.txt */
		if (ok)
			return value == NTFSMAC_CLI_DOCTOR_ACCESS_UNKNOWN
				       ? "It could not be determined if the NTFS daemon has Full Disk Access."
				       : "The NTFS daemon has Full Disk Access.";
		return value == NTFSMAC_CLI_DOCTOR_ACCESS_REFUSED
			       ? "macOS refused the NTFS daemon access to a disk. " ACCESS_HELP
			       : "The NTFS daemon has no Full Disk Access, so macOS does not let it read a USB "
				 "disk. " ACCESS_HELP;
	default:
		return NULL;
	}
}

const char *ntfsmac_cli_setup_text(ntfsmac_setup_cond c, const ntfsmac_setup_result *r, char *buf, size_t cap)
{
	const bool yes = r->answer == NTFSMAC_SETUP_YES, no = r->answer == NTFSMAC_SETUP_NO;

	if (r->code != 0) /* the same look as the daemon's, so the same sentence */
		return ntfsmac_cli_doctor_text(r->code, yes, r->value, buf, cap);
	switch (c) { /* no default: a condition without a text must not compile (-Wswitch) */
	case NTFSMAC_SETUP_MACOS_VERSION:
		snprintf(buf, cap, yes ? "This version of macOS is supported."
				   : no ? "This version of macOS is too old. ntfs-macos needs macOS %d or newer."
					: "The version of macOS could not be read.",
			 NTFSMAC_SETUP_MACOS_MIN_MAJOR);
		return buf;
	case NTFSMAC_SETUP_APPLE_SILICON:
		return yes ? "This Mac has an Apple chip."
		     : no  ? "This Mac has no Apple chip. ntfs-macos runs only on Apple silicon."
			   : "It could not be determined if this Mac has an Apple chip.";
	case NTFSMAC_SETUP_CONFLICT_NONE: /* a kernel extension, which has no finding */
		return no ? "A kernel extension with ntfs in its name is in /Library/Extensions: another NTFS driver is, or "
			    "was, installed. The installer of ntfs-macos refuses while it is there. Remove the driver with "
			    "its own uninstaller."
			  : "It could not be determined if another NTFS driver is installed.";
	case NTFSMAC_SETUP_MACFUSE_INSTALLED:
		return "It could not be determined if macFUSE is installed.";
	case NTFSMAC_SETUP_MACFUSE_VERSION:
	case NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY:
	case NTFSMAC_SETUP_MACFUSE_EXTENSION:
		return NULL; /* without macFUSE, or not known if it is there: the line about macFUSE says it */
	case NTFSMAC_SETUP_SERVICE_INSTALLED:
		return yes ? "The ntfs-macos service is installed."
		     : !no ? "It could not be determined if the ntfs-macos service is installed."
		     : r->cause[0] != '\0'
			     ? "A part of the ntfs-macos service is missing. Install ntfs-macos again."
			     : "The ntfs-macos service is not installed.";
	case NTFSMAC_SETUP_SERVICE_RUNNING:
		return yes ? "The ntfs-macos service is running."
		     : no  ? "The ntfs-macos service is not running, or is still starting."
			   : "It could not be determined if the ntfs-macos service is running: it gave no answer.";
	case NTFSMAC_SETUP_DISK_ACCESS:
		return strcmp(r->cause, "no_service") == 0
			       ? "It could not be determined if the NTFS daemon has Full Disk Access: only the running "
				 "daemon can tell."
			       : "It could not be determined if the NTFS daemon has Full Disk Access.";
	case NTFSMAC_SETUP_COUNT:
		break;
	}
	return NULL;
}
