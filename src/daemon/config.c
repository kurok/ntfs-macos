/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Where the automount mode comes from (T-M7-22; docs/ARCHITECTURE.md section 3.6, owner decision
 * 2026-12-02). The launchd plist is a payload file that every package upgrade replaces, so the
 * setting lives in the root-only file NTFSMAC_CFG_AUTOMOUNT_FILE, which no upgrade touches. A
 * `--automount-mode=` argument still wins (dev-install.sh --job-arg, HARDWARE_TEST_PROTOCOL.md
 * 3.1). A file that cannot be trusted or read gives `ro`: the mode that writes less.
 *
 * Plain POSIX: no Disk Arbitration, no CoreFoundation.
 */
#include "internal.h"
#include "trusted_file.h"

#include <string.h>

ntfsmac_cfg_status ntfsmac_cfg_automount_read(const char *path, uid_t owner, bool *ro,
					      const char **why)
{
	char buf[NTFSMAC_CFG_AUTOMOUNT_MAX];
	const char *w = NULL;
	size_t n;

	if (why != NULL)
		*why = NULL;
	if (path == NULL || ro == NULL) {
		if (why != NULL)
			*why = "no path";
		return NTFSMAC_CFG_INVALID;
	}
	switch (ntfsmac_trusted_read(path, owner, 0, buf, sizeof buf, &n)) {
	case NTFSMAC_TRUSTED_ABSENT:
		return NTFSMAC_CFG_ABSENT;
	case NTFSMAC_TRUSTED_LINK: w = "it is a symbolic link"; break;
	case NTFSMAC_TRUSTED_UNOPENED: w = "it cannot be opened"; break;
	case NTFSMAC_TRUSTED_NOT_REGULAR: w = "it is not a regular file"; break;
	case NTFSMAC_TRUSTED_NOT_OWNER: w = "it is not owned by root"; break;
	case NTFSMAC_TRUSTED_WRITABLE: w = "it is writable by group or others"; break;
	case NTFSMAC_TRUSTED_TOO_LONG: w = "it is too long"; break;
	case NTFSMAC_TRUSTED_UNREADABLE: w = "it cannot be read"; break;
	case NTFSMAC_TRUSTED_EMPTY: w = "its content is not ro or auto"; break;
	case NTFSMAC_TRUSTED_OK:
		/* exactly `ro` or `auto`, with an optional final newline; nothing else */
		if ((n == 2 || (n == 3 && buf[2] == '\n')) && memcmp(buf, "ro", 2) == 0) {
			*ro = true;
			return NTFSMAC_CFG_OK;
		}
		if ((n == 4 || (n == 5 && buf[4] == '\n')) && memcmp(buf, "auto", 4) == 0) {
			*ro = false;
			return NTFSMAC_CFG_OK;
		}
		w = "its content is not ro or auto";
	}
	if (why != NULL)
		*why = w;
	return NTFSMAC_CFG_INVALID;
}

bool ntfsmac_cfg_automount_pick(bool arg_given, bool arg_ro, ntfsmac_cfg_status st, bool file_ro,
				ntfsmac_cfg_source *src)
{
	ntfsmac_cfg_source s;
	bool ro;

	if (arg_given) {
		s = NTFSMAC_CFG_FROM_ARGUMENT;
		ro = arg_ro;
	} else if (st == NTFSMAC_CFG_OK) {
		s = NTFSMAC_CFG_FROM_FILE;
		ro = file_ro;
	} else if (st == NTFSMAC_CFG_ABSENT) {
		s = NTFSMAC_CFG_FROM_DEFAULT;
		ro = false;
	} else {
		s = NTFSMAC_CFG_FROM_INVALID_FILE; /* fail closed: the mode that writes less */
		ro = true;
	}
	if (src != NULL)
		*src = s;
	return ro;
}

const char *ntfsmac_cfg_source_name(ntfsmac_cfg_source s)
{
	switch (s) {
	case NTFSMAC_CFG_FROM_ARGUMENT: return "argument";
	case NTFSMAC_CFG_FROM_FILE: return "file";
	case NTFSMAC_CFG_FROM_DEFAULT: return "default";
	case NTFSMAC_CFG_FROM_INVALID_FILE: return "invalid_file";
	default: return "unknown";
	}
}
