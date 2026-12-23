/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Restart reconciliation (T-M4-05; docs/ARCHITECTURE.md section 7, row
 * "ntfsmacd crash", and section 3.5).
 *
 * When the daemon starts it looks at the session journal and at the live
 * mounts. For each journal entry it decides one of:
 *
 *   KEEP_ENTRY      no writable live mount belongs to the entry. The entry
 *                   stays. The next mount of that volume is read-only.
 *   READOPT         one writable mount, served by a live worker, and the
 *                   entry says the dirty marker was set (or the marker step
 *                   is off). The daemon takes the mount over. The read end of
 *                   the session channel died with the old daemon, so this
 *                   session can never be proven clean: the entry and the
 *                   marker stay when it ends.
 *   FORCE_UNMOUNT   a writable mount exists but it cannot be re-adopted
 *                   (no live worker, an inconsistent entry, or the mount
 *                   cannot be told apart from another one). The daemon
 *                   unmounts it with the forced path. The entry stays.
 *
 * This module never removes or changes a journal entry. Only the four paths
 * of section 3.5 remove entries, and none of them is a restart.
 *
 * How a mount is tied to an entry (T-M7-12): the daemon created the mount
 * point /Volumes/<leaf> from the sanitised label (section 4.1 step 7), and the
 * entry holds the same sanitised label, so the leaf must be the label, or the
 * label followed by " 2" to " 99". A label is chosen by whoever made the disk,
 * so the name alone proves nothing: once the worker's mount appeared, the
 * daemon recorded in the entry what the kernel says about it in struct statfs
 * (owner, f_fsid, f_mntfromname; no path walk, root never looks inside the
 * served file system, section 4.1 step 8), and a live mount belongs to the
 * entry only when all three are the same now. An entry without that record
 * (format 1, or a daemon that stopped before writing it) matches no mount: its
 * mount is left alone and logged. Two entries that claim one mount remain
 * ambiguous; ambiguity is resolved towards safety: such a writable mount is
 * force-unmounted, never re-adopted. The entry stays in every case, so the
 * volume is read-only on the next mount.
 *
 * The decision code is pure. Only ntfsmac_reconcile_list_mounts() calls the
 * system, and only on macOS; ntfsmac_reconcile_run_with() logs.
 */
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "internal.h"
#include "mountwatch.h"
#include "ntfsmac/log.h"
#include "sanitize.h"

#define VOLUMES_PREFIX "/Volumes/"
#define VOLUMES_PREFIX_LEN (sizeof(VOLUMES_PREFIX) - 1u)

/* ------------------------------------------------------------------ */
/* Pure decision logic                                                 */
/* ------------------------------------------------------------------ */

/* The label the mount-point leaf was built from (section 4.1 step 7). */
static size_t entry_leaf_base(const ntfsmac_journal_entry *e, char *out, size_t cap)
{
	size_t n = strnlen(e->label, sizeof e->label);

	if (n == 0 || n >= cap) {
		/* An empty label gets the fallback leaf of ADR-016. */
		return ntfsmac_label_sanitize("", 0, e->serial, out, cap);
	}
	memcpy(out, e->label, n);
	out[n] = '\0';
	return n;
}

/* "2" to "99", no leading zero. */
static bool suffix_2_to_99(const char *s)
{
	if (s[0] < '0' || s[0] > '9')
		return false;
	if (s[1] == '\0')
		return s[0] >= '2';
	if (s[1] < '0' || s[1] > '9' || s[2] != '\0')
		return false;
	return s[0] != '0';
}

bool ntfsmac_reconcile_name_matches(const ntfsmac_journal_entry *e, const char *mount_point)
{
	char base[NTFSMAC_LABEL_PART_SIZE];
	size_t base_len;
	const char *leaf;

	if (e == NULL || mount_point == NULL)
		return false;
	if (strncmp(mount_point, VOLUMES_PREFIX, VOLUMES_PREFIX_LEN) != 0)
		return false;
	leaf = mount_point + VOLUMES_PREFIX_LEN;
	if (strchr(leaf, '/') != NULL)
		return false;
	base_len = entry_leaf_base(e, base, sizeof base);
	if (base_len == 0)
		return false;
	if (strncmp(leaf, base, base_len) != 0)
		return false;
	if (leaf[base_len] == '\0')
		return true;
	return leaf[base_len] == ' ' && suffix_2_to_99(leaf + base_len + 1);
}

bool ntfsmac_reconcile_mount_matches(const ntfsmac_journal_entry *e, const ntfsmac_live_mount *m)
{
	if (e == NULL || m == NULL || !ntfsmac_reconcile_name_matches(e, m->mount_point))
		return false;
	/* The name is steered by a disk label; only what the kernel says about the mount counts. */
	return e->has_mount && !e->legacy && m->owner == e->mount_owner && m->fsid == e->mount_fsid &&
	       m->from[0] != '\0' && strcmp(m->from, e->mount_from) == 0;
}

bool ntfsmac_reconcile_left_alone(const ntfsmac_journal_entry *entries, size_t n_entries,
				  const ntfsmac_live_mount *m)
{
	size_t i;
	bool named = false;

	if (m == NULL || m->read_only || (n_entries != 0 && entries == NULL))
		return false;
	for (i = 0; i < n_entries; i++) {
		if (ntfsmac_reconcile_mount_matches(&entries[i], m))
			return false; /* the session's own mount: the plan acts on it */
		if (ntfsmac_reconcile_name_matches(&entries[i], m->mount_point))
			named = true;
	}
	return named;
}

size_t ntfsmac_reconcile_count_left(const ntfsmac_journal_entry *entries, size_t n_entries,
				    const ntfsmac_live_mount *mounts, size_t n_mounts)
{
	size_t i, n = 0;

	if (mounts == NULL)
		return 0;
	for (i = 0; i < n_mounts; i++)
		if (ntfsmac_reconcile_left_alone(entries, n_entries, &mounts[i]))
			n++;
	return n;
}

static pthread_mutex_t g_left_mu = PTHREAD_MUTEX_INITIALIZER;
static size_t g_left_mounted;

void ntfsmac_reconcile_set_left_mounted(size_t n)
{
	pthread_mutex_lock(&g_left_mu);
	g_left_mounted = n;
	pthread_mutex_unlock(&g_left_mu);
}

size_t ntfsmac_reconcile_left_mounted(void)
{
	size_t n;

	pthread_mutex_lock(&g_left_mu);
	n = g_left_mounted;
	pthread_mutex_unlock(&g_left_mu);
	return n;
}

static bool g_incomplete;
static size_t g_skipped;

void ntfsmac_reconcile_set_incomplete(bool incomplete, size_t skipped)
{
	pthread_mutex_lock(&g_left_mu);
	g_incomplete = incomplete;
	g_skipped = incomplete ? skipped : 0;
	pthread_mutex_unlock(&g_left_mu);
}

bool ntfsmac_reconcile_incomplete(size_t *skipped)
{
	bool on;

	pthread_mutex_lock(&g_left_mu);
	on = g_incomplete;
	if (skipped != NULL)
		*skipped = g_skipped;
	pthread_mutex_unlock(&g_left_mu);
	return on;
}

bool ntfsmac_reconcile_mount_may_come(const ntfsmac_journal_entry *e)
{
	if (e == NULL)
		return false;
	/* The worker starts only after `pending`; without a record its mount was never seen. */
	return (e->marker == NTFSMAC_JOURNAL_MARKER_SET || e->marker == NTFSMAC_JOURNAL_MARKER_PENDING) &&
	       (!e->has_mount || e->legacy);
}

bool ntfsmac_reconcile_mount_may_return(const ntfsmac_journal_entry *e, int64_t boot)
{
	/*
	 * `updated` was stamped when the mount was recorded, or later. macOS moves the time of the start when the
	 * clock is set, so the two compare unless the clock jumped by more than the Mac had been up.
	 */
	return e != NULL && e->has_mount && !e->legacy && e->updated >= boot;
}

static bool live_session(const ntfsmac_reconcile_live *live, size_t n_live, uint64_t session_id)
{
	size_t k;

	for (k = 0; session_id != 0 && k < n_live; k++)
		if (live[k].session_id == session_id)
			return true;
	return false;
}

static bool live_mount_point(const ntfsmac_reconcile_live *live, size_t n_live, const char *path)
{
	size_t k;

	for (k = 0; k < n_live; k++)
		if (live[k].mount_point[0] != '\0' &&
		    strncmp(live[k].mount_point, path, sizeof live[k].mount_point) == 0)
			return true;
	return false;
}

size_t ntfsmac_reconcile_drop_live(ntfsmac_journal_entry *entries, size_t *n_entries,
				   ntfsmac_live_mount *mounts, size_t *n_mounts,
				   const ntfsmac_reconcile_live *live, size_t n_live)
{
	size_t i, kept, dropped = 0;

	if (live == NULL || n_live == 0)
		return 0;
	if (entries != NULL && n_entries != NULL) {
		for (i = 0, kept = 0; i < *n_entries; i++) {
			if (live_session(live, n_live, entries[i].session_id)) {
				dropped++;
				continue;
			}
			if (kept != i)
				entries[kept] = entries[i];
			kept++;
		}
		*n_entries = kept;
	}
	if (mounts != NULL && n_mounts != NULL) {
		for (i = 0, kept = 0; i < *n_mounts; i++) {
			if (live_mount_point(live, n_live, mounts[i].mount_point)) {
				dropped++;
				continue;
			}
			if (kept != i)
				mounts[kept] = mounts[i];
			kept++;
		}
		*n_mounts = kept;
	}
	return dropped;
}

void ntfsmac_mount_from_copy(char *dst, size_t cap, const char *src, size_t srcsize)
{
	size_t n, i;

	if (dst == NULL || cap == 0)
		return;
	dst[0] = '\0';
	if (src == NULL)
		return;
	n = strnlen(src, srcsize);
	if (n == 0 || n >= cap)
		return;
	for (i = 0; i < n; i++)
		if ((unsigned char)src[i] < 0x20 || (unsigned char)src[i] > 0x7e)
			return;
	memcpy(dst, src, n);
	dst[n] = '\0';
}

/*
 * Entry facts that allow re-adoption of a writable session. `pending`: the
 * worker starts only after `volmark set`, so a live writable mount with
 * `pending` is inconsistent. `failed`: that session was to be read-only.
 */
static bool marker_allows_readopt(const ntfsmac_journal_entry *e)
{
	return e->marker == NTFSMAC_JOURNAL_MARKER_SET ||
	       e->marker == NTFSMAC_JOURNAL_MARKER_NONE;
}

static void put_item(ntfsmac_reconcile_item *it, size_t entry, ntfsmac_reconcile_action a,
		     long mount)
{
	it->entry_index = entry;
	it->action = a;
	it->mount_index = mount;
}

size_t ntfsmac_reconcile_plan(const ntfsmac_journal_entry *entries, size_t n_entries,
			      const ntfsmac_live_mount *mounts, size_t n_mounts,
			      ntfsmac_reconcile_item *items, size_t cap)
{
	size_t out = 0;
	size_t i, m;
	unsigned char *emitted;
	unsigned *claims;

	if (n_entries == 0 || entries == NULL || items == NULL)
		return 0;
	if (n_mounts != 0 && mounts == NULL)
		return 0;
	if (n_entries + n_mounts > cap)
		return 0;

	emitted = calloc(n_mounts != 0 ? n_mounts : 1, 1);
	claims = calloc(n_mounts != 0 ? n_mounts : 1, sizeof *claims);
	if (emitted == NULL || claims == NULL) {
		free(emitted);
		free(claims);
		return 0;
	}

	/* How many entries claim each mount. */
	for (i = 0; i < n_entries; i++)
		for (m = 0; m < n_mounts; m++)
			if (ntfsmac_reconcile_mount_matches(&entries[i], &mounts[m]))
				claims[m]++;

	for (i = 0; i < n_entries; i++) {
		size_t candidates = 0, writable = 0, first_writable = 0;
		size_t before = out;

		for (m = 0; m < n_mounts; m++) {
			if (!ntfsmac_reconcile_mount_matches(&entries[i], &mounts[m]))
				continue;
			candidates++;
			if (!mounts[m].read_only) {
				if (writable == 0)
					first_writable = m;
				writable++;
			}
		}

		if (writable == 0) {
			/* No mount, or only read-only mounts: nothing to adopt. */
			put_item(&items[out++], i, NTFSMAC_RECONCILE_KEEP_ENTRY, -1);
			continue;
		}

		if (candidates == 1 && claims[first_writable] == 1 &&
		    mounts[first_writable].worker_pid > 0 && marker_allows_readopt(&entries[i])) {
			put_item(&items[out++], i, NTFSMAC_RECONCILE_READOPT, (long)first_writable);
			emitted[first_writable] = 1;
			continue;
		}

		for (m = 0; m < n_mounts; m++) {
			if (mounts[m].read_only || emitted[m] ||
			    !ntfsmac_reconcile_mount_matches(&entries[i], &mounts[m]))
				continue;
			put_item(&items[out++], i, NTFSMAC_RECONCILE_FORCE_UNMOUNT, (long)m);
			emitted[m] = 1;
		}
		if (out == before) {
			/* Every writable mount was already taken by another entry. */
			put_item(&items[out++], i, NTFSMAC_RECONCILE_KEEP_ENTRY, -1);
		}
	}

	free(emitted);
	free(claims);
	return out;
}

/* ------------------------------------------------------------------ */
/* Run                                                                 */
/* ------------------------------------------------------------------ */

typedef struct collect {
	ntfsmac_journal_entry *v;
	size_t n;
	size_t cap;
	bool oom;
} collect;

static int collect_entry(const ntfsmac_journal_entry *e, void *ctx)
{
	collect *c = ctx;

	if (c->n == c->cap) {
		size_t ncap = c->cap != 0 ? c->cap * 2 : 8;
		ntfsmac_journal_entry *nv = realloc(c->v, ncap * sizeof *nv);

		if (nv == NULL) {
			c->oom = true;
			return 1;
		}
		c->v = nv;
		c->cap = ncap;
	}
	c->v[c->n++] = *e;
	return 0;
}

ntfsmac_dmn_status ntfsmac_reconcile_run_with(ntfsmac_journal *j,
					      const ntfsmac_live_mount *mounts,
					      size_t n_mounts, ntfsmac_reconcile_cb cb,
					      void *ctx)
{
	return ntfsmac_reconcile_run_limit(j, mounts, n_mounts, 0, cb, ctx, NULL, NULL);
}

ntfsmac_dmn_status ntfsmac_reconcile_run_limit(ntfsmac_journal *j,
					       const ntfsmac_live_mount *mounts,
					       size_t n_mounts, size_t max_items,
					       ntfsmac_reconcile_cb cb, void *ctx,
					       size_t *unlisted, size_t *skipped)
{
	ntfsmac_reconcile_opts o;
	ntfsmac_reconcile_out out;
	ntfsmac_dmn_status st;

	memset(&o, 0, sizeof o);
	o.max_items = max_items;
	st = ntfsmac_reconcile_run_opts(j, mounts, n_mounts, &o, cb, ctx, &out);
	if (unlisted != NULL)
		*unlisted = out.unlisted;
	if (skipped != NULL)
		*skipped = out.skipped;
	return st;
}

/* The decision over entries and mounts that the caller may change (the later looks filter them). */
static ntfsmac_dmn_status run_core(ntfsmac_journal *j, ntfsmac_live_mount *mounts, size_t n_mounts,
				   const ntfsmac_reconcile_opts *o, ntfsmac_reconcile_cb cb, void *ctx,
				   ntfsmac_reconcile_out *out, bool *listed)
{
	collect c = {NULL, 0, 0, false};
	ntfsmac_reconcile_item *items;
	size_t n_items, i;
	ntfsmac_journal_status js;
	ntfsmac_journal_list_info info;

	*listed = false;
	js = ntfsmac_journal_list_ex(j, o->max_items, collect_entry, &c, &info);
	if (c.oom || js != NTFSMAC_JOURNAL_OK) {
		free(c.v);
		return NTFSMAC_DMN_E_IO;
	}
	*listed = true;
	out->unlisted = info.unlisted;
	out->skipped = info.skipped;
	if (info.unlisted != 0) {
		/* Reconcile what was read; the rest keep their entries and are decided by their identity. */
		NTFSMAC_LOGW("restart reconciliation: the journal has %zu entries, %zu were not listed "
			     "(over the bound of one listing); reconciling the %zu that were. "
			     "`ntfsmac doctor` names `journal-clear`",
			     info.found, info.unlisted, c.n);
	}
	if (info.skipped != 0) {
		/* T-M7-43: the session of such an entry is neither planned nor counted; `doctor` says so. */
		NTFSMAC_LOGW("restart reconciliation: %u journal entries could not be read; their volumes "
			     "are not checked against the live mounts (`ntfsmac doctor` reports it)",
			     info.skipped);
	}
	/* The later looks leave out what this daemon runs now: its entries and its mount points. */
	(void)ntfsmac_reconcile_drop_live(c.v, &c.n, mounts, &n_mounts, o->live, o->n_live);
	if (o->back) {
		size_t kept = 0;

		for (i = 0; i < c.n; i++)
			if (ntfsmac_reconcile_mount_may_return(&c.v[i], o->boot))
				c.v[kept++] = c.v[i];
		c.n = kept;
	}
	if (c.n == 0) {
		free(c.v);
		return NTFSMAC_DMN_OK;
	}
	for (i = 0; i < c.n; i++) {
		if (ntfsmac_reconcile_mount_may_come(&c.v[i]))
			out->late++;
		if (ntfsmac_reconcile_mount_may_return(&c.v[i], o->boot))
			out->back++;
	}

	items = calloc(c.n + n_mounts, sizeof *items);
	if (items == NULL) {
		free(c.v);
		return NTFSMAC_DMN_E_IO;
	}
	/*
	 * A writable mount that has an entry's name and is no entry's session mount: say why it
	 * stays, and keep the count for `doctor`, `status` and the notification (owner decision
	 * 2026-11-26: it is left mounted, with a warning). Not in the look for mounts that came back.
	 */
	for (i = 0; !o->back && i < n_mounts; i++)
		if (ntfsmac_reconcile_left_alone(c.v, c.n, &mounts[i]))
			NTFSMAC_LOGW("reconcile: %s has the name of a journal entry but is not that "
				     "session's mount (owner, id or source differ, or none was "
				     "recorded): left mounted; the entry stays",
				     mounts[i].mount_point);
	out->left_mounted = o->back ? 0 : ntfsmac_reconcile_count_left(c.v, c.n, mounts, n_mounts);
	n_items = ntfsmac_reconcile_plan(c.v, c.n, mounts, n_mounts, items, c.n + n_mounts);
	if (n_items > c.n + n_mounts) /* the plan writes no more than its capacity */
		n_items = c.n + n_mounts;
	/*
	 * A cut listing does not show every entry, so a mount that looks claimed by one entry only may
	 * be claimed by an unlisted one too (the "only one claim" rule of the plan cannot be checked).
	 * No mount is adopted then: each READOPT becomes FORCE_UNMOUNT, the fail-closed choice.
	 */
	for (i = 0; info.unlisted != 0 && i < n_items; i++)
		if (items[i].action == NTFSMAC_RECONCILE_READOPT)
			items[i].action = NTFSMAC_RECONCILE_FORCE_UNMOUNT;
	for (i = 0; i < n_items; i++) {
		const ntfsmac_reconcile_item *it = &items[i];
		const ntfsmac_live_mount *m = it->mount_index >= 0 ? &mounts[it->mount_index] : NULL;

		if (cb(&c.v[it->entry_index], it->action, m, ctx) != 0)
			break;
	}
	free(items);
	free(c.v);
	return n_items != 0 ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_IO;
}

/*
 * The counts that `doctor` and `status` show. The first look replaces them; the second keeps the
 * larger left-mounted count and an incomplete mark of either look.
 */
static void publish(const ntfsmac_reconcile_opts *o, ntfsmac_dmn_status st, bool listed,
		    const ntfsmac_reconcile_out *out)
{
	bool inc = st != NTFSMAC_DMN_OK || out->skipped != 0;
	size_t skipped = out->skipped; /* 0 for a run that could not list the journal */
	size_t prev_skipped = 0;

	if (!o->second) {
		/* A run that could not list the journal leaves the count of mounts as it was. */
		if (listed)
			ntfsmac_reconcile_set_left_mounted(out->left_mounted);
		ntfsmac_reconcile_set_incomplete(inc, skipped);
		return;
	}
	if (listed && out->left_mounted > ntfsmac_reconcile_left_mounted())
		ntfsmac_reconcile_set_left_mounted(out->left_mounted);
	if (ntfsmac_reconcile_incomplete(&prev_skipped)) {
		inc = true;
		if (prev_skipped > skipped)
			skipped = prev_skipped;
	}
	ntfsmac_reconcile_set_incomplete(inc, skipped);
}

ntfsmac_dmn_status ntfsmac_reconcile_run_opts(ntfsmac_journal *j, const ntfsmac_live_mount *mounts,
					      size_t n_mounts, const ntfsmac_reconcile_opts *opts,
					      ntfsmac_reconcile_cb cb, void *ctx,
					      ntfsmac_reconcile_out *out)
{
	ntfsmac_reconcile_opts none;
	ntfsmac_reconcile_out local;
	ntfsmac_live_mount *copy = NULL;
	ntfsmac_dmn_status st;
	bool listed = false;

	if (out == NULL)
		out = &local;
	memset(out, 0, sizeof *out);
	if (opts == NULL) {
		memset(&none, 0, sizeof none);
		opts = &none;
	}
	if (j == NULL || cb == NULL || (n_mounts != 0 && mounts == NULL))
		return NTFSMAC_DMN_E_INVAL;
	if (n_mounts != 0) {
		/* the filter of the later looks changes the list: work on a copy */
		copy = malloc(n_mounts * sizeof *copy);
		if (copy == NULL) {
			publish(opts, NTFSMAC_DMN_E_IO, false, out);
			return NTFSMAC_DMN_E_IO;
		}
		memcpy(copy, mounts, n_mounts * sizeof *copy);
	}
	st = run_core(j, copy, n_mounts, opts, cb, ctx, out, &listed);
	free(copy);
	publish(opts, st, listed, out);
	return st;
}

ntfsmac_dmn_status ntfsmac_reconcile_run_live(ntfsmac_journal *j, const ntfsmac_reconcile_opts *opts,
					      ntfsmac_reconcile_cb cb, void *ctx,
					      ntfsmac_reconcile_out *out)
{
	ntfsmac_live_mount *mounts = NULL;
	size_t n = 0;
	ntfsmac_dmn_status st;
	ntfsmac_reconcile_opts none;

	if (out != NULL)
		memset(out, 0, sizeof *out);
	if (j == NULL || cb == NULL)
		return NTFSMAC_DMN_E_INVAL;
	if (opts == NULL) {
		memset(&none, 0, sizeof none);
		opts = &none;
	}
	st = ntfsmac_reconcile_list_mounts(&mounts, &n);
	if (st != NTFSMAC_DMN_OK) {
		/* No table, no decision: the entries stay, and `doctor` and `status` say the run failed. */
		ntfsmac_reconcile_out failed;

		memset(&failed, 0, sizeof failed);
		publish(opts, st, false, &failed);
		return st;
	}
	st = ntfsmac_reconcile_run_opts(j, mounts, n, opts, cb, ctx, out);
	free(mounts);
	return st;
}

ntfsmac_dmn_status ntfsmac_reconcile_run(ntfsmac_journal *j, ntfsmac_reconcile_cb cb,
					 void *ctx)
{
	return ntfsmac_reconcile_run_live(j, NULL, cb, ctx, NULL);
}

/* ------------------------------------------------------------------ */
/* Platform: list the live mounts                                      */
/* ------------------------------------------------------------------ */

#if defined(__APPLE__)

#include <sys/mount.h>
#include <sys/param.h>

/*
 * Only macFUSE mounts are looked at (ntfsmac_mw_fstype_is_fuse(), the list of the mount watcher). A
 * mount with another type name is never touched, so an APFS volume that has the same name as an
 * NTFS label cannot be unmounted by mistake.
 */
ntfsmac_dmn_status ntfsmac_reconcile_list_mounts(ntfsmac_live_mount **out, size_t *n)
{
	struct statfs *fs = NULL;
	ntfsmac_live_mount *v;
	int got = 0, i;
	size_t used = 0;
	ntfsmac_dmn_status st;

	if (out == NULL || n == NULL)
		return NTFSMAC_DMN_E_INVAL;
	*out = NULL;
	*n = 0;

	/* T-M7-43: the reader of the mount watcher, which cannot leave out rows of a growing table */
	st = ntfsmac_mounts_read(&fs, &got);
	if (st != NTFSMAC_DMN_OK)
		return st;
	if (got == 0) {
		free(fs);
		return NTFSMAC_DMN_OK;
	}
	v = calloc((size_t)got, sizeof *v);
	if (v == NULL) {
		free(fs);
		return NTFSMAC_DMN_E_IO;
	}
	for (i = 0; i < got; i++) {
		size_t len = strnlen(fs[i].f_mntonname, sizeof fs[i].f_mntonname);

		if (!ntfsmac_mw_fstype_is_fuse(fs[i].f_fstypename))
			continue;
		if (len >= sizeof v[used].mount_point)
			continue;
		if (strncmp(fs[i].f_mntonname, VOLUMES_PREFIX, VOLUMES_PREFIX_LEN) != 0)
			continue;
		memcpy(v[used].mount_point, fs[i].f_mntonname, len);
		v[used].mount_point[len] = '\0';
		v[used].read_only = (fs[i].f_flags & MNT_RDONLY) != 0;
		v[used].owner = (uint32_t)fs[i].f_owner;
		memcpy(&v[used].fsid, &fs[i].f_fsid, sizeof v[used].fsid);
		ntfsmac_mount_from_copy(v[used].from, sizeof v[used].from, fs[i].f_mntfromname,
					sizeof fs[i].f_mntfromname);
		/*
		 * No worker is looked up. Finding the process that serves a mount
		 * needs the process table and the worker's arguments, and a wrong
		 * guess would re-adopt a session we cannot vouch for. With
		 * worker_pid 0 every writable mount is force-unmounted, which is
		 * the fallback that section 7 allows. A later task may fill this.
		 */
		v[used].worker_pid = 0;
		used++;
	}
	free(fs);
	if (used == 0) {
		free(v);
		return NTFSMAC_DMN_OK;
	}
	*out = v;
	*n = used;
	return NTFSMAC_DMN_OK;
}

#else /* !__APPLE__ */

ntfsmac_dmn_status ntfsmac_reconcile_list_mounts(ntfsmac_live_mount **out, size_t *n)
{
	if (out != NULL)
		*out = NULL;
	if (n != NULL)
		*n = 0;
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif
