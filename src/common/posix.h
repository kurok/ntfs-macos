/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_COMMON_POSIX_H
#define NTFSMAC_COMMON_POSIX_H

/*
 * First include of every volmark source, and of the daemon and sanitiser files that need more than C17
 * (T-M7-102). The project builds with -std=c17 and no compiler extensions, so POSIX and what the systems
 * add to it (pread, off_t, ssize_t, clock_gettime, nanosleep) are asked for here, and what libntfs-3g's
 * installed headers expect from the system (they are written for a build with the library's config.h, which
 * we do not have) is declared before they are read.
 *
 * src/probe/posix.h has the same content and stays: scripts/build-ntfs3g.sh copies it, with nfc.c, into the
 * NTFS-3G build, where this directory does not exist.
 */
#ifndef _DEFAULT_SOURCE
#define _DEFAULT_SOURCE
#endif
#ifndef _POSIX_C_SOURCE
#define _POSIX_C_SOURCE 200809L
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE 1
#endif

#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h> /* defines st_mtime: ntfstime.h then does not declare its own timespec */
#include <sys/types.h>
#include <time.h> /* ntfstime.h calls time() without including it */

#endif /* NTFSMAC_COMMON_POSIX_H */
