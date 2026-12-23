/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-SPN-01..: tests of src/daemon/spawn.c (T-M4-01) with a stand-in program
 * (spawn_stub.c). They run without root: the "unprivileged" user is the
 * current user. The change of user itself needs root and is tested in
 * tests/integration/daemon/spawn_priv.sh (I-DMN-09).
 *
 * The stand-in checks inside the child what the module promises: only the
 * named descriptors are open, the child leads its own process group, signals
 * are at their defaults, the argument vector and environment are the fixed
 * ones. A failed check shows as a failed spawn call.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#define _POSIX_C_SOURCE 200809L
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#if defined(__APPLE__)
#include <libproc.h>
#endif

#include "check.h"
#include "kill_guard.h"
#include "proc_hook.h"
#include "wait_hook.h"
#include "unreaped.h"
#include "spawn_config.h"
#include "spawn_holder.h"
#include "ntfsmac/log.h"

static char g_dir[256];
static int g_polls_until_mount;
static int g_polls;
static bool g_mount_ro;
static int g_hook_calls;

static uint64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

static int count_open_fds(void)
{
	int fd, n = 0;

	for (fd = 3; fd < 256; fd++)
		if (fcntl(fd, F_GETFD) != -1)
			n++;
	return n;
}

static void link_as(const char *name)
{
	char path[300];

	snprintf(path, sizeof(path), "%s/%s", g_dir, name);
	(void)unlink(path);
	if (symlink(SPAWN_STUB_PATH, path) != 0) {
		perror("symlink");
		exit(2);
	}
}

static const char *path_of(const char *name)
{
	static char bufs[4][300];
	static int k;
	char *b = bufs[k++ & 3];

	snprintf(b, 300, "%s/%s", g_dir, name);
	return b;
}

/*
 * What the fake table shows at the mount point once the mount "appeared" (U-SPN-42, T-M7-31):
 * the worker's mount (one FUSE row of the test user with a new f_fsid at every look), a row that
 * is not FUSE, a FUSE row of another user, two FUSE rows of the test user, or one row that was
 * there before the spawn (the same f_fsid at every look).
 */
enum { ROWS_OWN, ROWS_NOT_FUSE, ROWS_OTHER_UID, ROWS_TWO, ROWS_STALE };
static int g_rows = ROWS_OWN;
static uint64_t g_last_id;

/* Fake mount table: the mount "appears" after g_polls_until_mount calls (the look before the start included). */
static ntfsmac_dmn_status fake_lookup(const char *mp, ntfsmac_mount_row *rows, size_t cap, size_t *n)
{
	size_t i;

	(void)mp;
	g_polls++;
	*n = 0;
	if (g_polls_until_mount < 0 || g_polls <= g_polls_until_mount)
		return NTFSMAC_DMN_OK;
	*n = g_rows == ROWS_TWO ? 2u : 1u;
	for (i = 0; i < *n && i < cap; i++) {
		rows[i].fuse = g_rows != ROWS_NOT_FUSE;
		rows[i].owner = g_rows == ROWS_OTHER_UID ? getuid() + 1 : getuid();
		rows[i].read_only = g_mount_ro;
		rows[i].id = g_rows == ROWS_STALE ? 4242u : 1000u + (uint64_t)g_polls * 4u + i;
	}
	g_last_id = rows[0].id;
	return NTFSMAC_DMN_OK;
}

static void drop_fskit_hook(ntfsmac_worker_argv *av)
{
	char *p = strstr(av->optstr, "backend=fskit");

	g_hook_calls++;
	if (p != NULL)
		memcpy(p, "backend=xxxxx", 13);
}

static int g_um_seen = -1; /* 1 if the vector had usermapping=, 0 if not */

static void um_hook(ntfsmac_worker_argv *av)
{
	g_um_seen = strstr(av->optstr, "usermapping=") != NULL;
}

/*
 * U-SPN-40 (T-M7-19): the steps of the end of a child that exited by itself, as the spawn module
 * reports them. At the group kill the leader must still be an unreaped zombie, so that its group
 * id cannot have been taken by another process.
 */
static char g_trace[16];
static unsigned g_ntrace;
static int g_zombie_at_kill = -1;

static void reap_trace(pid_t pid, char step)
{
	if (g_ntrace + 1 < sizeof g_trace)
		g_trace[g_ntrace++] = step;
	g_trace[g_ntrace] = '\0';
	if (step == 'k') {
		siginfo_t si;

		memset(&si, 0, sizeof si);
		g_zombie_at_kill = waitid(P_PID, (id_t)pid, &si, WEXITED | WNOHANG | WNOWAIT) == 0 &&
				   si.si_pid == pid && si.si_code != CLD_STOPPED; /* macOS: also a stopped child */
	}
}

static void trace_reset(void)
{
	g_ntrace = 0;
	g_trace[0] = '\0';
	g_zombie_at_kill = -1;
}

/* The lines of the log about refused arguments of the worker: their number and the last one. */
static unsigned g_nrefused;
static char g_refused[256];

static void refused_sink(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)level;
	(void)ctx;
	if (strstr(msg, "the arguments of the worker are refused") == NULL)
		return;
	g_nrefused++;
	snprintf(g_refused, sizeof g_refused, "%s", msg);
}

static ntfsmac_spawn_config base_config(void)
{
	ntfsmac_spawn_config c;

	ntfsmac_spawn_config_default(&c);
	c.sandbox_dir = NULL; /* these tests run stand-ins; sandbox tests: test_sandbox.c */
	c.unpriv_uid = getuid();
	c.unpriv_gid = getgid();
	c.mount_poll_ms = 10;
	c.volmark_write_wait_s = 1;
	c.mount_lookup = fake_lookup;
	c.look_ms = 20000; /* a look at a busy host is slow; the real limits are in U-SPN-51 and U-SPN-63 */
	return c;
}

static int open_device(int flags)
{
	char path[300];
	int fd;

	snprintf(path, sizeof(path), "%s/device.img", g_dir);
	fd = open(path, flags | O_CLOEXEC);
	if (fd < 0) {
		perror("open device");
		exit(2);
	}
	return fd;
}

static void make_device(void)
{
	static char path[300]; /* kill_guard.c keeps it: an orphan that holds the device is ours */
	int fd;

	snprintf(path, sizeof(path), "%s/device.img", g_dir);
	fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0600);
	if (fd < 0 || write(fd, "ABCDEFGH", 8) != 8) {
		perror("make device");
		exit(2);
	}
	close(fd);
	g_kill_guard_file = path;
}

/* pids reported by a worker stand-in on its stderr file */
static bool read_pids(const char *file, pid_t *a, pid_t *b)
{
	FILE *f = fopen(file, "r");
	char line[128];
	bool ok = false;

	if (f == NULL)
		return false;
	while (fgets(line, sizeof(line), f) != NULL) {
		int x, y;

		if (sscanf(line, "pids %d %d", &x, &y) == 2) {
			*a = (pid_t)x;
			*b = (pid_t)y;
			ok = true;
		}
	}
	fclose(f);
	return ok;
}

/* "<tag> a b [c]" reported by a stand-in on its stderr file; the number of pids found (0 if none). */
static int read_tagged(const char *file, const char *tag, pid_t *out, int want)
{
	FILE *f;
	char line[128], fmt[64];
	int n = 0, i;

	for (i = 0; i < 200; i++) { /* the stand-in reports a moment after the mount seems to be there */
		f = fopen(file, "r");
		if (f != NULL) {
			snprintf(fmt, sizeof(fmt), "%s %%d %%d %%d", tag);
			while (fgets(line, sizeof(line), f) != NULL) {
				int a = 0, b = 0, c = 0;
				int r = sscanf(line, fmt, &a, &b, &c);

				if (r >= want) {
					out[0] = (pid_t)a;
					out[1] = (pid_t)b;
					out[2] = (pid_t)c;
					n = r;
				}
			}
			fclose(f);
		}
		if (n >= want)
			return n;
		usleep(10000);
	}
	return 0;
}

static bool gone(pid_t p)
{
	int i;

	if (p <= 1)
		return false; /* no process id was read: the caller's CHECK reports it */
	for (i = 0; i < 200; i++) { /* up to 2 s: init reaps the orphan */
		if (test_kill(p, 0) != 0 && errno == ESRCH)
			return true;
		usleep(10000);
	}
	return false;
}

static int g_err_fd = -1;
static char g_err_path[300];

static void new_err_file(void)
{
	if (g_err_fd >= 0)
		close(g_err_fd);
	snprintf(g_err_path, sizeof(g_err_path), "%s/stderr.txt", g_dir);
	g_err_fd = open(g_err_path, O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
}

/* ---------------------------------------------------------------- */

static void test_probe(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_probe_verdict v;
	ntfsmac_probe_run run;
	uint64_t t0;
	int fd, before;

	link_as("probe-ok");
	link_as("probe-hang");
	link_as("probe-garbage");
	link_as("probe-exit3");
	link_as("probe-abort");
	link_as("probe-big");
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	fd = open_device(O_RDONLY);
	run.device_fd = fd;
	run.timeout_s = 5;
	before = count_open_fds();

	/* U-SPN-01: the verdict arrives parsed; the child saw exactly the descriptors it should. */
	c.probe_path = path_of("probe-ok");
	ntfsmac_spawn_config_set(&c);
	memset(&v, 0, sizeof(v));
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_CLEAN);
	CHECK(v.serial == UINT64_C(0x1A2B3C4D5E6F7788));
	CHECK_EQ_INT(v.total_sectors, 131071);

	/* U-SPN-40: a probe that exits normally ends as "peek, group kill, reap". */
	c.reap_trace = reap_trace;
	ntfsmac_spawn_config_set(&c);
	trace_reset();
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_CLEAN);
	CHECK(strcmp(g_trace, "pkr") == 0);
	CHECK_EQ_INT(g_zombie_at_kill, 1);
	c.reap_trace = NULL;

	/* U-SPN-02: a probe that hangs is killed at its deadline; the verdict is `unknown`. */
	c.probe_path = path_of("probe-hang");
	ntfsmac_spawn_config_set(&c);
	run.timeout_s = 1;
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 4000);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);
	run.timeout_s = 5;

	/* U-SPN-03: garbage, a non-zero exit, a crash and oversize output all give `unknown`. */
	{
		static const char *const modes[] = { "probe-garbage", "probe-exit3", "probe-abort",
						     "probe-big" };
		size_t i;

		for (i = 0; i < sizeof(modes) / sizeof(modes[0]); i++) {
			c.probe_path = path_of(modes[i]);
			ntfsmac_spawn_config_set(&c);
			v.state = NTFSMAC_PROBE_STATE_CLEAN;
			CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_IO);
			CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);
		}
	}

	/* U-SPN-04: a missing program is a failed start, reported at once. */
	c.probe_path = path_of("no-such-program");
	ntfsmac_spawn_config_set(&c);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_IO);
	CHECK(now_ms() - t0 < 2000);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);

	/* U-SPN-05: bad arguments. */
	c.probe_path = path_of("probe-ok");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_probe(NULL, &v), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, NULL), NTFSMAC_DMN_E_INVAL);
	run.device_fd = 2;
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);
	run.device_fd = fd;
	run.timeout_s = 0;
	CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_INVAL);
	run.timeout_s = 5;

	/* U-SPN-06: a user this process cannot become is refused (not testable as root). */
	if (geteuid() != 0) {
		c.unpriv_uid = geteuid() + 1;
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_probe(&run, &v), NTFSMAC_DMN_E_DENIED);
		CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);
	}

	/* U-SPN-07: no descriptor of ours is left behind by any of the above. */
	CHECK_EQ_INT(count_open_fds(), before);
	close(fd);
}

static void test_volmark(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_volmark_run run;
	uint64_t t0;
	int fd, code, before;

	link_as("volmark-set");
	link_as("volmark-clear");
	link_as("volmark-clearrepair");
	link_as("volmark-exit11");
	link_as("volmark-hang");
	link_as("volmark-hangafterw");
	link_as("volmark-slowwrite");
	fd = open_device(O_RDWR);
	run.device_fd = fd;
	run.serial = 0x12AB;
	run.total_sectors = 2048;
	run.timeout_s = 5;
	before = count_open_fds();

	/* U-SPN-10: `set` and `clear` pass the integers formatted as the tool expects. */
	c.volmark_path = path_of("volmark-set");
	ntfsmac_spawn_config_set(&c);
	code = 99;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);
	c.volmark_path = path_of("volmark-clear");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_CLEAR, &code), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);

	/* U-SPN-40: a volmark run that exits normally ends as "peek, group kill, reap". */
	c.reap_trace = reap_trace;
	ntfsmac_spawn_config_set(&c);
	trace_reset();
	code = 99;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_CLEAR, &code), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);
	CHECK(strcmp(g_trace, "pkr") == 0);
	CHECK_EQ_INT(g_zombie_at_kill, 1);
	c.reap_trace = NULL;
	ntfsmac_spawn_config_set(&c);

	/* U-SPN-10b (T-M4-14): the third command, `clear-repair`, and no other, gets that name. */
	c.volmark_path = path_of("volmark-clearrepair");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_CLEAR_REPAIR, &code),
		     NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_CLEAR, &code), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(code, 2);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, (ntfsmac_volmark_op)9, &code),
		     NTFSMAC_DMN_E_INVAL);

	/* U-SPN-11: an exit code is passed on. */
	c.volmark_path = path_of("volmark-exit11");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(code, 11);

	/* U-SPN-12: silence until the deadline is a kill with no write begun (-1). */
	c.volmark_path = path_of("volmark-hang");
	ntfsmac_spawn_config_set(&c);
	run.timeout_s = 1;
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -1);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 4000);

	/*
	 * U-SPN-13: once `w` is printed the first limit no longer applies: a stand-in that
	 * writes for 2 s with timeout_s 1 is not killed.
	 */
	c.volmark_path = path_of("volmark-slowwrite");
	c.volmark_write_wait_s = 10;
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);

	/* U-SPN-14: after `w` the further limit applies and the result says a write may be cut (-2). */
	c.volmark_path = path_of("volmark-hangafterw");
	c.volmark_write_wait_s = 1;
	ntfsmac_spawn_config_set(&c);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -2);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 4000);

	/* U-SPN-15: bad arguments; a failed start leaves the code at -3. */
	c.volmark_path = path_of("no-such-program");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(code, -3);
	run.total_sectors = 0;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_INVAL);
	run.total_sectors = 2048;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(NULL, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, NULL), NTFSMAC_DMN_E_INVAL);

	CHECK_EQ_INT(count_open_fds(), before);
	close(fd);
}

static ntfsmac_worker_run worker_run(int dev, int errw, bool ro, unsigned wait_s)
{
	ntfsmac_worker_run r;

	memset(&r, 0, sizeof(r));
	r.device_fd = dev;
	r.errfd_write = errw;
	r.mount_point = "/Volumes/TESTVOL";
	r.read_only = ro;
	r.console_uid = getuid();
	r.console_gid = getgid();
	r.mount_wait_s = wait_s;
	return r;
}

/*
 * U-SPN-33 (issue 1): the worker exits and leaves an orphan that exec'd another program
 * (/bin/sleep, not the worker binary) and kept the device descriptor. It is not a leftover by
 * the rules, so it is not killed, and the check reports it as still holding the device.
 * `mode` is the stand-in: worker-orphan-exec, or the one without a report (U-SPN-48).
 */
static void orphan_exec_case(const char *mode, int dev, ntfsmac_spawn_config *c, ntfsmac_child *child)
{
	ntfsmac_worker_run run;
	pid_t t[3] = { 0, 0, 0 };
	unsigned killed = 99;
	int status = 0, i;
	bool ro = true, exited = false;

	link_as(mode);
	new_err_file();
	c->child_stderr_fd = g_err_fd;
	c->worker_path = path_of(mode);
	ntfsmac_spawn_config_set(c);
	g_polls = 0;
	g_polls_until_mount = 0;
	run = worker_run(dev, -1, false, 5);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, child, &ro), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(read_tagged(g_err_path, "orphan", t, 2), 2);
	CHECK(t[1] > 1);
	for (i = 0; i < 300 && !exited; i++) {
		(void)ntfsmac_child_poll(child, &exited, &status);
		usleep(10000);
	}
	CHECK(exited);
	if (t[1] <= 1)
		return; /* reported above; there is no orphan to look at */
	usleep(100000); /* the orphan has exec'd by now */
	CHECK(test_kill(t[1], 0) == 0);
	CHECK_EQ_INT(ntfsmac_child_device_check(child, &killed), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(killed, 0);
	CHECK(test_kill(t[1], 0) == 0);
	(void)test_kill(t[1], SIGKILL);
	for (i = 0; i < 300 && !gone(t[1]); i++)
		usleep(10000);
	CHECK(gone(t[1]));
	CHECK_EQ_INT(ntfsmac_child_device_check(child, &killed), NTFSMAC_DMN_OK);
}

/*
 * U-SPN-48 (T-M7-75): U-SPN-33 with a stand-in that reports no process ids ends with normal
 * failures, each with its file and line, and sends no signal to the process group. The case runs in
 * a child in a session of its own, because a signal to process id 0 kills the whole group.
 */
static void test_no_report(void)
{
	char path[300], line[512];
	pid_t pid, w;
	int status = 0, n = 0;
	FILE *f;

	snprintf(path, sizeof(path), "%s/no-report.txt", g_dir);
	fflush(NULL);
	pid = fork();
	if (pid < 0) {
		perror("fork");
		exit(2);
	}
	if (pid == 0) {
		ntfsmac_spawn_config c = base_config();
		ntfsmac_child child;

		if (setsid() < 0 || freopen(path, "w", stderr) == NULL)
			_exit(3);
		/* No buffer: the case forks, and with ThreadSanitizer _exit() writes a copied buffer once more. */
		(void)setvbuf(stderr, NULL, _IONBF, 0);
		g_failures = 0;
		orphan_exec_case("worker-noreport", open_device(O_RDWR), &c, &child);
		fflush(stderr);
		_exit(g_failures != 0 ? 1 : 0); /* as main() ends */
	}
	do {
		w = waitpid(pid, &status, 0);
	} while (w < 0 && errno == EINTR);
	CHECK_EQ_INT(w, pid);
	CHECK(!WIFSIGNALED(status));
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 1);
	f = fopen(path, "r");
	CHECK(f != NULL);
	if (f == NULL)
		return;
	while (fgets(line, sizeof(line), f) != NULL) {
		const char *at = strstr(line, "test_spawn.c:");

		if (strncmp(line, "FAIL ", 5) != 0)
			continue; /* a log line of the spawn module */
		CHECK(at != NULL && atoi(at + 13) > 0);
		n++;
	}
	fclose(f);
	CHECK_EQ_INT(n, 2); /* the report was not read, and the process id is not valid */
}

static void test_worker(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	pid_t p1 = 0, p2 = 0;
	uint64_t t0;
	int dev, ep[2], before, status = 0, i;
	bool ro = true, exited;
	char buf[16];

	link_as("worker-ok");
	link_as("worker-exit0");
	link_as("worker-exit21");
	link_as("worker-exit7");
	link_as("worker-hang");
	link_as("worker-stop");
	link_as("worker-nofskit");
	link_as("worker-tree");
	link_as("worker-orphan");
	dev = open_device(O_RDWR);
	if (pipe(ep) != 0)
		exit(2);
	fcntl(ep[0], F_SETFD, FD_CLOEXEC);
	fcntl(ep[1], F_SETFD, FD_CLOEXEC);
	before = count_open_fds();

	/* U-SPN-20: a rw worker with a session channel; the mount appears after 3 polls. */
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-ok");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = 3;
	g_mount_ro = false;
	run = worker_run(dev, ep[1], false, 5);
	ro = true;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	CHECK(!ro);
	CHECK(child.pid > 1);
	if (child.pid > 1) {
		/* The worker leads its own group and wrote its record on the channel. */
		CHECK_EQ_INT(getpgid(child.pid), child.pid);
		memset(buf, 0, sizeof(buf));
		CHECK_EQ_INT(read(ep[0], buf, 5), 5);
		CHECK(memcmp(buf, "S rw\n", 5) == 0);
		exited = true;
		CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
		CHECK(!exited);
		/* U-SPN-21: kill the group; the poll then reports the signal and clears the handle. */
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
		exited = false;
		for (i = 0; i < 200 && !exited; i++) {
			CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
			usleep(10000);
		}
		CHECK(exited);
		CHECK_EQ_INT(status, 128 + SIGKILL);
		CHECK_EQ_INT(child.pid, -1);
		CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_E_STATE);
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
	}
	/* The grandchild in the worker's group died with it. */
	if (read_pids(g_err_path, &p1, &p2))
		CHECK(gone(p2));
	else
		CHECK(0 && "no pids reported");

	/* U-SPN-30 (audit M1): a descendant that left the group, with a child of its own that left the
	 * session, is killed with the worker by ntfsmac_child_kill_group(), while the worker is alive. */
	{
		pid_t t[3] = { 0, 0, 0 };
		bool all_exist;

		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-tree");
		ntfsmac_spawn_config_set(&c);
		g_polls = 0;
		g_polls_until_mount = 0;
		run = worker_run(dev, -1, false, 5);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(read_tagged(g_err_path, "tree", t, 3), 3);
		all_exist = t[1] > 1 && t[2] > 1 && test_kill(t[1], 0) == 0 && test_kill(t[2], 0) == 0;
		CHECK(all_exist);
		CHECK(all_exist && getpgid(t[1]) == t[1] && getpgid(t[1]) != getpgid(t[0])); /* it left the group */
		CHECK(all_exist && getsid(t[2]) == t[2]);                                   /* and this one the session */
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
		exited = false;
		for (i = 0; i < 300 && !exited; i++) {
			(void)ntfsmac_child_poll(&child, &exited, &status);
			usleep(10000);
		}
		CHECK(exited);
		CHECK(gone(t[1]));
		CHECK(gone(t[2]));
	}

	/* U-SPN-31 (audit M1): the worker exits by itself and leaves a descendant that left the group and
	 * has no parent. The tree cannot find it, but it holds the device descriptor it inherited, so
	 * the poll that reports the exit kills it. */
	{
		pid_t t[3] = { 0, 0, 0 };
		unsigned killed = 99;

		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-orphan");
		ntfsmac_spawn_config_set(&c);
		g_polls = 0;
		g_polls_until_mount = 0;
		run = worker_run(dev, -1, false, 5);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(read_tagged(g_err_path, "orphan", t, 2), 2);
		CHECK(t[1] > 1 && test_kill(t[1], 0) == 0);
		exited = false;
		for (i = 0; i < 300 && !exited; i++) {
			(void)ntfsmac_child_poll(&child, &exited, &status);
			usleep(10000);
		}
		CHECK(exited);
		CHECK(gone(t[1]));
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(killed, 0);
	}

	/* U-SPN-33: see orphan_exec_case(). */
	orphan_exec_case("worker-orphan-exec", dev, &c, &child);

	/* U-SPN-32 (issue 1, audit M4 F-02): the device check looks at no process of another user and
	 * leaves a process that does not hold the device. A holder of the device that is the user's
	 * but is neither the worker nor running the worker binary (this test process's own child: it
	 * only inherited the descriptor) is not killed; it still holds the device, so the check is
	 * not OK (BUSY, fail closed). The decision itself is tested in test_holder (U-HLD-*). */
	{
		int hp[2];
		pid_t holder, bystander;
		unsigned killed = 0;
		ntfsmac_child other = child;

		if (pipe(hp) != 0)
			exit(2);
		holder = fork();
		if (holder < 0) {
			perror("fork");
			exit(2);
		}
		if (holder == 0) { /* holds `dev` (inherited) and is in a group of its own */
			(void)setpgid(0, 0);
			close(hp[0]);
			for (;;)
				sleep(60);
		}
		bystander = fork();
		if (bystander < 0) {
			perror("fork");
			(void)test_kill(holder, SIGKILL); /* do not leave it behind */
			exit(2);
		}
		if (bystander == 0) { /* does not hold it: it closes the descriptor first */
			close(dev);
			for (;;)
				sleep(60);
		}
		close(hp[0]);
		close(hp[1]);
		usleep(100000);
		CHECK(child.dev_known);
		other.owner = getuid() + 1; /* nothing of this user holds the device: nothing is looked at */
		CHECK_EQ_INT(ntfsmac_child_device_check(&other, &killed), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(killed, 0);
		CHECK(test_kill(holder, 0) == 0);
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_E_BUSY);
		/* the test process holds `dev` too, but the check never touches its own process */
		CHECK_EQ_INT(killed, 0);
		CHECK(test_kill(holder, 0) == 0);
		(void)test_kill(holder, SIGKILL);
		CHECK_EQ_INT(waitpid(holder, &status, 0), holder);
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
		CHECK(test_kill(bystander, 0) == 0);
		(void)test_kill(bystander, SIGKILL);
		(void)waitpid(bystander, &status, 0);
		other.dev_known = false;
		CHECK_EQ_INT(ntfsmac_child_device_check(&other, NULL), NTFSMAC_DMN_E_STATE);
		CHECK_EQ_INT(ntfsmac_child_device_check(NULL, NULL), NTFSMAC_DMN_E_INVAL);
	}

	/* U-SPN-22: the mode of the mount is reported as the table shows it. */
	g_polls = 0;
	g_polls_until_mount = 0;
	g_mount_ro = true;
	run = worker_run(dev, -1, true, 5); /* no channel: no NTFSMAC_ERRFD at all */
	ro = false;
	{
		int rdev = open_device(O_RDONLY);

		run.device_fd = rdev;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
		CHECK(ro);
		(void)ntfsmac_child_kill_group(&child);
		for (i = 0; i < 200; i++) {
			exited = false;
			(void)ntfsmac_child_poll(&child, &exited, &status);
			if (exited)
				break;
			usleep(10000);
		}
		close(rdev);
	}

	/* U-SPN-23: a worker that exits before the mount fails fast, not at the deadline. */
	g_polls = 0;
	g_polls_until_mount = -1;
	c.worker_path = path_of("worker-exit0");
	ntfsmac_spawn_config_set(&c);
	run = worker_run(dev, ep[1], false, 20);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK(now_ms() - t0 < 5000);
	CHECK_EQ_INT(child.pid, -1);

	/*
	 * U-SPN-23b: the status of the chain is kept, and only exit 21 before the mount asks for the
	 * one retry (attach_run itself is in main.c and has no unit seam: it applies this decision,
	 * the one of U-SPN-49 and facts of its own, see src/daemon/main.c worker_retry_ok).
	 */
	{
		char how[64];

		c.worker_path = path_of("worker-exit21");
		ntfsmac_spawn_config_set(&c);
		g_polls = 0;
		g_polls_until_mount = -1;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(child.exit_kind, NTFSMAC_CHILD_EXIT_CODE);
		CHECK_EQ_INT(child.exit_code, NTFSMAC_WORKER_EXIT_FUSE_REFUSED);
		CHECK(ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_TIMEOUT, &child));
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_DENIED, &child));
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_OK, &child));
		ntfsmac_child_exit_text(&child, how, sizeof(how));
		CHECK(strcmp(how, "exited with status 21") == 0);

		/* A second refusal gives the same answer: the caller's own bound stops at one retry. */
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));

		c.worker_path = path_of("worker-exit7");
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(child.exit_code, 7);
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));

		c.worker_path = path_of("worker-exit0");
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(child.exit_code, 0);
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));

		/* A timeout never retries, and leaves no status. */
		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-hang");
		ntfsmac_spawn_config_set(&c);
		run = worker_run(dev, ep[1], false, 1);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
		CHECK_EQ_INT(child.exit_kind, NTFSMAC_CHILD_EXIT_UNKNOWN);
		CHECK(!ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_TIMEOUT, &child));
		ntfsmac_child_exit_text(&child, how, sizeof(how));
		CHECK(strcmp(how, "ended with an unknown status") == 0);
		c.child_stderr_fd = -1;
		run = worker_run(dev, ep[1], false, 20);
	}

	/* U-SPN-24 (I-DMN-26 c, unit form): a worker that ignores SIGTERM and never mounts is
	 * killed with its whole group at the deadline. */
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-hang");
	ntfsmac_spawn_config_set(&c);
	run = worker_run(dev, ep[1], false, 1);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 6000);
	CHECK_EQ_INT(child.pid, -1);
	if (read_pids(g_err_path, &p1, &p2)) {
		CHECK(gone(p1));
		CHECK(gone(p2));
	} else {
		CHECK(0 && "no pids reported");
	}

	/* U-SPN-25 (I-DMN-26 b, unit form): a worker stopped with SIGSTOP is killed too. */
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-stop");
	ntfsmac_spawn_config_set(&c);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(now_ms() - t0 < 6000);
	CHECK_EQ_INT(child.pid, -1);
	if (read_pids(g_err_path, &p1, &p2)) {
		CHECK(gone(p1));
		CHECK(gone(p2));
	} else {
		CHECK(0 && "no pids reported");
	}

	/* U-SPN-26 (I-DMN-26 c, hook form): the test seam can change the vector after the check. */
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-nofskit");
	c.after_check_hook = drop_fskit_hook;
	ntfsmac_spawn_config_set(&c);
	g_hook_calls = 0;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(g_hook_calls, 1);
	{
		char line[64] = "";
		FILE *f = fopen(g_err_path, "r");

		if (f != NULL) {
			if (fgets(line, sizeof(line), f) == NULL)
				line[0] = '\0';
			fclose(f);
		}
		CHECK(strcmp(line, "fskit=0\n") == 0);
	}
	c.after_check_hook = NULL;
	ntfsmac_spawn_config_set(&c);

	/* U-SPN-27: refusals before any start. */
	c.worker_path = path_of("worker-ok");
	ntfsmac_spawn_config_set(&c);
	run = worker_run(dev, ep[1], true, 1); /* ro decision, O_RDWR descriptor: rule 7 */
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_DENIED);
	run = worker_run(dev, ep[1], false, 1);
	run.mount_point = "/tmp/TESTVOL"; /* not under /Volumes */
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_INVAL);
	run.mount_point = "/Volumes/a/b"; /* a leaf with a slash: the builder refuses */
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_DENIED);
	run = worker_run(dev, dev, false, 1); /* channel and device must differ */
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_INVAL);
	run = worker_run(2, ep[1], false, 1);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_INVAL);
	run = worker_run(dev, ep[1], false, 0);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_spawn_worker(NULL, &child, &ro), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, NULL, &ro), NTFSMAC_DMN_E_INVAL);
	if (geteuid() != 0) {
		run = worker_run(dev, ep[1], false, 1);
		run.console_uid = geteuid() + 1; /* a user we cannot become: no fault of the arguments */
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	}
	/*
	 * U-SPN-41 (T-M7-21): `child.ran` says whether a program of the start chain ran, which decides
	 * whether a session whose worker failed may be ended the clean way (no process existed) or must
	 * keep its entry and marker. The pre-start check sees the same refusals without starting.
	 */
	{
		const char *sbd = c.sandbox_dir;

		g_polls = 0;
		g_polls_until_mount = -1;
		/* a refused vector: nothing ran */
		run = worker_run(dev, ep[1], true, 1); /* ro decision, O_RDWR descriptor */
		child.ran = true;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_DENIED);
		CHECK(!child.ran);
		/*
		 * The check before the session holds the probe descriptor, which is read-only also for an
		 * rw decision: it checks the text of the vector, not the access mode (the spawn does).
		 */
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_OK);
		{
			int rdonly = open_device(O_RDONLY);

			CHECK(rdonly >= 0);
			run = worker_run(rdonly, ep[1], false, 1); /* rw decision, O_RDONLY descriptor */
			CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_OK);
			/* a leaf the builder takes and the text rules refuse (rule 2: no leading '-') */
			run.mount_point = "/Volumes/-x";
			CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_DENIED);
			run.mount_point = "/Volumes/TESTVOL";
			run.console_uid = getuid() == 0 ? 0 : getuid() + 1; /* privileges the daemon lacks */
			if (getuid() != 0)
				CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_IO);
			if (rdonly >= 0)
				close(rdonly);
		}
		/* a worker program that does not exist: the exec fails, E_IO, nothing ran */
		c.worker_path = path_of("worker-absent");
		ntfsmac_spawn_config_set(&c);
		run = worker_run(dev, ep[1], false, 1);
		child.ran = true;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(!child.ran);
		CHECK_EQ_INT(child.pid, -1);
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_IO);
		/* a sandbox directory without the worker profile: refused before any start */
		c.worker_path = path_of("worker-ok");
		c.sandbox_dir = g_dir;
		ntfsmac_spawn_config_set(&c);
		child.ran = true;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(!child.ran);
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_IO);
		c.sandbox_dir = sbd;
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_OK);
		/* a worker that exits before the mount: it ran */
		c.worker_path = path_of("worker-exit7");
		ntfsmac_spawn_config_set(&c);
		child.ran = false;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(child.ran);
		/* the mount wait runs out: it ran */
		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-hang");
		ntfsmac_spawn_config_set(&c);
		child.ran = false;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
		CHECK(child.ran);
		c.child_stderr_fd = -1;
		c.worker_path = path_of("worker-ok");
		ntfsmac_spawn_config_set(&c);
	}
	/*
	 * U-UMP-20: `usermapping=` asked for, but the file is not one the daemon accepts (here: there is
	 * none): the worker is started as without the option (issue 2, ADR-012); it is not a refusal.
	 */
	{
		struct stat sb;

		if (lstat(NTFSMAC_USERMAPPING_PATH, &sb) != 0) {
			c.usermapping = true;
			c.worker_path = path_of("worker-ok");
			c.after_check_hook = um_hook;
			ntfsmac_spawn_config_set(&c);
			g_um_seen = -1;
			g_polls = 0;
			g_polls_until_mount = 1;
			g_mount_ro = false;
			run = worker_run(dev, ep[1], false, 5);
			CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
			CHECK_EQ_INT(g_um_seen, 0);
			if (child.pid > 1) {
				exited = false;
				CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
				for (i = 0; i < 200 && !exited; i++) {
					(void)ntfsmac_child_poll(&child, &exited, &status);
					usleep(10000);
				}
				CHECK(exited);
			}
			c.usermapping = false;
			c.after_check_hook = NULL;
			ntfsmac_spawn_config_set(&c);
		}
	}

	/*
	 * U-SPN-42 (T-M7-31; U-SPN-41 is T-M7-21's): the mount wait takes only the worker's own mount.
	 * A row at the mount point that is not FUSE, a FUSE row of another user, two FUSE rows of the
	 * worker's user, or a row whose f_fsid was there before the spawn: not OK (BUSY) and no process
	 * of the worker is left. One new FUSE row of the worker's user is OK, as in U-SPN-20, and gives
	 * the row's f_fsid. With the session channel to read (`ew`), the mount counts only after the
	 * worker's S record: a worker that never writes it runs into the deadline and is killed.
	 */
	{
		static const int bad[] = { ROWS_NOT_FUSE, ROWS_OTHER_UID, ROWS_TWO, ROWS_STALE };
		ntfsmac_errwatch ew;
		int crd = -1, cwr = -1;
		size_t k;

		c.worker_path = path_of("worker-ok");
		for (k = 0; k < sizeof bad / sizeof bad[0]; k++) {
			new_err_file();
			c.child_stderr_fd = g_err_fd;
			ntfsmac_spawn_config_set(&c);
			g_rows = bad[k];
			g_polls = 0;
			/* the stale row is there at the look before the start; the others appear after
			 * about 300 ms, when the stand-in has reported its pids */
			g_polls_until_mount = bad[k] == ROWS_STALE ? 0 : 30;
			run = worker_run(dev, ep[1], false, 5);
			p1 = p2 = 0;
			CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_BUSY);
			CHECK_EQ_INT(child.pid, -1);
			CHECK(!child.mount_known);
			CHECK(child.ran);
			if (bad[k] == ROWS_STALE) {
				/* refused at the first look after the start; the stand-in may not have run yet */
			} else if (read_pids(g_err_path, &p1, &p2)) {
				CHECK(gone(p1));
				CHECK(gone(p2));
			} else {
				CHECK(0 && "U-SPN-42: no pids reported");
			}
		}
		/* the worker's own mount: OK, and its f_fsid is what the daemon records */
		g_rows = ROWS_OWN;
		g_polls = 0;
		g_polls_until_mount = 1;
		g_mount_ro = false;
		run = worker_run(dev, ep[1], false, 5);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
		CHECK(child.mount_known);
		CHECK(child.mount_id == g_last_id);
		if (child.pid > 1) {
			exited = false;
			CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
			for (i = 0; i < 200 && !exited; i++) {
				(void)ntfsmac_child_poll(&child, &exited, &status);
				usleep(10000);
			}
			CHECK(exited);
		}

		/* the confirmation by the S record, on a channel of its own */
		CHECK_EQ_INT(ntfsmac_errwatch_pipe_open(&crd, &cwr), NTFSMAC_DMN_OK);
		ntfsmac_errwatch_init(&ew);
		run = worker_run(dev, cwr, false, 5);
		run.ew = &ew;
		run.errfd_read = crd;
		g_polls = 0;
		g_polls_until_mount = 1;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
		CHECK((ew.flags & NTFSMAC_EW_SAW_S_RW) != 0u);
		if (child.pid > 1) {
			exited = false;
			CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
			for (i = 0; i < 200 && !exited; i++) {
				(void)ntfsmac_child_poll(&child, &exited, &status);
				usleep(10000);
			}
			CHECK(exited);
		}
		close(crd);
		close(cwr);
		/* no S record: the mount is there, the worker never confirms it, the deadline ends it */
		link_as("worker-nos");
		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-nos");
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_errwatch_pipe_open(&crd, &cwr), NTFSMAC_DMN_OK);
		ntfsmac_errwatch_init(&ew);
		run = worker_run(dev, cwr, false, 1);
		run.ew = &ew;
		run.errfd_read = crd;
		g_polls = 0;
		g_polls_until_mount = 1;
		p1 = p2 = 0;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
		CHECK_EQ_INT(child.pid, -1);
		CHECK((ew.flags & (NTFSMAC_EW_SAW_S_RW | NTFSMAC_EW_SAW_S_RO)) == 0u);
		if (read_pids(g_err_path, &p1, &p2)) {
			CHECK(gone(p1));
			CHECK(gone(p2));
		} else {
			CHECK(0 && "U-SPN-42: no pids reported by worker-nos");
		}
		/* the confirmation needs the channel's write end too */
		run = worker_run(dev, -1, false, 1);
		run.ew = &ew;
		run.errfd_read = crd;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_INVAL);
		close(crd);
		close(cwr);
		c.child_stderr_fd = -1;
		c.worker_path = path_of("worker-ok");
		ntfsmac_spawn_config_set(&c);
	}

	/* U-SPN-28: handle checks never touch pid 0, 1 or a negative number. */
	child.pid = 0;
	CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
	child.pid = 1;
	CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
	child.pid = -1;
	CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
	CHECK_EQ_INT(ntfsmac_child_kill_group(NULL), NTFSMAC_DMN_E_INVAL);
	CHECK_EQ_INT(ntfsmac_child_poll(NULL, &exited, &status), NTFSMAC_DMN_E_INVAL);

	/* U-SPN-29: no descriptor of ours is left behind (the stderr file is
	 * replaced by new_err_file(), so the count stays the same). */
	CHECK_EQ_INT(count_open_fds(), before);
	close(ep[0]);
	close(ep[1]);
	close(dev);
}

/* The log lines of the spawn module about holders of the device (U-SPN-49, 50) and looks without an answer (63). */
static char g_log[64][256];
static unsigned g_nlog;

static void log_keep(ntfsmac_log_level level, const char *msg, void *ctx)
{
	(void)level;
	(void)ctx;
	if ((strncmp(msg, "device holder", 13) == 0 || strstr(msg, "not proven free: the look at") != NULL) && g_nlog < sizeof g_log / sizeof g_log[0])
		snprintf(g_log[g_nlog++], sizeof g_log[0], "%s", msg);
}

/* The number of these lines that begin with `text` and name the process `pid`. */
static int log_count(const char *text, pid_t pid)
{
	char who[32];
	unsigned i;
	int n = 0;

	snprintf(who, sizeof(who), "pid %d,", (int)pid);
	for (i = 0; i < g_nlog; i++)
		if (strncmp(g_log[i], text, strlen(text)) == 0 && strstr(g_log[i], who) != NULL)
			n++;
	return n;
}

/* A child of the test that holds the device and runs `prog`, which it has started when this returns. */
static pid_t start_holder(int dev, const char *prog)
{
	int p[2];
	char b;
	pid_t pid;

	if (pipe(p) != 0)
		exit(2);
	fcntl(p[1], F_SETFD, FD_CLOEXEC);
	pid = fork();
	if (pid < 0) {
		perror("fork");
		exit(2);
	}
	if (pid == 0) {
		if (dup(dev) >= 0) /* `dev` itself is closed by the exec */
			execl(prog, prog, (char *)NULL);
		_exit(1);
	}
	close(p[1]);
	while (read(p[0], &b, 1) < 0 && errno == EINTR) /* end of file: the exec closed it */
		;
	close(p[0]);
	return pid;
}

/* Wait for the end of a child of the test: up to 2 s, then it is killed and the answer is false. */
static bool ended(pid_t pid, int *status)
{
	int i;

	for (i = 0; i < 200; i++) {
		if (waitpid(pid, status, WNOHANG) == pid)
			return true;
		usleep(10000);
	}
	(void)test_kill(pid, SIGKILL);
	(void)waitpid(pid, status, 0);
	return false;
}

/*
 * U-SPN-49 (T-M7-79): no second start of the worker after a leftover was killed. The worker ends
 * with 21 and leaves a process of its own program in another session, with the device open. The
 * look at the end of the worker kills it, so the later device check finds nothing: the number in
 * the handle must say 1 and the answer must be "no". The same answer when only the later check
 * finds a leftover; "yes" when there was none. Each killed leftover has one log line.
 */
static void test_retry_guard(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	pid_t t[3] = { 0, 0, 0 }, late;
	unsigned killed = 99;
	int dev, status = 0;
	bool ro = true;

	link_as("worker-exit21");
	link_as("worker-leave21");
	link_as("holder");
	dev = open_device(O_RDWR);
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	g_nlog = 0;
	ntfsmac_log_set_sink(log_keep, NULL);

	c.worker_path = path_of("worker-leave21");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK(ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child)); /* the exit status asks for it */
	CHECK_EQ_INT(read_tagged(g_err_path, "orphan", t, 2), 2);
	CHECK(gone(t[1]));
	CHECK_EQ_INT(child.leftovers_killed, 1);
	CHECK(!ntfsmac_spawn_retry_device_ok(&child));
	CHECK_EQ_INT(log_count("device holder killed", t[1]), 1);
	/* the device is free and this check kills nobody; the answer stays */
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(killed, 0);
	CHECK(!ntfsmac_spawn_retry_device_ok(&child));
	CHECK_EQ_INT(g_nlog, 1);

	/* the next start of a worker begins with 0; no leftover: yes */
	c.worker_path = path_of("worker-exit21");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK(ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));
	CHECK_EQ_INT(child.leftovers_killed, 0);
	CHECK(ntfsmac_spawn_retry_device_ok(&child));

	/* a leftover that only the later check finds */
	late = start_holder(dev, path_of("holder"));
	CHECK(!ntfsmac_spawn_retry_device_ok(&child));
	CHECK(ended(late, &status));
	CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
	CHECK_EQ_INT(log_count("device holder killed", late), 1);
	CHECK_EQ_INT(g_nlog, 2);

	CHECK(!ntfsmac_spawn_retry_device_ok(NULL));
	ntfsmac_log_set_sink(NULL, NULL);
	close(dev);
}

/*
 * What a hook of proc_hook.h tells the test and a reader. In memory that all of them have: a look runs in a
 * child of the test (T-M7-149), which has none of its descriptors above 2 either.
 */
static struct shared {
	volatile unsigned looks;
	volatile unsigned in_daemon; /* questions that the daemon itself asked, not a child */
	volatile bool reader_waits, reader_go, reader_gone;
} *g_sh;
static pid_t g_test_pid;

static bool shared_wait(volatile bool *flag)
{
	uint64_t end = now_ms() + 10000u;

	while (!*flag && now_ms() < end)
		(void)poll(NULL, 0, 1);
	return *flag;
}

/*
 * The looks of the device sweep, counted by the first question about the descriptors of g_watch,
 * which holds the device: one for each look. Each look then takes SLOW_LOOK_MS at least, as on a
 * Mac with many processes. At the second look a reader that waits is let go and has closed the
 * device before the look goes on.
 */
#define SLOW_LOOK_MS 100u
#define LOOK_ROOM_MS (NTFSMAC_HOLDER_GAP_MS + NTFSMAC_DEVICE_LOOK_MS + NTFSMAC_DEVICE_LOOK_END_MS)
static pid_t g_watch = -1;

static int count_looks(proc_ask what, pid_t pid)
{
	if (what != PROC_ASK_FDS_SIZE || pid != g_watch)
		return 0;
	g_sh->looks++;
	(void)poll(NULL, 0, (int)SLOW_LOOK_MS);
	if (g_sh->reader_waits && g_sh->looks == 2) {
		g_sh->reader_go = true;
		(void)shared_wait(&g_sh->reader_gone);
	}
	return 0;
}

/*
 * U-SPN-50 (T-M7-79): another program holds the device after the worker ended. The look at the end
 * of the worker is one look, so it does not wait; the check before "detached" looks until its
 * written limit is over. Both are shown by the number of looks, not by the time they took: a look
 * takes SLOW_LOOK_MS at least, so only so many fit into the limit on any Mac, and a slower one
 * has fewer. The holder gets one log line for each worker, however often it is seen. A reader that
 * ends within the limit is no holder: the check says OK.
 */
static void test_device_wait(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child, next;
	pid_t t[3] = { 0, 0, 0 }, reader;
	uint64_t t0, waited;
	unsigned killed = 99, looked;
	int dev, status = 0, i;
	bool ro = true, exited = false;

	link_as("worker-orphan-exec");
	link_as("worker-exit21");
	dev = open_device(O_RDWR);
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-orphan-exec");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = 0;
	run = worker_run(dev, -1, false, 5);
	g_nlog = 0;
	ntfsmac_log_set_sink(log_keep, NULL);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(read_tagged(g_err_path, "orphan", t, 2), 2);
	g_watch = t[1];
	g_sh->looks = 0;
	g_proc_hook = count_looks;
	for (i = 0; i < 300 && !exited; i++) {
		usleep(10000);
		(void)ntfsmac_child_poll(&child, &exited, &status);
	}
	CHECK(exited);
	CHECK_EQ_INT(g_sh->looks, 1);
	g_sh->looks = 0;
	looked = child.looked_ms;
	CHECK(looked >= SLOW_LOOK_MS);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_E_BUSY);
	waited = now_ms() - t0;
	fprintf(stderr, "U-SPN-50: the check took %llu ms, %u looks\n", (unsigned long long)waited, g_sh->looks);
	/* it began a look for as long as one fits into the limit, less what the look at the end had taken */
	CHECK(waited + looked + LOOK_ROOM_MS >= NTFSMAC_DEVICE_CHECK_WAIT_MS);
	CHECK(g_sh->looks >= 2);
	/* the last look begins within the limit; one more for the rounding of the clock */
	CHECK(g_sh->looks <= NTFSMAC_DEVICE_CHECK_WAIT_MS / SLOW_LOOK_MS + 2u);
	g_proc_hook = NULL;
	CHECK_EQ_INT(killed, 0);
	CHECK_EQ_INT(child.leftovers_killed, 0);
	CHECK(!ntfsmac_spawn_retry_device_ok(&child)); /* held, though nothing was killed */
	CHECK(test_kill(t[1], 0) == 0);
	CHECK_EQ_INT(log_count("device holder not killed", t[1]), 1);
	CHECK_EQ_INT(g_nlog, 1);

	/* another worker: the same holder is logged for it again */
	c.worker_path = path_of("worker-exit21");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = -1;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &next, &ro), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(log_count("device holder not killed", t[1]), 2);
	(void)test_kill(t[1], SIGKILL);
	CHECK(gone(t[1]));
	/* it was seen, it is known to be another program, and it is gone: no reason against the retry */
	CHECK(ntfsmac_spawn_retry_device_ok(&next));

	/* a reader that ends between the first look and the second */
	g_sh->reader_go = g_sh->reader_gone = false;
	reader = fork();
	if (reader < 0) {
		perror("fork");
		exit(2);
	}
	if (reader == 0) {
		bool go = shared_wait(&g_sh->reader_go);

		close(dev);
		g_sh->reader_gone = true;
		_exit(go ? 0 : 1);
	}
	g_sh->reader_waits = true;
	g_watch = reader;
	g_sh->looks = 0;
	g_proc_hook = count_looks;
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
	g_proc_hook = NULL;
	CHECK_EQ_INT(g_sh->looks, 2);
	CHECK_EQ_INT(killed, 0);
	CHECK_EQ_INT(log_count("device holder not killed", reader), 1);
	g_sh->reader_waits = false;
	g_sh->reader_go = true; /* if there was no second look */
	CHECK(ended(reader, &status));
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	ntfsmac_log_set_sink(NULL, NULL);
	close(dev);
}

/* Let one kind of question fail with g_fail_errno: for the process g_fail_pid, or 0 for every one. */
static proc_ask g_fail_what;
static pid_t g_fail_pid;
static int g_fail_errno;
static int g_fail_times; /* how often, or -1 for always */

static int fail_question(proc_ask what, pid_t pid)
{
	if (what != g_fail_what || g_fail_times == 0 || (g_fail_pid != 0 && pid != 0 && pid != g_fail_pid))
		return 0;
	if (g_fail_times > 0)
		g_fail_times--;
	return g_fail_errno;
}

static void fail_next(proc_ask what, pid_t pid, int err, int times)
{
	g_fail_what = what;
	g_fail_pid = pid;
	g_fail_errno = err;
	g_fail_times = times;
	g_proc_hook = fail_question;
}

/*
 * U-SPN-53 (T-M7-79): a question about processes that fails is no "nobody holds the device". libproc
 * then gives 0 and sets errno, as for an empty list. A leftover of the worker runs and holds the
 * device; the look cannot see it, so the answer is IO: no retry, and not "detached" (the busy state
 * of the volume is set). A process that is gone, and a descriptor whose own file system refuses
 * the question, are answers: the last lines of the table.
 */
static void test_failed_question(void)
{
	static const struct {
		const char *name;
		proc_ask what;
		int err;
		ntfsmac_dmn_status want;
	} t[] = {
		{ "list of processes, first call", PROC_ASK_PIDS_SIZE, ENOMEM, NTFSMAC_DMN_E_IO },
		{ "descriptors of the leftover, first call", PROC_ASK_FDS_SIZE, ENOMEM, NTFSMAC_DMN_E_IO },
#if defined(__APPLE__)
		{ "list of processes, second call", PROC_ASK_PIDS, ENOMEM, NTFSMAC_DMN_E_IO },
		{ "descriptors, second call", PROC_ASK_FDS, ENOMEM, NTFSMAC_DMN_E_IO },
		{ "descriptors, not permitted", PROC_ASK_FDS_SIZE, EPERM, NTFSMAC_DMN_E_IO },
		{ "one descriptor", PROC_ASK_FD, ENOMEM, NTFSMAC_DMN_E_IO },
		{ "gone at the first call", PROC_ASK_FDS_SIZE, ESRCH, NTFSMAC_DMN_OK },
		{ "gone at the second call", PROC_ASK_FDS, ESRCH, NTFSMAC_DMN_OK },
		{ "a file that may not be looked at", PROC_ASK_FD, EPERM, NTFSMAC_DMN_OK },
#else
		{ "gone", PROC_ASK_FDS_SIZE, ENOENT, NTFSMAC_DMN_OK },
#endif
	};
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), status = 0;
	bool ro = true;
	size_t i;

	link_as("worker-exit21");
	link_as("holder");
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		const bool ok = t[i].want == NTFSMAC_DMN_OK;
		const int before = g_failures;
		ntfsmac_dmn_status st;
		unsigned killed = 99;
		bool busy = false;
		pid_t late;

		c.worker_path = path_of("worker-exit21"); /* here: path_of() keeps only the last few */
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		late = start_holder(dev, path_of("holder"));
		fail_next(t[i].what, late, t[i].err, -1);
		CHECK(ntfsmac_spawn_retry_device_ok(&child) == ok);
		st = ntfsmac_child_device_check(&child, &killed);
		g_proc_hook = NULL;
		CHECK_EQ_INT(st, t[i].want);
		CHECK_EQ_INT(killed, 0);
		ntfsmac_devbusy_note(&busy, st, false);
		CHECK(busy == !ok);
		CHECK(test_kill(late, 0) == 0);
		/* the next check can ask: it finds the leftover; the retry stays refused */
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(killed, 1);
		CHECK(ended(late, &status));
		CHECK(ntfsmac_spawn_retry_device_ok(&child) == ok);
		if (g_failures != before)
			fprintf(stderr, "U-SPN-53: in the case \"%s\"\n", t[i].name);
	}
	close(dev);
}

/* How a look fails to answer: at its first question about the descriptors of g_watch. */
typedef enum mute {
	MUTE_HANGS,  /* the call does not return, as for a file of a volume whose unmount macOS has not ended */
	MUTE_CRASHES,
	MUTE_SHORT   /* the child ends as if all was well, but has not said everything */
} mute;
static mute g_mute;

static int mute_look(proc_ask what, pid_t pid)
{
	if (what != PROC_ASK_FDS_SIZE || pid != g_watch)
		return 0;
	g_sh->looks++;
	if (getpid() == g_test_pid) { /* no child: a call that does not return would hold the daemon */
		g_sh->in_daemon++;
		return 0;
	}
	(void)alarm(60); /* if nobody kills it */
	while (g_mute == MUTE_HANGS)
		(void)pause();
	if (g_mute == MUTE_CRASHES)
		(void)raise(SIGKILL);
	_exit(0);
}

/*
 * U-SPN-63 (T-M7-149): a look at the device that gives no answer. The daemon does not wait in it, the device
 * is not free (E_TIMEOUT: the volume stays busy), nothing gets a signal, no worker is started again, and
 * the next look, which answers, finds the leftover. The same for the one look at the end of a worker.
 */
static void test_mute_look(void)
{
	static const struct {
		const char *name;
		mute how;
	} t[] = {
		{ "the look hangs", MUTE_HANGS },
		{ "the look crashes", MUTE_CRASHES },
		{ "the look ends without its whole answer", MUTE_SHORT },
	};
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), status = 0;
	bool ro = true;
	size_t i;

	link_as("worker-exit21");
	link_as("holder");
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		const int before = g_failures;
		unsigned killed = 99, sent;
		bool busy = false;
		pid_t late;
		uint64_t t0;

		c.worker_path = path_of("worker-exit21");
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(ntfsmac_spawn_retry_device_ok(&child));
		late = start_holder(dev, path_of("holder"));
		g_watch = late;
		g_mute = t[i].how;
		c.look_ms = 0; /* the real limits, which only a look that hangs reaches */
		ntfsmac_spawn_config_set(&c);
		g_nlog = 0;
		ntfsmac_log_set_sink(log_keep, NULL);
		g_sh->looks = g_sh->in_daemon = 0;
		sent = g_kill_sent;
		g_proc_hook = mute_look;
		t0 = now_ms();
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_E_TIMEOUT);
		CHECK(now_ms() - t0 < 30000); /* the limit is 2 s; the rest is for a busy host */
		ntfsmac_log_set_sink(NULL, NULL);
		/* one line, with the process that the question was about */
		CHECK_EQ_INT(g_nlog, 1);
		CHECK_EQ_INT(log_count("the device is not proven free: the look at the open files", late), 1);
		CHECK_EQ_INT(killed, 0);
		CHECK_EQ_INT(g_sh->looks, 1); /* no second look that would wait too */
		CHECK_EQ_INT(g_sh->in_daemon, 0);
		CHECK_EQ_INT(g_kill_sent - sent, t[i].how == MUTE_HANGS ? 1 : 0); /* its own child */
		CHECK_EQ_INT(child.look_pid, 0); /* that child is reaped */
		CHECK(!ntfsmac_spawn_retry_device_ok(&child));
		g_proc_hook = NULL;
		ntfsmac_devbusy_note(&busy, NTFSMAC_DMN_E_TIMEOUT, false);
		CHECK(busy);
		CHECK(test_kill(late, 0) == 0);

		c.look_ms = 20000;
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(killed, 1);
		CHECK(ended(late, &status));
		CHECK(WIFSIGNALED(status) && WTERMSIG(status) == SIGKILL);
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK); /* nobody any more */
		CHECK_EQ_INT(killed, 0);

		/* the look at the end of a worker */
		late = start_holder(dev, path_of("holder"));
		g_watch = late;
		c.look_ms = 0;
		ntfsmac_spawn_config_set(&c);
		g_proc_hook = mute_look;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		g_proc_hook = NULL;
		CHECK_EQ_INT(g_sh->in_daemon, 0);
		CHECK_EQ_INT(child.leftovers_killed, 0);
		CHECK(child.look_unknown);
		CHECK(test_kill(late, SIGKILL) == 0);
		CHECK(ended(late, &status));
		c.look_ms = 20000;
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
		CHECK(!ntfsmac_spawn_retry_device_ok(&child));
		if (g_failures != before)
			fprintf(stderr, "U-SPN-63: in the case \"%s\"\n", t[i].name);
	}
	g_watch = -1;
	close(dev);
}

#if defined(__APPLE__)
/*
 * The holder g_watch ends when the look has written down all about it and goes on with the next process, which
 * there is: the system lists the newest one first.
 */
static int ends_meanwhile(proc_ask what, pid_t pid)
{
	static bool seen; /* in the child of the look */
	struct proc_bsdinfo b;
	int i;

	if (what == PROC_ASK_EXE && pid == g_watch)
		seen = true;
	if (!seen || what != PROC_ASK_FDS_SIZE || g_sh->reader_go)
		return 0;
	g_sh->reader_go = true;
	(void)shared_wait(&g_sh->reader_gone);
	for (i = 0; i < 5000 && proc_pidinfo(g_watch, PROC_PIDTBSDINFO, 0, &b, (int)sizeof b) == (int)sizeof b; i++)
		(void)poll(NULL, 0, 1);
	return 0;
}

/*
 * U-SPN-65 (T-M7-149): the child of a look only reports; the daemon sends the signal, later. A leftover that has
 * ended meanwhile gets none: its pid can be a stranger's by then, and the start time says that it is not the same
 * process. It had the device open, so no worker is started again. The holder runs this program, which the case
 * gives out as the worker's.
 */
static void test_holder_ends_meanwhile(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), status = 0;
	unsigned killed = 99, sent;
	char self[PROC_PIDPATHINFO_MAXSIZE];
	bool ro = true;
	pid_t reader;

	link_as("worker-exit21");
	c.worker_path = path_of("worker-exit21");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK(proc_pidpath(getpid(), self, sizeof self) > 0);
	c.worker_path = self;
	ntfsmac_spawn_config_set(&c);

	g_sh->reader_go = g_sh->reader_gone = false;
	reader = fork();
	if (reader < 0) {
		perror("fork");
		exit(2);
	}
	if (reader == 0) {
		(void)shared_wait(&g_sh->reader_go);
		g_sh->reader_gone = true;
		_exit(0);
	}
	g_watch = reader;
	g_proc_hook = ends_meanwhile;
	sent = g_kill_sent;
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
	g_proc_hook = NULL;
	CHECK(g_sh->reader_gone); /* the look did see it */
	CHECK_EQ_INT(g_kill_sent, sent);
	CHECK_EQ_INT(killed, 0);
	CHECK(child.look_unknown);
	g_sh->reader_go = true;
	CHECK(ended(reader, &status));
	CHECK(WIFEXITED(status) && WEXITSTATUS(status) == 0);
	g_watch = -1;
	close(dev);
}
#endif

/*
 * U-SPN-54 (T-M7-79): the look at the end of the worker cannot tell whether a leftover holds the
 * device, and the leftover then ends by itself. The later check finds the device free, which is
 * true, but the leftover had it open and may have written: no retry. The next worker starts anew.
 */
static void test_first_look_unknown(void)
{
	static const struct {
		const char *name;
		proc_ask what;
		int err;
	} t[] = {
		{ "the list of processes failed", PROC_ASK_PIDS_SIZE, ENOMEM },
		{ "the descriptors could not be read", PROC_ASK_FDS_SIZE, ENOMEM },
#if defined(__APPLE__)
		{ "the program of the holder could not be read", PROC_ASK_EXE, ESRCH },
#endif
	};
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR);
	bool ro = true;
	size_t i;

	link_as("worker-exit21");
	link_as("worker-leave21");
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	for (i = 0; i < sizeof t / sizeof t[0]; i++) {
		const int before = g_failures;
		pid_t p[3] = { 0, 0, 0 };
		unsigned killed = 99;

		new_err_file();
		c.child_stderr_fd = g_err_fd;
		c.worker_path = path_of("worker-leave21");
		ntfsmac_spawn_config_set(&c);
		fail_next(t[i].what, 0, t[i].err, -1);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		g_proc_hook = NULL;
		CHECK(ntfsmac_spawn_retry_wanted(NTFSMAC_DMN_E_IO, &child));
		CHECK_EQ_INT(read_tagged(g_err_path, "orphan", p, 2), 2);
		CHECK_EQ_INT(child.leftovers_killed, 0);
		CHECK(p[1] > 1 && test_kill(p[1], 0) == 0);
		(void)test_kill(p[1], SIGKILL); /* its own end, for the daemon */
		CHECK(gone(p[1]));
		CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
		CHECK_EQ_INT(killed, 0);
		CHECK(!ntfsmac_spawn_retry_device_ok(&child));

		c.child_stderr_fd = -1;
		c.worker_path = path_of("worker-exit21");
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
		CHECK(ntfsmac_spawn_retry_device_ok(&child));
		if (g_failures != before)
			fprintf(stderr, "U-SPN-54: in the case \"%s\"\n", t[i].name);
	}
	close(dev);
}

/*
 * U-SPN-55 (T-M7-79): a list of children that fails is no "no children": the walk of the process
 * tree asks again. Else the kill of a live worker stops at the worker's own group, and a
 * descendant that left it runs on.
 */
static void test_failed_children(void)
{
#if defined(__APPLE__)
	const proc_ask kids = PROC_ASK_KIDS;
#else
	const proc_ask kids = PROC_ASK_PIDS_SIZE; /* the walk reads the list of all processes */
#endif
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	pid_t t[3] = { 0, 0, 0 };
	int dev = open_device(O_RDWR), status = 0, i;
	bool ro = true, exited = false;

	link_as("worker-tree");
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-tree");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = 0;
	run = worker_run(dev, -1, false, 5);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(read_tagged(g_err_path, "tree", t, 3), 3);
	fail_next(kids, 0, ENOMEM, 1);
	CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
	g_proc_hook = NULL;
	/* before the poll: its look at the device would find them too */
	CHECK(gone(t[1]));
	CHECK(gone(t[2]));
	for (i = 0; i < 300 && !exited; i++) {
		(void)ntfsmac_child_poll(&child, &exited, &status);
		usleep(10000);
	}
	CHECK(exited);
	close(dev);
}

/*
 * U-SPN-43 (T-M7-33; the volmark part is T-M7-30's): a child that got SIGKILL and was not reaped in
 * time is not dropped. The reap seam answers "not reaped" and reaps nothing, so the killed child
 * stays an unreaped zombie, as a child held in the kernel would. A worker that never mounts is
 * killed at its deadline and the handle keeps its pid (E_TIMEOUT); ntfsmac_child_abandon() hands
 * it to the list of unreaped children, which reaps it. A volmark that is not reaped is E_BUSY with
 * code -4 and is in that list too. At the end the test process has no child left.
 */
static pid_t g_unreaped_pid = -1;

static ntfsmac_reap reap_never(pid_t pid, unsigned ms, int *status)
{
	(void)status;
	(void)ms;
	g_unreaped_pid = pid;
	return NTFSMAC_REAP_RUNNING;
}

/* ntfsmac_mw_reap_pending() until the list is empty (at most 5 s); then `pid` is no child of ours. */
static bool reaped_from_list(pid_t pid)
{
	uint64_t end = now_ms() + 5000u;

	while (ntfsmac_mw_reap_pending() != 0 && now_ms() < end)
		usleep(10000);
	errno = 0;
	return waitpid(pid, NULL, WNOHANG) == -1 && errno == ECHILD;
}

/*
 * U-SPN-64 (T-M7-149): the child of a look is held in the kernel, so SIGKILL does not end it. It goes to the
 * list of unreaped children, the handle knows its pid, and while it is there a check answers E_TIMEOUT without
 * a new look. Once it is reaped the check looks again.
 */
static void test_stuck_look(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), status = 0, i;
	unsigned killed = 99;
	bool ro = true;
	pid_t late, stuck;

	link_as("worker-exit21");
	link_as("holder");
	c.worker_path = path_of("worker-exit21");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 5);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	late = start_holder(dev, path_of("holder"));
	g_watch = late;
	g_mute = MUTE_HANGS;
	g_sh->looks = g_sh->in_daemon = 0;
	g_proc_hook = mute_look;
	ntfsmac_test_reap_set(reap_never);
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_E_TIMEOUT);
	ntfsmac_test_reap_set(NULL);
	stuck = child.look_pid;
	CHECK_EQ_INT(g_sh->in_daemon, 0);
	CHECK(stuck > 1);
	if (stuck > 1) {
		g_wait_away = stuck; /* the list cannot reap it either */
		g_sh->looks = 0;
		for (i = 0; i < 3; i++) {
			CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_E_TIMEOUT);
			CHECK_EQ_INT(killed, 0);
			CHECK_EQ_INT(child.look_pid, stuck);
			CHECK(!ntfsmac_spawn_retry_device_ok(&child));
		}
		CHECK_EQ_INT(g_sh->looks, 0);
		CHECK(ntfsmac_mw_pending_has(stuck));
		g_wait_away = 0;
		CHECK(reaped_from_list(stuck));
	}
	g_proc_hook = NULL;
	CHECK_EQ_INT(ntfsmac_child_device_check(&child, &killed), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(killed, 1);
	CHECK_EQ_INT(child.look_pid, 0);
	CHECK(ended(late, &status));
	g_watch = -1;
	close(dev);
}

static void test_unreaped(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_volmark_run vrun;
	ntfsmac_child child;
	int dev, ep[2], code = 0;
	bool ro = true;
	pid_t pid;

	link_as("worker-hang");
	link_as("volmark-hang");
	dev = open_device(O_RDWR);
	if (pipe(ep) != 0)
		exit(2);
	fcntl(ep[0], F_SETFD, FD_CLOEXEC);
	fcntl(ep[1], F_SETFD, FD_CLOEXEC);

	/* the worker: killed at the deadline, not reaped, handed over, reaped from the list */
	c.worker_path = path_of("worker-hang");
	ntfsmac_test_reap_set(reap_never);
	ntfsmac_spawn_config_set(&c);
	g_unreaped_pid = -1;
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, ep[1], false, 1);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
	pid = child.pid;
	CHECK(pid > 1 && pid == g_unreaped_pid);
	if (pid > 1) {
		CHECK(ntfsmac_child_abandon(&child));
		CHECK_EQ_INT(child.pid, -1);
		CHECK(child.dev_known); /* the device check still has the worker's device */
		CHECK(ntfsmac_mw_pending_has(pid));
		CHECK(reaped_from_list(pid));
		CHECK(!ntfsmac_mw_pending_has(pid));
	}
	CHECK(!ntfsmac_child_abandon(&child)); /* pid -1: nothing is handed over */
	CHECK_EQ_INT(child.pid, -1);
	CHECK(!ntfsmac_mw_pending_has(-1));
	CHECK(!ntfsmac_child_abandon(NULL));

	/* volmark: killed at its deadline, not reaped: E_BUSY, -4, and in the list */
	c.volmark_path = path_of("volmark-hang");
	ntfsmac_spawn_config_set(&c);
	memset(&vrun, 0, sizeof vrun);
	vrun.device_fd = dev;
	vrun.serial = 0x12AB;
	vrun.total_sectors = 2048;
	vrun.timeout_s = 1;
	g_unreaped_pid = -1;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&vrun, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(code, -4);
	pid = g_unreaped_pid;
	CHECK(pid > 1 && ntfsmac_mw_pending_has(pid));
	if (pid > 1)
		CHECK(reaped_from_list(pid));

	/* no child of the test process is left, zombie or not */
	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);

	ntfsmac_test_reap_set(NULL);
	ntfsmac_spawn_config_set(&c);
	close(ep[0]);
	close(ep[1]);
	close(dev);
}

/*
 * U-SPN-61 (T-M7-96): the status of a child is lost (SIGCHLD is ignored, so the system reaps each child itself).
 * A worker that ends before its mount: E_IO at once, no signal to its pid, which can be another process by now
 * (kill_guard.c would refuse it). A volmark that is killed at its deadline: E_TIMEOUT with -1, as for one that was
 * reaped. A worker that ends later: the poll says E_IO. None of them is on the list of unreaped children.
 */
static void test_lost_status(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_volmark_run vrun;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), code = 0, status = 0, i;
	unsigned refused = g_kill_refused;
	bool ro = true, exited = false;
	ntfsmac_dmn_status st = NTFSMAC_DMN_OK;

	link_as("worker-exit7");
	link_as("worker-ok");
	link_as("volmark-hang");
	(void)ntfsmac_mw_take_handed_over();
	signal(SIGCHLD, SIG_IGN);

	c.worker_path = path_of("worker-exit7");
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 3);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK_EQ_INT(child.pid, -1);
	CHECK_EQ_INT(child.exit_kind, NTFSMAC_CHILD_EXIT_UNKNOWN);

	c.volmark_path = path_of("volmark-hang");
	c.worker_path = path_of("worker-ok");
	ntfsmac_spawn_config_set(&c);
	memset(&vrun, 0, sizeof vrun);
	vrun.device_fd = dev;
	vrun.serial = 0x12AB;
	vrun.total_sectors = 2048;
	vrun.timeout_s = 1;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&vrun, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -1);

	g_polls = 0;
	g_polls_until_mount = 0;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	if (child.pid > 1) {
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
		for (i = 0; i < 500 && st == NTFSMAC_DMN_OK && !exited; i++) {
			st = ntfsmac_child_poll(&child, &exited, &status);
			usleep(10000);
		}
		CHECK_EQ_INT(st, NTFSMAC_DMN_E_IO);
		CHECK(!exited);
	}

	signal(SIGCHLD, SIG_DFL);
	CHECK_EQ_INT(ntfsmac_mw_take_handed_over(), 0);
	CHECK_EQ_INT(g_kill_refused, refused);
	close(dev);
}

/* The worker of `child` can be waited for again: it is killed, if that is not done yet, and its end is seen. */
static void end_worker(ntfsmac_child *child)
{
	bool exited = false;
	int status = 0, i;

	g_wait_away = 0;
	(void)ntfsmac_child_kill_group(child);
	for (i = 0; i < 500 && !exited; i++) {
		CHECK_EQ_INT(ntfsmac_child_poll(child, &exited, &status), NTFSMAC_DMN_OK);
		usleep(10000);
	}
	CHECK(exited);
	CHECK_EQ_INT(status, 128 + SIGKILL);
	CHECK_EQ_INT(child->pid, -1);
}

/*
 * U-SPN-62 (T-M7-96): the worker lives, but the wait calls answer ECHILD, as on macOS while a debugger is attached
 * to it (wait_hook.h). It has not ended: the poll says so and sends no signal, the wait for the mount goes on until
 * the mount or the deadline, and on the list of unreaped children it stays. A kill that the daemon wants goes to
 * it only as the process that was started: with another start time its pid is a stranger's and gets nothing.
 */
static void test_debugged_worker(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	int dev = open_device(O_RDWR), status = 0, i;
	unsigned sent;
	bool ro = true, exited = true;
	uint64_t born, t0;
	pid_t pid;

	link_as("worker-ok");
	link_as("worker-hang");
	c.worker_path = path_of("worker-ok");
	ntfsmac_spawn_config_set(&c);
	run = worker_run(dev, -1, false, 5);

	/* the mount comes while the debugger is attached */
	g_wait_away = -1;
	g_polls = 0;
	g_polls_until_mount = 3;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	pid = child.pid;
	CHECK(pid > 1);
	if (pid > 1) {
		sent = g_kill_sent;
		for (i = 0; i < 5; i++) {
			exited = true;
			CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
			CHECK(!exited);
		}
		CHECK_EQ_INT(child.pid, pid);
		born = child.born;
		child.born = born + 1u;
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
		child.born = 0; /* not known */
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_E_STATE);
		CHECK_EQ_INT(g_kill_sent, sent);
		child.born = born;
#if defined(__APPLE__)
		CHECK(born != 0);
		CHECK_EQ_INT(ntfsmac_child_kill_group(&child), NTFSMAC_DMN_OK);
		CHECK(g_kill_sent > sent);
		/* killed, but nobody has reaped it: still not an end */
		CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
		CHECK(!exited);
#endif
		CHECK(ntfsmac_mw_track_unreaped(pid));
		CHECK_EQ_INT(ntfsmac_mw_reap_pending(), 1);
		CHECK(ntfsmac_mw_pending_has(pid));
		g_wait_away = 0;
		(void)ntfsmac_child_kill_group(&child);
		CHECK(reaped_from_list(pid));
	}

	/* no mount: not "ended" at once, but the deadline */
	c.worker_path = path_of("worker-hang");
	ntfsmac_spawn_config_set(&c);
	ntfsmac_test_reap_set(reap_never);
	g_wait_away = -1;
	g_polls = 0;
	g_polls_until_mount = -1;
	run = worker_run(dev, -1, false, 1);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(now_ms() - t0 >= 900);
	CHECK(child.pid > 1);
	ntfsmac_test_reap_set(NULL);
	if (child.pid > 1)
		end_worker(&child);
	g_wait_away = 0;
	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	close(dev);
}

/*
 * U-SPN-44 (M7-F05, T-M7-65): a child killed during its start. The seam holds the forked child
 * 1.5 s before its exec and the daemon waits only 200 ms for the exec status, so the start times
 * out. A volmark whose start timed out may have run, but got no go byte (M7-F08), so it wrote
 * nothing: E_TIMEOUT with -1 when it was reaped, and
 * E_BUSY with -4 and its pid in the list of unreaped children when the reap seam answers "not
 * reaped"; never -3 ("nothing ran"). A probe killed after its start (at its deadline) and not
 * reaped is in that list too. A worker whose start timed out and was not reaped is in the list,
 * its handle has no pid and says `start_unreaped` (the caller counts the device busy); reaped, the
 * flag is false. At the end the test process has no child left.
 */
static void test_start_timeout(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_volmark_run vrun;
	ntfsmac_probe_run prun;
	ntfsmac_probe_verdict v;
	int dev, code = 0;
	pid_t pid;

	link_as("volmark-set");
	link_as("probe-hang");
	dev = open_device(O_RDWR);
	memset(&vrun, 0, sizeof vrun);
	vrun.device_fd = dev;
	vrun.serial = 0x12AB;
	vrun.total_sectors = 2048;
	vrun.timeout_s = 5;

	/* the start times out, the child is reaped: ran but had no go byte (-1), not "not run" (-3) */
	c.volmark_path = path_of("volmark-set");
	c.exec_wait_ms = 200;
	c.exec_hold_ms = 1500;
	ntfsmac_spawn_config_set(&c);
	code = 0;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&vrun, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -1);
	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);

	/* the same, not reaped: E_BUSY, -4, and the pid is in the list */
	ntfsmac_test_reap_set(reap_never);
	ntfsmac_spawn_config_set(&c);
	g_unreaped_pid = -1;
	code = 0;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&vrun, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_BUSY);
	CHECK_EQ_INT(code, -4);
	pid = g_unreaped_pid;
	CHECK(pid > 1 && ntfsmac_mw_pending_has(pid));
	if (pid > 1)
		CHECK(reaped_from_list(pid));

	/* a probe killed at its deadline and not reaped: E_TIMEOUT, and the pid is in the list */
	c.exec_wait_ms = 0;
	c.exec_hold_ms = 0;
	c.probe_path = path_of("probe-hang");
	ntfsmac_spawn_config_set(&c);
	prun.device_fd = dev;
	prun.timeout_s = 1;
	g_unreaped_pid = -1;
	CHECK_EQ_INT(ntfsmac_spawn_probe(&prun, &v), NTFSMAC_DMN_E_TIMEOUT);
	pid = g_unreaped_pid;
	CHECK(pid > 1 && ntfsmac_mw_pending_has(pid));
	if (pid > 1)
		CHECK(reaped_from_list(pid));

	/* a worker whose start timed out, not reaped: in the list, start_unreaped, no pid */
	{
		ntfsmac_worker_run wrun;
		ntfsmac_child child;
		bool ro = true;
		int ep[2];

		link_as("worker-ok");
		if (pipe(ep) != 0)
			exit(2);
		fcntl(ep[0], F_SETFD, FD_CLOEXEC);
		fcntl(ep[1], F_SETFD, FD_CLOEXEC);
		c.worker_path = path_of("worker-ok");
		c.exec_wait_ms = 200;
		c.exec_hold_ms = 1500;
		ntfsmac_spawn_config_set(&c);
		g_polls = 0;
		g_polls_until_mount = -1;
		wrun = worker_run(dev, ep[1], false, 1);
		g_unreaped_pid = -1;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&wrun, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
		CHECK(child.ran);
		CHECK(child.start_unreaped);
		CHECK_EQ_INT(child.pid, -1);
		pid = g_unreaped_pid;
		CHECK(pid > 1 && ntfsmac_mw_pending_has(pid));
		CHECK_EQ_INT(child.start_unreaped_pid, pid); /* M7-D02: the daemon follows it */
		if (pid > 1)
			CHECK(reaped_from_list(pid));

		/* reaped: not flagged */
		ntfsmac_test_reap_set(NULL);
		ntfsmac_spawn_config_set(&c);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&wrun, &child, &ro), NTFSMAC_DMN_E_TIMEOUT);
		CHECK(!child.start_unreaped);
		CHECK_EQ_INT(child.start_unreaped_pid, -1);
		CHECK_EQ_INT(child.pid, -1);
		c.exec_wait_ms = 0;
		c.exec_hold_ms = 0;
		close(ep[0]);
		close(ep[1]);
	}

	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	ntfsmac_test_reap_set(NULL);
	ntfsmac_spawn_config_set(&c);
	close(dev);
}

/*
 * U-SPN-60 (T-M7-100): a refusal before the start of the worker. A refused vector gives E_DENIED and one log
 * line with the name of the rule, without the mount point (it has the volume's label in it); a refused sandbox
 * profile and missing rights give E_IO, in the check before the session and at the start.
 */
static void test_refused_worker(void)
{
	static const struct {
		const char *mount_point;
		bool read_only;
		const char *want; /* the end of the log line */
	} rows[] = {
		{ "/Volumes/-SECRET", false, "rule leaf" },
		{ "/Volumes/SECRET", true, "rule fd_mode" }, /* the descriptor is O_RDWR: only the start looks at it */
		{ "/Volumes/SECRET/b", false, "option builder, status 5" },
	};
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	char profile[320];
	int dev = open_device(O_RDWR), fd;
	bool ro;
	size_t i;

	CHECK_EQ_INT(NTFSMAC_OPTIONS_ERR_LEAF, 5);
	link_as("worker-ok");
	c.worker_path = path_of("worker-ok");
	ntfsmac_spawn_config_set(&c);
	ntfsmac_log_set_sink(refused_sink, NULL);
	for (i = 0; i < sizeof rows / sizeof rows[0]; i++) {
		size_t len = strlen(rows[i].want);

		run = worker_run(dev, -1, rows[i].read_only, 1);
		run.mount_point = rows[i].mount_point;
		g_nrefused = 0;
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_DENIED);
		CHECK(!child.ran);
		CHECK_EQ_INT(g_nrefused, 1);
		CHECK(strlen(g_refused) >= len && strcmp(g_refused + strlen(g_refused) - len, rows[i].want) == 0);
		CHECK(strstr(g_refused, "SECRET") == NULL);
		if (rows[i].read_only)
			continue;
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_DENIED);
		CHECK_EQ_INT(g_nrefused, 2);
	}

	/* a profile that others can write */
	snprintf(profile, sizeof profile, "%s/worker.sb", g_dir);
	fd = open(profile, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	CHECK(fd >= 0 && write(fd, "(version 1)", 11) == 11);
	if (fd >= 0)
		close(fd);
	c.sandbox_dir = g_dir;
	c.sandbox_owner = getuid();
	ntfsmac_spawn_config_set(&c);
	run = worker_run(dev, -1, false, 1);
	g_nrefused = 0;
	CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_OK); /* the control: only the mode is wrong below */
	CHECK_EQ_INT(chmod(profile, 0666), 0);
	CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_IO);
	child.ran = true;
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	CHECK(!child.ran);
	if (getuid() != 0) {
		c.sandbox_dir = NULL;
		ntfsmac_spawn_config_set(&c);
		run.console_uid = getuid() + 1; /* a user we cannot become */
		CHECK_EQ_INT(ntfsmac_spawn_worker_check(&run), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_E_IO);
	}
	CHECK_EQ_INT(g_nrefused, 0); /* no word of the arguments */
	(void)unlink(profile);
	ntfsmac_log_set_sink(NULL, NULL);
	close(dev);
}

/*
 * U-SPN-45 (M7-F08, T-M7-68): the go handshake. The stand-in `volmark-markfile` prints `w`, waits
 * for the go byte and creates a file 50 ms later in place of its write. With the read-loop seam
 * the daemon reads nothing until the first limit (1 s) has run out, so `w` waits unread in the
 * pipe: the result is E_TIMEOUT with -1, the file is never created and no child is left. Without
 * the seam the go byte comes at once: exit 0 and the file exists. Before M7-F08 volmark wrote right
 * after `w`, so in the first case the file was there while the daemon reported -1. Last, stand-ins
 * that print `w` and end without reading the byte: its write fails (EPIPE), so it counts as not sent.
 */
static void test_go_handshake(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_volmark_run run;
	char wrote[320];
	struct stat sb;
	int dev, code, before;

	link_as("volmark-markfile");
	snprintf(wrote, sizeof(wrote), "%s.wrote", path_of("volmark-markfile"));
	dev = open_device(O_RDWR);
	memset(&run, 0, sizeof run);
	run.device_fd = dev;
	run.serial = 0x12AB;
	run.total_sectors = 2048;
	before = count_open_fds();

	/* the first limit runs out with `w` unread: no go byte, nothing written, -1 */
	(void)unlink(wrote);
	c.volmark_path = path_of("volmark-markfile");
	c.volmark_read_hold_ms = 1500;
	ntfsmac_spawn_config_set(&c);
	run.timeout_s = 1;
	code = 0;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -1);
	(void)poll(NULL, 0, 300); /* longer than the stand-in's 50 ms */
	CHECK(stat(wrote, &sb) != 0 && errno == ENOENT);
	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);

	/* the same for sync-mirror, which shares the handshake */
	code = 0;
	c.volmark_path = path_of("volmark-markfile");
	ntfsmac_spawn_config_set(&c);
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SYNC_MIRROR, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -1);
	(void)poll(NULL, 0, 300);
	CHECK(stat(wrote, &sb) != 0 && errno == ENOENT);

	/* `w` read in time: the go byte is sent, the write happens, exit 0 */
	c.volmark_read_hold_ms = 0;
	ntfsmac_spawn_config_set(&c);
	run.timeout_s = 5;
	code = 99;
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_OK);
	CHECK_EQ_INT(code, 0);
	CHECK(stat(wrote, &sb) == 0);
	(void)unlink(wrote);

	/* `w`, then gone before the daemon answers (300 ms late): `g` cannot be delivered */
	{
		uint64_t t0 = now_ms();

		link_as("volmark-wexit");
		link_as("volmark-wdie");
		c.volmark_read_hold_ms = 300;
		c.volmark_path = path_of("volmark-wexit");
		ntfsmac_spawn_config_set(&c);
		code = 99;
		CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(code, 3);
		c.volmark_path = path_of("volmark-wdie");
		ntfsmac_spawn_config_set(&c);
		code = 99;
		CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_IO);
		CHECK_EQ_INT(code, -1); /* 143 would say that the byte was sent */
		CHECK(now_ms() - t0 < 4000);
		c.volmark_read_hold_ms = 0;
	}

	/* no descriptor of ours (the go pipe included) is left behind */
	CHECK_EQ_INT(count_open_fds(), before);
	errno = 0;
	CHECK(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
	ntfsmac_spawn_config_set(&c);
	close(dev);
}

/*
 * U-SPN-47 (M7-F08, T-M7-68): a volmark that dies by a signal. Before the go byte it wrote nothing:
 * -1, not 128 + n, which is only for a death after the byte (a write may be cut).
 */
static void test_volmark_signal(void)
{
	static const struct {
		const char *mode;
		int code;
	} cases[] = { { "volmark-diebeforew", -1 }, { "volmark-dieaftergo", 128 + SIGTERM } };
	static const ntfsmac_volmark_op ops[] = { NTFSMAC_VOLMARK_SET, NTFSMAC_VOLMARK_SYNC_MIRROR };
	ntfsmac_spawn_config c = base_config();
	ntfsmac_volmark_run run;
	size_t i, k;
	int code;

	memset(&run, 0, sizeof run);
	run.device_fd = open_device(O_RDWR);
	run.serial = 0x12AB;
	run.total_sectors = 2048;
	run.timeout_s = 5;
	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		link_as(cases[i].mode);
		c.volmark_path = path_of(cases[i].mode);
		ntfsmac_spawn_config_set(&c);
		for (k = 0; k < sizeof ops / sizeof ops[0]; k++) {
			code = 99;
			CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, ops[k], &code), NTFSMAC_DMN_E_IO);
			CHECK_EQ_INT(code, cases[i].code);
		}
	}
	close(run.device_fd);
}

/*
 * U-SPN-56 (T-M7-76): a volmark that exits with a code that is not its own (a stand-in, or
 * sandbox-exec when it did not start the tool). Without the go byte nothing was written: -1. After it
 * the code is passed on, and a code of volmark for "nothing written" becomes -2: the byte was sent.
 */
static void test_volmark_foreign_exit(void)
{
	static const struct {
		const char *mode;
		int code;
	} cases[] = { { "volmark-exit1", -1 }, { "volmark-exit1aftergo", 1 }, { "volmark-exit13aftergo", -2 } };
	static const ntfsmac_volmark_op ops[] = { NTFSMAC_VOLMARK_CLEAR_REPAIR, NTFSMAC_VOLMARK_SYNC_MIRROR };
	ntfsmac_spawn_config c = base_config();
	ntfsmac_volmark_run run;
	size_t i, k;
	int code;

	memset(&run, 0, sizeof run);
	run.device_fd = open_device(O_RDWR);
	run.serial = 0x12AB;
	run.total_sectors = 2048;
	run.timeout_s = 5;
	for (i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		link_as(cases[i].mode);
		c.volmark_path = path_of(cases[i].mode);
		ntfsmac_spawn_config_set(&c);
		for (k = 0; k < sizeof ops / sizeof ops[0]; k++) {
			code = 99;
			CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&run, ops[k], &code), NTFSMAC_DMN_E_IO);
			CHECK_EQ_INT(code, cases[i].code);
		}
	}
	close(run.device_fd);
}

/* Is the child `pid` stopped by a signal now? Asked for up to 2 s when `want` is true. */
static bool paused(pid_t pid, bool want)
{
	int i;

	for (i = 0; i < (want ? 200 : 1); i++) {
		siginfo_t si;

		memset(&si, 0, sizeof si);
		if (waitid(P_PID, (id_t)pid, &si, WSTOPPED | WNOHANG | WNOWAIT) == 0 && si.si_pid == pid &&
		    si.si_code == CLD_STOPPED)
			return true;
		if (want)
			usleep(10000);
	}
	return false;
}

/* Does the stand-in `worker-beat` write to its stderr file? Looks for up to `ms`. */
static bool beats(unsigned ms)
{
	uint64_t end = now_ms() + ms;
	struct stat a, b;

	if (fstat(g_err_fd, &a) != 0)
		return false;
	do {
		usleep(10000);
		if (fstat(g_err_fd, &b) == 0 && b.st_size > a.st_size)
			return true;
	} while (now_ms() < end);
	return false;
}

/*
 * U-SPN-57 (T-M7-138): a worker paused with SIGSTOP has not ended. On macOS waitid(WEXITED) reports a
 * stopped child too. The poll says "not exited", sends no signal and keeps the handle; after SIGCONT the
 * worker runs on. Killed while it is paused, it is reported as any other end.
 */
static void test_paused_worker(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_worker_run run;
	ntfsmac_child child;
	pid_t p1 = 0, p2 = 0;
	int dev = open_device(O_RDWR), status = 0, i;
	bool ro = true, exited = true;

	link_as("worker-beat");
	new_err_file();
	c.child_stderr_fd = g_err_fd;
	c.worker_path = path_of("worker-beat");
	c.reap_trace = reap_trace;
	ntfsmac_spawn_config_set(&c);
	g_polls = 0;
	g_polls_until_mount = 0;
	run = worker_run(dev, -1, false, 5);
	CHECK_EQ_INT(ntfsmac_spawn_worker(&run, &child, &ro), NTFSMAC_DMN_OK);
	CHECK(beats(5000)); /* it has reported its process ids before the first beat */
	CHECK(child.pid > 1 && read_pids(g_err_path, &p1, &p2));
	if (child.pid <= 1 || p2 <= 1) {
		(void)ntfsmac_child_kill_group(&child);
		close(dev);
		return; /* reported above */
	}
	CHECK_EQ_INT(p1, child.pid);
	trace_reset();
	CHECK_EQ_INT(test_kill(p1, SIGSTOP), 0);
	CHECK(paused(p1, true));
	for (i = 0; i < 20; i++) {
		exited = true;
		CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
		CHECK(!exited);
		if (exited)
			break;
		usleep(5000);
	}
	CHECK(strcmp(g_trace, "") == 0); /* no step of the end of a child: no kill, no reap */
	CHECK_EQ_INT(child.pid, p1);
	CHECK(paused(p1, false));
	CHECK(!beats(100));
	CHECK_EQ_INT(test_kill(p2, 0), 0); /* the rest of its group is alive too */
	if (child.pid == p1) {
		CHECK_EQ_INT(test_kill(p1, SIGCONT), 0);
		CHECK(beats(2000));
		CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
		CHECK(!exited);
		/* Paused again, then killed by somebody: this is an end. */
		CHECK_EQ_INT(test_kill(p1, SIGSTOP), 0);
		CHECK(paused(p1, true));
		CHECK_EQ_INT(test_kill(p1, SIGKILL), 0);
		for (i = 0; i < 500 && !exited; i++) {
			CHECK_EQ_INT(ntfsmac_child_poll(&child, &exited, &status), NTFSMAC_DMN_OK);
			usleep(10000);
		}
		CHECK(exited);
		CHECK_EQ_INT(status, 128 + SIGKILL);
		CHECK_EQ_INT(child.pid, -1);
		CHECK(strcmp(g_trace, "pkr") == 0);
		CHECK_EQ_INT(g_zombie_at_kill, 1);
	}
	CHECK(gone(p2));
	close(dev);
}

/*
 * U-SPN-58 (T-M7-138): a probe or a volmark that is paused after the end of its output and before its
 * exit gets the time that is left, no more: it is killed at the deadline.
 */
static void test_paused_tools(void)
{
	ntfsmac_spawn_config c = base_config();
	ntfsmac_probe_run pr;
	ntfsmac_volmark_run vr;
	ntfsmac_probe_verdict v;
	uint64_t t0;
	int code = 99, dev = open_device(O_RDWR);

	link_as("probe-pauseatend");
	link_as("volmark-pauseatend");
	c.probe_path = path_of("probe-pauseatend");
	c.volmark_path = path_of("volmark-pauseatend");
	ntfsmac_spawn_config_set(&c);

	memset(&pr, 0, sizeof pr);
	pr.device_fd = dev;
	pr.timeout_s = 1;
	memset(&v, 0, sizeof v);
	t0 = now_ms();
	CHECK_EQ_INT(ntfsmac_spawn_probe(&pr, &v), NTFSMAC_DMN_E_TIMEOUT);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 6000);
	CHECK_EQ_INT(v.state, NTFSMAC_PROBE_STATE_UNKNOWN);

	memset(&vr, 0, sizeof vr);
	vr.device_fd = dev;
	vr.serial = 0x12AB;
	vr.total_sectors = 2048;
	vr.timeout_s = 5;
	t0 = now_ms();
	/* volmark_write_wait_s of base_config(), 1 s, counts from the go byte */
	CHECK_EQ_INT(ntfsmac_spawn_volmark_op(&vr, NTFSMAC_VOLMARK_SET, &code), NTFSMAC_DMN_E_TIMEOUT);
	CHECK_EQ_INT(code, -2);
	CHECK(now_ms() - t0 >= 900 && now_ms() - t0 < 6000);
	close(dev);
}

int main(void)
{
	const char *tmp = getenv("TMPDIR");
	char tmpl[256];
	char cmd[300];

	if (tmp == NULL || tmp[0] == '\0')
		tmp = "/tmp";
	snprintf(tmpl, sizeof(tmpl), "%s/spawn-test.XXXXXX", tmp);
	if (mkdtemp(tmpl) == NULL) {
		perror("mkdtemp");
		return 2;
	}
	snprintf(g_dir, sizeof(g_dir), "%s", tmpl);
	make_device();
	signal(SIGPIPE, SIG_IGN); /* as a daemon would: the child must still get the default */
	g_kill_guard_exe = SPAWN_STUB_PATH;
	g_proc_mine = kill_guard_mine;
	g_test_pid = getpid();
	g_sh = mmap(NULL, sizeof *g_sh, PROT_READ | PROT_WRITE, MAP_ANON | MAP_SHARED, -1, 0);
	REQUIRE(g_sh != MAP_FAILED);

	test_probe();
	test_volmark();
	test_worker();
	test_no_report();
	test_retry_guard();
	test_device_wait();
	test_failed_question();
	test_first_look_unknown();
	test_failed_children();
	test_mute_look();
#if defined(__APPLE__)
	test_holder_ends_meanwhile();
#endif
	test_stuck_look();
	test_unreaped();
	test_lost_status();
	test_debugged_worker();
	test_start_timeout();
	test_refused_worker();
	test_go_handshake();
	test_volmark_signal();
	test_volmark_foreign_exit();
	test_paused_worker();
	test_paused_tools();
	CHECK(g_kill_sent > 0 && g_kill_refused == 0);

	snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_dir);
	if (system(cmd) != 0)
		fprintf(stderr, "warning: could not remove %s\n", g_dir);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	printf("test_spawn: ok\n");
	return 0;
}
