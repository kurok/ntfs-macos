/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-HLD-01..: the decision of the device sweep (src/daemon/spawn_holder.c, issue 1, audit M4 F-02),
 * driven with a fake holder list: no device, no mount, no process. U-HLD-06 checks that the macFUSE
 * helper path of spawn_config.h is the one process-exec rule of the worker sandbox profile.
 * U-SPN-51 and U-SPN-52 (T-M7-79): how long the device check looks, and which holder is new.
 *
 * usage: test_holder <integration/sandbox directory> <docs/ARCHITECTURE.md>
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "check.h"
#include "spawn_config.h"
#include "spawn_holder.h"

#define WORKER_PID 4000

static const ntfsmac_exe_id WORKER = { 7, 1001 };
static const ntfsmac_exe_id HELPER = { 7, 2002 };

typedef struct fake {
	const char *what;
	ntfsmac_holder h;
	bool kill;
} fake;

static ntfsmac_holder holder(pid_t pid, const char *exe, bool known, ntfsmac_exe_id id, unsigned n,
			     pid_t a0, pid_t a1)
{
	ntfsmac_holder h;

	memset(&h, 0, sizeof(h));
	h.pid = pid;
	h.exe = exe;
	h.exe_known = known;
	h.exe_id = id;
	h.nancestors = n;
	h.ancestors[0] = a0;
	h.ancestors[1] = a1;
	return h;
}

static void test_profile(const char *dir)
{
	char path[512], line[1024], want[512];
	FILE *f;
	bool found = false;

	if (snprintf(path, sizeof(path), "%s/worker.sb", dir) >= (int)sizeof(path)) {
		CHECK(0); /* the profile directory path is too long */
		return;
	}
	snprintf(want, sizeof(want), "(literal \"%s\")", NTFSMAC_PATH_MACFUSE_HELPER);
	f = fopen(path, "r");
	if (f == NULL) {
		fprintf(stderr, "cannot read %s\n", path);
		CHECK(f != NULL);
		return;
	}
	while (fgets(line, sizeof(line), f) != NULL)
		if (strstr(line, want) != NULL)
			found = true;
	fclose(f);
	CHECK(found);
}

/* The text of the file `path` with a final NUL, or NULL. */
static char *read_all(const char *path)
{
	FILE *f = fopen(path, "r");
	char *s = NULL;
	long n;

	if (f == NULL)
		return NULL;
	if (fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 &&
	    (s = malloc((size_t)n + 1u)) != NULL)
		s[fread(s, 1, (size_t)n, f)] = '\0';
	fclose(f);
	return s;
}

/*
 * U-SPN-51: the check before "detached" takes at least two looks and starts no other one after its
 * limit, and the limit in ARCHITECTURE.md section 4.5 is the number in internal.h.
 */
static void test_wait_limit(const char *architecture)
{
	/* the last time at which one more look, its limit and the end of its child fit into the whole */
	const unsigned room = NTFSMAC_HOLDER_GAP_MS + NTFSMAC_DEVICE_LOOK_MS + NTFSMAC_DEVICE_LOOK_END_MS;
	const unsigned last = NTFSMAC_DEVICE_CHECK_WAIT_MS - room;
	const unsigned first = NTFSMAC_DEVICE_LOOK_MS + NTFSMAC_DEVICE_LOOK_END_MS; /* the look at the worker's end */
	char want[96], *doc = read_all(architecture);
	unsigned before, w;

	CHECK(ntfsmac_holder_look_again(1, 0));
	CHECK(ntfsmac_holder_look_again(1, 60000)); /* one slow look is not enough */
	CHECK(ntfsmac_holder_look_again(2, last));
	CHECK(!ntfsmac_holder_look_again(2, last + 1u));
	CHECK(ntfsmac_holder_look_again(1000, last)); /* no limit in looks */
	CHECK(!ntfsmac_holder_look_again(1000, 60000));

	/*
	 * T-M7-149: with every look at its limit, whatever the look at the worker's end took, two looks fit into
	 * the whole, and none has less than NTFSMAC_DEVICE_LOOK_MS.
	 */
	CHECK_EQ_INT(ntfsmac_holder_look_ms(false, 0, 0), NTFSMAC_DEVICE_LOOK_MS);
	for (before = 0; before <= first; before += 10u) {
		unsigned looks = 0;

		for (w = before; looks == 0 || ntfsmac_holder_look_again(looks, w); looks++) {
			unsigned ms;

			w += looks == 0 ? 0u : NTFSMAC_HOLDER_GAP_MS;
			ms = ntfsmac_holder_look_ms(true, looks, w);
			CHECK(ms >= NTFSMAC_DEVICE_LOOK_MS);
			w += ms; /* it answers at the last moment, or it does not and its child has to end */
			CHECK(w + NTFSMAC_DEVICE_LOOK_END_MS <= NTFSMAC_DEVICE_CHECK_WAIT_MS);
		}
		CHECK_EQ_INT(looks, 2);
	}
	CHECK_EQ_INT(ntfsmac_holder_look_ms(true, 1, 60000), NTFSMAC_DEVICE_LOOK_MS);
	CHECK_EQ_INT(ntfsmac_holder_look_ms(true, 1, UINT64_MAX), NTFSMAC_DEVICE_LOOK_MS);

	snprintf(want, sizeof(want), "for at most %u ms (`NTFSMAC_DEVICE_CHECK_WAIT_MS`", NTFSMAC_DEVICE_CHECK_WAIT_MS);
	CHECK(doc != NULL);
	if (doc != NULL) {
		if (strstr(doc, want) == NULL)
			fprintf(stderr, "not in %s: %s\n", architecture, want);
		CHECK(strstr(doc, want) != NULL);
	}
	free(doc);
}

/* U-SPN-52: a holder is new once for each worker, by its pid and its executable. */
static void test_note(void)
{
	const ntfsmac_exe_id none = { 0, 0 }, other = { 7, 3003 }, third = { 7, 4004 };
	ntfsmac_child c;
	ntfsmac_holder h;
	unsigned i;

	memset(&c, 0, sizeof(c));
	h = holder(500, "/usr/sbin/lsof", true, other, 0, 0, 0);
	CHECK(ntfsmac_holder_note(&c, &h, false));
	CHECK(!ntfsmac_holder_note(&c, &h, false));
	h.pid = 501; /* another process of the same program */
	CHECK(ntfsmac_holder_note(&c, &h, false));
	h = holder(500, "/usr/sbin/diskutil", true, third, 0, 0, 0); /* the pid is another program now */
	CHECK(ntfsmac_holder_note(&c, &h, false));
	h = holder(500, "/w", true, WORKER, 0, 0, 0); /* and now a leftover */
	CHECK(ntfsmac_holder_note(&c, &h, true));
	CHECK(!ntfsmac_holder_note(&c, &h, true));
	h = holder(500, NULL, false, none, 0, 0, 0); /* killed, and its executable cannot be read any more */
	CHECK(!ntfsmac_holder_note(&c, &h, false));
	h.pid = 502; /* never killed: one line, although the program is unknown */
	CHECK(ntfsmac_holder_note(&c, &h, false));
	CHECK(!ntfsmac_holder_note(&c, &h, false));
	CHECK_EQ_INT(c.ntold, 5);

	/* a full list: no more lines for a holder that is left alone, but a killed one is always counted */
	for (i = c.ntold; i < NTFSMAC_HOLDERS_TOLD_MAX; i++) {
		h = holder((pid_t)(1000u + i), "/usr/sbin/lsof", true, other, 0, 0, 0);
		CHECK(ntfsmac_holder_note(&c, &h, false));
	}
	h.pid = 2000;
	CHECK(!ntfsmac_holder_note(&c, &h, false));
	h = holder(2001, "/w", true, WORKER, 0, 0, 0);
	CHECK(ntfsmac_holder_note(&c, &h, true));
	CHECK(ntfsmac_holder_note(&c, &h, true));
	CHECK_EQ_INT(c.ntold, NTFSMAC_HOLDERS_TOLD_MAX);
}

int main(int argc, char **argv)
{
	const ntfsmac_exe_id known[2] = { WORKER, HELPER };
	const ntfsmac_exe_id other = { 7, 3003 };
	const ntfsmac_exe_id same_ino_other_dev = { 8, 1001 };
	fake list[16];
	size_t i, n = 0, killed = 0;
	ntfsmac_holder deep;

	/* U-HLD-01: processes of the console user that only opened the device are kept. */
	list[n++] = (fake){ "lsof", holder(5001, "/usr/sbin/lsof", true, other, 2, 600, 1), false };
	list[n++] = (fake){ "hdiutil", holder(5002, "/usr/bin/hdiutil", true, other, 1, 600, 0), false };
	list[n++] = (fake){ "exe unreadable", holder(5003, NULL, false, WORKER, 1, 600, 0), false };
	list[n++] = (fake){ "exe path known but file gone (replaced binary)",
			    holder(5004, "/x/worker (deleted)", false, WORKER, 0, 0, 0), false };
	list[n++] = (fake){ "same inode number on another device",
			    holder(5005, "/Volumes/x/ntfsmac-worker", true, same_ino_other_dev, 1, 600, 0), false };
	/* U-HLD-02: leftovers of the worker are killed, whatever the parent chain (worker already reaped). */
	list[n++] = (fake){ "orphan running the worker binary",
			    holder(5101, "/w/ntfsmac-worker", true, WORKER, 0, 0, 0), true };
	list[n++] = (fake){ "the macFUSE helper, orphan", holder(5102, "/h/macfuse", true, HELPER, 0, 0, 0), true };
	list[n++] = (fake){ "worker binary reached by another path (symlink): same inode",
			    holder(5103, "/other/link-target", true, WORKER, 1, 1, 0), true };
	for (i = 0; i < n; i++) {
		bool k = ntfsmac_holder_is_worker_leftover(&list[i].h, -1, known, 2);

		if (k != list[i].kill)
			fprintf(stderr, "holder \"%s\": kill=%d, expected %d\n", list[i].what, k, list[i].kill);
		CHECK(k == list[i].kill);
		killed += k;
	}
	CHECK_EQ_INT((int)killed, 3);

	/* U-HLD-03: the ancestor match counts only for a live worker (pid given), at any depth of
	 * the chain; with the worker reaped (-1) the same holder is kept. */
	deep = holder(5200, "/bin/sleep", true, other, NTFSMAC_HOLDER_ANC_MAX, 0, 0);
	for (i = 0; i < NTFSMAC_HOLDER_ANC_MAX; i++)
		deep.ancestors[i] = (pid_t)(700 + i);
	CHECK(!ntfsmac_holder_is_worker_leftover(&deep, WORKER_PID, known, 2));
	deep.ancestors[NTFSMAC_HOLDER_ANC_MAX - 1] = WORKER_PID;
	CHECK(ntfsmac_holder_is_worker_leftover(&deep, WORKER_PID, known, 2));
	CHECK(!ntfsmac_holder_is_worker_leftover(&deep, -1, known, 2));
	{
		ntfsmac_holder w = holder(WORKER_PID, NULL, false, other, 1, 1, 0);

		CHECK(ntfsmac_holder_is_worker_leftover(&w, WORKER_PID, known, 2));
		CHECK(!ntfsmac_holder_is_worker_leftover(&w, -1, known, 2));
	}

	/* U-HLD-04: nothing known matches nothing; a chain that ends in pid 1 never matches a
	 * worker pid of 0 or 1. */
	{
		ntfsmac_holder a = holder(5300, "/usr/sbin/lsof", true, other, 2, 1, 0);

		CHECK(!ntfsmac_holder_is_worker_leftover(&a, 1, NULL, 0));
		CHECK(!ntfsmac_holder_is_worker_leftover(&a, 0, known, 0));
		CHECK(!ntfsmac_holder_is_worker_leftover(NULL, WORKER_PID, known, 2));
		a.exe_id = WORKER;
		CHECK(ntfsmac_holder_is_worker_leftover(&a, -1, known, 2));
		CHECK(!ntfsmac_holder_is_worker_leftover(&a, -1, NULL, 0));
	}

	/* U-HLD-06: the helper the sweep may kill is the program the sandbox lets the worker exec. */
	CHECK(argc == 3);
	if (argc == 3) {
		test_profile(argv[1]);
		test_wait_limit(argv[2]);
	}
	test_note();

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	printf("test_holder: ok\n");
	return 0;
}
