/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-EJ-01..05, -07 (T-M7-98; -06 is in volrec_test.c): when a volume that the user ejected also ejects its disk (eject.c, eject_run.c).
 * No Disk Arbitration here and no eject: the questions of the rule go to a fake disk4. Only -07 reads this Mac.
 */
#include "check.h"
#include "eject.h"

#include <stdbool.h>
#include <string.h>

#if defined(__APPLE__)
#include <dispatch/dispatch.h>
#include <unistd.h>
#endif

#define FUSE  "disk7s1"
#define PATH  "IODeviceTree:/fake/disk4s1"
#define T0    1000000u
#define LIMIT ((uint64_t)NTFSMAC_EJECT_ASK_MS)

static ntfsmac_eject_ask bound(void)
{
	ntfsmac_eject_ask a;

	ntfsmac_eject_begin(&a, PATH);
	ntfsmac_eject_bind(&a, FUSE);
	return a;
}

/* U-DMN-EJ-01: what counts as a request, and when it ends. */
static void test_ask(void)
{
	ntfsmac_eject_ask a = bound();

	/* nobody asked Disk Arbitration: umount(8), so also the upgrade and the uninstall of the package */
	ntfsmac_eject_mount_gone(&a, T0);
	CHECK(!ntfsmac_eject_wanted(&a, false, T0));

	a = bound();
	CHECK(!ntfsmac_eject_note(&a, "disk8s1", true, T0)); /* another disk */
	CHECK(!ntfsmac_eject_note(&a, FUSE, false, T0));     /* macFUSE itself, after the mount went */
	CHECK(!ntfsmac_eject_note(&a, NULL, true, T0));
	CHECK(!ntfsmac_eject_wanted(&a, false, T0));
	ntfsmac_eject_begin(&a, PATH); /* no disk bound yet */
	CHECK(!ntfsmac_eject_note(&a, FUSE, true, T0));
	CHECK(!ntfsmac_eject_note(&a, "", true, T0));

	/* asked; the first disk of the session is kept */
	a = bound();
	ntfsmac_eject_bind(&a, "disk9s1");
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	CHECK(ntfsmac_eject_wanted(&a, false, T0 + LIMIT));
	CHECK(!ntfsmac_eject_note(&a, FUSE, true, T0)); /* the session is over */

	/* the mount stayed longer than the limit: the unmount was refused, and this is another one */
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	CHECK(!ntfsmac_eject_wanted(&a, false, T0 + LIMIT + 1));
	/* it went in time, and the worker needed long to write the rest */
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	ntfsmac_eject_mount_gone(&a, T0 + LIMIT);
	CHECK(ntfsmac_eject_wanted(&a, false, T0 + 10 * LIMIT));

	/*
	 * umount(8) took the mount away and the worker still writes: another volume gets the name of macFUSE's disk
	 * and is ejected. That is no request for this one, and changes none that was made before.
	 */
	a = bound();
	ntfsmac_eject_mount_gone(&a, T0);
	CHECK(!ntfsmac_eject_note(&a, FUSE, true, T0 + 1));
	CHECK(!ntfsmac_eject_wanted(&a, false, T0 + 2));
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	ntfsmac_eject_mount_gone(&a, T0 + 1);
	CHECK(!ntfsmac_eject_note(&a, FUSE, true, T0 + 2));
	CHECK(ntfsmac_eject_wanted(&a, false, T0 + 10 * LIMIT));

	/* the daemon's own unmount, by its start and by the record of its request */
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	CHECK(!ntfsmac_eject_wanted(&a, true, T0));
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	ntfsmac_eject_own_unmount(&a);
	CHECK(!ntfsmac_eject_wanted(&a, false, T0));
	/* the disk went; a new session */
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	ntfsmac_eject_disk_gone(&a);
	CHECK(!ntfsmac_eject_note(&a, FUSE, true, T0));
	CHECK(!ntfsmac_eject_wanted(&a, false, T0) && a.gone);
	a = bound();
	CHECK(ntfsmac_eject_note(&a, FUSE, true, T0));
	ntfsmac_eject_begin(&a, PATH);
	CHECK(!ntfsmac_eject_wanted(&a, false, T0) && !a.gone);
}

/* What is wrong with the fake disk4 (disk4s1 is ours, disk4s2 a neighbour, disk5 a container on it). */
enum fault {
	F_NONE,
	F_STOPPING,
	F_STOPPING_LATE,
	F_GONE,
	F_GONE_LATE,
	F_OWN_NO_ANSWER,
	F_OWN_OTHER_PATH,
	F_OWN_MOUNTED,
	F_OWN_IN_WORK,
	F_WHOLE_NO_ANSWER,
	F_WHOLE_IS_PART,
	F_FIXED,
	F_EJECTABLE_UNKNOWN,
	F_LIST_FAILS,
	F_LIST_FULL,
	F_LIST_EMPTY,
	F_LIST_WITHOUT_OWN,
	F_NEIGHBOUR_NO_ANSWER,
	F_NEIGHBOUR_DA_MOUNT,
	F_NEIGHBOUR_TABLE_MOUNT,
	F_NEIGHBOUR_IN_WORK,
	F_CONTAINER_MOUNTED,
	F_TABLE_UNREADABLE,
	F_ASK_FAILS
};

typedef struct fake {
	enum fault f;
	unsigned stop_asks, gone_asks;
	unsigned ejects;
	bool answers;
	uint32_t answer;
	ntfsmac_da_eject_fn done;
	void *dctx;
} fake;

static bool f_stopping(void *ctx)
{
	fake *k = ctx;

	return k->f == F_STOPPING || (k->f == F_STOPPING_LATE && k->stop_asks++ > 0);
}

static bool f_gone(void *ctx)
{
	fake *k = ctx;

	return k->f == F_GONE || (k->f == F_GONE_LATE && k->gone_asks++ > 0);
}

static ntfsmac_dmn_status f_describe(void *ctx, const char *bsd, ntfsmac_disk_info *out)
{
	const fake *k = ctx;
	bool own = strcmp(bsd, "disk4s1") == 0, whole = strcmp(bsd, "disk4") == 0;

	memset(out, 0, sizeof *out);
	if ((own && k->f == F_OWN_NO_ANSWER) || (whole && k->f == F_WHOLE_NO_ANSWER) ||
	    (strcmp(bsd, "disk4s2") == 0 && k->f == F_NEIGHBOUR_NO_ANSWER))
		return NTFSMAC_DMN_E_IO;
	snprintf(out->bsd_name, sizeof out->bsd_name, "%s", bsd);
	snprintf(out->media_path, sizeof out->media_path, "%s",
		 own && k->f != F_OWN_OTHER_PATH ? PATH : "IODeviceTree:/fake/other");
	out->whole_disk = whole && k->f != F_WHOLE_IS_PART;
	if (k->f != F_EJECTABLE_UNKNOWN)
		out->ejectable = k->f == F_FIXED ? NTFSMAC_EJECTABLE_NO : NTFSMAC_EJECTABLE_YES;
	out->has_volume_path = (own && k->f == F_OWN_MOUNTED) ||
			       (strcmp(bsd, "disk4s2") == 0 && k->f == F_NEIGHBOUR_DA_MOUNT) ||
			       (strcmp(bsd, "disk5s1") == 0 && k->f == F_CONTAINER_MOUNTED);
	return NTFSMAC_DMN_OK;
}

static ntfsmac_dmn_status f_below(void *ctx, const char *whole, ntfsmac_media_list *out)
{
	static const char *const names[] = {"disk4", "disk4s1", "disk4s2", "disk5", "disk5s1"};
	const fake *k = ctx;
	unsigned i;

	CHECK(strcmp(whole, "disk4") == 0);
	memset(out, 0, sizeof *out);
	for (i = 0; i < 5 && k->f != F_LIST_EMPTY; i++)
		if (i != 1 || k->f != F_LIST_WITHOUT_OWN)
			strcpy(out->names[out->count++], names[i]);
	return k->f == F_LIST_FAILS ? NTFSMAC_DMN_E_IO : k->f == F_LIST_FULL ? NTFSMAC_DMN_E_RANGE : NTFSMAC_DMN_OK;
}

static int f_mounted(void *ctx, const char *bsd)
{
	const fake *k = ctx;

	if (k->f == F_TABLE_UNREADABLE)
		return -1;
	return k->f == F_NEIGHBOUR_TABLE_MOUNT && strcmp(bsd, "disk4s2") == 0;
}

static bool f_in_work(void *ctx, const char *bsd)
{
	const fake *k = ctx;

	return (k->f == F_OWN_IN_WORK && strcmp(bsd, "disk4s1") == 0) ||
	       (k->f == F_NEIGHBOUR_IN_WORK && strcmp(bsd, "disk4s2") == 0);
}

static ntfsmac_dmn_status f_eject(void *ctx, const char *bsd, ntfsmac_da_eject_fn done, void *dctx)
{
	fake *k = ctx;

	CHECK(strcmp(bsd, "disk4s1") == 0);
	k->ejects++;
	if (k->f == F_ASK_FAILS)
		return NTFSMAC_DMN_E_STATE;
	k->done = done;
	k->dctx = dctx;
	if (k->answers)
		done(k->answer, dctx);
	return NTFSMAC_DMN_OK;
}

static ntfsmac_eject_ops ops_of(fake *k)
{
	ntfsmac_eject_ops o = {k, f_stopping, f_gone, f_describe, f_below, f_mounted, f_in_work, f_eject};

	return o;
}

/* U-DMN-EJ-02: every row of the rule. */
static void test_rule(void)
{
	static const struct {
		enum fault f;
		ntfsmac_eject_why why;
		const char *about;
	} rows[] = {
		{F_NONE, NTFSMAC_EJECT_OK, ""},
		{F_STOPPING, NTFSMAC_EJECT_STOPPING, ""},
		{F_STOPPING_LATE, NTFSMAC_EJECT_STOPPING, ""},
		{F_GONE, NTFSMAC_EJECT_DISK_GONE, ""},
		{F_GONE_LATE, NTFSMAC_EJECT_DISK_GONE, ""},
		{F_OWN_NO_ANSWER, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_OWN_OTHER_PATH, NTFSMAC_EJECT_DISK_GONE, ""},
		{F_OWN_MOUNTED, NTFSMAC_EJECT_BUSY, ""},
		{F_OWN_IN_WORK, NTFSMAC_EJECT_BUSY, "disk4s1"},
		{F_WHOLE_NO_ANSWER, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_WHOLE_IS_PART, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_FIXED, NTFSMAC_EJECT_FIXED, ""},
		{F_EJECTABLE_UNKNOWN, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_LIST_FAILS, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_LIST_FULL, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_LIST_EMPTY, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_LIST_WITHOUT_OWN, NTFSMAC_EJECT_UNKNOWN, ""},
		{F_NEIGHBOUR_NO_ANSWER, NTFSMAC_EJECT_UNKNOWN, "disk4s2"},
		{F_NEIGHBOUR_DA_MOUNT, NTFSMAC_EJECT_OTHER_VOLUME, "disk4s2"},
		{F_NEIGHBOUR_TABLE_MOUNT, NTFSMAC_EJECT_OTHER_VOLUME, "disk4s2"},
		{F_NEIGHBOUR_IN_WORK, NTFSMAC_EJECT_OTHER_VOLUME, "disk4s2"},
		{F_CONTAINER_MOUNTED, NTFSMAC_EJECT_OTHER_VOLUME, "disk5s1"},
		{F_TABLE_UNREADABLE, NTFSMAC_EJECT_UNKNOWN, "disk4"},
	};
	ntfsmac_eject_ops o;
	char about[32];
	fake k;
	size_t i;

	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		int before = g_failures;

		memset(&k, 0, sizeof k);
		k.f = rows[i].f;
		o = ops_of(&k);
		CHECK_EQ_INT(ntfsmac_eject_decide("disk4s1", PATH, true, &o, about), rows[i].why);
		CHECK(strcmp(about, rows[i].about) == 0);
		CHECK_EQ_INT(k.ejects, 0); /* the decision itself never ejects */
		if (g_failures != before)
			fprintf(stderr, "  in row %zu (about \"%s\")\n", i, about);
	}
	memset(&k, 0, sizeof k);
	o = ops_of(&k);
	CHECK_EQ_INT(ntfsmac_eject_decide("disk4s1", PATH, false, &o, about), NTFSMAC_EJECT_NOT_CLEAN);
	CHECK_EQ_INT(ntfsmac_eject_decide("disk4s1", "", true, &o, about), NTFSMAC_EJECT_UNKNOWN); /* no identity */
	/* a volume on the whole disk, with no partition */
	CHECK_EQ_INT(ntfsmac_eject_decide("disk4", "IODeviceTree:/fake/other", true, &o, about), NTFSMAC_EJECT_OK);
	CHECK_EQ_INT(ntfsmac_eject_decide("../disk4", PATH, true, &o, about), NTFSMAC_EJECT_UNKNOWN);
}

/* U-DMN-EJ-03: names and rows of the mount table. */
static void test_names(void)
{
	ntfsmac_media_list l;
	char w[32];

	CHECK(ntfsmac_eject_whole_name("disk4", w, sizeof w) && strcmp(w, "disk4") == 0);
	CHECK(ntfsmac_eject_whole_name("disk14s2", w, sizeof w) && strcmp(w, "disk14") == 0);
	CHECK(ntfsmac_eject_whole_name("disk5s1s1", w, sizeof w) ? strcmp(w, "disk5") == 0 : w[0] == '\0');
	CHECK(!ntfsmac_eject_whole_name("rdisk4", w, sizeof w));
	CHECK(!ntfsmac_eject_whole_name(NULL, w, sizeof w));
	CHECK(!ntfsmac_eject_whole_name("disk14s2", w, 6));

	CHECK(ntfsmac_eject_mounted_from("/dev/disk4s1", "disk4s1"));
	CHECK(ntfsmac_eject_mounted_from("com.apple.os.update-1@/dev/disk4s1", "disk4s1"));
	CHECK(!ntfsmac_eject_mounted_from("/dev/disk4s10", "disk4s1"));
	CHECK(!ntfsmac_eject_mounted_from("/dev/disk4s1", "disk4"));
	CHECK(!ntfsmac_eject_mounted_from("//host/dev/disk4s1", "disk4s1"));
	CHECK(!ntfsmac_eject_mounted_from("map auto_home", "disk4s1"));
	CHECK(!ntfsmac_eject_mounted_from(NULL, "disk4s1"));

	/* the real registry has no such disk, and then says so (it only reads) */
	CHECK(ntfsmac_media_below("disk99999", &l) != NTFSMAC_DMN_OK);
	CHECK(ntfsmac_media_below("not a disk", &l) != NTFSMAC_DMN_OK);
}

/* U-DMN-EJ-04: the answer of macOS, and the notice: "ejected" only for an eject that was made. */
static void test_notice(void)
{
	static const struct {
		ntfsmac_session_report report;
		ntfsmac_notify_kind ejected, not_ejected;
	} rows[] = {
		{NTFSMAC_SREPORT_CLEAN, NTFSMAC_NOTIFY_EJECTED_CLEAN, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN},
		{NTFSMAC_SREPORT_CLEAN_NO_FLUSH, NTFSMAC_NOTIFY_EJECTED_NO_FLUSH_CONFIRM,
		 NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM},
		{NTFSMAC_SREPORT_RO_CLOSED, NTFSMAC_NOTIFY_EJECTED_RO, NTFSMAC_NOTIFY_NOT_EJECTED},
	};
	ntfsmac_teardown_note n;
	size_t i;
	int w;

	CHECK_EQ_INT(ntfsmac_eject_answer(0), NTFSMAC_EJECT_OK);
	CHECK_EQ_INT(ntfsmac_eject_answer(0xC010), NTFSMAC_EJECT_BUSY);
	CHECK_EQ_INT(ntfsmac_eject_answer(0xF8DA0002u), NTFSMAC_EJECT_BUSY);
	CHECK_EQ_INT(ntfsmac_eject_answer(0xF8DA0004u), NTFSMAC_EJECT_BUSY);
	CHECK_EQ_INT(ntfsmac_eject_answer(0xF8DA0001u), NTFSMAC_EJECT_REFUSED);
	for (i = 0; i < 3; i++) {
		for (w = 0; w < NTFSMAC_EJECT_COUNT_; w++) {
			n = ntfsmac_eject_notice(true, rows[i].report, (ntfsmac_eject_why)w);
			CHECK(n.post);
			CHECK_EQ_INT(n.kind, w == NTFSMAC_EJECT_OK ? rows[i].ejected : rows[i].not_ejected);
			/* every reason has a sentence */
			CHECK(w == NTFSMAC_EJECT_OK ? n.reason == NULL : n.reason != NULL && n.reason[0] != '\0');
		}
	}
	n = ntfsmac_eject_notice(false, NTFSMAC_SREPORT_UNCLEAN, NTFSMAC_EJECT_NOT_CLEAN);
	CHECK(n.post && n.kind == NTFSMAC_NOTIFY_NOT_EJECTED && n.reason != NULL);
}

#if defined(__APPLE__)
static ntfsmac_dmn_status real_below(void *ctx, const char *whole, ntfsmac_media_list *out)
{
	(void)ctx;
	return ntfsmac_media_below(whole, out);
}

/* Every medium is an ejectable disk that Disk Arbitration knows no volume of. */
static ntfsmac_dmn_status free_describe(void *ctx, const char *bsd, ntfsmac_disk_info *out)
{
	(void)ctx;
	memset(out, 0, sizeof *out);
	snprintf(out->bsd_name, sizeof out->bsd_name, "%s", bsd);
	snprintf(out->media_path, sizeof out->media_path, "%s", PATH);
	out->whole_disk = true;
	out->ejectable = NTFSMAC_EJECTABLE_YES;
	return NTFSMAC_DMN_OK;
}

/* A disk of this Mac with a mounted medium that is not one of its own partitions (diskN has a volume of diskM). */
static bool find_nested(char disk[32], char medium[32])
{
	ntfsmac_media_list l;
	char whole[32];
	unsigned n, i;

	for (n = 0; n < 64; n++) {
		snprintf(disk, 32, "disk%u", n);
		if (ntfsmac_media_below(disk, &l) != NTFSMAC_DMN_OK)
			continue;
		for (i = 0; i < l.count; i++) {
			if (ntfsmac_eject_whole_name(l.names[i], whole, sizeof whole) && strcmp(whole, disk) != 0 &&
			    ntfsmac_eject_mounted(NULL, l.names[i]) == 1) {
				snprintf(medium, 32, "%s", l.names[i]);
				return true;
			}
		}
	}
	return false;
}

/*
 * U-DMN-EJ-07: the real I/O Registry and mount table behind the questions of the rule; both are only read, and the
 * eject is the fake one. macOS runs from an APFS container on a partition, so a disk of every Mac has a mounted
 * medium that only the whole tree below the disk shows.
 */
static void test_real_registry(void)
{
	ntfsmac_eject_ops o;
	ntfsmac_eject_why why = NTFSMAC_EJECT_UNKNOWN;
	char disk[32] = "", medium[32] = "", about[32] = "";
	bool found = false;
	fake k;
	int i;

	memset(&k, 0, sizeof k);
	o = ops_of(&k);
	o.describe = free_describe;
	o.below = real_below;
	o.mounted = ntfsmac_eject_mounted;
	/* again when a disk came or went during the look: the list is then refused */
	for (i = 0; i < 20 && !(found && why == NTFSMAC_EJECT_OTHER_VOLUME); i++) {
		if (i > 0)
			usleep(100000);
		found = find_nested(disk, medium);
		if (found)
			why = ntfsmac_eject_decide(disk, PATH, true, &o, about);
	}
	CHECK(found);
	CHECK_EQ_INT(why, NTFSMAC_EJECT_OTHER_VOLUME);
	CHECK_EQ_INT(ntfsmac_eject_mounted(NULL, about), 1);
	CHECK_EQ_INT(k.ejects, 0);
	printf("U-DMN-EJ-07: %s has the mounted %s; the rule names %s\n", disk, medium, about);
}

#if defined(NTFSMAC_TEST_SEAMS) /* the sink for the notices is a test seam */
static struct {
	unsigned n;
	ntfsmac_notify_kind kind;
	char text[512];
	dispatch_semaphore_t sem;
} g_sent;

static void sink(ntfsmac_notify_kind kind, const char *text, void *ctx)
{
	(void)ctx;
	g_sent.n++;
	g_sent.kind = kind;
	snprintf(g_sent.text, sizeof g_sent.text, "%s", text);
	dispatch_semaphore_signal(g_sent.sem);
}

static void nothing(void *p)
{
	(void)p;
}

/* U-DMN-EJ-05: one notice for each request, whatever macOS answers, and also when it never does. */
static void test_run(void)
{
	static const struct {
		enum fault f;
		bool answers;
		uint32_t answer;
		unsigned ejects;
		ntfsmac_notify_kind kind;
		const char *text;
	} rows[] = {
		{F_NONE, true, 0, 1, NTFSMAC_NOTIFY_EJECTED_CLEAN, "Disk ejected, all data written."},
		{F_NONE, true, 0xC010, 1, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "The disk was not ejected: it is still in use."},
		{F_NONE, false, 0, 1, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "The disk was not ejected: macOS has not answered yet."},
		{F_ASK_FAILS, false, 0, 1, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "The disk was not ejected: macOS did not do it."},
		{F_NEIGHBOUR_IN_WORK, true, 0, 0, NTFSMAC_NOTIFY_UNMOUNTED_CLEAN,
		 "The disk was not ejected: another volume on it is in use."},
	};
	dispatch_queue_t q = dispatch_queue_create("eject-test", DISPATCH_QUEUE_SERIAL);
	ntfsmac_eject_run_in in;
	ntfsmac_eject_ops o;
	fake k;
	size_t i;

	memset(&in, 0, sizeof in);
	strcpy(in.bsd, "disk4s1");
	strcpy(in.media_path, PATH);
	strcpy(in.label, "Disk");
	in.clean = true;
	in.report = NTFSMAC_SREPORT_CLEAN;
	in.limit_ms = 200;
	g_sent.sem = dispatch_semaphore_create(0);
	ntfsmac_notify_set_sink(sink, NULL);
	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		memset(&k, 0, sizeof k);
		k.f = rows[i].f;
		k.answers = rows[i].answers;
		k.answer = rows[i].answer;
		o = ops_of(&k);
		g_sent.n = 0;
		ntfsmac_eject_run(q, &in, &o);
		REQUIRE(dispatch_semaphore_wait(g_sent.sem, dispatch_time(DISPATCH_TIME_NOW, 10 * NSEC_PER_SEC)) == 0);
		if (k.done != NULL && !k.answers)
			k.done(0, k.dctx); /* a late answer: the log only */
		/* the time limit of an answered request passes too, and says nothing */
		dispatch_semaphore_wait(g_sent.sem, dispatch_time(DISPATCH_TIME_NOW, 300 * NSEC_PER_MSEC));
		dispatch_sync_f(q, NULL, nothing);
		CHECK_EQ_INT(g_sent.n, 1);
		CHECK_EQ_INT(k.ejects, rows[i].ejects);
		CHECK_EQ_INT(g_sent.kind, rows[i].kind);
		CHECK(strstr(g_sent.text, rows[i].text) != NULL);
	}
	ntfsmac_notify_set_sink(NULL, NULL);
	dispatch_release(g_sent.sem);
	dispatch_release(q);
}
#endif
#endif

int main(void)
{
	test_ask();
	test_rule();
	test_names();
	test_notice();
#if defined(__APPLE__)
	test_real_registry();
#endif
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	test_run();
#endif
	return g_failures != 0;
}
