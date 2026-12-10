/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-UEV-*: the per-session evidence of rule 3 of the clean-session proof (unmount_ev.c).
 * Found by T-M5-05 and its review: a bounded unmount that timed out, a stale session or another
 * disk must never make a later module death look like a clean unmount.
 */
#include "check.h"
#include "internal.h"

#include <stdbool.h>
#include <string.h>

static ntfsmac_unmount_ev session(uint64_t id)
{
	ntfsmac_unmount_ev e;

	ntfsmac_uev_begin(&e, id);
	return e;
}

/* A stand-in for the daemon's volume list, walked by ntfsmac_fuse_bind_target(). */
struct tvol {
	const struct tvol *next;
	const char *mountpoint; /* NULL: none */
	bool live;              /* Mounting or Mounted */
};

static const void *tvol_next(const void *p)
{
	return ((const struct tvol *)p)->next;
}

static const char *tvol_live_mountpoint(const void *p)
{
	const struct tvol *v = p;

	return v->live ? v->mountpoint : NULL;
}

static const ntfsmac_fuse_bind_ops tvol_ops = {tvol_next, tvol_live_mountpoint};

/* U-DMN-UEV-02 (T-M7-59): the volume a macFUSE disk is bound to. */
static void test_bind_target(void)
{
	struct tvol c = {NULL, "/Volumes/c", true};
	struct tvol b = {&c, "/Volumes/b", true};
	struct tvol a = {&b, "/Volumes/a", true};
	struct tvol dup = {NULL, "/Volumes/a", true};
	unsigned n = 99;

	/* exactly one match: that volume */
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/b", &n) == &b);
	CHECK_EQ_INT(n, 1);
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/c", NULL) == &c);
	/* no match */
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/d", &n) == NULL);
	CHECK_EQ_INT(n, 0);
	CHECK(ntfsmac_fuse_bind_target(NULL, &tvol_ops, "/Volumes/a", &n) == NULL);
	CHECK_EQ_INT(n, 0);
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, NULL, &n) == NULL);
	CHECK(ntfsmac_fuse_bind_target(&a, NULL, "/Volumes/a", &n) == NULL);
	/* a volume that is not Mounting or Mounted, or has no mount point, never matches */
	b.live = false;
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/b", &n) == NULL);
	CHECK_EQ_INT(n, 0);
	b.live = true;
	b.mountpoint = "";
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "", &n) == NULL);
	CHECK_EQ_INT(n, 0);
	b.mountpoint = "/Volumes/b";
	/* two volumes with the same path: ambiguous, bound to none (fail closed) */
	c.next = &dup;
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/a", &n) == NULL);
	CHECK_EQ_INT(n, 2);
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/b", &n) == &b); /* the others still bind */
	dup.live = false; /* the second one is gone: no longer ambiguous */
	CHECK(ntfsmac_fuse_bind_target(&a, &tvol_ops, "/Volumes/a", &n) == &a);
	CHECK_EQ_INT(n, 1);
#if defined(__APPLE__)
	/* macOS: the same path under normalisation is ambiguous too (NFD and NFC of one name) */
	{
		struct tvol nfd = {NULL, "/Volumes/xe\xCC\x81", true};
		struct tvol nfc = {&nfd, "/Volumes/x\xC3\xA9", true};
		struct tvol sup = {NULL, "/Volumes/x\xF0\x90\x81\x84\xCC\xA3", true}; /* U+10044 U+0323 */
		struct tvol dot = {&sup, "/Volumes/x\xE1\xB8\x8C", true};               /* U+1E0C */

		CHECK(ntfsmac_fuse_bind_target(&nfc, &tvol_ops, "/Volumes/x\xC3\xA9", &n) == NULL);
		CHECK_EQ_INT(n, 2);
		/* the volumes of the finding: each disk path matches its own volume only */
		CHECK(ntfsmac_fuse_bind_target(&dot, &tvol_ops, "/Volumes/x\xE1\xB8\x8C", &n) == &dot);
		CHECK_EQ_INT(n, 1);
		CHECK(ntfsmac_fuse_bind_target(&dot, &tvol_ops, "/Volumes/x\xF0\x90\x81\x84\xCC\xA3", &n) == &sup);
		CHECK_EQ_INT(n, 1);
	}
#endif
}

int main(void)
{
	ntfsmac_unmount_ev e;

	/* fresh session: nothing known, the wait goes on until its bound */
	e = session(7);
	CHECK(!ntfsmac_uev_have(&e));
	CHECK(ntfsmac_uev_wait_more(&e, 0, 5000, false));
	CHECK(ntfsmac_uev_wait_more(&e, 4950, 5000, false));
	CHECK(!ntfsmac_uev_wait_more(&e, 5000, 5000, false));
	CHECK(!ntfsmac_uev_wait_more(&e, 0, 5000, true)); /* the daemon is stopping */

	/* the request counts only for OK with no mount left */
	e = session(7);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_OK, false);
	CHECK(e.requested && ntfsmac_uev_have(&e));
	CHECK(!ntfsmac_uev_wait_more(&e, 0, 5000, false)); /* known: no wait */
	e = session(7);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_E_TIMEOUT, false); /* every unmount(2) got EBUSY */
	CHECK(!e.requested);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_E_BUSY, false);
	CHECK(!e.requested);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_E_STATE, false);
	CHECK(!e.requested);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_OK, true); /* OK but the mount is still there */
	CHECK(!e.requested);

	/* cleared again when a later call fails or the BUSY path runs */
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_OK, false);
	CHECK(e.requested);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_E_TIMEOUT, false);
	CHECK(!e.requested);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_OK, false);
	ntfsmac_uev_unmount_failed(&e);
	CHECK(!e.requested);

	/* the DA report: only the bound BSD name, only while the session is current */
	e = session(7);
	CHECK(!ntfsmac_uev_da_gone(&e, 7, "disk7s1")); /* nothing bound yet */
	CHECK(!ntfsmac_uev_bind(&e, 8, "disk7s1"));    /* another (newer) session is current */
	CHECK(!ntfsmac_uev_bind(&e, 7, ""));
	CHECK(ntfsmac_uev_bind(&e, 7, "disk7s1"));
	CHECK(!ntfsmac_uev_da_gone(&e, 7, "disk9s1")); /* another disk */
	CHECK(!ntfsmac_uev_da_gone(&e, 7, "disk7"));   /* the whole disk is not the bound one */
	CHECK(!ntfsmac_uev_da_gone(&e, 8, "disk7s1")); /* the volume has a newer session */
	CHECK(!ntfsmac_uev_da_gone(&e, 0, "disk7s1")); /* no session */
	CHECK(!e.da_seen);
	CHECK(ntfsmac_uev_da_gone(&e, 7, "disk7s1"));
	CHECK(e.da_seen && ntfsmac_uev_have(&e));
	CHECK(!ntfsmac_uev_wait_more(&e, 0, 5000, false));

	/* the DA report arriving before the bind of a later session cannot count for it */
	e = session(7);
	CHECK(ntfsmac_uev_bind(&e, 7, "disk7s1"));
	ntfsmac_uev_reset(&e); /* teardown */
	CHECK(!ntfsmac_uev_da_gone(&e, 0, "disk7s1"));
	CHECK(!ntfsmac_uev_bind(&e, 0, "disk7s1"));
	ntfsmac_uev_begin(&e, 9); /* the next attach resets everything */
	CHECK(!e.requested && !e.da_seen && e.fuse_bsd[0] == '\0');
	CHECK(!ntfsmac_uev_da_gone(&e, 9, "disk7s1")); /* the old session's disk: not bound */

	/* U-DMN-UEV-01 (T-M7-59): a bound disk is never replaced by another disk for the same session */
	e = session(7);
	CHECK(ntfsmac_uev_bind(&e, 7, "disk7s1"));
	CHECK(ntfsmac_uev_bind(&e, 7, "disk7s1")); /* the same disk again: no change */
	CHECK(!ntfsmac_uev_bind(&e, 7, "disk9s1")); /* another disk: refused */
	CHECK(strcmp(e.fuse_bsd, "disk7s1") == 0);
	CHECK(!ntfsmac_uev_da_gone(&e, 7, "disk9s1")); /* its disappearance is no evidence */
	CHECK(!e.da_seen && !ntfsmac_uev_have(&e));
	CHECK(ntfsmac_uev_da_gone(&e, 7, "disk7s1")); /* the first disk still counts */
	CHECK(e.da_seen);
	ntfsmac_uev_begin(&e, 8); /* a new session may bind another disk */
	CHECK(ntfsmac_uev_bind(&e, 8, "disk9s1"));

	test_bind_target();

	/* attach and teardown reset a session that had both */
	e = session(7);
	ntfsmac_uev_note_unmount_call(&e, NTFSMAC_DMN_OK, false);
	CHECK(ntfsmac_uev_bind(&e, 7, "disk7s1") && ntfsmac_uev_da_gone(&e, 7, "disk7s1"));
	ntfsmac_uev_reset(&e);
	CHECK(!ntfsmac_uev_have(&e) && e.session_id == 0);

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}
