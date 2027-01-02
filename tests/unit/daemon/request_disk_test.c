/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-RD-01..07 (T-M7-174): `mount` and `unmount` with a serial number, in main.c itself: op_mount(), attach_run(),
 * op_unmount(), unmount_run() and the attach at login. U-DMN-VR-08 has the rule; here it is asked, each time before
 * anything is done.
 *   01 the disk of the request, and a request that names none: the attach runs up to the policy decision
 *   02 another disk, or one whose number nobody has read, has the name when the request comes
 *   03 the disk goes, and one with the same number comes, while the request waits for its turn
 *   04 another disk is under the probe
 *   05 a check that fails: refused until an attach without a number has read it again
 *   06 the attach at login asks for the disk of the earlier request
 *   07 unmount, plain and forced: the disk of the request, another one at once, another one at its turn
 * After each refusal nothing stays behind: the descriptor is closed, the dissent is released, and macOS is asked to
 * mount again what the attach had unmounted.
 *
 * main.c is included, because the functions are static. What it calls outside is replaced twice:
 *   - the FAKE functions below take the place of the module functions that reach a disk, a child, Disk Arbitration
 *     or the journal. The policy "refuses", so no attach comes to its session or a worker.
 *   - the TRAP functions have the names of the system's functions. This program defines them, so the linker gives them
 *     to the daemon's library too: a path that a fake does not cover ends the test and touches nothing. kill() and
 *     killpg() are those of kill_guard.c.
 */
#define ntfsmac_spawn_probe fake_probe
#define ntfsmac_da_guard_hold fake_da_hold
#define ntfsmac_da_guard_drop fake_da_drop
#define ntfsmac_da_dissent fake_dissent
#define ntfsmac_da_release fake_release
#define ntfsmac_da_unmount fake_da_unmount
#define ntfsmac_da_describe fake_describe
#define ntfsmac_mw_unmount_bounded_ex fake_unmount
#define ntfsmac_session_decide fake_decide
#define ntfsmac_journal_get fake_journal_get
#define ntfsmac_notify_post fake_notify
#define ntfsmac_conflict_detect fake_conflict
#define ntfsmac_disk_access_note fake_access_note
#define ntfsmac_console_watch_kick fake_watch_kick
#define ntfsmac_queue_call_bounded fake_queue_call
#define main ntfsmacd_main
int ntfsmacd_main(int argc, char **argv);
#include "main.c"
#undef main
#undef ntfsmac_queue_call_bounded

#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOKitLib.h>
#include <Security/Authorization.h>
#include <dlfcn.h>
#include <spawn.h>
#include <stdarg.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/socket.h>
#include <xpc/xpc.h>

#include "check.h"
#include "kill_guard.h"

/* ---------------- the system: nothing of it can be reached ---------------- */

static _Noreturn void trap(const char *name)
{
	fprintf(stderr, "FAIL: the test came to %s()\n", name);
	abort();
}

#define TRAP(type, name, args) \
	type name args         \
	{                      \
		trap(#name);   \
	}
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
TRAP(pid_t, fork, (void))
TRAP(int, posix_spawn, (pid_t * p, const char *path, const posix_spawn_file_actions_t *fa, const posix_spawnattr_t *at,
			char *const argv[], char *const envp[]))
TRAP(int, execve, (const char *path, char *const argv[], char *const envp[]))
TRAP(int, unmount, (const char *path, int flags))
TRAP(int, socket, (int domain, int type, int protocol))
TRAP(int, connect, (int fd, const struct sockaddr *a, socklen_t n))
TRAP(int, bind, (int fd, const struct sockaddr *a, socklen_t n))
TRAP(int, listen, (int fd, int n))
TRAP(int, openat, (int fd, const char *path, int flags, ...))
TRAP(int, ioctl, (int fd, unsigned long req, ...))
TRAP(int, mkdirat, (int fd, const char *path, mode_t m))
TRAP(int, unlinkat, (int fd, const char *path, int flags))
TRAP(int, renameat, (int fd, const char *from, int tofd, const char *to))
TRAP(int, renameatx_np, (int fd, const char *from, int tofd, const char *to, unsigned flags))
TRAP(int, accept, (int fd, struct sockaddr *a, socklen_t *n))
TRAP(OSStatus, AuthorizationCreateFromExternalForm, (const AuthorizationExternalForm *form, AuthorizationRef *out))
TRAP(DASessionRef, DASessionCreate, (CFAllocatorRef a))
TRAP(DADiskRef, DADiskCreateFromBSDName, (CFAllocatorRef a, DASessionRef s, const char *name))
TRAP(void, DADiskMount, (DADiskRef d, CFURLRef path, DADiskMountOptions o, DADiskMountCallback cb, void *ctx))
TRAP(void, DADiskUnmount, (DADiskRef d, DADiskUnmountOptions o, DADiskUnmountCallback cb, void *ctx))
TRAP(void, DADiskEject, (DADiskRef d, DADiskEjectOptions o, DADiskEjectCallback cb, void *ctx))
TRAP(io_service_t, IOServiceGetMatchingService, (mach_port_t port, CFDictionaryRef match))
TRAP(xpc_connection_t, xpc_connection_create_mach_service, (const char *name, dispatch_queue_t q, uint64_t flags))
#pragma clang diagnostic pop

/* In the coverage build, the recording code of the compiler makes its folder before main() and its file after it. */
static bool g_in_main;
int mkdir(const char *path, mode_t m)
{
	int (*real)(const char *, mode_t);

	if (g_in_main)
		trap("mkdir");
	*(void **)&real = dlsym(RTLD_NEXT, "mkdir");
	return real != NULL ? real(path, m) : -1;
}

int open(const char *path, int flags, ...)
{
	int (*real)(const char *, int, ...);
	va_list ap;
	int mode;

	if (g_in_main)
		trap("open");
	va_start(ap, flags);
	mode = (flags & O_CREAT) != 0 ? va_arg(ap, int) : 0;
	va_end(ap);
	*(void **)&real = dlsym(RTLD_NEXT, "open");
	return real != NULL ? real(path, flags, mode) : -1;
}

/* No file system is mounted, and the system has one user: the same on every Mac, and nobody is asked. */
int getfsstat(struct statfs *buf, int size, int flags)
{
	(void)buf;
	(void)size;
	(void)flags;
	return 0;
}

#define USER 501
int getpwuid_r(uid_t uid, struct passwd *pw, char *buf, size_t size, struct passwd **res)
{
	(void)buf;
	(void)size;
	memset(pw, 0, sizeof *pw);
	pw->pw_uid = uid;
	pw->pw_gid = 20;
	*res = uid == USER ? pw : NULL;
	return 0;
}

/* ---------------- the modules ---------------- */

#define FD 1000 /* of descriptor A; never a real one */

/* What an operation did. Written on the volume's queue, read when it is empty (drain()). */
static struct {
	int opens, closes, probes, decides;
	int da_unmounts, releases, mounts_again;
	int unmounts, forced;
	int queued; /* unmount requests that were given to the queue */
} did;
static bool g_dissent;            /* our dissent is there */
static uint64_t g_under_probe;    /* the number that the probe reads; 0: it reads none */
static dispatch_semaphore_t g_gate; /* opened once the request has asked the first time, before its turn */

static void open_gate(void)
{
	if (g_gate != NULL)
		dispatch_semaphore_signal(g_gate);
}

ntfsmac_dmn_status fake_probe(const ntfsmac_probe_run *run, ntfsmac_probe_verdict *out)
{
	CHECK_EQ_INT(run->device_fd, FD);
	did.probes++;
	ntfsmac_probe_verdict_unknown(out);
	if (g_under_probe != 0) {
		out->is_ntfs = true;
		out->serial = g_under_probe;
	}
	return NTFSMAC_DMN_OK;
}

void *fake_da_hold(ntfsmac_da_guard *g)
{
	return g;
}

void fake_da_drop(ntfsmac_da_guard *g, void *obj)
{
	CHECK(obj == g);
}

ntfsmac_dmn_status fake_dissent(ntfsmac_da *da, const char *bsd)
{
	(void)da;
	(void)bsd;
	g_dissent = true;
	open_gate();
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_release(ntfsmac_da *da, const char *bsd, bool mount_again)
{
	(void)da;
	(void)bsd;
	g_dissent = false;
	did.releases++;
	did.mounts_again += mount_again;
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_da_unmount(ntfsmac_da *da, const char *bsd)
{
	(void)da;
	(void)bsd;
	did.da_unmounts++;
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_describe(ntfsmac_da *da, const char *bsd, ntfsmac_disk_info *out)
{
	(void)da;
	(void)bsd;
	memset(out, 0, sizeof *out);
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_unmount(const char *path, bool force, unsigned retries, unsigned timeout_ms, pid_t *busy,
				ntfsmac_mw_um_info *info)
{
	(void)retries;
	(void)timeout_ms;
	CHECK(strcmp(path, "/Volumes/OURS") == 0);
	if (busy != NULL)
		*busy = 0;
	memset(info, 0, sizeof *info);
	did.unmounts++;
	did.forced += force;
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_decide(const ntfsmac_session_config *cfg, ntfsmac_journal *j, const ntfsmac_probe_verdict *v,
			       bool automatic, bool request_ro, int64_t now, bool (*live)(void *, uint64_t), void *ctx,
			       ntfsmac_session_decision *out)
{
	(void)cfg;
	(void)j;
	(void)v;
	(void)automatic;
	(void)request_ro;
	(void)now;
	(void)live;
	(void)ctx;
	memset(out, 0, sizeof *out);
	out->policy.decision = NTFSMAC_POLICY_REFUSE;
	did.decides++;
	return NTFSMAC_DMN_OK;
}

ntfsmac_journal_status fake_journal_get(ntfsmac_journal *j, uint64_t serial, uint64_t sectors, ntfsmac_journal_entry *out)
{
	(void)j;
	(void)serial;
	(void)sectors;
	(void)out;
	return NTFSMAC_JOURNAL_ERR_NOT_FOUND;
}

ntfsmac_dmn_status fake_notify(ntfsmac_notify_kind kind, const char *label, const char *reason)
{
	(void)kind;
	(void)label;
	(void)reason;
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status fake_conflict(ntfsmac_conflict_report *out)
{
	memset(out, 0, sizeof *out);
	return NTFSMAC_DMN_OK;
}

void fake_access_note(bool refused)
{
	(void)refused;
}

void fake_watch_kick(void)
{
}

ntfsmac_qcall ntfsmac_queue_call_bounded(dispatch_queue_t q, void *arg, size_t size, void (*fn)(void *), unsigned ms);
ntfsmac_qcall fake_queue_call(dispatch_queue_t q, void *arg, size_t size, void (*fn)(void *), unsigned ms)
{
	did.queued++;
	open_gate();
	return ntfsmac_queue_call_bounded(q, arg, size, fn, ms);
}

static int dev_open(void *ctx, const char *bsd, bool writable)
{
	(void)ctx;
	(void)bsd;
	CHECK(!writable);
	did.opens++;
	return FD;
}

static void dev_close(void *ctx, int fd)
{
	(void)ctx;
	CHECK_EQ_INT(fd, FD);
	did.closes++;
}

static int dev_block0(void *ctx, int fd, uint8_t *buf)
{
	(void)ctx;
	CHECK_EQ_INT(fd, FD);
	memset(buf, 0, NTFSMAC_BLOCK0_BYTES);
	return 0;
}

/* ---------------- disks and requests ---------------- */

#define NAME "disk90s1"
static const uint64_t A = 0xA1, B = 0xB2;
static vol *g_v;
static char g_reply[4096];

static void nothing(void *arg)
{
	(void)arg;
}

static void drain(void)
{
	dispatch_sync_f(g_v->q, NULL, nothing);
}

static appeared_arg *appearance(void)
{
	appeared_arg *ap = calloc(1, sizeof *ap);

	REQUIRE(ap != NULL);
	ap->v = vol_get_or_create(NAME); /* held until appeared_run() */
	REQUIRE(ap->v != NULL);
	ap->dissent = true;
	copy_str(ap->volume_kind, sizeof ap->volume_kind, "ntfs");
	return ap;
}

/* A new disk has the name; its automatic attach has read `serial`, and the policy left the disk alone. */
static void disk(uint64_t serial)
{
	if (g_v != NULL) {
		g_v->mp_valid = false;
		dispatch_sync_f(g_v->q, g_v, disk_gone_run);
	}
	g_under_probe = serial;
	{
		appeared_arg *ap = appearance();

		g_v = ap->v;
		dispatch_sync_f(g_v->q, ap, appeared_run);
	}
	CHECK_EQ_INT(vol_state(g_v), NTFSMAC_VOL_FAILED);
	CHECK(!g_dissent && g_v->holds == 0);
	memset(&did, 0, sizeof did);
}

static void sm(ntfsmac_vol_event ev, ntfsmac_vol_mode mode)
{
	CHECK_EQ_INT(sm_apply(g_v, ev, mode, NTFSMAC_VREASON_NONE, NULL), NTFSMAC_DMN_OK);
}

/* The volume becomes Mounted, without a worker. */
static void mounted(void)
{
	sm(NTFSMAC_VEV_START, NTFSMAC_VMODE_NONE);
	sm(NTFSMAC_VEV_PROBE_DONE, NTFSMAC_VMODE_NONE);
	sm(NTFSMAC_VEV_DECIDED, NTFSMAC_VMODE_RO);
	sm(NTFSMAC_VEV_MOUNTED, NTFSMAC_VMODE_RO);
	g_v->mp_valid = true;
	copy_str(g_v->mp.path, sizeof g_v->mp.path, "/Volumes/OURS");
}

static void wait_gate(void *arg)
{
	(void)arg;
	/* never opened: the request was refused at once, or it did not come this far */
	CHECK(dispatch_semaphore_wait(g_gate, dispatch_time(DISPATCH_TIME_NOW, 2 * (int64_t)NSEC_PER_SEC)) == 0);
}

/* The next request finds the queue of the volume busy, and its turn comes after `fn`. */
static void before_its_turn(void (*fn)(void *), void *arg)
{
	g_gate = dispatch_semaphore_create(0);
	dispatch_async_f(g_v->q, NULL, wait_gate);
	dispatch_async_f(g_v->q, arg, fn);
}

static ntfsmac_dmn_status mount_it(const uint64_t *serial)
{
	ntfsmac_dmn_status st = op_mount(NULL, NAME, false, serial, g_reply, sizeof g_reply);

	drain();
	CHECK_EQ_INT(did.opens, did.closes); /* descriptor A never stays open */
	CHECK_EQ_INT(g_v->holds, 0);
	return st;
}

static ntfsmac_dmn_status unmount_it(bool force, const uint64_t *serial)
{
	ntfsmac_dmn_status st = op_unmount(NULL, NAME, force, serial, g_reply, sizeof g_reply);

	drain();
	CHECK_EQ_INT(g_v->holds, 0);
	return st;
}

#define REFUSED(call)                                                                                    \
	do {                                                                                             \
		CHECK_EQ_INT((call), NTFSMAC_DMN_E_STATE);                                               \
		CHECK(strcmp(g_reply, "{\"ok\":false,\"error\":\"failed\",\"reason\":\"disk_changed\"}") == 0); \
	} while (0)

/* The attach went on to the policy, which refuses here; then the disk was left to the system again. */
static void check_decided(void)
{
	CHECK_EQ_INT(did.probes, 1);
	CHECK_EQ_INT(did.decides, 1);
	CHECK_EQ_INT(did.releases, 1);
	CHECK(!g_dissent);
	CHECK(strstr(g_reply, "\"reason\":\"policy_refused\",\"volume\":{") != NULL);
	memset(&did, 0, sizeof did);
}

static void check_untouched(void)
{
	static const __typeof__(did) none;

	CHECK(memcmp(&did, &none, sizeof did) == 0);
	CHECK(!g_dissent);
}

static void test_right_disk(void)
{
	disk(A);
	CHECK_EQ_INT(mount_it(&A), NTFSMAC_DMN_E_STATE);
	check_decided();
	CHECK_EQ_INT(mount_it(NULL), NTFSMAC_DMN_E_STATE);
	check_decided();
	/* without a number the disk that is there is the right one, also another than before */
	g_under_probe = B;
	CHECK_EQ_INT(mount_it(NULL), NTFSMAC_DMN_E_STATE);
	check_decided();
}

static void test_before_the_request(void)
{
	disk(A);
	disk(B);
	REFUSED(mount_it(&A));
	check_untouched();
	disk(0);
	REFUSED(mount_it(&A));
	check_untouched();
}

static void test_before_its_turn(void)
{
	/* only gone */
	disk(A);
	before_its_turn(disk_gone_run, g_v);
	REFUSED(mount_it(&A));
	CHECK_EQ_INT(did.opens + did.da_unmounts + did.decides, 0);
	CHECK(!g_dissent && vol_state(g_v) == NTFSMAC_VOL_GONE);

	/* gone, and a disk with the same number (a clone) came and had its own attach: that is the only one */
	disk(A);
	before_its_turn(disk_gone_run, g_v);
	dispatch_async_f(g_v->q, appearance(), appeared_run);
	REFUSED(mount_it(&A));
	CHECK_EQ_INT(did.opens, 1);
	CHECK_EQ_INT(did.decides, 1);
	CHECK(!g_dissent && g_v->sm.reason == NTFSMAC_VREASON_POLICY_REFUSED);
}

static void test_under_the_probe(void)
{
	disk(A);
	g_under_probe = B;
	REFUSED(mount_it(&A));
	CHECK(did.probes == 1 && did.decides == 0 && did.opens == 1);
	CHECK(did.releases == 1 && did.da_unmounts == 0 && did.mounts_again == 0 && !g_dissent);
	CHECK(vol_state(g_v) == NTFSMAC_VOL_FAILED && g_v->sm.reason == NTFSMAC_VREASON_BINDING);

	/* the same, and macOS had mounted it: it gets its mount back */
	disk(A);
	g_v->apple_mounted = true;
	g_under_probe = B;
	REFUSED(mount_it(&A));
	CHECK(did.decides == 0 && did.da_unmounts == 1 && did.releases == 1 && did.mounts_again == 1 && !g_dissent);
}

static void test_failed_check(void)
{
	disk(A);
	g_under_probe = 0;
	REFUSED(mount_it(&A));
	CHECK(did.probes == 1 && did.decides == 0 && did.releases == 1 && !g_dissent);
	CHECK(g_v->sm.reason == NTFSMAC_VREASON_PROBE_FAILED);
	memset(&did, 0, sizeof did);
	g_under_probe = A; /* it could be read again, but nobody looks */
	REFUSED(mount_it(&A));
	check_untouched();
	CHECK_EQ_INT(mount_it(NULL), NTFSMAC_DMN_E_STATE);
	check_decided();
	CHECK_EQ_INT(mount_it(&A), NTFSMAC_DMN_E_STATE);
	check_decided();
}

/* A `mount` while nobody is logged in, then a login with the disk `now` under the probe. */
static void login(const uint64_t *serial, uint64_t now)
{
	disk(A);
	g_opt.console_uid = 0;
	CHECK_EQ_INT(mount_it(serial), NTFSMAC_DMN_E_STATE);
	CHECK(strstr(g_reply, "\"reason\":\"no_console_user\"") != NULL && did.opens == 0);
	memset(&did, 0, sizeof did);
	g_opt.console_uid = USER;
	g_under_probe = now;
	console_queue_waiting(NULL);
	drain();
	CHECK(did.probes == 1 && did.opens == 1 && did.closes == 1 && did.releases == 1 && !g_dissent);
	CHECK(!g_v->console_retry && g_v->holds == 0);
}

static void test_login(void)
{
	login(&A, A);
	CHECK_EQ_INT(did.decides, 1);
	login(&A, B);
	CHECK_EQ_INT(did.decides, 0);
	CHECK(g_v->sm.reason == NTFSMAC_VREASON_BINDING);
	login(NULL, B);
	CHECK_EQ_INT(did.decides, 1);
}

/* Our mount of disk A ends, and disk B gets the name and is mounted, all before the request's turn. */
static void other_disk_mounted(void *arg)
{
	(void)arg;
	sm(NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE);
	sm(NTFSMAC_VEV_UNMOUNTED, NTFSMAC_VMODE_NONE);
	g_v->mp_valid = false;
	disk_gone_run(g_v);
	g_under_probe = B;
	appeared_run(appearance());
	mounted();
	memset(&did, 0, sizeof did);
}

static void test_unmount(void)
{
	for (int force = 0; force < 2; force++) {
		const uint64_t *right[] = {&A, NULL};

		for (size_t i = 0; i < 2; i++) {
			disk(A);
			mounted();
			CHECK_EQ_INT(unmount_it(force != 0, right[i]), NTFSMAC_DMN_OK);
			CHECK(strcmp(g_reply, "{\"ok\":true,\"result\":\"unmounting\"}") == 0);
			CHECK(did.unmounts == 1 && did.forced == force && vol_state(g_v) == NTFSMAC_VOL_UNMOUNTING);
			sm(NTFSMAC_VEV_UNMOUNTED, NTFSMAC_VMODE_NONE); /* the end of the worker, which is not here */
		}
		disk(A);
		mounted();
		REFUSED(unmount_it(force != 0, &B));
		check_untouched();
		CHECK_EQ_INT(vol_state(g_v), NTFSMAC_VOL_MOUNTED);

		before_its_turn(other_disk_mounted, NULL);
		REFUSED(unmount_it(force != 0, &A));
		check_untouched();
		CHECK(vol_state(g_v) == NTFSMAC_VOL_MOUNTED && g_v->mp_valid);
		sm(NTFSMAC_VEV_UNMOUNT, NTFSMAC_VMODE_NONE);
		sm(NTFSMAC_VEV_UNMOUNTED, NTFSMAC_VMODE_NONE);
	}
}

int main(void)
{
	g_in_main = true;
	g_journal_q = dispatch_queue_create("test.journal", NULL);
	g_mw_q = dispatch_queue_create("test.mw", NULL);
	g_opt.has_console_uid = true;
	g_opt.console_uid = USER;
	g_real.open_device = dev_open;
	g_real.close_fd = dev_close;
	g_real.read_block0 = dev_block0;
	test_right_disk();
	test_before_the_request();
	test_before_its_turn();
	test_under_the_probe();
	test_failed_check();
	test_login();
	test_unmount();
	g_in_main = false;
	CHECK(g_kill_sent == 0 && g_kill_refused == 0);
	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
