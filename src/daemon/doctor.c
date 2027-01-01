/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * `doctor` checks (docs/ARCHITECTURE.md section 3.4 `doctor` row, section 8.4
 * and the macFUSE row of the failure table in section 5): macFUSE version
 * and extension state, the root-only path of macFUSE's library (T-M7-50), other NTFS drivers
 * found, journal entries.
 *
 * Each check reports one or more findings with a fixed code. The CLI maps
 * codes to text. No finding carries a disk-derived string.
 *
 * Pure parts: version parse and compare, the plist string reader. File
 * system access is limited to the two directories and the library path in
 * ntfsmac_doctor_env (the library walk lstats each directory from `/` down),
 * so tests use temporary directories. All checks only read.
 */
#include "internal.h"
#include "trusted_file.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define PLIST_MAX_BYTES (256u * 1024u)

/* ---- pure helpers ---- */

static bool line_is(const char *l, size_t n, const char *want)
{
	return n == strlen(want) && memcmp(l, want, n) == 0;
}

/*
 * The answers of NTFSMAC_EXT_QUERY_ARGV (macOS 27.2, T-M7-163):
 *   on               "mount: Probing resource: <text>\nmount: Unable to invoke task\n"
 *   off              "Module <id> is disabled!\nmount: Unable to invoke task\n"
 *   not registered   "mount: Unable to invoke task\n", also for any other error of FSKit, so the caller asks
 *                    again; or only "mount: File system named <name> not found\n" (from the program text of
 *                    mount(8), not seen in a run)
 * <text> is a message of the system in the user's language, so it is not looked at. Lines of other
 * programs of the chain (launchctl, sudo) can come before; only "not registered" needs the output alone.
 */
ntfsmac_doctor_ext_state ntfsmac_doctor_ext_parse(const char *buf, size_t len)
{
	static const char off[] = "Module " NTFSMAC_EXT_MODULE_ID " is disabled!";
	static const char probing[] = "mount: Probing resource: ";
	static const char end[] = "mount: Unable to invoke task";
	static const char absent[] = "mount: File system named macfuse-local not found";
	unsigned n_off = 0, n_probing = 0, n_absent = 0, n_end = 0, n_other = 0;
	size_t i, n;

	if (buf == NULL || len == 0 || len > NTFSMAC_EXT_OUT_MAX || buf[len - 1] != '\n')
		return NTFSMAC_EXT_UNKNOWN;
	for (i = 0; i < len; i += n + 1) {
		const char *l = buf + i;

		n = (size_t)((const char *)memchr(l, '\n', len - i) - l); /* there is one: the last byte */
		if (line_is(l, n, off))
			n_off++;
		else if (line_is(l, n, end))
			n_end++;
		else if (line_is(l, n, absent))
			n_absent++;
		else if (n > sizeof probing - 1 && memcmp(l, probing, sizeof probing - 1) == 0)
			n_probing++;
		else
			n_other++;
	}
	if (n_absent == 1 && n_end + n_off + n_probing == 0)
		return NTFSMAC_EXT_NOT_FOUND;
	if (n_end != 1 || n_off + n_probing + n_absent > 1)
		return NTFSMAC_EXT_UNKNOWN;
	if (n_off == 1)
		return NTFSMAC_EXT_NOT_APPROVED;
	if (n_probing == 1)
		return NTFSMAC_EXT_ENABLED;
	return n_absent + n_other == 0 ? NTFSMAC_EXT_NOT_FOUND : NTFSMAC_EXT_UNKNOWN;
}

bool ntfsmac_version_parse(const char *s, ntfsmac_version *out)
{
	unsigned parts[3] = {0, 0, 0};
	unsigned n = 0;

	if (s == NULL || out == NULL)
		return false;
	for (;;) {
		unsigned long v = 0;
		unsigned digits = 0;

		while (*s >= '0' && *s <= '9') {
			v = v * 10 + (unsigned long)(*s - '0');
			if (++digits > 6)
				return false; /* absurdly long component */
			s++;
		}
		if (digits == 0)
			return false;
		parts[n++] = (unsigned)v;
		if (*s != '.' || n == 3)
			break;
		s++;
	}
	out->major = parts[0];
	out->minor = parts[1];
	out->patch = parts[2];
	return true;
}

int ntfsmac_version_cmp(const ntfsmac_version *a, const ntfsmac_version *b)
{
	if (a->major != b->major)
		return a->major < b->major ? -1 : 1;
	if (a->minor != b->minor)
		return a->minor < b->minor ? -1 : 1;
	if (a->patch != b->patch)
		return a->patch < b->patch ? -1 : 1;
	return 0;
}

static const char *find_bytes(const char *buf, size_t len, const char *needle)
{
	size_t n = strlen(needle);

	if (n == 0 || len < n)
		return NULL;
	for (size_t i = 0; i + n <= len; i++)
		if (memcmp(buf + i, needle, n) == 0)
			return buf + i;
	return NULL;
}

static bool is_xml_space(char c)
{
	return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

bool ntfsmac_plist_string(const char *buf, size_t len, const char *key, char *out, size_t cap)
{
	char pat[96];
	const char *p, *end, *val, *close;
	size_t vlen;
	int n;

	if (buf == NULL || key == NULL || out == NULL || cap == 0)
		return false;
	out[0] = '\0';
	n = snprintf(pat, sizeof pat, "<key>%s</key>", key);
	if (n < 0 || (size_t)n >= sizeof pat)
		return false;
	p = find_bytes(buf, len, pat);
	if (p == NULL)
		return false;
	p += n;
	end = buf + len;
	while (p < end && is_xml_space(*p))
		p++;
	if ((size_t)(end - p) < 8 || memcmp(p, "<string>", 8) != 0)
		return false;
	val = p + 8;
	close = find_bytes(val, (size_t)(end - val), "</string>");
	if (close == NULL)
		return false;
	vlen = (size_t)(close - val);
	if (vlen >= cap)
		return false;
	memcpy(out, val, vlen);
	out[vlen] = '\0';
	return true;
}

/* ---- file system checks ---- */

static bool join3(char *out, size_t cap, const char *a, const char *b, const char *c)
{
	int n = snprintf(out, cap, "%s/%s%s%s", a, b, c[0] != '\0' ? "/" : "", c);

	return n >= 0 && (size_t)n < cap;
}

static int emit(ntfsmac_doctor_cb cb, void *ctx, ntfsmac_doctor_code code, bool ok, long value)
{
	ntfsmac_doctor_finding f;

	f.code = (int)code;
	f.ok = ok;
	f.value = value;
	return cb != NULL ? cb(&f, ctx) : 0;
}

bool ntfsmac_macfuse_installed(const char *fs_dir)
{
	char path[PATH_MAX];
	struct stat st;

	if (fs_dir == NULL)
		fs_dir = NTFSMAC_FS_DIR_DEFAULT;
	return join3(path, sizeof path, fs_dir, "macfuse.fs", "") && stat(path, &st) == 0 &&
	       S_ISDIR(st.st_mode);
}

bool ntfsmac_macfuse_version(const char *fs_dir, ntfsmac_version *out)
{
	char path[PATH_MAX];
	char *buf;
	size_t len;
	char text[64];
	bool have_ver = false;

	if (out == NULL)
		return false;
	if (fs_dir == NULL)
		fs_dir = NTFSMAC_FS_DIR_DEFAULT;
	buf = malloc(PLIST_MAX_BYTES);
	if (buf != NULL && join3(path, sizeof path, fs_dir, "macfuse.fs", "Contents/Info.plist") &&
	    /* no rule for the owner and the mode: the version is only compared, nothing is run from this file */
	    ntfsmac_trusted_read(path, 0, NTFSMAC_TRUSTED_ANY_OWNER | NTFSMAC_TRUSTED_ANY_MODE, buf,
				 PLIST_MAX_BYTES, &len) == NTFSMAC_TRUSTED_OK) {
		have_ver = (ntfsmac_plist_string(buf, len, "CFBundleShortVersionString", text, sizeof text) ||
			    ntfsmac_plist_string(buf, len, "CFBundleVersion", text, sizeof text)) &&
			   ntfsmac_version_parse(text, out);
	}
	free(buf);
	return have_ver;
}

/* Returns non-zero when the callback asked to stop. */
static int check_macfuse(const ntfsmac_doctor_env *env, const char *fs_dir, ntfsmac_doctor_cb cb,
			 void *ctx)
{
	ntfsmac_version have, min = {NTFSMAC_MACFUSE_MIN_MAJOR, NTFSMAC_MACFUSE_MIN_MINOR,
				     NTFSMAC_MACFUSE_MIN_PATCH};
	bool have_ver;
	ntfsmac_doctor_ext_state ext = NTFSMAC_EXT_UNKNOWN;

	if (!ntfsmac_macfuse_installed(fs_dir))
		return emit(cb, ctx, NTFSMAC_DOCTOR_MACFUSE_INSTALLED, false, 0);
	if (emit(cb, ctx, NTFSMAC_DOCTOR_MACFUSE_INSTALLED, true, 0))
		return 1;

	have_ver = ntfsmac_macfuse_version(fs_dir, &have);
	if (emit(cb, ctx, NTFSMAC_DOCTOR_MACFUSE_VERSION,
		 have_ver && ntfsmac_version_cmp(&have, &min) >= 0,
		 have_ver ? (long)(have.major * 10000u + have.minor * 100u + have.patch) : 0))
		return 1;

	if (env->ext_fn != NULL)
		ext = env->ext_fn(env->ext_ctx);
	return emit(cb, ctx, NTFSMAC_DOCTOR_MACFUSE_EXTENSION, ext == NTFSMAC_EXT_ENABLED,
		    (long)ext);
}

/* ---- T-M7-50: the library every worker loads is root-only ---- */

static bool lib_fail(ntfsmac_lib_check *c, ntfsmac_lib_fail f, const char *bad, size_t n)
{
	if (n >= sizeof c->bad)
		n = sizeof c->bad - 1;
	memcpy(c->bad, bad, n);
	c->bad[n] = '\0';
	c->fail = f;
	return false;
}

static bool lib_owner_ok(const struct stat *st, uid_t owner)
{
	return (st->st_uid == 0 || st->st_uid == owner) && (st->st_mode & 022) == 0;
}

/* One directory of the walk, `p` cut at `end`: 1 passes, 0 missing (the walk ends), -1 failed. */
static int lib_dir_one(char *p, size_t end, uid_t owner, ntfsmac_lib_check *c)
{
	struct stat st;
	char keep = p[end];
	int r = 1;

	p[end] = '\0';
	if (lstat(p, &st) != 0) {
		if (errno == ENOENT)
			r = 0;
		else
			r = (lib_fail(c, NTFSMAC_LIB_UNREADABLE, p, end), -1);
	} else if (S_ISLNK(st.st_mode)) {
		r = (lib_fail(c, NTFSMAC_LIB_DIR_LINK, p, end), -1);
	} else if (!S_ISDIR(st.st_mode)) {
		r = (lib_fail(c, NTFSMAC_LIB_NOT_DIR, p, end), -1);
	} else if (!lib_owner_ok(&st, owner)) {
		r = (lib_fail(c, NTFSMAC_LIB_DIR_WRITABLE, p, end), -1);
	}
	p[end] = keep;
	return r;
}

/*
 * The directory `dir` (its first `len` bytes, absolute) walked from `/`: each component a real
 * directory of root or `owner`, not writable by group or others. A missing component ends the walk
 * with true, as root_only_chain does; what is below it is then missing too.
 */
static bool lib_dir_chain(const char *dir, size_t len, uid_t owner, ntfsmac_lib_check *c)
{
	char p[NTFSMAC_LIB_PATH_MAX];
	size_t i = 1;
	int r;

	if (len == 0 || len >= sizeof p || dir[0] != '/')
		return lib_fail(c, NTFSMAC_LIB_BAD_PATH, dir, len);
	memcpy(p, dir, len);
	p[len] = '\0';
	r = lib_dir_one(p, 1, owner, c);
	while (r == 1 && i < len) {
		size_t end = i;

		while (end < len && p[end] != '/')
			end++;
		/* a component is not empty, not `.` and not `..` */
		if (end == i || (end - i == 1 && p[i] == '.') ||
		    (end - i == 2 && p[i] == '.' && p[i + 1] == '.'))
			return lib_fail(c, NTFSMAC_LIB_BAD_PATH, p, len);
		r = lib_dir_one(p, end, owner, c);
		i = end + 1;
	}
	return r >= 0;
}

static size_t dir_len_of(const char *path)
{
	const char *slash = strrchr(path, '/');

	return slash == path ? 1 : (size_t)(slash - path);
}

bool ntfsmac_lib_root_only(const char *path, uid_t owner, ntfsmac_lib_check *out)
{
	ntfsmac_lib_check local;
	ntfsmac_lib_check *c = out != NULL ? out : &local;
	char target[NTFSMAC_LIB_PATH_MAX], link[NTFSMAC_LIB_PATH_MAX];
	const char *f = path;
	struct stat st;
	size_t plen, dlen;

	c->fail = NTFSMAC_LIB_OK;
	c->bad[0] = '\0';
	if (path == NULL)
		return lib_fail(c, NTFSMAC_LIB_BAD_PATH, "", 0);
	plen = strlen(path);
	if (plen < 2 || plen >= sizeof target || path[0] != '/' || path[plen - 1] == '/')
		return lib_fail(c, NTFSMAC_LIB_BAD_PATH, path, plen);
	dlen = dir_len_of(path);
	if (!lib_dir_chain(path, dlen, owner, c))
		return false;
	if (lstat(f, &st) != 0)
		return lib_fail(c, errno == ENOENT ? NTFSMAC_LIB_NOT_FILE : NTFSMAC_LIB_UNREADABLE, f, strlen(f));
	if (S_ISLNK(st.st_mode)) {
		ssize_t n = readlink(f, link, sizeof link - 1);
		size_t tlen;

		if (n < 0 || (size_t)n >= sizeof link - 1)
			return lib_fail(c, NTFSMAC_LIB_UNREADABLE, f, strlen(f));
		link[n] = '\0';
		if (link[0] == '/') {
			memcpy(target, link, (size_t)n + 1);
		} else if (n == 0 || strchr(link, '/') != NULL || strcmp(link, ".") == 0 ||
			   strcmp(link, "..") == 0) {
			return lib_fail(c, NTFSMAC_LIB_LINK_RELATIVE, f, strlen(f));
		} else {
			int k = snprintf(target, sizeof target, "%.*s/%s", (int)(dlen == 1 ? 0 : dlen), path, link);

			if (k < 0 || (size_t)k >= sizeof target)
				return lib_fail(c, NTFSMAC_LIB_BAD_PATH, f, strlen(f));
		}
		tlen = strlen(target);
		if (tlen < 2 || target[tlen - 1] == '/')
			return lib_fail(c, NTFSMAC_LIB_BAD_PATH, target, tlen);
		if (!lib_dir_chain(target, dir_len_of(target), owner, c))
			return false;
		f = target;
		if (lstat(f, &st) != 0)
			return lib_fail(c, errno == ENOENT ? NTFSMAC_LIB_NOT_FILE : NTFSMAC_LIB_UNREADABLE, f,
					strlen(f));
		if (S_ISLNK(st.st_mode))
			return lib_fail(c, NTFSMAC_LIB_LINK_TO_LINK, f, strlen(f));
	}
	if (!S_ISREG(st.st_mode))
		return lib_fail(c, NTFSMAC_LIB_NOT_FILE, f, strlen(f));
	if (!lib_owner_ok(&st, owner))
		return lib_fail(c, NTFSMAC_LIB_FILE_WRITABLE, f, strlen(f));
	return true;
}

const char *ntfsmac_lib_fail_name(ntfsmac_lib_fail f)
{
	switch (f) {
	case NTFSMAC_LIB_OK: return "ok";
	case NTFSMAC_LIB_BAD_PATH: return "is not a plain absolute path";
	case NTFSMAC_LIB_UNREADABLE: return "cannot be read";
	case NTFSMAC_LIB_DIR_LINK: return "is a symbolic link";
	case NTFSMAC_LIB_NOT_DIR: return "is not a directory";
	case NTFSMAC_LIB_DIR_WRITABLE: return "is a directory that a user other than root can change";
	case NTFSMAC_LIB_LINK_RELATIVE:
		return "is a symbolic link to a relative path that is not a name in its own directory";
	case NTFSMAC_LIB_LINK_TO_LINK: return "is a symbolic link (a link to a link is not followed)";
	case NTFSMAC_LIB_NOT_FILE: return "is missing or not a regular file";
	case NTFSMAC_LIB_FILE_WRITABLE: return "is a file that a user other than root can change";
	default: return "unknown";
	}
}

/* Only when the macFUSE bundle is there: a missing macFUSE is one problem, reported once. */
static int check_libfuse(const ntfsmac_doctor_env *env, const char *fs_dir, ntfsmac_doctor_cb cb,
			 void *ctx)
{
	ntfsmac_lib_check c;
	bool ok;

	if (!ntfsmac_macfuse_installed(fs_dir))
		return 0;
	ok = ntfsmac_lib_root_only(env->lib_path != NULL ? env->lib_path : NTFSMAC_LIBFUSE_PATH,
				   env->lib_owner, &c);
	return emit(cb, ctx, NTFSMAC_DOCTOR_LIBFUSE_ROOT_ONLY, ok, (long)c.fail);
}

static int check_conflicts(const char *fs_dir, ntfsmac_doctor_cb cb, void *ctx)
{
	ntfsmac_conflict_report r;
	static const struct {
		ntfsmac_conflict_kind kind;
		ntfsmac_doctor_code code;
	} map[] = {
		{NTFSMAC_CONFLICT_PARAGON, NTFSMAC_DOCTOR_CONFLICT_PARAGON},
		{NTFSMAC_CONFLICT_TUXERA, NTFSMAC_DOCTOR_CONFLICT_TUXERA},
		{NTFSMAC_CONFLICT_OTHER, NTFSMAC_DOCTOR_CONFLICT_OTHER},
	};

	if (ntfsmac_conflict_scan(fs_dir, &r) != NTFSMAC_DMN_OK)
		return emit(cb, ctx, NTFSMAC_DOCTOR_CONFLICT_UNREADABLE, false, 0);
	if (r.drivers_found == 0)
		return emit(cb, ctx, NTFSMAC_DOCTOR_CONFLICT_NONE, true, 0);
	for (size_t i = 0; i < sizeof map / sizeof map[0]; i++)
		if ((r.kind_mask & (1u << (unsigned)map[i].kind)) != 0 &&
		    emit(cb, ctx, map[i].code, false, 0))
			return 1;
	return 0;
}

typedef struct entry_count {
	const ntfsmac_doctor_env *env;
	unsigned long n;
} entry_count;

/* The entry of a session that is mounted read/write now was not left open (T-M7-150). */
static int count_entry(const ntfsmac_journal_entry *e, void *ctx)
{
	entry_count *c = ctx;

	if (e->state != NTFSMAC_JOURNAL_STATE_OPEN || c->env->in_use == NULL ||
	    !c->env->in_use(c->env->in_use_ctx, e))
		c->n++;
	return 0;
}

static int count_tomb(uint64_t serial, int64_t when, void *ctx)
{
	(void)serial;
	(void)when;
	(*(unsigned long *)ctx)++;
	return 0;
}

static int check_journal(const ntfsmac_doctor_env *env, const char *dir, ntfsmac_doctor_cb cb,
			 void *ctx)
{
	struct stat st;
	ntfsmac_journal *j = NULL;
	entry_count entries = {env, 0};
	unsigned long tombs = 0;
	unsigned skipped = 0;
	ntfsmac_journal_list_info info;
	size_t soft = env->journal_soft_max != 0 ? env->journal_soft_max : NTFSMAC_JOURNAL_SOFT_MAX;

	/* A missing directory is an empty journal, not an unreadable one. */
	if (lstat(dir, &st) != 0) {
		if (errno != ENOENT)
			return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, true, 0) ||
		       emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, true, 0) ||
		       emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, 0);
	}
	/*
	 * Doctor runs on the control thread, not on the journal queue: it must not
	 * remove the temporary file of a write in progress or create cleared/ (T-M7-42).
	 */
	if (ntfsmac_journal_open_ro(dir, &j) != NTFSMAC_JOURNAL_OK)
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
	/* A journal with more entries than one listing holds is not "unreadable" (T-M7-15). */
	if (ntfsmac_journal_list_ex(j, env->journal_list_max, count_entry, &entries, &info) !=
		    NTFSMAC_JOURNAL_OK ||
	    ntfsmac_journal_list_tombstones(j, count_tomb, &tombs) != NTFSMAC_JOURNAL_OK) {
		ntfsmac_journal_close(j);
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_UNREADABLE, false, 0);
	}
	skipped = info.skipped;
	ntfsmac_journal_close(j);
	if (emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_ENTRIES, entries.n == 0, (long)entries.n) ||
	    emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CORRUPT, skipped == 0, (long)skipped) ||
	    emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_CLEARED, true, (long)tombs))
		return 1;
	if (info.unlisted != 0 || info.found >= soft)
		return emit(cb, ctx, NTFSMAC_DOCTOR_JOURNAL_LARGE, false,
			    info.found > (size_t)LONG_MAX ? LONG_MAX : (long)info.found);
	return 0;
}

/* The last banner (T-M7-06): never sent is "unknown" (ok), not a failure. */
static int check_notify(ntfsmac_doctor_cb cb, void *ctx)
{
	ntfsmac_banner_outcome o = ntfsmac_banner_last();
	ntfsmac_doctor_finding f = ntfsmac_banner_finding(&o);

	return emit(cb, ctx, NTFSMAC_DOCTOR_NOTIFY_DELIVERY, f.ok, f.value);
}

/*
 * #9, owner decision 2026-11-26: writable mounts that the last restart left mounted because they
 * have a journal entry's name and are no entry's recorded mount. A count only: no path.
 */
static int check_left_mounted(ntfsmac_doctor_cb cb, void *ctx)
{
	size_t n = ntfsmac_reconcile_left_mounted();

	return emit(cb, ctx, NTFSMAC_DOCTOR_RECONCILE_LEFT_MOUNTED, n == 0, (long)n);
}

/*
 * T-M7-43: the last restart could not check every journal entry against the live mounts (the
 * journal or the mount table could not be read, or entries were skipped), so a mount it should
 * have counted may be missing from RECONCILE_LEFT_MOUNTED.
 */
static int check_reconcile_incomplete(ntfsmac_doctor_cb cb, void *ctx)
{
	size_t skipped = 0;
	bool inc = ntfsmac_reconcile_incomplete(&skipped);

	return emit(cb, ctx, NTFSMAC_DOCTOR_RECONCILE_INCOMPLETE, !inc,
		    !inc ? 0 : skipped > (size_t)LONG_MAX ? LONG_MAX : (long)skipped);
}

/* ---- T-M7-162: may the daemon read the devices of external disks? ---- */

static atomic_bool g_disk_refused;

void ntfsmac_disk_access_note(bool refused)
{
	atomic_store(&g_disk_refused, refused);
}

/*
 * 0, or the errno of an open of a file that macOS gives only to a program with Full Disk Access, whoever
 * runs it. Nothing is read from it.
 */
static int access_probe(void)
{
	int fd = open("/Library/Application Support/com.apple.TCC/TCC.db", O_RDONLY | O_CLOEXEC | O_NOFOLLOW);

	if (fd < 0)
		return errno;
	close(fd);
	return 0;
}

static int check_disk_access(const ntfsmac_doctor_env *env, ntfsmac_doctor_cb cb, void *ctx)
{
	int e = env->access_fn != NULL ? env->access_fn() : access_probe();
	ntfsmac_disk_access a = e == 0 ? NTFSMAC_ACCESS_OK : e == EPERM ? NTFSMAC_ACCESS_MISSING
									 : NTFSMAC_ACCESS_UNKNOWN;

	if (atomic_load(&g_disk_refused)) /* a fact about a disk counts more than the sign */
		a = NTFSMAC_ACCESS_REFUSED;
	return emit(cb, ctx, NTFSMAC_DOCTOR_DISK_ACCESS, a == NTFSMAC_ACCESS_OK || a == NTFSMAC_ACCESS_UNKNOWN,
		    (long)a);
}

ntfsmac_dmn_status ntfsmac_doctor_run_env(const ntfsmac_doctor_env *env, ntfsmac_doctor_cb cb,
					  void *ctx)
{
	static const ntfsmac_doctor_env defaults = {NULL, NULL, NULL, NULL, 0, 0, NULL, 0, NULL, NULL, NULL};
	const char *fs_dir, *journal_dir;

	if (cb == NULL)
		return NTFSMAC_DMN_E_INVAL;
	if (env == NULL)
		env = &defaults;
	fs_dir = env->fs_dir != NULL ? env->fs_dir : NTFSMAC_FS_DIR_DEFAULT;
	journal_dir = env->journal_dir != NULL ? env->journal_dir : NTFSMAC_JOURNAL_DEFAULT_DIR;

	if (check_macfuse(env, fs_dir, cb, ctx) || check_libfuse(env, fs_dir, cb, ctx) ||
	    check_conflicts(fs_dir, cb, ctx) ||
	    check_journal(env, journal_dir, cb, ctx) || check_notify(cb, ctx) ||
	    check_left_mounted(cb, ctx) || check_reconcile_incomplete(cb, ctx) ||
	    check_disk_access(env, cb, ctx))
		return NTFSMAC_DMN_OK; /* the callback stopped the run */
	return NTFSMAC_DMN_OK;
}
