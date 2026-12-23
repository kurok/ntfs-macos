/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_VOLMARK_INT_H
#define NTFSMAC_VOLMARK_INT_H

/*
 * What volmark.c (modes set, clear, clear-repair) shares with syncmirror.c (mode sync-mirror).
 * Needs libntfs-3g; include after posix.h.
 */

#include <ntfs-3g/device.h>
#include <ntfs-3g/volume.h>

#include "../common/mftmirr.h"
#include "vdev.h"
#include "volmark.h"

/* One line on stderr: fixed texts and errno strings only, nothing read from the disk (ADR-016). */
void volmark_say(const char *what, const char *detail);

/* ntfs_device_mount() through the descriptor layer, or NULL with errno. */
ntfs_volume *volmark_mount_fd(vdev *v, ntfs_mount_flags flags);

/* The $LogFile refusal of volume.c, through the public functions. 0 if the log is acceptable. */
int volmark_check_log(ntfs_volume *vol);

/*
 * What sector 0 says about the volume: read it once, then the size, then the binding, in the order of the
 * mode (sections 3.6 and 3.7). Each returns VOLMARK_EXIT_OK, or the exit status after its text on stderr.
 *   read_boot      15 when sector 0 cannot be read, or is not a usable NTFS boot sector
 *   check_fits     10 when the size of the device is not known, or the volume is larger (the probe's check 2)
 *   check_binding  15 when the serial number or the number of sectors is not the expected one (ADR-020)
 */
int volmark_read_boot(const vdev *v, ntfsmac_mm_geometry *g);
int volmark_check_fits(const ntfsmac_mm_geometry *g, const vdev *v);
int volmark_check_binding(const ntfsmac_mm_geometry *g, const volmark_args *a);

/* `w` and `d`: one line each on stdout, delivered before the process goes on. 0, or -1. */
int volmark_progress(char c);

/*
 * After `w`: wait for the daemon's go byte on `go_fd` (M7-F08). 0 when `g` was read, or when there
 * is no go descriptor (-1); -1 on end of file, an error or another byte: then nothing may be written.
 */
int volmark_await_go(int go_fd);

/* Block every catchable signal that would end the process, for the rest of the run. */
void volmark_block_termination(void);

/* Step 5: fsync, then the drive flush (macOS, ADR-022). 0, or -1 if fsync failed. */
int volmark_sync_descriptor(const vdev *v);

#endif /* NTFSMAC_VOLMARK_INT_H */
