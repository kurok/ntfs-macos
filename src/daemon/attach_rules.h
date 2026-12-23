/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_DAEMON_ATTACH_RULES_H
#define NTFSMAC_DAEMON_ATTACH_RULES_H

/*
 * The decisions of an attach that need no call to the system (attach_rules.c, T-M7-86;
 * docs/ARCHITECTURE.md section 4.1). attach_run() in main.c, which no host test links, makes the
 * looks and the calls and asks here what follows from them, so that a host test checks the rules the
 * daemon really uses. All functions are pure.
 */

#include "internal.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * The looks before a second start of the worker (section 4.1 step 8), in the order in which main.c
 * makes them. The order matters: the device check kills leftovers of the first worker, so it comes
 * after everything that can say "no" without a change.
 */
typedef enum ntfsmac_retry_look {
	NTFSMAC_RETRY_LOOK_EXIT = 0, /* how the first start ended */
	NTFSMAC_RETRY_LOOK_STOP,     /* the stop of the daemon */
	NTFSMAC_RETRY_LOOK_CHANNEL,  /* the session channel */
	NTFSMAC_RETRY_LOOK_MOUNT,    /* the mount point */
	NTFSMAC_RETRY_LOOK_DEVICE,   /* the device */
	NTFSMAC_RETRY_LOOK_TABLE     /* the stray mounts; the last one */
} ntfsmac_retry_look;

/* What the looks found. A fact whose look was not made yet is not read. */
typedef struct ntfsmac_retry_facts {
	bool exit_refused;      /* EXIT: ntfsmac_spawn_retry_wanted(): the worker ended by itself with exit 21 */
	bool stopping;          /* STOP: the daemon stops */
	bool channel_read;      /* CHANNEL: it could be read */
	uint32_t channel_flags; /* CHANNEL: ntfsmac_errwatch.flags after that */
	int mount_seen;         /* MOUNT: 1 listed, 0 not listed (or no mount point), -1 table not readable */
	bool device_ok;         /* DEVICE: ntfsmac_spawn_retry_device_ok(): the device is free, and no leftover
				 * was killed, neither by this check nor when the worker ended (T-M7-79) */
	bool table_judged;      /* TABLE: the mount table could be read and judged */
	bool stray;             /* TABLE: the worker counts as one with a stray mount */
} ntfsmac_retry_facts;

/*
 * Is there no "no" in the looks up to `last`? With NTFSMAC_RETRY_LOOK_TABLE: may the worker be started
 * a second time? The retry starts a new record stream, so nothing of the first one may be lost: a rw
 * ntfs-3g can write E or W records while it unwinds a failed fuse_mount. Any flag but EOF, which
 * follows every record already parsed, is a "no", and so is everything that is not known.
 */
bool ntfsmac_attach_retry_ok(const ntfsmac_retry_facts *f, ntfsmac_retry_look last);

/*
 * The reason word of a read-only mount, "" for none. The sources, each of which wins over the ones
 * before it: the note of the policy; the external check that this attach found (`evidence_removed`);
 * the serial number of another attached disk; the reason of the session's begin (`begun`); a rw
 * decision that the engine mounted read-only (`engine_ro`).
 */
const char *ntfsmac_attach_ro_token(const ntfsmac_session_decision *d, ntfsmac_session_reason begun,
				    bool engine_ro);

/*
 * The reason of a worker that could not be started or did not mount, from the status `st` of the
 * check before the session or of the start. `marked`: a mount at the mount point belongs to a user
 * whose workers on other volumes were stopped for it. Not for E_BUSY of the mount wait (another mount
 * is at the mount point), which attach_run() answers itself.
 */
ntfsmac_vol_reason ntfsmac_attach_fail_reason(ntfsmac_dmn_status st, bool marked);

#ifdef __cplusplus
}
#endif

#endif /* NTFSMAC_DAEMON_ATTACH_RULES_H */
