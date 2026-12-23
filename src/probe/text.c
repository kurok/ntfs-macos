/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "posix.h"
#include "text.h"

#include "../common/utf8_hex.h"

#include <string.h>

size_t probe_utf16_to_utf8(const uint16_t *u, size_t n, char *out, size_t cap)
{
	size_t i = 0, len = 0;

	if (cap == 0)
		return 0;
	while (i < n) {
		uint32_t c = u[i];
		char tmp[4];
		size_t k;

		if (c >= 0xD800 && c <= 0xDBFF && i + 1 < n && u[i + 1] >= 0xDC00 && u[i + 1] <= 0xDFFF) {
			c = 0x10000 + ((c - 0xD800) << 10) + (u[i + 1] - 0xDC00);
			i += 2;
		} else {
			i++;
			if (c == 0 || (c >= 0xD800 && c <= 0xDFFF))
				c = 0xFFFD;
		}
		k = ntfsmac_utf8_encode(c, tmp);
		if (len + k > cap - 1)
			break;
		memcpy(out + len, tmp, k);
		len += k;
	}
	out[len] = '\0';
	return len;
}

size_t probe_utf8_append_cut(char *out, size_t len, size_t cap, const char *s, size_t n, bool *cut)
{
	size_t take = n;

	if (cut)
		*cut = n > 0;
	if (cap == 0 || len >= cap)
		return len;
	if (take > cap - 1 - len)
		take = cap - 1 - len;
	/* Do not cut inside a code point: back up over continuation bytes and the lead byte. */
	if (take < n) {
		while (take > 0 && ((unsigned char)s[take] & 0xC0) == 0x80)
			take--;
	}
	memcpy(out + len, s, take);
	len += take;
	out[len] = '\0';
	if (cut)
		*cut = take < n;
	return len;
}

size_t probe_utf8_append(char *out, size_t len, size_t cap, const char *s, size_t n)
{
	return probe_utf8_append_cut(out, len, cap, s, n, NULL);
}
