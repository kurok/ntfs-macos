/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef NTFSMAC_COMMON_UTF8_HEX_H
#define NTFSMAC_COMMON_UTF8_HEX_H

/*
 * Two small text helpers of the parsers and of the probe (T-M7-115): a code point as UTF-8, and the
 * value of a hex digit. The way back, UTF-8 to a code point, is ntfsmac_utf8_decode() in
 * include/ntfsmac/label_cp.h: that is the only rule for what is valid UTF-8.
 *
 * Static inline functions in a header, as in devread.h: the scripts that compile the programs by hand
 * have their own source lists.
 *
 * Two places keep their own code. src/probe/nfc_utf8.c is compiled into NTFS-3G as well, with a fixed
 * list of files (scripts/build-ntfs3g.sh). The journal and the serial number of a verdict accept one
 * case of hex digits only, as their formats say.
 */

#include <stddef.h>
#include <stdint.h>

/*
 * Write code point `cp` as UTF-8 to `out` and return the number of bytes, 1 to 4. Not more than these
 * bytes are written, and no NUL. The caller makes sure that there is room for them and that `cp` is
 * not a surrogate and not above U+10FFFF: this function does not check it.
 */
static inline size_t ntfsmac_utf8_encode(uint32_t cp, char *out)
{
	if (cp < 0x80) {
		out[0] = (char)cp;
		return 1;
	}
	if (cp < 0x800) {
		out[0] = (char)(0xC0 | (cp >> 6));
		out[1] = (char)(0x80 | (cp & 0x3F));
		return 2;
	}
	if (cp < 0x10000) {
		out[0] = (char)(0xE0 | (cp >> 12));
		out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
		out[2] = (char)(0x80 | (cp & 0x3F));
		return 3;
	}
	out[0] = (char)(0xF0 | (cp >> 18));
	out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
	out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
	out[3] = (char)(0x80 | (cp & 0x3F));
	return 4;
}

/* The value of the hex digit `c`, upper or lower case, or -1 for any other byte (also NUL). */
static inline int ntfsmac_hex_digit(unsigned char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

#endif /* NTFSMAC_COMMON_UTF8_HEX_H */
