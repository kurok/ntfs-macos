/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-NT-01..13: notification texts (src/daemon/notify.c; ARCHITECTURE.md sections 3.2, 3.6, 3.7,
 * 4.1 step 9, 4.5 step 3, 7). The texts are pure; delivery goes to a sink here, so a unit test never
 * shows a banner. U-DMN-NT-11 and -13 run the code that starts the banner's helper (src/daemon/helper.c)
 * with a shell in place of launchctl (macOS only).
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/wait.h>
#include <unistd.h>

#include "check.h"
#include "helper.h"
#include "kill_guard.h"
#include "internal.h"
#include "unreaped.h"

#if defined(NTFSMAC_TEST_SEAMS)
static char g_last[600];
static ntfsmac_notify_kind g_kind;
static int g_calls;

static void sink(ntfsmac_notify_kind kind, const char *text, void *ctx)
{
	(void)ctx;
	g_kind = kind;
	snprintf(g_last, sizeof g_last, "%s", text);
	g_calls++;
}
#endif

static bool has(ntfsmac_notify_kind k, const char *label, const char *reason, const char *want)
{
	char buf[512];

	return ntfsmac_notify_text(k, label, reason, buf, sizeof buf) > 0 && strstr(buf, want) != NULL;
}

/* U-DMN-NT-01: the wordings the architecture fixes. */
static void test_wording(void)
{
	/* section 4.5 steps 3 and 4: "ejected" only when the disk was (T-M7-98) */
	CHECK(has(NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "Disk", NULL, "Disk unmounted, all data written."));
	CHECK(!has(NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "Disk", NULL, "eject"));
	CHECK(has(NTFSMAC_NOTIFY_UNMOUNTED_CLEAN, "Disk", "it is still in use",
		  "Disk unmounted, all data written. The disk was not ejected: it is still in use."));
	CHECK(has(NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM, "Disk", NULL,
		  "Disk unmounted, all data written; this drive did not confirm that its cache was flushed."));
	CHECK(has(NTFSMAC_NOTIFY_NOT_EJECTED, "Disk", "it is still in use",
		  "The disk of Disk was not ejected: it is still in use."));
	CHECK(has(NTFSMAC_NOTIFY_EJECTED_RO, "Disk", NULL, "Disk ejected."));
	CHECK(has(NTFSMAC_NOTIFY_EJECTED_CLEAN, "Disk", NULL, "ejected, all data written."));
	CHECK(has(NTFSMAC_NOTIFY_EJECTED_NO_FLUSH_CONFIRM, "Disk", NULL,
		  "ejected, all data written; this drive did not confirm that its cache was flushed"));
	CHECK(has(NTFSMAC_NOTIFY_SESSION_UNCLEAN, "Disk", NULL, "read-only next time"));
	/* T-M7-146: chkdsk alone leaves the journal entry, and with it the volume read-only */
	CHECK(has(NTFSMAC_NOTIFY_SESSION_UNCLEAN, "Disk", NULL,
		  "run chkdsk /f on Windows, then attach it to this Mac, run sudo ntfsmac journal-clear, and "
		  "unmount and mount it again."));
	/* T-M7-151: the entry is gone, but a power cut may bring it back: "may", not "will" */
	CHECK(has(NTFSMAC_NOTIFY_END_NOT_SAVED, "Disk", NULL, "The volume may be read-only next time. If it is, run chkdsk"));
	CHECK(!has(NTFSMAC_NOTIFY_END_NOT_SAVED, "Disk", NULL, "will be"));
	/* section 3.6, interrupted marking */
	CHECK(has(NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, "Disk", "Run chkdsk.",
		  "this Mac was interrupted while marking the volume; data was not changed"));
	CHECK(has(NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, "Disk", "Run chkdsk.", "Run chkdsk."));
	/* sections 3.2 and 3.7, mirror_split without an entry */
	CHECK(has(NTFSMAC_NOTIFY_MIRROR_SPLIT, "Disk", NULL,
		  "this volume was interrupted while NTFS-3G updated its file table; the data region was "
		  "not touched"));
	CHECK(has(NTFSMAC_NOTIFY_MIRROR_SPLIT, "Disk", NULL, "ntfsmac repair --sync-mirror"));
	/* section 7, first E record */
	CHECK(has(NTFSMAC_NOTIFY_WRITE_ERROR, "Disk", "14:02", "Write error on Disk: unmounting"));
	CHECK(has(NTFSMAC_NOTIFY_WRITE_ERROR, "Disk", "14:02", "Data written after 14:02 may be lost."));
	CHECK(has(NTFSMAC_NOTIFY_WRITE_ERROR, "Disk", NULL, "Data written in this session may be lost."));
	/* section 4.1 step 9 */
	CHECK(has(NTFSMAC_NOTIFY_MOUNTED_RW, "Disk", NULL, "Disk is mounted read/write."));
	CHECK(has(NTFSMAC_NOTIFY_MOUNTED_RO, "Disk", "the engine mounted read-only",
		  "mounted read-only: the engine mounted read-only."));
	CHECK(has(NTFSMAC_NOTIFY_MOUNTED_RO, "Disk", NULL, "Disk is mounted read-only."));
	CHECK(has(NTFSMAC_NOTIFY_REFUSED, "Disk", "damaged", "was not mounted: damaged."));
	CHECK(has(NTFSMAC_NOTIFY_STRAY_MOUNT, "Disk", NULL, "mounted another file system"));
	/* T-M7-89: stopped as for a stray mount, but none was found: no word of one */
	CHECK(has(NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, "Disk", NULL,
		  "Disk was detached. The mounts on this Mac could not be checked, so its session counts as not clean"));
	/* also sent when the user unmounted the volume: it must not say that ntfsmac stopped it */
	CHECK(!has(NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, "Disk", NULL, "stopped"));
	CHECK(!has(NTFSMAC_NOTIFY_MOUNTS_UNCHECKED, "Disk", NULL, "file system"));
	/* #9: a writable mount left mounted at the restart; no label, never a disk-derived name */
	CHECK(has(NTFSMAC_NOTIFY_LEFT_MOUNTED, NULL, NULL, "was left mounted when ntfsmac restarted"));
	CHECK(has(NTFSMAC_NOTIFY_LEFT_MOUNTED, "Disk", NULL, "Eject it before you unplug its disk"));
	CHECK(!has(NTFSMAC_NOTIFY_LEFT_MOUNTED, "Disk", NULL, "Disk"));
}

/* U-DMN-NT-02: no label, control bytes, limits. */
static void test_safety(void)
{
	char buf[512], small[10];

	CHECK(has(NTFSMAC_NOTIFY_MOUNTED_RW, NULL, NULL, "the volume is mounted read/write."));
	CHECK(has(NTFSMAC_NOTIFY_MOUNTED_RW, "", NULL, "the volume is mounted"));
	CHECK(ntfsmac_notify_text(NTFSMAC_NOTIFY_MOUNTED_RW, "a\nb\x1b" "c", NULL, buf, sizeof buf) > 0);
	CHECK(strchr(buf, '\n') == NULL && strchr(buf, '\x1b') == NULL && strstr(buf, "a?b?c") != NULL);
	CHECK_EQ_INT(ntfsmac_notify_text((ntfsmac_notify_kind)99, "x", NULL, buf, sizeof buf), 0);
	CHECK(buf[0] == '\0');
	CHECK_EQ_INT(ntfsmac_notify_text(NTFSMAC_NOTIFY_MOUNTED_RW, "Disk", NULL, small, sizeof small), 0);
	CHECK_EQ_INT(ntfsmac_notify_text(NTFSMAC_NOTIFY_MOUNTED_RW, "Disk", NULL, NULL, 10), 0);
	CHECK_EQ_INT(ntfsmac_notify_text(NTFSMAC_NOTIFY_MOUNTED_RW, "Disk", NULL, buf, 0), 0);
}

/* U-DMN-NT-03: every kind has a text. */
static void test_all_kinds(void)
{
	char buf[512];
	int k;

	for (k = 0; k <= (int)NTFSMAC_NOTIFY_LEFT_MOUNTED; k++) {
		CHECK(ntfsmac_notify_text((ntfsmac_notify_kind)k, "Disk", "x", buf, sizeof buf) > 0);
		CHECK(!strstr(buf, "(null)"));
	}
}

#if defined(NTFSMAC_TEST_SEAMS)
/* U-DMN-NT-04: the sink gets the text and the kind; post refuses a bad kind. */
static void test_sink(void)
{
	ntfsmac_notify_set_sink(sink, NULL);
	CHECK_EQ_INT(ntfsmac_notify_post(NTFSMAC_NOTIFY_EJECTED_CLEAN, "Disk", NULL), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(g_calls, 1);
	CHECK_EQ_INT(g_kind, NTFSMAC_NOTIFY_EJECTED_CLEAN);
	CHECK(strcmp(g_last, "Disk ejected, all data written.") == 0);
	CHECK_EQ_INT(ntfsmac_notify_post((ntfsmac_notify_kind)99, "Disk", NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(g_calls, 1);
	ntfsmac_notify_set_sink(NULL, NULL);
}
#endif

/* U-DMN-NT-05 (T-M7-06): the outcome of a helper run, as a pure function driven by fake outcomes. */
static void test_banner_classify(void)
{
	ntfsmac_banner_outcome o;

	o = ntfsmac_banner_classify(true, false, 0);
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_OK);
	CHECK_EQ_INT(o.exit_code, 0);
	o = ntfsmac_banner_classify(false, false, 0); /* posix_spawn failed: no status to read */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_START_FAILED);
	CHECK_EQ_INT(o.exit_code, 0);
	o = ntfsmac_banner_classify(false, true, 1); /* not started wins over everything */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_START_FAILED);
	o = ntfsmac_banner_classify(true, true, 137); /* killed after 10 s: timeout, not exit 137 */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_TIMEOUT);
	CHECK_EQ_INT(o.exit_code, 0);
	o = ntfsmac_banner_classify(true, false, 1); /* 1 alone proves nothing: see test_banner_probe */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 1);
	o = ntfsmac_banner_classify(true, false, 2);
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 2);
	o = ntfsmac_banner_classify(true, false, 137); /* 128 + SIGKILL by someone else */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 137);
	o = ntfsmac_banner_classify(true, false, -1); /* the wait failed */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 255);
}

/* A real wait status of a child that exits with `code` (code >= 0) or dies of signal -code. */
static int child_status(int code)
{
	int st = 0;
	pid_t p = fork();

	if (p == 0) {
		if (code >= 0)
			_exit(code);
		signal(-code, SIG_DFL);
		raise(-code);
		pause();
		_exit(99);
	}
	CHECK(p > 0 && waitpid(p, &st, 0) == p);
	return st;
}

/* U-DMN-NT-08: wait status -> status, with real statuses; "our SIGKILL ended it" is the runner's (13). */
static void test_banner_status(void)
{
	int s0 = child_status(0), s1 = child_status(1), s77 = child_status(77);
	int sterm = child_status(-SIGTERM), skill = child_status(-SIGKILL);

	CHECK_EQ_INT(ntfsmac_banner_status(true, s0), 0);
	CHECK_EQ_INT(ntfsmac_banner_status(true, s1), 1);
	CHECK_EQ_INT(ntfsmac_banner_status(true, s77), 77);
	CHECK_EQ_INT(ntfsmac_banner_status(true, sterm), 128 + SIGTERM);
	CHECK_EQ_INT(ntfsmac_banner_status(true, skill), 128 + SIGKILL);
	CHECK_EQ_INT(ntfsmac_banner_status(false, s0), -1); /* the wait failed: the status is garbage */
	/* a child that died of SIGTERM while we were killing it keeps its real status */
	{
		ntfsmac_banner_outcome o = ntfsmac_banner_classify(true, false, ntfsmac_banner_status(true, sterm));

		CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
		CHECK_EQ_INT(o.exit_code, 128 + SIGTERM);
		o = ntfsmac_banner_classify(true, true, ntfsmac_banner_status(true, skill));
		CHECK_EQ_INT(o.state, NTFSMAC_BANNER_TIMEOUT);
	}
}

/* U-DMN-NT-09: status 1 and the sudo probe: exact SUDO_REFUSED, or nothing claimed. */
static void test_banner_probe(void)
{
	ntfsmac_banner_outcome one = ntfsmac_banner_classify(true, false, 1);
	ntfsmac_banner_outcome two = ntfsmac_banner_classify(true, false, 2);
	ntfsmac_banner_outcome ok = ntfsmac_banner_classify(true, false, 0);
	ntfsmac_banner_outcome o;

	CHECK(ntfsmac_banner_needs_probe(&one));
	CHECK(!ntfsmac_banner_needs_probe(&two));
	CHECK(!ntfsmac_banner_needs_probe(&ok));
	o = ntfsmac_banner_refine(one, 1); /* sudo itself refuses */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_SUDO_REFUSED);
	CHECK_EQ_INT(o.exit_code, 1);
	o = ntfsmac_banner_refine(one, 0); /* sudo allows it: osascript or launchctl failed */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 1);
	o = ntfsmac_banner_refine(one, -1); /* probe not run, timed out or unreadable */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	o = ntfsmac_banner_refine(one, 2);
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	o = ntfsmac_banner_refine(two, 1); /* only status 1 is refined */
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NONZERO_EXIT);
	CHECK_EQ_INT(o.exit_code, 2);
	o = ntfsmac_banner_refine(ok, 1);
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_OK);
	CHECK(strcmp(ntfsmac_banner_state_name(NTFSMAC_BANNER_SUDO_REFUSED), "sudo-refused") == 0);
	CHECK(strcmp(ntfsmac_banner_state_name(NTFSMAC_BANNER_TIMEOUT), "timeout") == 0);
	CHECK(strcmp(ntfsmac_banner_state_name((ntfsmac_banner_state)99), "unknown") == 0);
}

/* U-DMN-NT-14 (T-M7-188): when osascript shows the banner after the app. Never twice, never against the user. */
static void test_banner_app(void)
{
	CHECK(ntfsmac_banner_app_gives_up(false, false, -1)); /* no app, or it could not be started */
	CHECK(!ntfsmac_banner_app_gives_up(true, false, 0));
	CHECK(!ntfsmac_banner_app_gives_up(true, false, NTFSMAC_BANNER_APP_OFF));
	CHECK(!ntfsmac_banner_app_gives_up(true, false, NTFSMAC_BANNER_APP_NO_ANSWER));
	CHECK(!ntfsmac_banner_app_gives_up(true, true, 137));
	CHECK(ntfsmac_banner_app_gives_up(true, false, NTFSMAC_BANNER_APP_NOT_ASKED));
	CHECK(ntfsmac_banner_app_gives_up(true, false, NTFSMAC_BANNER_APP_FAILED));
	CHECK(ntfsmac_banner_app_gives_up(true, false, 128 + SIGTRAP)); /* it crashed */
	CHECK(ntfsmac_banner_app_gives_up(true, false, -1));
}

/* A banner that starts and ends now, with the outcome `o`: a fresh sequence number is always the newest. */
static void banner_record(const ntfsmac_banner_outcome *o)
{
	CHECK(ntfsmac_banner_record_seq(ntfsmac_banner_begin(), o));
}

/* U-DMN-NT-10: a slow older banner never overwrites a newer outcome. */
static void test_banner_seq(void)
{
	ntfsmac_banner_outcome ok = {NTFSMAC_BANNER_OK, 0};
	ntfsmac_banner_outcome to = {NTFSMAC_BANNER_TIMEOUT, 0};
	ntfsmac_banner_outcome never = {NTFSMAC_BANNER_NEVER, 0};
	uint64_t older = ntfsmac_banner_begin(), newer = ntfsmac_banner_begin();

	CHECK(newer > older);
	CHECK(ntfsmac_banner_record_seq(newer, &ok));
	CHECK(!ntfsmac_banner_record_seq(older, &to)); /* finished late: dropped */
	CHECK_EQ_INT(ntfsmac_banner_last().state, NTFSMAC_BANNER_OK);
	CHECK(ntfsmac_banner_record_seq(newer, &to)); /* same banner may refine its own record */
	CHECK_EQ_INT(ntfsmac_banner_last().state, NTFSMAC_BANNER_TIMEOUT);
	banner_record(&never);
	CHECK_EQ_INT(ntfsmac_banner_last().state, NTFSMAC_BANNER_NEVER);
}

/* U-DMN-NT-06: outcome -> doctor finding; no banner yet is ok ("unknown"), not a failure. */
static void test_banner_finding(void)
{
	ntfsmac_banner_outcome never = {NTFSMAC_BANNER_NEVER, 0};
	ntfsmac_banner_outcome ok = {NTFSMAC_BANNER_OK, 0};
	ntfsmac_banner_outcome sf = {NTFSMAC_BANNER_START_FAILED, 0};
	ntfsmac_banner_outcome sr = {NTFSMAC_BANNER_SUDO_REFUSED, 1};
	ntfsmac_banner_outcome to = {NTFSMAC_BANNER_TIMEOUT, 0};
	ntfsmac_banner_outcome nz = {NTFSMAC_BANNER_NONZERO_EXIT, 77};
	ntfsmac_doctor_finding f;

	f = ntfsmac_banner_finding(&never);
	CHECK_EQ_INT(f.code, NTFSMAC_DOCTOR_NOTIFY_DELIVERY);
	CHECK(f.ok);
	CHECK_EQ_INT(f.value, 0);
	f = ntfsmac_banner_finding(&ok);
	CHECK(f.ok);
	CHECK_EQ_INT(f.value, 1000);
	f = ntfsmac_banner_finding(&sf);
	CHECK(!f.ok);
	CHECK_EQ_INT(f.value, 2000);
	f = ntfsmac_banner_finding(&sr);
	CHECK(!f.ok);
	CHECK_EQ_INT(f.value, 3001);
	f = ntfsmac_banner_finding(&to);
	CHECK(!f.ok);
	CHECK_EQ_INT(f.value, 4000);
	f = ntfsmac_banner_finding(&nz);
	CHECK(!f.ok);
	CHECK_EQ_INT(f.value, 5077);
	CHECK_EQ_INT(f.code, NTFSMAC_DOCTOR_NOTIFY_DELIVERY);
}

/* U-DMN-NT-07: the store keeps the last outcome; a sink (tests) delivers nothing and records nothing. */
static void test_banner_store(void)
{
	ntfsmac_banner_outcome sr = {NTFSMAC_BANNER_SUDO_REFUSED, 1};
	ntfsmac_banner_outcome never = {NTFSMAC_BANNER_NEVER, 0};
	ntfsmac_banner_outcome o = ntfsmac_banner_last();

	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_NEVER);
#if defined(NTFSMAC_TEST_SEAMS)
	ntfsmac_notify_set_sink(sink, NULL);
	CHECK_EQ_INT(ntfsmac_notify_post(NTFSMAC_NOTIFY_MOUNTED_RW, "Disk", NULL), NTFSMAC_DMN_OK);
	ntfsmac_notify_set_sink(NULL, NULL);
	g_calls = 0;
	CHECK_EQ_INT(ntfsmac_banner_last().state, NTFSMAC_BANNER_NEVER);
#endif
	banner_record(&sr);
	o = ntfsmac_banner_last();
	CHECK_EQ_INT(o.state, NTFSMAC_BANNER_SUDO_REFUSED);
	CHECK_EQ_INT(o.exit_code, 1);
	banner_record(&never);
	CHECK_EQ_INT(ntfsmac_banner_last().state, NTFSMAC_BANNER_NEVER);
}

#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
/*
 * U-DMN-NT-11 (M7-F04, T-M7-64): a helper of the console user (the banner, the extension query) gets no descriptor of the daemon but its
 * three standard streams (POSIX_SPAWN_CLOEXEC_DEFAULT), and a helper that outlives its wait is
 * killed with its whole process group. The test opens descriptors without FD_CLOEXEC, as a
 * pipe() or accept() of another thread would be between the call and its fcntl(); the helper
 * looks at /dev/fd/3 to /dev/fd/255 (a stat, which opens nothing) and exits 1 if any is open.
 * The second helper starts a `sleep` in the background, writes its pid to a file and waits; at
 * the end of the wait both must be gone.
 */
static uint64_t nt_now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static void test_helper_spawn(void)
{
	char list[] = "i=3; while [ $i -lt 256 ]; do if [ -e /dev/fd/$i ]; then exit 1; fi; "
		      "i=$((i+1)); done; exit 0";
	char *argv_fds[] = {(char *)"/bin/sh", (char *)"-c", list, NULL};
	char pidfile[256], script[400];
	char *argv_grp[] = {(char *)"/bin/sh", (char *)"-c", script, NULL};
	const char *tmp = getenv("TMPDIR");
	ntfsmac_helper_end end;
	int leak, leak_hi, p[2];
	FILE *f;
	long bg = -1;
	uint64_t until;

	leak = open("/dev/null", O_RDONLY); /* no O_CLOEXEC */
	leak_hi = leak >= 0 ? fcntl(leak, F_DUPFD, 40) : -1; /* F_DUPFD: FD_CLOEXEC is clear */
	CHECK(leak >= 3 && leak_hi >= 40);
	CHECK(pipe(p) == 0);
	CHECK((fcntl(leak, F_GETFD) & FD_CLOEXEC) == 0 && (fcntl(p[1], F_GETFD) & FD_CLOEXEC) == 0);
	ntfsmac_helper_run(argv_fds, 5000u, NULL, 0, &end);
	CHECK(end.started && end.reaped && !end.timed_out);
	CHECK_EQ_INT(ntfsmac_banner_status(end.reaped, end.wst), 0); /* 1: a descriptor above 2 reached the helper */
	close(p[0]);
	close(p[1]);
	close(leak);
	close(leak_hi);

	if (tmp == NULL || tmp[0] == '\0')
		tmp = "/tmp";
	snprintf(pidfile, sizeof pidfile, "%s/nt11-%ld.pid", tmp, (long)getpid());
	(void)unlink(pidfile);
	snprintf(script, sizeof script, "sleep 30 & echo $! > '%s'; wait", pidfile);
	ntfsmac_helper_run(argv_grp, 1000u, NULL, 0, &end);
	CHECK(end.started && end.reaped && end.timed_out);
	f = fopen(pidfile, "r");
	CHECK(f != NULL);
	if (f != NULL) {
		if (fscanf(f, "%ld", &bg) != 1)
			bg = -1;
		fclose(f);
	}
	(void)unlink(pidfile);
	CHECK(bg > 1);
	if (bg > 1) {
		/* the orphan is reaped by launchd: wait until it is gone, at most 3 s */
		until = nt_now_ms() + 3000u;
		while (test_kill((pid_t)bg, 0) == 0 && nt_now_ms() < until)
			usleep(20000);
		errno = 0;
		CHECK(test_kill((pid_t)bg, 0) == -1 && errno == ESRCH); /* the group got the SIGKILL */
		(void)test_kill((pid_t)bg, SIGKILL); /* old code: do not leave it behind */
	}
}

static pid_t g_stuck = -1;

static ntfsmac_reap reap_never(pid_t pid, unsigned ms, int *status)
{
	(void)ms;
	(void)status;
	g_stuck = pid;
	return NTFSMAC_REAP_RUNNING;
}

static ntfsmac_helper_end run_sh(const char *script, unsigned wait_ms, char *out, size_t cap)
{
	char *argv[] = {(char *)"/bin/sh", (char *)"-c", (char *)script, NULL};
	ntfsmac_helper_end end;

	memset(&end, 0xff, sizeof end); /* every field must be set */
	ntfsmac_helper_run(argv, wait_ms, out, cap, &end);
	return end;
}

/*
 * U-DMN-NT-13 (T-M7-96): the output of a helper, and each way a run ends. No run waits for its `sleep 60`; where
 * a run must end before its limit, the limit is 20 s, so that a slow machine is no failure.
 */
static void test_helper_ends(void)
{
	char *none[] = {(char *)"/nonexistent-ntfsmac-test", NULL};
	char *trueargv[] = {(char *)"/usr/bin/true", NULL};
	char *longargv[24];
	char out[8];
	ntfsmac_helper_end end;
	uint64_t t0;
	long bg = -1;
	int i;

	end = run_sh("printf abc; exit 3", 20000u, out, sizeof out);
	CHECK(end.started && end.reaped && !end.timed_out && end.output_ok);
	CHECK(end.len == 3 && memcmp(out, "abc", 3) == 0);
	CHECK(WIFEXITED(end.wst) && WEXITSTATUS(end.wst) == 3);

	/* stderr too: some tools say only there what is wrong (T-M7-163) */
	end = run_sh("echo ab >&2; exit 1", 20000u, out, sizeof out);
	CHECK(end.output_ok && end.len == 3 && memcmp(out, "ab\n", 3) == 0);

	/* as many bytes as there is room for; then one more, from a helper that would run on */
	end = run_sh("printf abcd", 20000u, out, 4);
	CHECK(end.output_ok && end.len == 4 && memcmp(out, "abcd", 4) == 0);
	out[4] = '#';
	t0 = nt_now_ms();
	end = run_sh("printf abcde; exec sleep 60", 20000u, out, 4);
	CHECK(end.started && end.reaped && !end.output_ok && !end.timed_out);
	CHECK_EQ_INT(out[4], '#');
	CHECK(nt_now_ms() - t0 < 20000u);

	/* the output ends, the helper does not: it has 1 s for its exit */
	t0 = nt_now_ms();
	end = run_sh("printf ab; exec sleep 60 >&- 2>&-", 20000u, out, sizeof out);
	CHECK(end.output_ok && end.len == 2);
	CHECK(end.timed_out && end.reaped && WIFSIGNALED(end.wst) && WTERMSIG(end.wst) == SIGKILL);
	CHECK(nt_now_ms() - t0 < 20000u);

	/* the helper exits, its child keeps the pipe: the output never ends, and the child is killed */
	end = run_sh("sleep 60 & echo $!", 1000u, out, sizeof out);
	CHECK(end.started && end.reaped && !end.output_ok);
	CHECK(end.len > 1 && end.len < sizeof out);
	if (end.len > 1 && end.len < sizeof out) {
		out[end.len] = '\0';
		bg = strtol(out, NULL, 10);
	}
	CHECK(bg > 1);
	if (bg > 1) {
		uint64_t until = nt_now_ms() + 3000u;

		while (test_kill((pid_t)bg, 0) == 0 && nt_now_ms() < until)
			usleep(20000);
		CHECK(test_kill((pid_t)bg, 0) == -1 && errno == ESRCH);
	}

	/* no output in time; another signal than ours is not a time-out */
	end = run_sh("exec sleep 60", 300u, out, sizeof out);
	CHECK(end.timed_out && end.reaped && !end.output_ok && end.len == 0);
	end = run_sh("kill -TERM $$", 20000u, NULL, 0); /* kill-ok: the shell ends itself */
	CHECK(end.reaped && !end.timed_out && WIFSIGNALED(end.wst) && WTERMSIG(end.wst) == SIGTERM);

	/* killed and not gone after 1 s: the call returns, and the process is on the list */
	(void)ntfsmac_mw_take_handed_over();
	ntfsmac_test_reap_set(reap_never);
	end = run_sh("exec sleep 60", 300u, NULL, 0);
	ntfsmac_test_reap_set(NULL);
	CHECK(end.started && end.timed_out && !end.reaped);
	CHECK(g_stuck > 1 && ntfsmac_mw_take_handed_over() == g_stuck);
	for (i = 0; i < 500 && ntfsmac_mw_reap_pending() != 0; i++)
		usleep(10000);
	CHECK(!ntfsmac_mw_pending_has(g_stuck));

	/* the status is lost (no one else waits for a child of the daemon today): not a success, no signal to
	 * the pid (kill_guard.c would refuse it), nothing on the list */
	signal(SIGCHLD, SIG_IGN);
	end = run_sh("printf ab", 20000u, out, sizeof out);
	CHECK(end.started && !end.reaped && !end.timed_out);
	end = run_sh("exec sleep 60", 300u, NULL, 0);
	CHECK(end.started && !end.reaped && !end.timed_out);
	signal(SIGCHLD, SIG_DFL);
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);

	/* nothing runs: no such program, root, too many arguments */
	ntfsmac_helper_run(none, 1000u, out, sizeof out, &end);
	CHECK(!end.started && !end.reaped && !end.output_ok);
	ntfsmac_helper_run_as(0, trueargv, 1000u, NULL, 0, &end);
	CHECK(!end.started && !end.reaped);
	for (i = 0; i < 23; i++)
		longargv[i] = trueargv[0];
	longargv[23] = NULL;
	ntfsmac_helper_run_as(getuid() != 0 ? getuid() : 501, longargv, 1000u, NULL, 0, &end);
	CHECK(!end.started && !end.reaped);
}
#endif

/*
 * U-DMN-NT-12 (M7-F09, T-M7-69): the notification of a refused volume at the next attach. An entry
 * as a `set` stopped after the go byte leaves it (marker `pending`; the session part is in
 * session_test.c, test_volmark_failures) with a `mirror_split` or `corrupt` probe gives the
 * interrupted text of section 3.6 step 2 with the remedy of the state; an entry as a failure before
 * the go byte leaves it (`failed`) gives the generic texts, never the interrupted one.
 */
static void test_refused_kind(void)
{
	ntfsmac_probe_verdict pv;
	ntfsmac_journal_entry cut, before;
	const char *remedy = "x";
	char buf[512];

	memset(&pv, 0, sizeof pv);
	pv.is_ntfs = true;
	pv.state = NTFSMAC_PROBE_STATE_MIRROR_SPLIT;
	memset(&cut, 0, sizeof cut);
	cut.marker = NTFSMAC_JOURNAL_MARKER_PENDING;
	cut.state = NTFSMAC_JOURNAL_STATE_OPEN;
	before = cut;
	before.marker = NTFSMAC_JOURNAL_MARKER_FAILED;

	/* mirror_split: interrupted after the go byte -> the residual text and the remedy */
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_MIRROR_SPLIT, true, &cut, &remedy),
		     NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED);
	CHECK(remedy != NULL && strstr(remedy, "ntfsmac repair --sync-mirror") != NULL);
	CHECK(ntfsmac_notify_text(NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED, "Disk", remedy, buf, sizeof buf) > 0);
	CHECK(strstr(buf, "this Mac was interrupted while marking the volume") != NULL);
	/* failed before the go byte -> the generic mirror_split text */
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_MIRROR_SPLIT, true, &before, &remedy),
		     NTFSMAC_NOTIFY_MIRROR_SPLIT);
	CHECK(remedy == NULL);
	/* no entry */
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_MIRROR_SPLIT, false, &cut, &remedy),
		     NTFSMAC_NOTIFY_MIRROR_SPLIT);
	/* a clear that did not finish (marker set, state open) is interrupted too */
	before.marker = NTFSMAC_JOURNAL_MARKER_SET;
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_MIRROR_SPLIT, true, &before, &remedy),
		     NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED);
	before.marker = NTFSMAC_JOURNAL_MARKER_FAILED;

	/* corrupt (a torn copy): chkdsk only */
	pv.state = NTFSMAC_PROBE_STATE_CORRUPT;
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_NONE, true, &cut, &remedy),
		     NTFSMAC_NOTIFY_VOLMARK_INTERRUPTED);
	CHECK(remedy != NULL && strcmp(remedy, "Run Windows chkdsk.") == 0);
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_NONE, true, &before, &remedy),
		     NTFSMAC_NOTIFY_REFUSED);
	CHECK(remedy == NULL);

	/* another refusal with an interrupted entry stays the policy's refusal */
	pv.state = NTFSMAC_PROBE_STATE_HIBERNATED;
	CHECK_EQ_INT(ntfsmac_notify_refused_kind(&pv, NTFSMAC_POLICY_NOTE_NONE, true, &cut, &remedy),
		     NTFSMAC_NOTIFY_REFUSED);
}

int main(void)
{
	test_refused_kind();
#if defined(__APPLE__) && defined(NTFSMAC_TEST_SEAMS)
	test_helper_spawn();
	test_helper_ends();
	CHECK(g_kill_sent > 0);
#endif
	CHECK_EQ_INT(g_kill_refused, 0);
	test_banner_status();
	test_banner_probe();
	test_banner_app();
	test_banner_seq();
	test_banner_classify();
	test_banner_finding();
	test_banner_store();
	test_wording();
	test_safety();
	test_all_kinds();
#if defined(NTFSMAC_TEST_SEAMS)
	test_sink();
#endif
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
