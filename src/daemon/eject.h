/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_EJECT_H
#define NTFSMAC_DAEMON_EJECT_H

/*
 * The eject of the whole disk after the user ejected a volume (T-M7-98; docs/ARCHITECTURE.md section 4.5
 * step 4). eject.c holds the rule, eject_run.c carries it out, media_below.c asks the I/O Registry, da.c makes the eject.
 */

#include "internal.h"
#include "sanitize.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * What a volume knows about a request to eject it. macFUSE's disk of the mount is bound here and not taken from
 * ntfsmac_unmount_ev, which has none for a read-only session. No locking: the caller holds the lock.
 *
 * The signal is the unmount approval of Disk Arbitration for that disk. Finder and every other program that asks
 * Disk Arbitration for the unmount give it, umount(8) and the daemon's own unmount do not (measured 2026-12-23).
 */
typedef struct ntfsmac_eject_ask {
	char fuse_bsd[32];                             /* "disk7s1"; "" while not known */
	char media_path[NTFSMAC_DISK_MEDIA_PATH_SIZE]; /* DAMediaPath of our disk when the session began */
	uint64_t at_ms;                                /* when it was asked (monotonic) */
	bool asked;
	bool in_time; /* the mount went within NTFSMAC_EJECT_ASK_MS after that */
	bool gone;    /* our disk went since the session began; another one can have its name by now */
} ntfsmac_eject_ask;

/*
 * Nobody tells the daemon when macOS refuses the unmount (the volume is in use), so a request counts only for a
 * mount that goes within this time. The mount can stay for a while after a request that works: 10.7 s were seen.
 */
#define NTFSMAC_EJECT_ASK_MS 60000u

void ntfsmac_eject_begin(ntfsmac_eject_ask *a, const char *media_path); /* a new session */
/* macFUSE's disk of the session's mount. The first one is kept. */
void ntfsmac_eject_bind(ntfsmac_eject_ask *a, const char *fuse_bsd);
/*
 * Disk Arbitration is asked to unmount `bsd`. It counts only for the bound disk and while its mount is `listed` in
 * the mount table: macFUSE asks for the unmount of its own disk too, after each mount has gone. True: noted.
 */
bool ntfsmac_eject_note(ntfsmac_eject_ask *a, const char *bsd, bool listed, uint64_t now_ms);
/* The mount left the table, or macFUSE's disk went: that disk is not the one of this session any more. */
void ntfsmac_eject_mount_gone(ntfsmac_eject_ask *a, uint64_t now_ms);
void ntfsmac_eject_own_unmount(ntfsmac_eject_ask *a);                 /* the daemon starts an unmount itself */
void ntfsmac_eject_disk_gone(ntfsmac_eject_ask *a);
/* At the end of the session: was the eject asked? `own_unmount`: ntfsmac_unmount_ev.requested. */
bool ntfsmac_eject_wanted(ntfsmac_eject_ask *a, bool own_unmount, uint64_t now_ms);

/* The names of all media of a disk: itself, its partitions, and what is made from them (APFS containers, ...). */
#define NTFSMAC_MEDIA_MAX 128u
typedef struct ntfsmac_media_list {
	unsigned count;
	char names[NTFSMAC_MEDIA_MAX][32];
} ntfsmac_media_list;

/*
 * From the I/O Registry (media_below.c). DAMediaPath cannot tell this: on a real disk a partition has an
 * IODeviceTree path and an APFS container on it an IOService path. E_RANGE: more than fit; E_IO: no answer, or a
 * medium without a name. The list is then not complete and must not be used.
 */
ntfsmac_dmn_status ntfsmac_media_below(const char *whole, ntfsmac_media_list *out);

/* "disk4s1" -> "disk4". False for a name that is not valid. */
bool ntfsmac_eject_whole_name(const char *bsd, char *out, size_t cap);
/* Is `from` (f_mntfromname) a mount of `bsd`: "/dev/disk4s1", or a snapshot "NAME@/dev/disk4s1"? */
bool ntfsmac_eject_mounted_from(const char *from, const char *bsd);
/* 1: a mount of `bsd` is in the mount table, 0: none is, -1: the table cannot be read. */
int ntfsmac_eject_mounted(void *ctx, const char *bsd);

/* What became of the eject. */
typedef enum ntfsmac_eject_why {
	NTFSMAC_EJECT_OK = 0,
	NTFSMAC_EJECT_STOPPING,
	NTFSMAC_EJECT_NOT_CLEAN,
	NTFSMAC_EJECT_DISK_GONE,    /* it went, or another disk has its name */
	NTFSMAC_EJECT_FIXED,        /* DAMediaEjectable is false */
	NTFSMAC_EJECT_OTHER_VOLUME, /* mounted, or in work here */
	NTFSMAC_EJECT_UNKNOWN,      /* a question of the rule got no answer */
	NTFSMAC_EJECT_BUSY,         /* macOS says so, or the volume itself is in work again */
	NTFSMAC_EJECT_REFUSED,
	NTFSMAC_EJECT_NO_ANSWER,
	NTFSMAC_EJECT_COUNT_
} ntfsmac_eject_why;

const char *ntfsmac_eject_why_name(ntfsmac_eject_why why); /* the word for the log and the table of texts */

/* The questions of the rule. Tests replace them. */
typedef struct ntfsmac_eject_ops {
	void *ctx;
	bool (*stopping)(void *ctx);
	bool (*gone)(void *ctx); /* ntfsmac_eject_ask.gone of the volume */
	ntfsmac_dmn_status (*describe)(void *ctx, const char *bsd, ntfsmac_disk_info *out);
	ntfsmac_dmn_status (*below)(void *ctx, const char *whole, ntfsmac_media_list *out);
	int (*mounted)(void *ctx, const char *bsd); /* ntfsmac_eject_mounted() */
	bool (*in_work)(void *ctx, const char *bsd); /* a volume of the daemon that is mounted or in work */
	/* ntfsmac_da_eject(); not a question: ntfsmac_eject_run() calls it after the rule said OK */
	ntfsmac_dmn_status (*eject)(void *ctx, const char *bsd, ntfsmac_da_eject_fn done, void *dctx);
} ntfsmac_eject_ops;

/*
 * May the whole disk of `bsd` be ejected now? The session has ended, the device is closed and the volume is
 * Appeared. `clean`: the session ended clean and the daemon proved that nothing holds the device. OK only when
 * every question has an answer, and the right one; `about` (32 bytes) gets the disk that says no, or "".
 */
ntfsmac_eject_why ntfsmac_eject_decide(const char *bsd, const char *media_path, bool clean,
				       const ntfsmac_eject_ops *ops, char about[32]);

/* The answer of DADiskEject() (a DAReturn; 0xC0nn is errno nn). */
ntfsmac_eject_why ntfsmac_eject_answer(uint32_t dareturn);

/* The notice after an eject was asked, made (`why` OK) or not. */
ntfsmac_teardown_note ntfsmac_eject_notice(bool clean, ntfsmac_session_report report, ntfsmac_eject_why why);

typedef struct ntfsmac_eject_run_in {
	char bsd[32];
	char media_path[NTFSMAC_DISK_MEDIA_PATH_SIZE]; /* ntfsmac_eject_ask.media_path */
	char label[NTFSMAC_LABEL_PART_SIZE];
	bool clean;
	ntfsmac_session_report report;
	unsigned limit_ms; /* then the user is told that macOS did not answer */
} ntfsmac_eject_run_in;

/*
 * Decide, ask macOS for the eject, and tell the user what became of it (eject_run.c, macOS only). `queue` is the
 * volume's serial dispatch queue, which this is called on. Returns at once; `in` and `ops` are not kept.
 */
void ntfsmac_eject_run(void *queue, const ntfsmac_eject_run_in *in, const ntfsmac_eject_ops *ops);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_EJECT_H */
