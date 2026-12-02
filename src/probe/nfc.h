/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_PROBE_NFC_H
#define NTFSMAC_PROBE_NFC_H

/*
 * Unicode NFC for the non-NFC name scan (docs/ARCHITECTURE.md section 3.1
 * check 5a, ADR-023). Pure C, no allocation, no I/O. The tables come from
 * nfc_data.h (src/probe/gen_nfc.py).
 *
 * Input is a UTF-16 string as NTFS stores a name: any 16-bit unit sequence,
 * lone surrogates included. A lone surrogate is an ordinary code point with no
 * decomposition and combining class 0, so it never makes a name non-NFC by
 * itself.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * Linkage of the functions below: external in the project's build. Patch 0017 of NTFS-3G
 * (third_party/patches/ntfs-3g) compiles this file and nfc.c into libntfs-3g/unistr.c with it
 * defined as static, so libntfs-3g exports none of these names (the probe links both).
 */
#ifndef NTFSMAC_NFC_LINKAGE
#define NTFSMAC_NFC_LINKAGE
#endif

/* A name has at most 255 UTF-16 units (NTFS FILE_NAME length is one byte). */
#define NTFSMAC_NFC_MAX_UNITS 255u

/* Largest full canonical decomposition of one code point is 18; room to spare. */
#define NTFSMAC_NFC_EXPANSION 20u
#define NTFSMAC_NFC_MAX_CODEPOINTS (NTFSMAC_NFC_MAX_UNITS * NTFSMAC_NFC_EXPANSION)

/*
 * NFC of u[0..n) as code points. Writes at most cap code points to out (cap
 * must be at least NTFSMAC_NFC_MAX_CODEPOINTS for n up to the maximum) and
 * returns the number written, or (size_t)-1 if n or cap is too large.
 */
NTFSMAC_NFC_LINKAGE size_t ntfsmac_nfc_normalize(const uint16_t *u, size_t n, uint32_t *out, size_t cap);

/*
 * NFC of the code points cp[0..n), with no limit of a name's length: for nfc_utf8.c, whose
 * input is not always one name. out must not overlap cp. Writes at most cap code points to out
 * and returns the number written, or (size_t)-1 if cap is less than n * NTFSMAC_NFC_EXPANSION.
 * The time is quadratic in the longest run of combining marks (canonical ordering), so the caller
 * bounds n.
 */
NTFSMAC_NFC_LINKAGE size_t ntfsmac_nfc_normalize_codepoints(const uint32_t *cp, size_t n, uint32_t *out,
							   size_t cap);

/*
 * 1 if u[0..n) equals its NFC form, 0 if not, -1 if n exceeds
 * NTFSMAC_NFC_MAX_UNITS. Strings of units below U+0300 (no combining mark, no
 * code point that NFC changes) are answered without the tables. A string with a
 * code point that is unassigned in the tables' Unicode version (private use is
 * assigned; a lone surrogate is neutral) is answered 0: the tables cannot say how a
 * newer Unicode version normalises it, so it is not trusted (fail closed). It is never
 * taken for a starter without a decomposition: a later version may give it a combining
 * class or a decomposition. The tables are Unicode 17.0.0, the version the normaliser of
 * macOS 27 knows; the code points where that normaliser differs from 17.0.0 (Todhri, three
 * Kirat Rai vowel signs; src/common/unicode_pin.py) count as unassigned too (ADR-023).
 */
NTFSMAC_NFC_LINKAGE int ntfsmac_nfc_is_normalized(const uint16_t *u, size_t n);

/* Unicode version of the tables, for the test log. */
NTFSMAC_NFC_LINKAGE const char *ntfsmac_nfc_unicode_version(void);

#endif /* NTFSMAC_PROBE_NFC_H */
