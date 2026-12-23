/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-UTF8-01 (T-M7-115): the UTF-8 encoder and the hex digit of utf8_hex.h and ntfsmac_utf8_decode()
 * (label_cp.c), which the probe, the parsers and the output of the CLI share. The decoder is compared
 * with the table of well-formed sequences of the Unicode Standard (table 3-7), which gives the limits
 * of the second byte and not of the code point, so it is not the same code written twice.
 */
#include "check.h"
#include "ntfsmac/label_cp.h"
#include "utf8_hex.h"

#include <string.h>

/* Table 3-7: the first byte, and the limits of the second one. Every later byte is 80..BF. */
static const struct {
	unsigned char lo, hi, lo2, hi2;
	size_t len;
} well_formed[] = {
	{ 0x00, 0x7F, 0x00, 0xFF, 1 }, { 0xC2, 0xDF, 0x80, 0xBF, 2 }, { 0xE0, 0xE0, 0xA0, 0xBF, 3 },
	{ 0xE1, 0xEC, 0x80, 0xBF, 3 }, { 0xED, 0xED, 0x80, 0x9F, 3 }, { 0xEE, 0xEF, 0x80, 0xBF, 3 },
	{ 0xF0, 0xF0, 0x90, 0xBF, 4 }, { 0xF1, 0xF3, 0x80, 0xBF, 4 }, { 0xF4, 0xF4, 0x80, 0x8F, 4 },
};

static size_t table_len(const unsigned char *s, size_t avail)
{
	size_t i, k;

	for (i = 0; i < sizeof(well_formed) / sizeof(well_formed[0]); i++) {
		if (s[0] < well_formed[i].lo || s[0] > well_formed[i].hi)
			continue;
		if (avail < well_formed[i].len)
			return 0;
		if (well_formed[i].len > 1 && (s[1] < well_formed[i].lo2 || s[1] > well_formed[i].hi2))
			return 0;
		for (k = 2; k < well_formed[i].len; k++)
			if (s[k] < 0x80 || s[k] > 0xBF)
				return 0;
		return well_formed[i].len;
	}
	return 0;
}

/* The sequence s[0..n) and each cut of it. Returns 0 and says which one at a difference. */
static int same_as_table(const unsigned char *s, size_t n)
{
	size_t avail;

	for (avail = 0; avail <= n; avail++) {
		uint32_t cp = 0xFFFFFFFF;
		size_t want = avail > 0 ? table_len(s, avail) : 0;
		size_t got = ntfsmac_utf8_decode(s, avail, &cp);

		if (got != want || (got == 0) != (cp == 0xFFFFFFFF)) {
			fprintf(stderr, "bytes %02X %02X %02X %02X, %zu of them given: length %zu, not %zu\n",
				s[0], s[1], s[2], s[3], avail, got, want);
			return 0;
		}
	}
	return 1;
}

/* Every sequence of 1 to 3 bytes; with 4 bytes the last two are the edges of 80..BF. */
static void test_decode_sequences(void)
{
	static const unsigned char edge[] = { 0x00, 0x41, 0x7F, 0x80, 0xA5, 0xBF, 0xC0, 0xFF };
	unsigned a, b, c, d;

	for (a = 0; a < 256; a++) {
		for (b = 0; b < 256; b++) {
			for (c = 0; c < 256; c++) {
				unsigned char s[4] = { (unsigned char)a, (unsigned char)b, (unsigned char)c, 0 };

				REQUIRE(same_as_table(s, 3));
			}
			for (c = 0; a >= 0xF0 && c < sizeof(edge); c++) {
				for (d = 0; d < sizeof(edge); d++) {
					unsigned char s[4] = { (unsigned char)a, (unsigned char)b, edge[c], edge[d] };

					REQUIRE(same_as_table(s, 4));
				}
			}
		}
	}
}

/* Every code point to UTF-8 and back. The encoder does not check its input, so what it makes of a
 * surrogate or of a value above U+10FFFF is the sequence that the decoder must refuse. */
static void test_round_trip(void)
{
	uint32_t cp;

	for (cp = 0; cp < 0x140000; cp++) {
		size_t want = cp < 0x80 ? 1 : cp < 0x800 ? 2 : cp < 0x10000 ? 3 : 4;
		int scalar = cp <= 0x10FFFF && !(cp >= 0xD800 && cp <= 0xDFFF);
		unsigned char u[5];
		uint32_t back = 0xFFFFFFFF;
		size_t n, i;

		memset(u, 0xEE, sizeof(u));
		n = ntfsmac_utf8_encode(cp, (char *)u);
		REQUIRE(n == want);
		for (i = n; i < sizeof(u); i++)
			REQUIRE(u[i] == 0xEE); /* nothing behind the sequence */
		REQUIRE(ntfsmac_utf8_decode(u, n, &back) == (scalar ? n : 0));
		REQUIRE(back == (scalar ? cp : 0xFFFFFFFF));
		REQUIRE(ntfsmac_utf8_decode(u, n - 1, &back) == 0);
	}
}

static void test_too_long(void)
{
	static const struct {
		const char *bytes;
		size_t len;
	} bad[] = {
		{ "\xC0\x80", 2 }, { "\xC0\xAF", 2 }, { "\xC1\xBF", 2 },		 /* NUL, '/', U+007F */
		{ "\xE0\x80\xAF", 3 }, { "\xE0\x9F\xBF", 3 },			 /* '/', U+07FF */
		{ "\xF0\x80\x80\xAF", 4 }, { "\xF0\x8F\xBF\xBF", 4 },		 /* '/', U+FFFF */
		{ "\xF8\x88\x80\x80\x80", 5 }, { "\xFC\x84\x80\x80\x80\x80", 6 }, /* forms of 5 and 6 bytes */
	};
	size_t i;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		uint32_t cp;

		CHECK(ntfsmac_utf8_decode((const unsigned char *)bad[i].bytes, bad[i].len, &cp) == 0);
	}
}

static void test_hex_digit(void)
{
	static const char lower[] = "0123456789abcdef", upper[] = "0123456789ABCDEF";
	int c;

	for (c = 0; c < 256; c++) {
		int want = -1, i;

		for (i = 0; i < 16; i++)
			if (c == lower[i] || c == upper[i])
				want = i;
		CHECK_EQ_INT(ntfsmac_hex_digit((unsigned char)c), want);
	}
}

int main(void)
{
	test_decode_sequences();
	test_round_trip();
	test_too_long();
	test_hex_digit();
	if (g_failures != 0)
		return 1;
	puts("test_utf8_hex: OK");
	return 0;
}
