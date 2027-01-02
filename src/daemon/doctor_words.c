/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The fixed names of the `doctor` findings and the words of their causes (T-M7-168, T-M7-178). Apart from
 * report.c since T-M7-180, so that `ntfsmac` can use the same words without the rest of the daemon. Pure C.
 */
#include "doctor_words.h"

/* No default: a code of the enum without a name here must not compile (-Wswitch). */
const char *ntfsmac_report_doctor_name(int code)
{
	switch ((ntfsmac_doctor_code)code) {
	case NTFSMAC_DOCTOR_MACFUSE_INSTALLED: return "macfuse_installed";
	case NTFSMAC_DOCTOR_MACFUSE_VERSION: return "macfuse_version";
	case NTFSMAC_DOCTOR_MACFUSE_EXTENSION: return "macfuse_extension";
	case NTFSMAC_DOCTOR_CONFLICT_NONE: return "conflict_none";
	case NTFSMAC_DOCTOR_CONFLICT_PARAGON: return "conflict_paragon";
	case NTFSMAC_DOCTOR_CONFLICT_TUXERA: return "conflict_tuxera";
	case NTFSMAC_DOCTOR_CONFLICT_OTHER: return "conflict_other";
	case NTFSMAC_DOCTOR_CONFLICT_UNREADABLE: return "conflict_unreadable";
	case NTFSMAC_DOCTOR_JOURNAL_ENTRIES: return "journal_entries";
	case NTFSMAC_DOCTOR_JOURNAL_CORRUPT: return "journal_corrupt";
	case NTFSMAC_DOCTOR_JOURNAL_CLEARED: return "journal_cleared";
	case NTFSMAC_DOCTOR_JOURNAL_UNREADABLE: return "journal_unreadable";
	case NTFSMAC_DOCTOR_NOTIFY_DELIVERY: return "notify_delivery";
	case NTFSMAC_DOCTOR_JOURNAL_LARGE: return "journal_large";
	case NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED: return "reconcile_left_mounted";
	case NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY: return "libfuse_root_only";
	case NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE: return "reconcile_incomplete";
	case NTFSMAC_DOCTOR_DISK_ACCESS: return "disk_access";
	}
	return "unknown";
}

/*
 * The four switches below have no default either, so a new value without a word does not compile. Each gets a
 * number that has passed CAUSE_ENUM(): a cast alone could turn a number that is none of the enum into one that is.
 */
#define CAUSE_ENUM(type, v) ((long)(type)(v) == (v))

static const char *ext_cause(ntfsmac_doctor_ext_state s)
{
	switch (s) {
	case NTFSMAC_EXT_UNKNOWN: return "not_determined";
	case NTFSMAC_EXT_ENABLED: return NULL;
	case NTFSMAC_EXT_NOT_APPROVED: return "turned_off";
	case NTFSMAC_EXT_NOT_FOUND: return "not_found";
	}
	return NULL;
}

static const char *notify_cause(ntfsmac_banner_state s)
{
	switch (s) {
	case NTFSMAC_BANNER_NEVER: return "none_sent";
	case NTFSMAC_BANNER_OK: return NULL;
	case NTFSMAC_BANNER_START_FAILED: return "helper_not_started";
	case NTFSMAC_BANNER_SUDO_REFUSED: return "sudo_refused";
	case NTFSMAC_BANNER_TIMEOUT: return "timed_out";
	case NTFSMAC_BANNER_NONZERO_EXIT: return "helper_failed";
	}
	return NULL;
}

static const char *lib_cause(ntfsmac_lib_fail s)
{
	switch (s) {
	case NTFSMAC_LIB_OK: return NULL;
	case NTFSMAC_LIB_BAD_PATH: return "bad_path";
	case NTFSMAC_LIB_UNREADABLE: return "unreadable";
	case NTFSMAC_LIB_DIR_LINK: return "folder_is_link";
	case NTFSMAC_LIB_NOT_DIR: return "not_a_folder";
	case NTFSMAC_LIB_DIR_WRITABLE: return "folder_not_protected";
	case NTFSMAC_LIB_LINK_RELATIVE: return "relative_link";
	case NTFSMAC_LIB_LINK_TO_LINK: return "link_to_link";
	case NTFSMAC_LIB_NOT_FILE: return "no_file";
	case NTFSMAC_LIB_FILE_WRITABLE: return "file_not_protected";
	}
	return NULL;
}

static const char *access_cause(ntfsmac_disk_access s)
{
	switch (s) {
	case NTFSMAC_ACCESS_OK: return NULL;
	case NTFSMAC_ACCESS_MISSING: return "no_access";
	case NTFSMAC_ACCESS_REFUSED: return "disk_refused";
	case NTFSMAC_ACCESS_UNKNOWN: return "not_determined";
	}
	return NULL;
}

const char *ntfsmac_report_doctor_cause(const ntfsmac_doctor_finding *f)
{
	const long v = f->value;
	const char *c = NULL;

	switch (f->code) {
	case NTFSMAC_DOCTOR_MACFUSE_VERSION:
		if (!f->ok && v >= 0)
			c = v == 0 ? "unreadable" : "too_old";
		break;
	case NTFSMAC_DOCTOR_MACFUSE_EXTENSION:
		if (CAUSE_ENUM(ntfsmac_doctor_ext_state, v))
			c = ext_cause((ntfsmac_doctor_ext_state)v);
		break;
	case NTFSMAC_DOCTOR_NOTIFY_DELIVERY: /* ntfsmac_banner_value() */
		if (v >= 0 && CAUSE_ENUM(ntfsmac_banner_state, v / 1000))
			c = v == 1000L * NTFSMAC_BANNER_NONZERO_EXIT + NTFSMAC_BANNER_APP_OFF
				    ? "turned_off"
				    : notify_cause((ntfsmac_banner_state)(v / 1000));
		break;
	case NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY:
		if (CAUSE_ENUM(ntfsmac_lib_fail, v))
			c = lib_cause((ntfsmac_lib_fail)v);
		break;
	case NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE:
		if (!f->ok && v >= 0)
			c = v == 0 ? "check_failed" : "entries_skipped";
		break;
	case NTFSMAC_DOCTOR_DISK_ACCESS:
		if (CAUSE_ENUM(ntfsmac_disk_access, v))
			c = access_cause((ntfsmac_disk_access)v);
		break;
	default: /* the name says all */
		return NULL;
	}
	return c == NULL && !f->ok ? "unknown" : c;
}
