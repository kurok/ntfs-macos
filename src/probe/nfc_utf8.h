/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_PROBE_NFC_UTF8_H
#define NTFSMAC_PROBE_NFC_UTF8_H

/*
 * NFC of a UTF-8 string with the probe's normaliser (nfc.c), for the name conversion of the
 * worker (NTFS-3G `nfconv`, libntfs-3g/unistr.c ntfs_utf8_to_utf16). Patch 0017 of NTFS-3G
 * (third_party/patches/ntfs-3g, ADR-023 amendment item 4(b)) compiles this file and nfc.c into
 * unistr.c and calls ntfsmac_nfc_utf8() instead of CFStringNormalize for a name that holds a code
 * point at or above U+10000: CFStringNormalize composes such a code point followed by a combining
 * mark as if it were its low 16 bits (NFC of U+10044 U+0323 gives U+1E0C). Names without one keep
 * going through CFStringNormalize. The worker and the probe (check 5a) then use the same tables
 * for every name with a supplementary code point.
 *
 * Linkage: see NTFSMAC_NFC_LINKAGE in nfc.h.
 */

#include "nfc.h"

/*
 * Longest input ntfsmac_nfc_utf8() normalises, in bytes without the NUL. NTFS-3G converts more
 * than single names with ntfs_utf8_to_utf16() (a symbolic link target, for one), and a name in NFD
 * may need more than 255 UTF-16 units before NFC and fit after it (e U+0301 written 130 times, an
 * emoji and ".txt": 266 units in, 136 out), so the limit of a name is not applied here; NTFS-3G
 * checks the length after the conversion. 4096 is more than macOS's PATH_MAX (1024) and keeps the
 * work bounded (canonical ordering is quadratic in a run of combining marks). A longer input is
 * returned unchanged, as an invalid one is.
 */
#define NTFSMAC_NFC_UTF8_MAX_BYTES 4096u

/*
 * 1 if the NUL-terminated string s holds a byte 0xF0 or above (the lead byte of a 4-byte UTF-8
 * sequence, a code point at or above U+10000, or an invalid byte), else 0. This is the choice
 * patch 0017 makes: 1 means ntfsmac_nfc_utf8(), 0 means CFStringNormalize as before.
 */
NTFSMAC_NFC_LINKAGE int ntfsmac_utf8_has_supplementary(const char *s);

/*
 * NFC of the NUL-terminated UTF-8 string in, with the contract of NTFS-3G's
 * ntfs_macosx_normalize_utf8(): on success *target is set to a new NUL-terminated string
 * (malloc; the caller frees it) and its length in bytes is returned.
 *
 * The result is the Unicode NFC of the tables of nfc_data.h (Unicode 17.0.0). A code point the
 * tables do not assign (newer than 17.0.0, a noncharacter, the Todhri and Kirat Rai code points
 * of ADR-023 amendment item 2) has no decomposition, no combining class and no composition there,
 * so it is kept as it is and composes with nothing; that is also what CFStringNormalize does with
 * them on macOS 27 (measured: NFC of U+105D2 U+0307, U+16D68 and U+16D67 U+16D67 unchanged).
 * The probe still calls a name with such a code point not NFC (fail closed); this function does
 * not judge, it only converts.
 *
 * If the input cannot be normalised here (not valid UTF-8: an overlong form, an encoded surrogate,
 * a code point above U+10FFFF, a cut sequence; or longer than NTFSMAC_NFC_UTF8_MAX_BYTES bytes),
 * *target is set to a copy of the input and its length is returned: the name is used as given.
 * There is deliberately no fallback to CFStringNormalize, which would compose such a name wrongly;
 * CFStringNormalize also refuses invalid UTF-8, so NTFS-3G used those names unchanged before.
 * Returns -1 only when memory cannot be allocated; *target is then not changed and NTFS-3G uses
 * the input unchanged as well.
 */
NTFSMAC_NFC_LINKAGE int ntfsmac_nfc_utf8(const char *in, char **target);

#endif /* NTFSMAC_PROBE_NFC_UTF8_H */
