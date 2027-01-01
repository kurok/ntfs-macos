/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The texts of the volume reason tokens, see reason_text.h. */
#include "reason_text.h"

#include <stddef.h>
#include <string.h>

#include "ntfsmac/ctl_proto.h"

static const struct reason_row {
	const char *token;
	bool noted;
	const char *text;
} rows[] = {
	{"probe_failed", false, "the volume could not be checked"},
	{"disk_access", false, "macOS does not let ntfsmacd read the disk: give it Full Disk Access in System Settings > Privacy & Security, then restart the Mac; see `ntfsmac doctor`"},
	{"policy_refused", false, "the daemon could not decide if the volume is safe to mount"},
	{"binding", false, "the disk changed while it was being checked"},
	{"session_binding", false, "the disk changed while it was being checked"},
	{"mount_point", false, "the mount point could not be created, or another mount is there"},
	{"argv_rejected", false, "a safety check refused the mount"},
	{"spawn", false, "the file system program was not started, or it did not give a working mount"},
	{"mount_timeout", false, "the mount did not appear in time"},
	{"mode_mismatch", false, "the mount did not have the mode that was decided"},
	{"unmount", false, "the volume could not be unmounted"},
	{"stray_mount", false, "the program that serves the volume mounted another file system"},
	{"mounts_unchecked", false, "the mounts on this Mac could not be checked, so its session counts as not clean"},
	{NTFSMAC_CTL_REASON_NOT_NTFS, false, "the volume is not NTFS (the system's own driver handles it), so ntfsmac does not mount it"},
	{"macfuse", false, "macFUSE is missing, too old, or its file system extension is turned off; run ntfsmac doctor"},
	{"no_console_user", true, "no user is logged in, so the volume is left to the system; it is attached when a user logs in"},
	{NTFSMAC_CTL_REASON_PASSIVE_MODE, false, "another NTFS driver is installed, so ntfsmac does not mount volumes. `ntfsmac doctor` names it"},
	{NTFSMAC_CTL_REASON_STOPPING, true, "the daemon is stopping; try again after it starts"},
	/* `list` and `status` of a volume that is Unmounting (T-M7-60); in no notification, which holds
	 * 159 bytes of reason */
	{NTFSMAC_CTL_REASON_UNMOUNT_RUNNING, true,
	 "the volume is being unmounted, and its data may still be being written to the disk. Do not "
	 "unplug the disk while `ntfsmac list` shows any volume on it as Unmounting or with a mount point, "
	 "or while another volume on it is mounted. After heavy writes this can take many minutes. After a "
	 "read/write mount, also look for the notification that all data was written; macOS may not show it"},
	{"ro_requested", false, "read-only was requested"},
	{"external_check", false, "checked on another system; re-attach or `ntfsmac mount` for read/write"},
	{"same_serial", false, "another attached volume has the same serial number (a clone?); this one is read-only. Detach one of them, or give one a new serial number on Windows"},
	{"unclean_session", false, "the last session on this Mac did not end cleanly; run chkdsk /f on Windows, then `sudo ntfsmac journal-clear` on this Mac, then unmount and mount it again"},
	{"dirty_flag", false, "the volume is marked dirty; run chkdsk on Windows"},
	{"dirty_flag_journal", false, "this Mac left the volume open and writes from that session may be incomplete; run chkdsk on Windows"},
	{"unclean_log", false, "the NTFS journal shows an unclean shutdown; run chkdsk on Windows"},
	{"hibernated", false, "Windows hibernation or fast startup is on; boot Windows, run powercfg /h off, shut down fully"},
	{"unknown", false, "the safety check could not finish"},
	{"mirror_split", true, "an update of the volume's file table was interrupted; run `ntfsmac repair --sync-mirror`, or chkdsk on Windows"},
	{"names_not_nfc", false, "the volume holds names this Mac cannot handle safely (not in NFC, or with characters this version does not know); rename them on Windows or Linux"},
	{"refused", false, "the volume is damaged or not supported"},
	{"other_driver", false, "another driver has the volume mounted"},
	{"journal", false, "the session journal could not be written"},
	{"marker_failed", false, "could not mark the volume; mounted read-only"},
	{"marker_interrupted", true, "marking the volume was interrupted; mounted read-only. If it does not mount again, run `ntfsmac repair --sync-mirror`, or chkdsk on Windows"},
	{"binding_after_mark", false, "the disk changed while it was being marked"},
	{"engine_ro", false, "the engine mounted read-only"},
};

/* Why a disk was not ejected (T-M7-98): in notifications and the log only, so not in docs/REASONS.md. */
static const struct {
	const char *token;
	const char *text;
} eject_rows[] = {
	{"stopping", "the daemon is stopping"},
	{"not_clean", "the session did not end cleanly"},
	{"disk_gone", "it is not there any more"},
	{"fixed", "macOS says that this disk cannot be ejected"},
	{"other_volume", "another volume on it is in use"},
	{"unknown", "ntfsmac could not check if another volume on it is in use"},
	{"busy", "it is still in use"},
	{"refused", "macOS did not do it"},
	{"no_answer", "macOS has not answered yet"},
};

const char *ntfsmac_report_eject_text(const char *token)
{
	size_t i;

	for (i = 0; token != NULL && i < sizeof eject_rows / sizeof eject_rows[0]; i++)
		if (strcmp(eject_rows[i].token, token) == 0)
			return eject_rows[i].text;
	return "";
}

static const struct reason_row *find(const char *token)
{
	size_t i;

	if (token == NULL)
		return NULL;
	for (i = 0; i < sizeof rows / sizeof rows[0]; i++)
		if (strcmp(rows[i].token, token) == 0)
			return &rows[i];
	return NULL;
}

const char *ntfsmac_report_reason_text(const char *token)
{
	const struct reason_row *r = find(token);

	return r != NULL ? r->text : "";
}

const char *ntfsmac_report_reason_word(size_t i)
{
	return i < sizeof rows / sizeof rows[0] ? rows[i].token : NULL;
}

bool ntfsmac_report_reason_noted(const char *token)
{
	const struct reason_row *r = find(token);

	return r != NULL && r->noted;
}
