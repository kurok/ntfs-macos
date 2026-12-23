/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-OPT-03 (T-M7-91): what ntfsmac_options_parse() makes of the command line (src/daemon/options.c): each option in
 * its own field and in no other, the last --automount-mode= counts, the three delays at their limits, and what is
 * refused. options_test.sh starts the real program and checks its exit codes and the usage line.
 */
#include <string.h>

#include "check.h"
#include "options.h"
#include "spawn_config.h"

static bool parse(ntfsmac_options *o, const char *a, const char *b, const char *c)
{
	char *argv[5] = { (char *)"ntfsmacd", (char *)a, (char *)b, (char *)c, NULL };
	int argc = 1;

	while (argv[argc] != NULL)
		argc++;
	memset(o, 0, sizeof *o);
	return ntfsmac_options_parse(o, argc, argv);
}

static void test_automount(void)
{
	ntfsmac_options o;

	CHECK(parse(&o, NULL, NULL, NULL) && !o.automount_given && !o.automount_ro);
	CHECK(parse(&o, "--automount-mode=ro", NULL, NULL) && o.automount_given && o.automount_ro);
	CHECK(parse(&o, "--automount-mode=auto", NULL, NULL) && o.automount_given && !o.automount_ro);
	CHECK(parse(&o, "--automount-mode=ro", "--automount-mode=auto", NULL) && o.automount_given && !o.automount_ro);
	CHECK(parse(&o, "--automount-mode=auto", "--automount-mode=ro", NULL) && o.automount_given && o.automount_ro);
	CHECK(!parse(&o, "--automount-mode=rw", NULL, NULL));
	CHECK(!parse(&o, "--automount-mode", "ro", NULL));
	CHECK(!parse(&o, "--bogus", NULL, NULL));
	CHECK(!parse(&o, "--automount-mode=ro", "--bogus", NULL));
	CHECK(!parse(&o, "", NULL, NULL));
}

#if defined(NTFSMAC_TEST_SEAMS)
static void test_seams(void)
{
	static const struct {
		const char *name;
		size_t off;
	} text[] = {
		{ "--socket", offsetof(ntfsmac_options, socket_path) },
		{ "--journal-dir", offsetof(ntfsmac_options, journal_dir) },
		{ "--child-log", offsetof(ntfsmac_options, child_log) },
		{ "--console-uid-file", offsetof(ntfsmac_options, console_uid_file) },
		{ "--fail-forced-unmount-file", offsetof(ntfsmac_options, fail_fu_file) },
		{ "--stall-plain-unmount-file", offsetof(ntfsmac_options, stall_pu_file) },
		{ "--fail-mount-look-file", offsetof(ntfsmac_options, fail_ml_file) },
	}, delay[] = {
		{ "--worker-mount-delay", offsetof(ntfsmac_options, worker_delay_s) },
		{ "--prespawn-delay", offsetof(ntfsmac_options, prespawn_delay_s) },
		{ "--decided-delay", offsetof(ntfsmac_options, decided_delay_s) },
	};
	static const char *const bad[] = { "0", "", "x", "1x", "-1", "99999999999999999999" };
	static const char value[] = "/some/path";
	char max[16], above[16];
	ntfsmac_options o, want;
	size_t i, k;

	for (i = 0; i < sizeof text / sizeof text[0]; i++) {
		const char *p = value;

		memset(&want, 0, sizeof want);
		memcpy((char *)&want + text[i].off, &p, sizeof p);
		CHECK(parse(&o, text[i].name, value, NULL) && memcmp(&o, &want, sizeof o) == 0);
		CHECK(!parse(&o, text[i].name, NULL, NULL));
		/* the value is taken as it is, also when it looks like an option */
		CHECK(parse(&o, text[i].name, "--no-marker", NULL) && !o.marker_disabled);
	}
	snprintf(max, sizeof max, "%u", NTFSMAC_TEST_WORKER_DELAY_MAX);
	snprintf(above, sizeof above, "%u", NTFSMAC_TEST_WORKER_DELAY_MAX + 1u);
	for (i = 0; i < sizeof delay / sizeof delay[0]; i++) {
		unsigned v = 1;

		memset(&want, 0, sizeof want);
		memcpy((char *)&want + delay[i].off, &v, sizeof v);
		CHECK(parse(&o, delay[i].name, "1", NULL) && memcmp(&o, &want, sizeof o) == 0);
		v = NTFSMAC_TEST_WORKER_DELAY_MAX;
		memcpy((char *)&want + delay[i].off, &v, sizeof v);
		CHECK(parse(&o, delay[i].name, max, NULL) && memcmp(&o, &want, sizeof o) == 0);
		CHECK(!parse(&o, delay[i].name, above, NULL));
		CHECK(!parse(&o, delay[i].name, NULL, NULL));
		for (k = 0; k < sizeof bad / sizeof bad[0]; k++)
			CHECK(!parse(&o, delay[i].name, bad[k], NULL));
	}
	CHECK(parse(&o, "--no-marker", NULL, NULL) && o.marker_disabled);
	CHECK(parse(&o, "--console-uid", "501", "--no-marker") && o.has_console_uid && o.console_uid == 501 && o.marker_disabled);
	CHECK(!parse(&o, "--console-uid", NULL, NULL));
}
#endif

int main(void)
{
	test_automount();
#if defined(NTFSMAC_TEST_SEAMS)
	test_seams();
#endif
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
