/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * Disk Arbitration module (T-M4-02; docs/ARCHITECTURE.md sections 4.1 and
 * 8.1, ADR-003, ADR-020). The only daemon module besides main.c that may
 * use DiskArbitration or CoreFoundation.
 *
 * Threads: one serial dispatch queue ("the DA queue") runs every Disk
 * Arbitration callback, and so every ntfsmac_da_callbacks function. The
 * callbacks must be short and must not call ntfsmac_da_unmount,
 * ntfsmac_da_quiesce or ntfsmac_da_stop: these wait for the DA queue and
 * would deadlock. The other functions may be called from
 * any thread, also from a callback. ntfsmac_da_dissent, called from inside
 * disk_appeared, takes effect before the mount approval of the same disk,
 * because the approval is answered later on the same queue.
 *
 * Dissent: while a BSD name is in the dissent table, the mount-approval
 * callback refuses every mount of it, so Apple's read-only NTFS driver does
 * not mount it. The entry is dropped when the disk disappears.
 * ntfsmac_da_release drops it earlier. If a mount was really refused, it
 * also asks Disk Arbitration to mount the disk, so the system handles it as
 * if the daemon had never been there (section 4.1 step 5). It asks too when
 * the daemon itself removed another driver's mount of the disk (T-M7-11).
 * A volume the daemon mounts itself keeps its dissent until the disk is gone.
 */
#include "internal.h"

#include "da_filter.h"
#include "ntfsmac/log.h"

#if defined(__APPLE__)

#include <CoreFoundation/CoreFoundation.h>
#include <DiskArbitration/DiskArbitration.h>
#include <IOKit/IOTypes.h>
#include <dispatch/dispatch.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>

#include "nfc_utf8.h" /* src/probe: the normaliser alone (T-M7-59) */
#include <time.h>

#define OP_TIMEOUT_S 30

/* A DAMediaPath is an IORegistry path: it fits io_string_t (T-M7-29). */
_Static_assert(sizeof(io_string_t) == NTFSMAC_DISK_MEDIA_PATH_SIZE, "media_path holds an io_string_t");

struct ntfsmac_da {
	DASessionRef session;
	dispatch_queue_t queue;
	ntfsmac_da_callbacks cb;
	void *ctx;
	pthread_mutex_t lock;
	ntfsmac_da_table dissent; /* flag: a mount of this disk was refused */
	ntfsmac_da_table known;   /* candidates seen; flag: reported as mounted */
	ntfsmac_da_table fuse;    /* macFUSE disks that got a mount path; the flag is not used */
	bool fuse_full_logged;
};

/* ---------------------------------------------------------------- */
/* Description to plain C                                            */
/* ---------------------------------------------------------------- */

static bool cf_to_cstr(CFStringRef s, char *buf, size_t cap)
{
	if (s == NULL || CFGetTypeID(s) != CFStringGetTypeID())
		return false;
	return CFStringGetCString(s, buf, (CFIndex)cap, kCFStringEncodingUTF8);
}

/*
 * Volume kind: a driver name such as "ntfs", "exfat" or Paragon's "ufsd_NTFS". Folded to lower
 * case; a kind that is there but cannot be kept as it is becomes "?", never "" (no kind), so it
 * is left alone and not taken for a disk without a file system (T-M7-11 review).
 */
static void copy_kind(CFTypeRef s, char *buf, size_t cap)
{
	char raw[256];
	bool ok = s != NULL && CFGetTypeID(s) == CFStringGetTypeID() &&
		  cf_to_cstr((CFStringRef)s, raw, sizeof raw);

	ntfsmac_da_kind_normalize(ok ? raw : NULL, s != NULL, buf, cap);
}

/*
 * DAMediaPath for the binding of ADR-020. A path that is absent, not a string or does not fit
 * the field is stored as "", which the binding takes as no answer (never as "the same disk").
 * The cases are logged apart (T-M7-29); a warning only for an NTFS candidate, whose attach then
 * fails closed, and only once per disk and change of the case (every description of the disk,
 * also each attach and each change callback, goes through here). The others get DEBUG, which the
 * daemon never writes (ntfsmac/log.h): another disk, and a case that was logged before, are not in
 * its log. Only candidates are recorded, and on_disappeared() forgets the disk.
 */
enum { MP_KEPT = 0, MP_ABSENT = 1, MP_TOO_LONG = 2, MP_NOT_UTF8 = 3 };
static pthread_mutex_t g_mp_note_mu = PTHREAD_MUTEX_INITIALIZER;
static ntfsmac_da_note_table g_mp_note; /* zero is the empty table */

static ntfsmac_log_level mp_level(const char *bsd, bool candidate, unsigned char state)
{
	bool news;

	if (!candidate)
		return NTFSMAC_LOG_DEBUG;
	pthread_mutex_lock(&g_mp_note_mu);
	news = ntfsmac_da_note_changed(&g_mp_note, bsd, state);
	pthread_mutex_unlock(&g_mp_note_mu);
	return news ? NTFSMAC_LOG_WARN : NTFSMAC_LOG_DEBUG;
}

static void copy_media_path(CFTypeRef v, const char *bsd, bool candidate, char *buf, size_t cap)
{
	CFIndex used = 0, len;

	buf[0] = '\0';
	if (v == NULL || CFGetTypeID(v) != CFStringGetTypeID()) {
		ntfsmac_log(mp_level(bsd, candidate, MP_ABSENT),
			    "%s: DAMediaPath absent or not a string; the binding will have no answer", bsd);
		return;
	}
	if (cf_to_cstr((CFStringRef)v, buf, cap)) {
		(void)mp_level(bsd, candidate, MP_KEPT);
		return;
	}
	buf[0] = '\0';
	len = CFStringGetLength((CFStringRef)v);
	(void)CFStringGetBytes((CFStringRef)v, CFRangeMake(0, len), kCFStringEncodingUTF8, 0, false,
			       NULL, 0, &used);
	if ((size_t)used >= cap)
		ntfsmac_log(mp_level(bsd, candidate, MP_TOO_LONG),
			    "%s: DAMediaPath longer than the field (%ld bytes, field %zu); the binding "
			    "will have no answer",
			    bsd, (long)used, cap);
	else
		ntfsmac_log(mp_level(bsd, candidate, MP_NOT_UTF8),
			    "%s: DAMediaPath could not be converted to UTF-8; the binding will "
			    "have no answer",
			    bsd);
}

static bool describe_disk(DADiskRef disk, ntfsmac_disk_info *out)
{
	CFDictionaryRef d;
	const char *bsd;
	char content[64], model[32], protocol[32];
	CFTypeRef v;
	bool has_content;
	long long size = 0;

	memset(out, 0, sizeof *out);
	bsd = DADiskGetBSDName(disk);
	if (bsd == NULL || !ntfsmac_da_bsd_name_valid(bsd) || strlen(bsd) >= sizeof out->bsd_name)
		return false;
	strcpy(out->bsd_name, bsd);
	d = DADiskCopyDescription(disk);
	if (d == NULL)
		return false;
	v = CFDictionaryGetValue(d, kDADiskDescriptionMediaWholeKey);
	out->whole_disk = v != NULL && CFGetTypeID(v) == CFBooleanGetTypeID() &&
			  CFBooleanGetValue((CFBooleanRef)v);
	v = CFDictionaryGetValue(d, kDADiskDescriptionMediaEjectableKey);
	if (v != NULL && CFGetTypeID(v) == CFBooleanGetTypeID())
		out->ejectable = CFBooleanGetValue((CFBooleanRef)v) ? NTFSMAC_EJECTABLE_YES : NTFSMAC_EJECTABLE_NO;
	v = CFDictionaryGetValue(d, kDADiskDescriptionMediaSizeKey);
	if (v != NULL && CFGetTypeID(v) == CFNumberGetTypeID() &&
	    CFNumberGetValue((CFNumberRef)v, kCFNumberLongLongType, &size) && size > 0)
		out->size_bytes = (uint64_t)size;
	has_content = cf_to_cstr(CFDictionaryGetValue(d, kDADiskDescriptionMediaContentKey),
				 content, sizeof content);
	out->is_ntfs_candidate =
		ntfsmac_da_content_is_candidate(has_content ? content : NULL, out->whole_disk);
	/* macFUSE's own 8 MiB device is never ours: no probe, no claim, no dissent (T-M4-11) */
	if (!cf_to_cstr(CFDictionaryGetValue(d, kDADiskDescriptionDeviceModelKey), model, sizeof model))
		model[0] = '\0';
	if (!cf_to_cstr(CFDictionaryGetValue(d, kDADiskDescriptionDeviceProtocolKey), protocol,
			sizeof protocol))
		protocol[0] = '\0';
	if (ntfsmac_da_is_macfuse_backing(out->size_bytes, out->whole_disk, has_content ? content : NULL,
					  model, protocol))
		out->is_ntfs_candidate = false;
	v = CFDictionaryGetValue(d, kDADiskDescriptionVolumePathKey);
	out->has_volume_path = v != NULL;
	out->volume_path[0] = '\0';
	if (v != NULL && CFGetTypeID(v) == CFURLGetTypeID() &&
	    !CFURLGetFileSystemRepresentation((CFURLRef)v, true, (UInt8 *)out->volume_path,
					      (CFIndex)sizeof out->volume_path))
		out->volume_path[0] = '\0';
	copy_media_path(CFDictionaryGetValue(d, kDADiskDescriptionMediaPathKey), out->bsd_name,
			out->is_ntfs_candidate, out->media_path, sizeof out->media_path);
	copy_kind(CFDictionaryGetValue(d, kDADiskDescriptionVolumeKindKey), out->volume_kind,
		  sizeof out->volume_kind);
	CFRelease(d);
	return true;
}

static ntfsmac_dmn_status map_dareturn(DAReturn r)
{
	switch (r) {
	case kDAReturnSuccess:
		return NTFSMAC_DMN_OK;
	case kDAReturnBusy:
	case kDAReturnExclusiveAccess:
		return NTFSMAC_DMN_E_BUSY;
	case kDAReturnNotMounted:
		return NTFSMAC_DMN_E_STATE;
	case kDAReturnNotPermitted:
	case kDAReturnNotPrivileged:
	case kDAReturnNotWritable:
		return NTFSMAC_DMN_E_DENIED;
	case kDAReturnBadArgument:
	case kDAReturnNotFound:
		return NTFSMAC_DMN_E_INVAL;
	default:
		return NTFSMAC_DMN_E_IO;
	}
}

/* ---------------------------------------------------------------- */
/* Callbacks (run on the DA queue)                                   */
/* ---------------------------------------------------------------- */

/*
 * macFUSE's disk of a mount ("macfuse-local") is remembered by its name once it has a mount path,
 * so that on_disappeared() can report its end. The path goes to the daemon here and is not kept.
 */
static void fuse_track(struct ntfsmac_da *da, const ntfsmac_disk_info *info)
{
	bool ok, full;

	if (strcmp(info->volume_kind, "macfuse-local") != 0 || info->volume_path[0] == '\0')
		return;
	pthread_mutex_lock(&da->lock);
	ok = ntfsmac_da_table_add(&da->fuse, info->bsd_name);
	full = !ok && da->fuse.count >= NTFSMAC_DA_TABLE_MAX && !da->fuse_full_logged;
	if (full)
		da->fuse_full_logged = true;
	pthread_mutex_unlock(&da->lock);
	if (full)
		NTFSMAC_LOGW("the table of macFUSE disks is full: unmounts of later mounts are not reported");
	/* The entry is kept when a later change shows no path: an orderly umount sends that change
	 * before the disappearance (T-M5-05 VM run). The daemon binds the BSD name to its session. */
	if (ok && da->cb.fuse_volume_mounted != NULL)
		da->cb.fuse_volume_mounted(info->bsd_name, info->volume_path, da->ctx);
}

static void on_appeared(DADiskRef disk, void *context)
{
	struct ntfsmac_da *da = context;
	ntfsmac_disk_info info;
	bool known;

	if (!describe_disk(disk, &info))
		return;
	fuse_track(da, &info);
	if (!info.is_ntfs_candidate)
		return;
	pthread_mutex_lock(&da->lock);
	known = ntfsmac_da_table_add(&da->known, info.bsd_name);
	if (known)
		ntfsmac_da_table_set_flag(&da->known, info.bsd_name, info.has_volume_path);
	pthread_mutex_unlock(&da->lock);
	if (!known)
		return; /* table full: fail closed, the disk is not handled */
	if (da->cb.disk_appeared != NULL)
		da->cb.disk_appeared(&info, da->ctx);
	/* Already mounted when first seen: report it as a mount too. */
	if (info.has_volume_path && da->cb.disk_mounted != NULL)
		da->cb.disk_mounted(&info, da->ctx);
}

static void on_disappeared(DADiskRef disk, void *context)
{
	struct ntfsmac_da *da = context;
	const char *bsd = DADiskGetBSDName(disk);
	char name[NTFSMAC_DA_NAME_MAX];
	bool was_known, flag, was_fuse;

	if (bsd == NULL || !ntfsmac_da_bsd_name_valid(bsd) || strlen(bsd) >= sizeof name)
		return;
	strcpy(name, bsd);
	pthread_mutex_lock(&g_mp_note_mu);
	ntfsmac_da_note_forget(&g_mp_note, name); /* a new disk under the name starts afresh */
	pthread_mutex_unlock(&g_mp_note_mu);
	pthread_mutex_lock(&da->lock);
	was_fuse = ntfsmac_da_table_remove(&da->fuse, name, NULL);
	pthread_mutex_unlock(&da->lock);
	if (was_fuse && da->cb.fuse_volume_gone != NULL)
		da->cb.fuse_volume_gone(name, da->ctx);
	pthread_mutex_lock(&da->lock);
	was_known = ntfsmac_da_table_remove(&da->known, name, &flag);
	ntfsmac_da_table_remove(&da->dissent, name, &flag);
	pthread_mutex_unlock(&da->lock);
	if (was_known && da->cb.disk_disappeared != NULL)
		da->cb.disk_disappeared(name, da->ctx);
}

static void on_changed(DADiskRef disk, CFArrayRef keys, void *context)
{
	struct ntfsmac_da *da = context;
	ntfsmac_disk_info info;
	bool known, was_mounted = false;

	(void)keys;
	if (!describe_disk(disk, &info))
		return;
	fuse_track(da, &info);
	pthread_mutex_lock(&da->lock);
	known = ntfsmac_da_table_get_flag(&da->known, info.bsd_name, &was_mounted);
	if (known && was_mounted != info.has_volume_path)
		ntfsmac_da_table_set_flag(&da->known, info.bsd_name, info.has_volume_path);
	pthread_mutex_unlock(&da->lock);
	if (!known || was_mounted == info.has_volume_path)
		return;
	if (info.has_volume_path) {
		if (da->cb.disk_mounted != NULL)
			da->cb.disk_mounted(&info, da->ctx);
	} else if (da->cb.disk_unmounted != NULL) {
		da->cb.disk_unmounted(info.bsd_name, da->ctx);
	}
}

/* DiskArbitration releases the dissenter that an approval callback returns (a +1 object). */
static DADissenterRef on_approval(DADiskRef disk, void *context) CF_RETURNS_RETAINED;
static DADissenterRef on_approval(DADiskRef disk, void *context)
{
	struct ntfsmac_da *da = context;
	const char *bsd = DADiskGetBSDName(disk);
	bool dissent;

	if (bsd == NULL)
		return NULL;
	pthread_mutex_lock(&da->lock);
	dissent = ntfsmac_da_table_contains(&da->dissent, bsd);
	if (dissent)
		ntfsmac_da_table_set_flag(&da->dissent, bsd, true);
	pthread_mutex_unlock(&da->lock);
	if (!dissent)
		return NULL;
	return DADissenterCreate(kCFAllocatorDefault, kDAReturnNotPermitted,
				 CFSTR("claimed by ntfsmacd"));
}

/* Always yes, at once: the daemon only learns that somebody asks (T-M7-98). */
static DADissenterRef on_unmount_approval(DADiskRef disk, void *context) CF_RETURNS_RETAINED;
static DADissenterRef on_unmount_approval(DADiskRef disk, void *context)
{
	struct ntfsmac_da *da = context;
	const char *bsd = DADiskGetBSDName(disk);
	bool fuse;

	if (bsd == NULL || da->cb.fuse_unmount_asked == NULL)
		return NULL;
	pthread_mutex_lock(&da->lock);
	fuse = ntfsmac_da_table_contains(&da->fuse, bsd);
	pthread_mutex_unlock(&da->lock);
	if (fuse)
		da->cb.fuse_unmount_asked(bsd, da->ctx);
	return NULL;
}

/* ---------------------------------------------------------------- */
/* Start and stop                                                    */
/* ---------------------------------------------------------------- */

ntfsmac_dmn_status ntfsmac_da_start(const ntfsmac_da_callbacks *cb, void *ctx,
				    ntfsmac_da **out)
{
	struct ntfsmac_da *da;
	CFStringRef watch_key = kDADiskDescriptionVolumePathKey;
	CFArrayRef watch;

	if (out != NULL)
		*out = NULL;
	if (cb == NULL || out == NULL || cb->disk_appeared == NULL)
		return NTFSMAC_DMN_E_INVAL;
	da = calloc(1, sizeof *da);
	if (da == NULL)
		return NTFSMAC_DMN_E_IO;
	da->cb = *cb;
	da->ctx = ctx;
	pthread_mutex_init(&da->lock, NULL);
	ntfsmac_da_table_init(&da->dissent);
	ntfsmac_da_table_init(&da->known);
	ntfsmac_da_table_init(&da->fuse);
	da->session = DASessionCreate(kCFAllocatorDefault);
	da->queue = dispatch_queue_create("ntfsmac.da", DISPATCH_QUEUE_SERIAL);
	watch = CFArrayCreate(kCFAllocatorDefault, (const void **)&watch_key, 1,
			      &kCFTypeArrayCallBacks);
	if (da->session == NULL || da->queue == NULL || watch == NULL) {
		if (watch != NULL)
			CFRelease(watch);
		if (da->session != NULL)
			CFRelease(da->session);
		if (da->queue != NULL)
			dispatch_release(da->queue);
		pthread_mutex_destroy(&da->lock);
		free(da);
		return NTFSMAC_DMN_E_IO;
	}
	/* The approval callback first, so there is no window without it. */
	DARegisterDiskMountApprovalCallback(da->session, NULL, on_approval, da);
	DARegisterDiskUnmountApprovalCallback(da->session, NULL, on_unmount_approval, da);
	DARegisterDiskAppearedCallback(da->session, NULL, on_appeared, da);
	DARegisterDiskDisappearedCallback(da->session, NULL, on_disappeared, da);
	DARegisterDiskDescriptionChangedCallback(da->session, NULL, watch, on_changed, da);
	CFRelease(watch);
	DASessionSetDispatchQueue(da->session, da->queue);
	*out = da;
	return NTFSMAC_DMN_OK;
}

static void noop(void *p)
{
	(void)p;
}

void ntfsmac_da_quiesce(ntfsmac_da *da)
{
	if (da == NULL)
		return;
	DASessionSetDispatchQueue(da->session, NULL);
	DAUnregisterCallback(da->session, (void *)on_approval, da);
	DAUnregisterCallback(da->session, (void *)on_unmount_approval, da);
	DAUnregisterCallback(da->session, (void *)on_appeared, da);
	DAUnregisterCallback(da->session, (void *)on_disappeared, da);
	DAUnregisterCallback(da->session, (void *)on_changed, da);
	dispatch_sync_f(da->queue, NULL, noop); /* drain callbacks in flight */
}

void ntfsmac_da_stop(ntfsmac_da *da)
{
	if (da == NULL)
		return;
	ntfsmac_da_quiesce(da);
	CFRelease(da->session);
	dispatch_release(da->queue);
	pthread_mutex_destroy(&da->lock);
	free(da);
}

/* ---------------------------------------------------------------- */
/* Dissent, describe                                                 */
/* ---------------------------------------------------------------- */

ntfsmac_dmn_status ntfsmac_da_dissent(ntfsmac_da *da, const char *bsd_name)
{
	bool ok;

	if (da == NULL || !ntfsmac_da_bsd_name_valid(bsd_name))
		return NTFSMAC_DMN_E_INVAL;
	pthread_mutex_lock(&da->lock);
	ok = ntfsmac_da_table_add(&da->dissent, bsd_name);
	pthread_mutex_unlock(&da->lock);
	return ok ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_BUSY;
}

static void mount_done(DADiskRef disk, DADissenterRef dissenter, void *context)
{
	(void)disk;
	(void)dissenter;
	(void)context;
}

ntfsmac_dmn_status ntfsmac_da_release(ntfsmac_da *da, const char *bsd_name, bool mount_again)
{
	bool refused = false;
	DADiskRef disk;

	if (da == NULL || !ntfsmac_da_bsd_name_valid(bsd_name))
		return NTFSMAC_DMN_E_INVAL;
	pthread_mutex_lock(&da->lock);
	if (!ntfsmac_da_table_remove(&da->dissent, bsd_name, &refused))
		refused = false;
	pthread_mutex_unlock(&da->lock);
	if (!refused && !mount_again)
		return NTFSMAC_DMN_OK;
	disk = DADiskCreateFromBSDName(kCFAllocatorDefault, da->session, bsd_name);
	if (disk == NULL)
		return NTFSMAC_DMN_E_INVAL;
	DADiskMount(disk, NULL, kDADiskMountOptionDefault, mount_done, NULL);
	CFRelease(disk);
	return NTFSMAC_DMN_OK;
}

ntfsmac_dmn_status ntfsmac_da_describe(ntfsmac_da *da, const char *bsd_name,
				       ntfsmac_disk_info *out)
{
	DADiskRef disk;
	bool ok;

	if (out != NULL)
		memset(out, 0, sizeof *out);
	if (da == NULL || out == NULL || !ntfsmac_da_bsd_name_valid(bsd_name))
		return NTFSMAC_DMN_E_INVAL;
	disk = DADiskCreateFromBSDName(kCFAllocatorDefault, da->session, bsd_name);
	if (disk == NULL)
		return NTFSMAC_DMN_E_INVAL;
	ok = describe_disk(disk, out);
	CFRelease(disk);
	return ok ? NTFSMAC_DMN_OK : NTFSMAC_DMN_E_INVAL;
}

/* ---------------------------------------------------------------- */
/* Unmount: start, then wait for the completion callback              */
/* ---------------------------------------------------------------- */

typedef struct waiter {
	pthread_mutex_t lock;
	pthread_cond_t cond;
	bool done;
	bool abandoned;
	DAReturn result;
} waiter;

static void waiter_done(DADiskRef disk, DADissenterRef dissenter, void *context)
{
	waiter *w = context;
	bool free_it;

	(void)disk;
	pthread_mutex_lock(&w->lock);
	w->result = dissenter != NULL ? DADissenterGetStatus(dissenter) : kDAReturnSuccess;
	if (w->result == kDAReturnSuccess && dissenter != NULL)
		w->result = kDAReturnError;
	w->done = true;
	free_it = w->abandoned;
	pthread_cond_broadcast(&w->cond);
	pthread_mutex_unlock(&w->lock);
	if (free_it) {
		pthread_mutex_destroy(&w->lock);
		pthread_cond_destroy(&w->cond);
		free(w);
	}
}

static ntfsmac_dmn_status wait_for(waiter *w)
{
	struct timespec ts;
	ntfsmac_dmn_status st;
	int rc = 0;

	clock_gettime(CLOCK_REALTIME, &ts);
	ts.tv_sec += OP_TIMEOUT_S;
	pthread_mutex_lock(&w->lock);
	while (!w->done && rc == 0)
		rc = pthread_cond_timedwait(&w->cond, &w->lock, &ts);
	if (!w->done) {
		/* The callback frees the waiter when it finally runs. */
		w->abandoned = true;
		pthread_mutex_unlock(&w->lock);
		return NTFSMAC_DMN_E_TIMEOUT;
	}
	st = map_dareturn(w->result);
	pthread_mutex_unlock(&w->lock);
	pthread_mutex_destroy(&w->lock);
	pthread_cond_destroy(&w->cond);
	free(w);
	return st;
}

static waiter *waiter_new(void)
{
	waiter *w = calloc(1, sizeof *w);

	if (w == NULL)
		return NULL;
	pthread_mutex_init(&w->lock, NULL);
	pthread_cond_init(&w->cond, NULL);
	return w;
}

ntfsmac_dmn_status ntfsmac_da_unmount(ntfsmac_da *da, const char *bsd_name)
{
	DADiskRef disk;
	waiter *w;

	if (da == NULL || !ntfsmac_da_bsd_name_valid(bsd_name))
		return NTFSMAC_DMN_E_INVAL;
	disk = DADiskCreateFromBSDName(kCFAllocatorDefault, da->session, bsd_name);
	if (disk == NULL)
		return NTFSMAC_DMN_E_INVAL;
	w = waiter_new();
	if (w == NULL) {
		CFRelease(disk);
		return NTFSMAC_DMN_E_IO;
	}
	DADiskUnmount(disk, kDADiskUnmountOptionDefault, waiter_done, w);
	CFRelease(disk);
	return wait_for(w);
}

typedef struct eject_call {
	ntfsmac_da_eject_fn done;
	void *ctx;
} eject_call;

static void eject_done(DADiskRef disk, DADissenterRef dissenter, void *context)
{
	eject_call *c = context;
	DAReturn r = dissenter != NULL ? DADissenterGetStatus(dissenter) : kDAReturnSuccess;

	(void)disk;
	if (dissenter != NULL && r == kDAReturnSuccess)
		r = kDAReturnError;
	c->done((uint32_t)r, c->ctx);
	free(c);
}

/* Nobody waits: without an answer the eject_call stays, some bytes for a request that macOS never ended. */
ntfsmac_dmn_status ntfsmac_da_eject(ntfsmac_da *da, const char *bsd_name, ntfsmac_da_eject_fn done, void *ctx)
{
	DADiskRef disk, whole;
	eject_call *c;

	if (da == NULL || done == NULL || !ntfsmac_da_bsd_name_valid(bsd_name))
		return NTFSMAC_DMN_E_INVAL;
	disk = DADiskCreateFromBSDName(kCFAllocatorDefault, da->session, bsd_name);
	if (disk == NULL)
		return NTFSMAC_DMN_E_INVAL;
	whole = DADiskCopyWholeDisk(disk);
	CFRelease(disk);
	if (whole == NULL)
		return NTFSMAC_DMN_E_INVAL;
	c = calloc(1, sizeof *c);
	if (c == NULL) {
		CFRelease(whole);
		return NTFSMAC_DMN_E_IO;
	}
	c->done = done;
	c->ctx = ctx;
	DADiskEject(whole, kDADiskEjectOptionDefault, eject_done, c);
	CFRelease(whole);
	return NTFSMAC_DMN_OK;
}

/*
 * NFC of both paths by the probe's tables (Unicode 17.0.0), then a byte comparison: the path of
 * ntfsmac_da_same_path() for strings with a code point at or above U+10000, where
 * CFStringNormalize composes a supplementary starter with a following mark as if it were its low
 * 16 bits (U+10044 U+0323 would equal U+1E0C; ADR-023 amendment item 4(b), T-M7-59). Patch 0017
 * makes the same choice for the worker's lookups. An input that ntfsmac_nfc_utf8() cannot
 * normalise (invalid UTF-8, too long) comes back as given and is compared as given. Without
 * memory the answer is "not the same": a missing bind only removes evidence (fail closed).
 */
static bool same_path_own_nfc(const char *a, const char *b)
{
	char *na = NULL, *nb = NULL;
	bool same;

	if (ntfsmac_nfc_utf8(a, &na) < 0 || ntfsmac_nfc_utf8(b, &nb) < 0) {
		free(na);
		return false;
	}
	same = strcmp(na, nb) == 0;
	free(na);
	free(nb);
	return same;
}

bool ntfsmac_da_same_path(const char *a, const char *b)
{
	CFStringRef x, y;
	CFMutableStringRef mx, my;
	bool same;

	if (a == NULL || b == NULL)
		return false;
	if (strcmp(a, b) == 0)
		return true;
	if (ntfsmac_utf8_has_supplementary(a) || ntfsmac_utf8_has_supplementary(b))
		return same_path_own_nfc(a, b);
	x = CFStringCreateWithCString(kCFAllocatorDefault, a, kCFStringEncodingUTF8);
	y = CFStringCreateWithCString(kCFAllocatorDefault, b, kCFStringEncodingUTF8);
	if (x == NULL || y == NULL) {
		if (x != NULL)
			CFRelease(x);
		if (y != NULL)
			CFRelease(y);
		return false;
	}
	mx = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, x);
	my = CFStringCreateMutableCopy(kCFAllocatorDefault, 0, y);
	CFRelease(x);
	CFRelease(y);
	if (mx == NULL || my == NULL) {
		if (mx != NULL)
			CFRelease(mx);
		if (my != NULL)
			CFRelease(my);
		return false;
	}
	CFStringNormalize(mx, kCFStringNormalizationFormC);
	CFStringNormalize(my, kCFStringNormalizationFormC);
	same = CFStringCompare(mx, my, 0) == kCFCompareEqualTo;
	CFRelease(mx);
	CFRelease(my);
	return same;
}

#else /* !__APPLE__ */

#include <string.h>

bool ntfsmac_da_same_path(const char *a, const char *b)
{
	return a != NULL && b != NULL && strcmp(a, b) == 0;
}

/* No Disk Arbitration on this host: every call reports "not implemented". */

ntfsmac_dmn_status ntfsmac_da_start(const ntfsmac_da_callbacks *cb, void *ctx,
				    ntfsmac_da **out)
{
	(void)cb;
	(void)ctx;
	if (out != NULL)
		*out = NULL;
	return NTFSMAC_DMN_E_NOTIMPL;
}

void ntfsmac_da_quiesce(ntfsmac_da *da)
{
	(void)da;
}

void ntfsmac_da_stop(ntfsmac_da *da)
{
	(void)da;
}

ntfsmac_dmn_status ntfsmac_da_dissent(ntfsmac_da *da, const char *bsd_name)
{
	(void)da;
	(void)bsd_name;
	return NTFSMAC_DMN_E_NOTIMPL;
}

ntfsmac_dmn_status ntfsmac_da_release(ntfsmac_da *da, const char *bsd_name, bool mount_again)
{
	(void)da;
	(void)bsd_name;
	(void)mount_again;
	return NTFSMAC_DMN_E_NOTIMPL;
}

ntfsmac_dmn_status ntfsmac_da_describe(ntfsmac_da *da, const char *bsd_name,
				       ntfsmac_disk_info *out)
{
	(void)da;
	(void)bsd_name;
	(void)out;
	return NTFSMAC_DMN_E_NOTIMPL;
}

ntfsmac_dmn_status ntfsmac_da_unmount(ntfsmac_da *da, const char *bsd_name)
{
	(void)da;
	(void)bsd_name;
	return NTFSMAC_DMN_E_NOTIMPL;
}

ntfsmac_dmn_status ntfsmac_da_eject(ntfsmac_da *da, const char *bsd_name, ntfsmac_da_eject_fn done, void *ctx)
{
	(void)da;
	(void)bsd_name;
	(void)done;
	(void)ctx;
	return NTFSMAC_DMN_E_NOTIMPL;
}

#endif /* __APPLE__ */
