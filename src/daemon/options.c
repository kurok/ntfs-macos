/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The command line of ntfsmacd (options.h). Pure C, on every system.
 */
#include "options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "spawn_config.h"

void ntfsmac_options_usage(void)
{
	fputs("usage: ntfsmacd [--automount-mode=ro|auto]"
#if defined(NTFSMAC_TEST_SEAMS)
	      " [--socket PATH] [--journal-dir DIR] [--child-log FILE] [--no-marker] [--console-uid UID]"
	      " [--console-uid-file PATH] [--fail-forced-unmount-file PATH] [--worker-mount-delay SECONDS]"
	      " [--stall-plain-unmount-file PATH] [--prespawn-delay SECONDS] [--fail-mount-look-file PATH]"
	      " [--decided-delay SECONDS]"
#endif
	      "\n",
	      stderr);
}

#if defined(NTFSMAC_TEST_SEAMS)
/* The value of the three delays: 1 to NTFSMAC_TEST_WORKER_DELAY_MAX seconds. */
static bool parse_delay(const char *s, unsigned *out)
{
	char *end;
	unsigned long ds = strtoul(s, &end, 10);

	if (*end != '\0' || ds == 0 || ds > NTFSMAC_TEST_WORKER_DELAY_MAX)
		return false;
	*out = (unsigned)ds;
	return true;
}
#endif

bool ntfsmac_options_parse(ntfsmac_options *o, int argc, char **argv)
{
	int i;

	for (i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (strcmp(a, "--automount-mode=ro") == 0) {
			o->automount_ro = true;
			o->automount_given = true;
		} else if (strcmp(a, "--automount-mode=auto") == 0) {
			o->automount_ro = false;
			o->automount_given = true;
		}
#if defined(NTFSMAC_TEST_SEAMS)
		else if (strcmp(a, "--socket") == 0 && i + 1 < argc)
			o->socket_path = argv[++i];
		else if (strcmp(a, "--journal-dir") == 0 && i + 1 < argc)
			o->journal_dir = argv[++i];
		else if (strcmp(a, "--child-log") == 0 && i + 1 < argc)
			o->child_log = argv[++i];
		else if (strcmp(a, "--no-marker") == 0)
			o->marker_disabled = true;
		else if (strcmp(a, "--console-uid") == 0 && i + 1 < argc) {
			o->console_uid = (uid_t)strtoul(argv[++i], NULL, 10);
			o->has_console_uid = true;
		} else if (strcmp(a, "--console-uid-file") == 0 && i + 1 < argc)
			o->console_uid_file = argv[++i];
		else if (strcmp(a, "--fail-forced-unmount-file") == 0 && i + 1 < argc)
			o->fail_fu_file = argv[++i];
		else if (strcmp(a, "--stall-plain-unmount-file") == 0 && i + 1 < argc)
			o->stall_pu_file = argv[++i];
		else if (strcmp(a, "--fail-mount-look-file") == 0 && i + 1 < argc)
			o->fail_ml_file = argv[++i];
		else if (strcmp(a, "--worker-mount-delay") == 0 && i + 1 < argc) {
			if (!parse_delay(argv[++i], &o->worker_delay_s))
				return false;
		} else if (strcmp(a, "--prespawn-delay") == 0 && i + 1 < argc) {
			if (!parse_delay(argv[++i], &o->prespawn_delay_s))
				return false;
		} else if (strcmp(a, "--decided-delay") == 0 && i + 1 < argc) {
			if (!parse_delay(argv[++i], &o->decided_delay_s))
				return false;
		}
#endif
		else
			return false;
	}
	return true;
}
