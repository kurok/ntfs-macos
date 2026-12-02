/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * NFC of a UTF-8 string with the probe's tables, for NTFS-3G's name conversion (patch 0017).
 * See nfc_utf8.h. Also compiled into libntfs-3g/unistr.c by that patch, so it uses only the C
 * library and nfc.c, and keeps the work buffer off the stack (worker threads).
 */
#include "posix.h"
#include "nfc_utf8.h"

#include <stdlib.h>
#include <string.h>

/*
 * CESU-8 (a supplementary code point written as two encoded surrogates, e.g. ED A0 80 ED B1 84
 * CC A3 for U+10044 U+0323) has no byte 0xF0 or above, so it goes to CFStringNormalize as before.
 * That is safe: measured on macOS 27.2, CFStringCreateWithCString refuses such a string (NULL), so
 * ntfs_macosx_normalize_utf8() fails and NTFS-3G uses the name unchanged; the wrong composition of
 * issue #72 is not reached this way. test_has_supplementary() in tests/unit/probe/test_nfc_utf8.c
 * asserts this routing on purpose.
 */
NTFSMAC_NFC_LINKAGE int ntfsmac_utf8_has_supplementary(const char *s)
{
	const unsigned char *p = (const unsigned char *)s;

	for (; *p; p++)
		if (*p >= 0xF0)
			return 1;
	return 0;
}

/*
 * Strict UTF-8 to code points: no overlong form, no encoded surrogate, nothing above U+10FFFF, no
 * cut sequence (the rules CoreFoundation applies too). cp has room for strlen(s) code points.
 * Returns the number of code points written, or (size_t)-1 if s is not valid UTF-8.
 */
static size_t nfc_utf8_to_codepoints(const unsigned char *s, uint32_t *cp)
{
	size_t n = 0;

	while (*s) {
		uint32_t c = *s, min;
		int more, i;

		if (c < 0x80) {
			more = 0;
			min = 0;
		} else if (c >= 0xC2 && c <= 0xDF) {
			more = 1;
			c &= 0x1F;
			min = 0x80;
		} else if (c >= 0xE0 && c <= 0xEF) {
			more = 2;
			c &= 0x0F;
			min = 0x800;
		} else if (c >= 0xF0 && c <= 0xF4) {
			more = 3;
			c &= 0x07;
			min = 0x10000;
		} else {
			return (size_t)-1;
		}
		for (i = 1; i <= more; i++) {
			if ((s[i] & 0xC0) != 0x80)
				return (size_t)-1; /* also stops at the terminating NUL */
			c = (c << 6) | (s[i] & 0x3Fu);
		}
		if (c < min || c > 0x10FFFF || (c >= 0xD800 && c <= 0xDFFF))
			return (size_t)-1;
		s += more + 1;
		cp[n++] = c;
	}
	return n;
}

/* Input unchanged: a copy, so the caller frees *target as after a conversion. */
static int nfc_utf8_copy(const char *in, char **target)
{
	size_t len = strlen(in);
	char *r = malloc(len + 1);

	if (r == NULL)
		return -1;
	memcpy(r, in, len + 1);
	*target = r;
	return (int)len;
}

NTFSMAC_NFC_LINKAGE int ntfsmac_nfc_utf8(const char *in, char **target)
{
	size_t inlen = strlen(in), n, k, i, len = 0;
	uint32_t *src, *cp;
	char *r;

	if (inlen > NTFSMAC_NFC_UTF8_MAX_BYTES)
		return nfc_utf8_copy(in, target); /* not normalised here; never CFStringNormalize */
	/* At most one code point per input byte; heap, not stack (worker threads). */
	src = malloc((inlen + 1) * sizeof(*src));
	cp = malloc((inlen + 1) * NTFSMAC_NFC_EXPANSION * sizeof(*cp));
	if (src == NULL || cp == NULL) {
		free(src);
		free(cp);
		return -1;
	}
	n = nfc_utf8_to_codepoints((const unsigned char *)in, src);
	k = n == (size_t)-1 ? (size_t)-1
			    : ntfsmac_nfc_normalize_codepoints(src, n, cp, (inlen + 1) * NTFSMAC_NFC_EXPANSION);
	free(src);
	if (k == (size_t)-1) {
		free(cp);
		return nfc_utf8_copy(in, target);
	}
	r = malloc(k * 4 + 1);
	if (r == NULL) {
		free(cp);
		return -1;
	}
	/*
	 * The output holds no surrogate (the input had none) and nothing above U+10FFFF. k is at most
	 * (inlen + 1) * NTFSMAC_NFC_EXPANSION, so k * 4 + 1 does not overflow and len fits in an int.
	 */
	for (i = 0; i < k; i++) {
		uint32_t c = cp[i];

		if (c < 0x80) {
			r[len++] = (char)c;
		} else if (c < 0x800) {
			r[len++] = (char)(0xC0 | (c >> 6));
			r[len++] = (char)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			r[len++] = (char)(0xE0 | (c >> 12));
			r[len++] = (char)(0x80 | ((c >> 6) & 0x3F));
			r[len++] = (char)(0x80 | (c & 0x3F));
		} else {
			r[len++] = (char)(0xF0 | (c >> 18));
			r[len++] = (char)(0x80 | ((c >> 12) & 0x3F));
			r[len++] = (char)(0x80 | ((c >> 6) & 0x3F));
			r[len++] = (char)(0x80 | (c & 0x3F));
		}
	}
	r[len] = '\0';
	free(cp);
	*target = r;
	return (int)len;
}
