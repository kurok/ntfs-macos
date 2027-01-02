/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * The setup conditions (setup_check.h, T-M7-180). The facts about macFUSE and other drivers come from the code that
 * the daemon runs for `doctor` (src/daemon/setup_facts.c), and the words from src/daemon/doctor_words.c, so a look
 * without the daemon and the daemon's own answer say the same thing in the same words.
 */
#include "../common/posix.h"

#include "setup_check.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#if defined(__APPLE__)
#include <bsm/audit.h>
#include <bsm/audit_session.h>
#include <sys/sysctl.h>

#include "../common/mono.h"
#include "console.h"
#include "helper.h"
#endif

#include "doctor_words.h"
#include "internal.h"
#include "json.h"
#include "ntfsmac/ctl_proto.h"

/* Words of their own: for these facts no `doctor` finding has one (docs/REASONS.md, "Setup conditions"). */
#define CAUSE_UNREADABLE "unreadable"         /* also a cause of two findings, with the same meaning */
#define CAUSE_NOT_DETERMINED "not_determined" /* the same */
#define CAUSE_TOO_OLD "too_old"               /* the same */
#define CAUSE_NOT_INSTALLED "not_installed"
#define CAUSE_INCOMPLETE "incomplete"
#define CAUSE_NO_ANSWER "no_answer"
#define CAUSE_NO_SERVICE "no_service"
#define CAUSE_CONFLICT_KEXT "conflict_kext"

const char *ntfsmac_setup_name(ntfsmac_setup_cond c)
{
	switch (c) { /* no default: a condition without a name must not compile (-Wswitch) */
	case NTFSMAC_SETUP_MACOS_VERSION: return "macos_version";
	case NTFSMAC_SETUP_APPLE_SILICON: return "apple_silicon";
	case NTFSMAC_SETUP_CONFLICT_NONE: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_CONFLICT_NONE);
	case NTFSMAC_SETUP_MACFUSE_INSTALLED: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_MACFUSE_INSTALLED);
	case NTFSMAC_SETUP_MACFUSE_VERSION: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_MACFUSE_VERSION);
	case NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY);
	case NTFSMAC_SETUP_SERVICE_INSTALLED: return "service_installed";
	case NTFSMAC_SETUP_SERVICE_RUNNING: return "service_running";
	case NTFSMAC_SETUP_MACFUSE_EXTENSION: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_MACFUSE_EXTENSION);
	case NTFSMAC_SETUP_DISK_ACCESS: return ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_DISK_ACCESS);
	case NTFSMAC_SETUP_COUNT: break;
	}
	return "unknown";
}

const char *ntfsmac_setup_answer_name(ntfsmac_setup_answer a)
{
	return a == NTFSMAC_SETUP_YES ? "yes" : a == NTFSMAC_SETUP_NO ? "no" : "unknown";
}

/* ---- results ---- */

typedef struct checks {
	ntfsmac_setup_result *out;
	bool done[NTFSMAC_SETUP_COUNT]; /* answered by the daemon or by an earlier look: a later look does not count */
	const ntfsmac_setup_env *env;
} checks;

static void set(ntfsmac_setup_result *r, ntfsmac_setup_answer a, const char *cause)
{
	size_t i, n;
	bool ok;

	memset(r, 0, sizeof *r);
	r->answer = a;
	if (cause == NULL)
		return;
	n = strlen(cause);
	ok = n < sizeof r->cause;
	for (i = 0; ok && i < n; i++) /* it can be text of another program */
		ok = (cause[i] >= 'a' && cause[i] <= 'z') || (cause[i] >= '0' && cause[i] <= '9') || cause[i] == '_';
	if (!ok) {
		memcpy(r->cause, "unknown", sizeof "unknown");
		return;
	}
	memcpy(r->cause, cause, n + 1);
}

/* An answer for a condition that has none yet. */
static void fill(checks *c, ntfsmac_setup_cond k, ntfsmac_setup_answer a, const char *cause)
{
	if (c->done[k])
		return;
	set(&c->out[k], a, cause);
	c->done[k] = true;
}

/*
 * What a finding says about its condition. `ok` with a cause is not a yes: the daemon sends it when it could not
 * find out (disk_access, not_determined).
 */
static ntfsmac_setup_answer answer_of(bool ok, const char *cause)
{
	if (ok)
		return cause == NULL ? NTFSMAC_SETUP_YES : NTFSMAC_SETUP_UNKNOWN;
	if (cause == NULL)
		return NTFSMAC_SETUP_NO;
	return strcmp(cause, CAUSE_NOT_DETERMINED) == 0 || strcmp(cause, CAUSE_UNREADABLE) == 0 ||
			       strcmp(cause, "unknown") == 0
		       ? NTFSMAC_SETUP_UNKNOWN
		       : NTFSMAC_SETUP_NO;
}

/*
 * The condition and the answer of one finding, by its name; false for a finding that is not about the setup. Of the
 * other drivers each has a finding of its own: its name is then the cause.
 */
static bool from_finding(const char *name, bool ok, const char *cause, ntfsmac_setup_cond *k, ntfsmac_setup_result *r)
{
	static const char conflict[] = "conflict_";
	size_t i;

	if (strncmp(name, conflict, sizeof conflict - 1) == 0) {
		bool none = strcmp(name, ntfsmac_setup_name(NTFSMAC_SETUP_CONFLICT_NONE)) == 0;

		if (ok && !none)
			return false;
		*k = NTFSMAC_SETUP_CONFLICT_NONE;
		if (none)
			set(r, answer_of(ok, cause), cause);
		else
			set(r, strcmp(name, ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_CONFLICT_UNREADABLE)) == 0
				       ? NTFSMAC_SETUP_UNKNOWN
				       : NTFSMAC_SETUP_NO, name);
		return true;
	}
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++) {
		*k = (ntfsmac_setup_cond)i;
		if (*k != NTFSMAC_SETUP_MACOS_VERSION && *k != NTFSMAC_SETUP_APPLE_SILICON &&
		    *k != NTFSMAC_SETUP_SERVICE_INSTALLED && *k != NTFSMAC_SETUP_SERVICE_RUNNING &&
		    strcmp(name, ntfsmac_setup_name(*k)) == 0) {
			set(r, answer_of(ok, cause), cause);
			return true;
		}
	}
	return false;
}

static int badness(ntfsmac_setup_answer a)
{
	return a == NTFSMAC_SETUP_NO ? 2 : a == NTFSMAC_SETUP_UNKNOWN ? 1 : 0;
}

/* Of two findings for one condition (two other drivers) the worse one counts, and the first of two that are equal. */
static void take(checks *c, bool *seen, ntfsmac_setup_cond k, const ntfsmac_setup_result *r)
{
	if (seen[k] && badness(r->answer) <= badness(c->out[k].answer))
		return;
	c->out[k] = *r;
	seen[k] = true;
}

/* ---- the daemon's answer ---- */

/* A number of a finding; false when it is not there or not an integer. */
static bool number_of(const json_node *obj, const char *key, long *v)
{
	const json_node *m = json_member(obj, key);
	char *end;

	if (m == NULL || m->type != JSON_NUMBER || m->text == NULL)
		return false;
	errno = 0;
	*v = strtol(m->text, &end, 10);
	return errno == 0 && *end == '\0';
}

/* True when `reply` is a reply of the daemon at all; its findings are then taken. */
static bool take_reply(checks *c, const char *reply)
{
	json_doc *doc = reply != NULL ? json_parse(reply, strlen(reply)) : NULL;
	const json_node *root = json_root(doc);
	const json_node *ok = json_member(root, "ok");
	const json_node *arr = json_member(root, "findings");
	const json_node *f;
	bool answered = ok != NULL && ok->type == JSON_BOOL;

	if (answered && ok->boolean && arr != NULL && arr->type == JSON_ARRAY)
		for (f = arr->first; f != NULL; f = f->next) {
			const json_node *fok = json_member(f, "ok");
			const char *name = json_member_str(f, "name"), *cause = json_member_str(f, "cause");
			ntfsmac_setup_result r;
			ntfsmac_setup_cond k;
			long code, value;

			if (fok == NULL || fok->type != JSON_BOOL)
				continue;
			/* A daemon from before T-M7-168 sends no name, one from before T-M7-178 no cause. */
			if (number_of(f, "code", &code) && code > 0 && code <= INT_MAX && number_of(f, "value", &value)) {
				ntfsmac_doctor_finding old = {(int)code, fok->boolean, value};

				if (name == NULL)
					name = ntfsmac_report_doctor_name(old.code);
				if (cause == NULL && strcmp(name, ntfsmac_report_doctor_name(old.code)) == 0)
					cause = ntfsmac_report_doctor_cause(&old);
			}
			if (name == NULL || !from_finding(name, fok->boolean, cause, &k, &r))
				continue;
			r.from_daemon = true;
			take(c, c->done, k, &r);
		}
	json_free(doc);
	return answered;
}

/* ---- a look on this Mac ---- */

typedef struct local_run {
	checks *c;
	bool seen[NTFSMAC_SETUP_COUNT];
} local_run;

static int take_local(const ntfsmac_doctor_finding *f, void *ctx)
{
	local_run *l = ctx;
	ntfsmac_setup_result r;
	ntfsmac_setup_cond k;

	if (from_finding(ntfsmac_report_doctor_name(f->code), f->ok, ntfsmac_report_doctor_cause(f), &k, &r) &&
	    !l->c->done[k]) {
		r.code = f->code;
		r.value = f->value;
		take(l->c, l->seen, k, &r);
	}
	return 0;
}

/* Not asked when the daemon has said it: the question starts a program. */
static ntfsmac_doctor_ext_state ask_ext(void *ctx)
{
	const checks *c = ctx;

	return c->done[NTFSMAC_SETUP_MACFUSE_EXTENSION] ? NTFSMAC_EXT_UNKNOWN
							: (ntfsmac_doctor_ext_state)c->env->ext_state();
}

/* 1: `path` is there and is a `type`; 0: it is not; -1: this cannot be told. */
static int is_there(const char *path, mode_t type)
{
	struct stat st;

	if (stat(path, &st) != 0)
		return errno == ENOENT || errno == ENOTDIR ? 0 : -1;
	return (st.st_mode & S_IFMT) == type;
}

static void look_macfuse(checks *c)
{
	ntfsmac_doctor_env env;
	local_run l;
	char path[PATH_MAX];
	int n = snprintf(path, sizeof path, "%s/macfuse.fs", c->env->fs_dir);
	int there = n > 0 && (size_t)n < sizeof path ? is_there(path, S_IFDIR) : -1;
	size_t i;

	if (there < 0) /* ntfsmac_doctor_run_setup() would say that it is not installed */
		fill(c, NTFSMAC_SETUP_MACFUSE_INSTALLED, NTFSMAC_SETUP_UNKNOWN, CAUSE_UNREADABLE);

	memset(&l, 0, sizeof l);
	l.c = c;
	memset(&env, 0, sizeof env);
	env.fs_dir = c->env->fs_dir;
	env.lib_path = c->env->lib_path;
	env.lib_owner = c->env->lib_owner;
	env.ext_fn = ask_ext;
	env.ext_ctx = c;
	(void)ntfsmac_doctor_run_setup(&env, take_local, &l);
	for (i = 0; i < NTFSMAC_SETUP_COUNT; i++)
		c->done[i] = c->done[i] || l.seen[i];

	/*
	 * Without macFUSE there are no findings about its parts. The owner of the folders on the path of its library is
	 * looked at all the same: it can be set right before macFUSE is installed.
	 */
	if (!c->done[NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY]) {
		ntfsmac_lib_check lc;
		ntfsmac_doctor_finding f = {NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, true, 0};

		f.ok = ntfsmac_lib_root_only(env.lib_path, env.lib_owner, &lc);
		f.value = (long)lc.fail;
		if (lc.fail != NTFSMAC_LIB_NOT_FILE || there < 0) /* a missing library is part of a missing macFUSE */
			(void)take_local(&f, &l);
		c->done[NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY] = l.seen[NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY];
	}
	fill(c, NTFSMAC_SETUP_LIBFUSE_ROOT_ONLY, NTFSMAC_SETUP_UNKNOWN, CAUSE_NOT_INSTALLED);
	fill(c, NTFSMAC_SETUP_MACFUSE_VERSION, NTFSMAC_SETUP_UNKNOWN, there < 0 ? CAUSE_UNREADABLE : CAUSE_NOT_INSTALLED);
	fill(c, NTFSMAC_SETUP_MACFUSE_EXTENSION, NTFSMAC_SETUP_UNKNOWN,
	     there < 0 ? CAUSE_NOT_DETERMINED : CAUSE_NOT_INSTALLED);
}

/*
 * The installer refuses a kernel extension with "ntfs" in its name, and the daemon does not look for one
 * (ARCHITECTURE.md section 8.4, known gap). So it is looked for here, also when the daemon found no other driver.
 */
static bool is_ntfs_kext(const char *name)
{
	size_t n = strlen(name);

	if (name[0] == '.') /* a hidden file, which the installer does not count */
		return false;
	if (n <= 5 || strcasecmp(name + n - 5, ".kext") != 0)
		return false;
	for (; *name != '\0'; name++)
		if (strncasecmp(name, "ntfs", 4) == 0)
			return true;
	return false;
}

static void look_kext(checks *c)
{
	ntfsmac_setup_result *r = &c->out[NTFSMAC_SETUP_CONFLICT_NONE];
	DIR *d;
	struct dirent *de;
	bool found = false, failed;

	if (r->answer == NTFSMAC_SETUP_NO)
		return;
	d = opendir(c->env->kext_dir);
	failed = d == NULL && errno != ENOENT;
	if (d != NULL) {
		errno = 0;
		while (!found && (de = readdir(d)) != NULL) {
			found = is_ntfs_kext(de->d_name);
			errno = 0;
		}
		failed = !found && errno != 0;
		closedir(d);
	}
	if (found)
		set(r, NTFSMAC_SETUP_NO, CAUSE_CONFLICT_KEXT);
	else if (failed && r->answer == NTFSMAC_SETUP_YES)
		set(r, NTFSMAC_SETUP_UNKNOWN, ntfsmac_report_doctor_name(NTFSMAC_DOCTOR_CONFLICT_UNREADABLE));
}

static void look_mac(checks *c)
{
	char text[64] = "";
	ntfsmac_version v;
	bool yes = false;

	if (c->env->macos_version(text, sizeof text) != 0 || !ntfsmac_version_parse(text, &v))
		fill(c, NTFSMAC_SETUP_MACOS_VERSION, NTFSMAC_SETUP_UNKNOWN, CAUSE_UNREADABLE);
	else if (v.major < NTFSMAC_SETUP_MACOS_MIN_MAJOR)
		fill(c, NTFSMAC_SETUP_MACOS_VERSION, NTFSMAC_SETUP_NO, CAUSE_TOO_OLD);
	else
		fill(c, NTFSMAC_SETUP_MACOS_VERSION, NTFSMAC_SETUP_YES, NULL);

	if (c->env->apple_silicon(&yes) != 0)
		fill(c, NTFSMAC_SETUP_APPLE_SILICON, NTFSMAC_SETUP_UNKNOWN, CAUSE_UNREADABLE);
	else
		fill(c, NTFSMAC_SETUP_APPLE_SILICON, yes ? NTFSMAC_SETUP_YES : NTFSMAC_SETUP_NO, NULL);
}

static void look_service(checks *c, bool answered)
{
	int prog = is_there(c->env->daemon_path, S_IFREG), plist = is_there(c->env->plist_path, S_IFREG);

	if (prog < 0 || plist < 0)
		fill(c, NTFSMAC_SETUP_SERVICE_INSTALLED, NTFSMAC_SETUP_UNKNOWN, CAUSE_UNREADABLE);
	else if (prog + plist == 2)
		fill(c, NTFSMAC_SETUP_SERVICE_INSTALLED, NTFSMAC_SETUP_YES, NULL);
	else
		fill(c, NTFSMAC_SETUP_SERVICE_INSTALLED, NTFSMAC_SETUP_NO, prog + plist == 1 ? CAUSE_INCOMPLETE : NULL);

	/* the daemon makes its socket at each start, in a folder that macOS empties at a restart of the Mac */
	if (answered)
		fill(c, NTFSMAC_SETUP_SERVICE_RUNNING, NTFSMAC_SETUP_YES, NULL);
	else if (is_there(c->env->socket_path, S_IFSOCK) == 0)
		fill(c, NTFSMAC_SETUP_SERVICE_RUNNING, NTFSMAC_SETUP_NO, NULL);
	else /* busy, hung, ended without removing it, or this user may not use it */
		fill(c, NTFSMAC_SETUP_SERVICE_RUNNING, NTFSMAC_SETUP_UNKNOWN, CAUSE_NO_ANSWER);

	fill(c, NTFSMAC_SETUP_DISK_ACCESS, NTFSMAC_SETUP_UNKNOWN, answered ? CAUSE_NOT_DETERMINED : CAUSE_NO_SERVICE);
}

/* ---- this Mac ---- */

static int real_macos_version(char *buf, size_t cap)
{
#if defined(__APPLE__)
	size_t n = cap;

	/* not SystemVersion.plist, which can give an old program a compatible, older number */
	return sysctlbyname("kern.osproductversion", buf, &n, NULL, 0) == 0 ? 0 : errno;
#else
	(void)buf;
	(void)cap;
	return ENOTSUP;
#endif
}

static int real_apple_silicon(bool *yes)
{
#if defined(__APPLE__)
	int v = 0;
	size_t n = sizeof v;

	/* of the Mac, not of this process: also 1 under Rosetta. An Intel Mac does not have the name. */
	if (sysctlbyname("hw.optional.arm64", &v, &n, NULL, 0) != 0 && errno != ENOENT)
		return errno;
	*yes = v == 1;
	return 0;
#else
	(void)yes;
	return ENOTSUP;
#endif
}

#if defined(__APPLE__)
#define EXT_WAIT_MS 3000u /* as the daemon's own question (main.c) */

static ntfsmac_doctor_ext_state ext_query(void *ctx, unsigned wait_ms)
{
	char *tool[] = NTFSMAC_EXT_QUERY_ARGV;
	char out[NTFSMAC_EXT_OUT_MAX];
	ntfsmac_helper_end end;

	(void)ctx;
	ntfsmac_helper_run(tool, wait_ms, out, sizeof out, &end);
	/* the question always ends as a failed mount */
	if (!end.output_ok || !end.reaped || !WIFEXITED(end.wst) || WEXITSTATUS(end.wst) == 0)
		return NTFSMAC_EXT_UNKNOWN;
	return ntfsmac_doctor_ext_parse(out, end.len);
}
#endif

/*
 * The question that the daemon asks as the user at the console (ARCHITECTURE.md section 8.4). The switch is per user,
 * so this process may ask it only when it runs as that user: the answer for root says nothing. And only in the session
 * of the screen: it is not known if FSKit gives a process in another session, such as one of ssh, the same answer. The
 * daemon asks with `launchctl asuser` for this reason.
 */
bool ntfsmac_setup_may_ask_ext(bool console, uid_t console_uid, uid_t uid, uid_t euid, bool graphic)
{
	return console && uid != 0 && uid == console_uid && euid == console_uid && graphic;
}

static int real_ext_state(void)
{
#if defined(__APPLE__)
	uid_t uid = 0;
	bool console = ntfsmac_console_uid(&uid);
	auditinfo_addr_t session;

	memset(&session, 0, sizeof session);
	if (getaudit_addr(&session, (int)sizeof session) != 0 ||
	    !ntfsmac_setup_may_ask_ext(console, uid, getuid(), geteuid(),
				       (session.ai_flags & AU_SESSION_FLAG_HAS_GRAPHIC_ACCESS) != 0))
		return NTFSMAC_EXT_UNKNOWN;
	return ntfsmac_ext_ask(ext_query, NULL, EXT_WAIT_MS, ntfsmac_mono_ms, ntfsmac_sleep_ms);
#else
	return NTFSMAC_EXT_UNKNOWN;
#endif
}

void ntfsmac_setup_check(const ntfsmac_setup_env *env, const char *reply,
			 ntfsmac_setup_result out[NTFSMAC_SETUP_COUNT])
{
	ntfsmac_setup_env e;
	checks c;
	bool answered;

	memset(&e, 0, sizeof e);
	if (env != NULL)
		e = *env;
#define DEFAULT(member, value) (e.member = e.member != NULL ? e.member : (value))
	DEFAULT(macos_version, real_macos_version);
	DEFAULT(apple_silicon, real_apple_silicon);
	DEFAULT(ext_state, real_ext_state);
	DEFAULT(fs_dir, NTFSMAC_FS_DIR_DEFAULT);
	DEFAULT(kext_dir, "/Library/Extensions");
	DEFAULT(lib_path, NTFSMAC_LIBFUSE_PATH);
	/* the paths of packaging/manifest.txt (U-CTL-SET-06) */
	DEFAULT(daemon_path, "/usr/local/libexec/ntfs-macos/ntfsmacd");
	DEFAULT(plist_path, "/Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist");
	DEFAULT(socket_path, NTFSMAC_CTL_SOCKET_PATH);
#undef DEFAULT

	memset(out, 0, NTFSMAC_SETUP_COUNT * sizeof out[0]);
	memset(&c, 0, sizeof c);
	c.out = out;
	c.env = &e;
	answered = take_reply(&c, reply);
	look_mac(&c);
	look_macfuse(&c);
	look_kext(&c);
	look_service(&c, answered);
}
