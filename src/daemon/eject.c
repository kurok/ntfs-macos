/* SPDX-License-Identifier: GPL-2.0-or-later */
/* The rule for the eject of the whole disk, see eject.h. */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include "eject.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "da_filter.h"
#include "mounts.h"
#include "reason_text.h"

#if defined(__APPLE__)
#include <sys/mount.h>
#include <sys/param.h>
#endif

void ntfsmac_eject_begin(ntfsmac_eject_ask *a, const char *media_path)
{
	memset(a, 0, sizeof *a);
	snprintf(a->media_path, sizeof a->media_path, "%s", media_path != NULL ? media_path : "");
}

void ntfsmac_eject_bind(ntfsmac_eject_ask *a, const char *fuse_bsd)
{
	if (a->fuse_bsd[0] == '\0' && ntfsmac_da_bsd_name_valid(fuse_bsd) && strlen(fuse_bsd) < sizeof a->fuse_bsd)
		strcpy(a->fuse_bsd, fuse_bsd);
}

bool ntfsmac_eject_note(ntfsmac_eject_ask *a, const char *bsd, bool listed, uint64_t now_ms)
{
	if (!listed || a->gone || a->fuse_bsd[0] == '\0' || bsd == NULL || strcmp(a->fuse_bsd, bsd) != 0)
		return false;
	a->asked = true;
	a->in_time = false;
	a->at_ms = now_ms;
	return true;
}

void ntfsmac_eject_mount_gone(ntfsmac_eject_ask *a, uint64_t now_ms)
{
	/*
	 * macFUSE's disk goes with the mount, while the worker can still write for minutes. The next mount of any
	 * volume can get its name, and the eject of that volume is no request for this one.
	 */
	a->fuse_bsd[0] = '\0';
	if (!a->asked || a->in_time)
		return;
	if (now_ms >= a->at_ms && now_ms - a->at_ms <= NTFSMAC_EJECT_ASK_MS)
		a->in_time = true;
	else
		a->asked = false;
}

void ntfsmac_eject_own_unmount(ntfsmac_eject_ask *a)
{
	a->asked = false;
	a->in_time = false;
}

void ntfsmac_eject_disk_gone(ntfsmac_eject_ask *a)
{
	ntfsmac_eject_own_unmount(a);
	a->gone = true;
}

bool ntfsmac_eject_wanted(ntfsmac_eject_ask *a, bool own_unmount, uint64_t now_ms)
{
	ntfsmac_eject_mount_gone(a, now_ms); /* the session is over: the mount went now at the latest */
	return a->asked && !own_unmount;
}

bool ntfsmac_eject_whole_name(const char *bsd, char *out, size_t cap)
{
	size_t n;

	if (cap == 0)
		return false;
	out[0] = '\0';
	if (!ntfsmac_da_bsd_name_valid(bsd))
		return false;
	n = strlen("disk") + strspn(bsd + strlen("disk"), "0123456789");
	if (n >= cap)
		return false;
	memcpy(out, bsd, n);
	out[n] = '\0';
	return true;
}

bool ntfsmac_eject_mounted_from(const char *from, const char *bsd)
{
	static const char dev[] = "/dev/";
	const char *at = from != NULL ? strstr(from, dev) : NULL;

	if (at == NULL || bsd == NULL || (at != from && at[-1] != '@'))
		return false;
	return strcmp(at + sizeof dev - 1, bsd) == 0;
}

int ntfsmac_eject_mounted(void *ctx, const char *bsd)
{
#if defined(__APPLE__)
	struct statfs *fs = NULL;
	int n = 0, i, found = 0;

	(void)ctx;
	if (ntfsmac_mounts_read(&fs, &n) != NTFSMAC_DMN_OK)
		return -1;
	for (i = 0; i < n && !found; i++)
		found = ntfsmac_eject_mounted_from(fs[i].f_mntfromname, bsd);
	free(fs);
	return found;
#else
	(void)ctx;
	(void)bsd;
	return -1;
#endif
}

const char *ntfsmac_eject_why_name(ntfsmac_eject_why why)
{
	static const char *const names[NTFSMAC_EJECT_COUNT_] = {
		[NTFSMAC_EJECT_OK] = "ejected",
		[NTFSMAC_EJECT_STOPPING] = "stopping",
		[NTFSMAC_EJECT_NOT_CLEAN] = "not_clean",
		[NTFSMAC_EJECT_DISK_GONE] = "disk_gone",
		[NTFSMAC_EJECT_FIXED] = "fixed",
		[NTFSMAC_EJECT_OTHER_VOLUME] = "other_volume",
		[NTFSMAC_EJECT_UNKNOWN] = "unknown",
		[NTFSMAC_EJECT_BUSY] = "busy",
		[NTFSMAC_EJECT_REFUSED] = "refused",
		[NTFSMAC_EJECT_NO_ANSWER] = "no_answer",
	};

	return (unsigned)why < NTFSMAC_EJECT_COUNT_ ? names[why] : "?";
}

/* Is a medium of the disk free: not mounted for Disk Arbitration or in the mount table, and not in work here? */
static ntfsmac_eject_why medium_free(const char *bsd, const ntfsmac_eject_ops *ops)
{
	ntfsmac_disk_info info;
	int mounted;

	if (ops->describe(ops->ctx, bsd, &info) != NTFSMAC_DMN_OK)
		return NTFSMAC_EJECT_UNKNOWN;
	mounted = ops->mounted(ops->ctx, bsd);
	if (mounted < 0)
		return NTFSMAC_EJECT_UNKNOWN;
	/* a volume of the daemon is mounted from macFUSE's disk: only the daemon knows it */
	if (mounted > 0 || info.has_volume_path || ops->in_work(ops->ctx, bsd))
		return NTFSMAC_EJECT_OTHER_VOLUME;
	return NTFSMAC_EJECT_OK;
}

ntfsmac_eject_why ntfsmac_eject_decide(const char *bsd, const char *media_path, bool clean,
				       const ntfsmac_eject_ops *ops, char about[32])
{
	ntfsmac_disk_info own, disk;
	ntfsmac_media_list *l;
	ntfsmac_eject_why why = NTFSMAC_EJECT_OK;
	ntfsmac_dmn_status st;
	char whole[32];
	bool has_own = false;
	unsigned i;

	about[0] = '\0';
	if (ops->stopping(ops->ctx))
		return NTFSMAC_EJECT_STOPPING;
	if (!clean)
		return NTFSMAC_EJECT_NOT_CLEAN;
	if (ops->gone(ops->ctx))
		return NTFSMAC_EJECT_DISK_GONE;
	if (!ntfsmac_eject_whole_name(bsd, whole, sizeof whole))
		return NTFSMAC_EJECT_UNKNOWN;
	/* the same disk as when the session began, by the rule of ADR-020 */
	memset(&own, 0, sizeof own);
	st = ops->describe(ops->ctx, bsd, &own);
	switch (ntfsmac_bind_check_disk(bsd, media_path, &own, st)) {
	case NTFSMAC_BIND_OK:
		break;
	case NTFSMAC_BIND_DISK_CHANGED:
		return NTFSMAC_EJECT_DISK_GONE;
	case NTFSMAC_BIND_APPLE_MOUNTED:
	case NTFSMAC_BIND_OTHER_MOUNTED:
		return NTFSMAC_EJECT_BUSY;
	case NTFSMAC_BIND_NO_ANSWER:
	default:
		return NTFSMAC_EJECT_UNKNOWN;
	}
	if (ops->describe(ops->ctx, whole, &disk) != NTFSMAC_DMN_OK || !disk.whole_disk ||
	    disk.ejectable == NTFSMAC_EJECTABLE_UNKNOWN)
		return NTFSMAC_EJECT_UNKNOWN;
	if (disk.ejectable != NTFSMAC_EJECTABLE_YES)
		return NTFSMAC_EJECT_FIXED;

	l = calloc(1, sizeof *l);
	if (l == NULL)
		return NTFSMAC_EJECT_UNKNOWN;
	if (ops->below(ops->ctx, whole, l) != NTFSMAC_DMN_OK || l->count == 0 || l->count > NTFSMAC_MEDIA_MAX)
		why = NTFSMAC_EJECT_UNKNOWN;
	for (i = 0; why == NTFSMAC_EJECT_OK && i < l->count; i++) {
		has_own = has_own || strcmp(l->names[i], bsd) == 0;
		why = medium_free(l->names[i], ops);
		if (why == NTFSMAC_EJECT_OTHER_VOLUME && strcmp(l->names[i], bsd) == 0)
			why = NTFSMAC_EJECT_BUSY; /* mounted again, or macOS is still busy with its mount point */
		if (why != NTFSMAC_EJECT_OK)
			snprintf(about, 32, "%s", l->names[i]);
	}
	free(l);
	if (why == NTFSMAC_EJECT_OK && !has_own) /* a list without the volume that was just used is not true */
		why = NTFSMAC_EJECT_UNKNOWN;
	if (why != NTFSMAC_EJECT_OK)
		return why;
	/* the looks took time */
	if (ops->gone(ops->ctx))
		return NTFSMAC_EJECT_DISK_GONE;
	return ops->stopping(ops->ctx) ? NTFSMAC_EJECT_STOPPING : NTFSMAC_EJECT_OK;
}

ntfsmac_eject_why ntfsmac_eject_answer(uint32_t dareturn)
{
	switch (dareturn) {
	case 0:
		return NTFSMAC_EJECT_OK;
	case 0xF8DA0002u:                 /* kDAReturnBusy */
	case 0xF8DA0004u:                 /* kDAReturnExclusiveAccess */
	case 0xC000u | (uint32_t)EBUSY: /* seen with a mounted neighbour */
		return NTFSMAC_EJECT_BUSY;
	default:
		return NTFSMAC_EJECT_REFUSED;
	}
}

ntfsmac_teardown_note ntfsmac_eject_notice(bool clean, ntfsmac_session_report report, ntfsmac_eject_why why)
{
	bool ejected = why == NTFSMAC_EJECT_OK;
	ntfsmac_teardown_note n = {true, NTFSMAC_NOTIFY_NOT_EJECTED, NULL};

	if (!ejected)
		n.reason = ntfsmac_report_eject_text(ntfsmac_eject_why_name(why));
	if (!clean)
		return n; /* the notice about the end of the session was sent before */
	switch (report) {
	case NTFSMAC_SREPORT_CLEAN:
		n.kind = ejected ? NTFSMAC_NOTIFY_EJECTED_CLEAN : NTFSMAC_NOTIFY_UNMOUNTED_CLEAN;
		break;
	case NTFSMAC_SREPORT_CLEAN_NO_FLUSH:
		n.kind = ejected ? NTFSMAC_NOTIFY_EJECTED_NO_FLUSH_CONFIRM : NTFSMAC_NOTIFY_UNMOUNTED_NO_FLUSH_CONFIRM;
		break;
	case NTFSMAC_SREPORT_RO_CLOSED:
		n.kind = ejected ? NTFSMAC_NOTIFY_EJECTED_RO : NTFSMAC_NOTIFY_NOT_EJECTED;
		break;
	case NTFSMAC_SREPORT_UNCLEAN:
	case NTFSMAC_SREPORT_CLEAR_FAILED:
	default:
		break; /* never with `clean` */
	}
	return n;
}
