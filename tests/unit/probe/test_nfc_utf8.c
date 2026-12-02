/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * probe.nfc_utf8: the UTF-8 wrapper of the probe's normaliser (src/probe/nfc_utf8.c), which
 * patch 0017 of NTFS-3G uses for names with a code point at or above U+10000 (issue #72,
 * ADR-023 amendment item 4(b)).
 *
 * Without arguments: the fixed cases below; exit 0 if all pass.
 * With --tool: a filter for test_nfc_utf8.py; each input line is a string as hexadecimal UTF-8
 * bytes (an empty line is the empty string), each output line the result as hexadecimal bytes, or
 * "ERR" if the returned length is not the length of the result.
 */
#include "../../../src/probe/posix.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "nfc_utf8.h"

static int failures;

#define CHECK(cond)                                                              \
	do {                                                                     \
		if (!(cond)) {                                                   \
			fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
			failures++;                                              \
		}                                                                \
	} while (0)

#define END 0xFFFFFFFFu /* terminator of the code point lists below */

static size_t encode(const uint32_t *cp, char *out)
{
	size_t n = 0;

	for (; *cp != END; cp++) {
		uint32_t c = *cp;

		if (c < 0x80) {
			out[n++] = (char)c;
		} else if (c < 0x800) {
			out[n++] = (char)(0xC0 | (c >> 6));
			out[n++] = (char)(0x80 | (c & 0x3F));
		} else if (c < 0x10000) {
			out[n++] = (char)(0xE0 | (c >> 12));
			out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
			out[n++] = (char)(0x80 | (c & 0x3F));
		} else {
			out[n++] = (char)(0xF0 | (c >> 18));
			out[n++] = (char)(0x80 | ((c >> 12) & 0x3F));
			out[n++] = (char)(0x80 | ((c >> 6) & 0x3F));
			out[n++] = (char)(0x80 | (c & 0x3F));
		}
	}
	out[n] = '\0';
	return n;
}

/* ntfsmac_nfc_utf8(in) must give exactly want (both NUL-terminated byte strings). */
static void expect_bytes(const char *what, const char *in, const char *want)
{
	char *got = NULL;
	int len = ntfsmac_nfc_utf8(in, &got);

	if (len < 0 || got == NULL) {
		fprintf(stderr, "FAIL %s: returned %d\n", what, len);
		failures++;
		return;
	}
	if ((size_t)len != strlen(got) || strcmp(got, want) != 0) {
		size_t i;

		fprintf(stderr, "FAIL %s: length %d, got", what, len);
		for (i = 0; got[i]; i++)
			fprintf(stderr, " %02X", (unsigned char)got[i]);
		fprintf(stderr, "\n");
		failures++;
	}
	free(got);
}

/* NFC of the code points in must be the code points want. */
static void expect(const char *what, const uint32_t *in, const uint32_t *want)
{
	static char a[4 * 300 + 1], b[4 * 300 + 1];

	encode(in, a);
	encode(want, b);
	expect_bytes(what, a, b);
}

static void expect_same(const char *what, const uint32_t *in)
{
	expect(what, in, in);
}

static void test_measured_table(void)
{
	/* Supplementary starter + mark: CFStringNormalize composes the low 16 bits; Unicode leaves them. */
	static const uint32_t a[] = { 0x10044, 0x0323, END };             /* CF: U+1E0C */
	static const uint32_t b[] = { 0x10041, 0x0300, END };             /* CF: U+00C0 */
	static const uint32_t c[] = { 0x10044, 0x0323, 0x0301, END };     /* CF: U+1E0C U+0301 */
	static const uint32_t d[] = { 0x10044, 0x0301, 0x0323, END };     /* CF: U+1E0C U+0301 */
	static const uint32_t d_nfc[] = { 0x10044, 0x0323, 0x0301, END }; /* canonical order only */
	static const uint32_t e[] = { 0x10044, 0x0300, 0x0301, END };     /* CF: unchanged too */
	static const uint32_t f[] = { 0x20049, 0x0301, END };             /* CF: U+00CD */
	static const uint32_t g[] = { 0x41, 0x0300, 0x10044, 0x0323, END };
	static const uint32_t g_nfc[] = { 0xC0, 0x10044, 0x0323, END };   /* CF: U+00C0 U+1E0C */
	static const uint32_t h[] = { 0x10044, 0x0323, 0x44, 0x0323, END };
	static const uint32_t h_nfc[] = { 0x10044, 0x0323, 0x1E0C, END }; /* CF: U+1E0C U+1E0C */

	/* Where CFStringNormalize is right, the result is the same. */
	static const uint32_t chakma[] = { 0x11131, 0x11127, END }, chakma_nfc[] = { 0x1112E, END };
	static const uint32_t kaithi[] = { 0x11099, 0x110BA, END }, kaithi_nfc[] = { 0x1109A, END };
	static const uint32_t grantha[] = { 0x11347, 0x1133E, END }, grantha_nfc[] = { 0x1134B, END };
	static const uint32_t music[] = { 0x1D15E, END }, music_nfc[] = { 0x1D157, 0x1D165, END };
	static const uint32_t cjk[] = { 0x2F800, END }, cjk_nfc[] = { 0x4E3D, END };

	expect_same("10044 0323", a);
	expect_same("10041 0300", b);
	expect_same("10044 0323 0301", c);
	expect("10044 0301 0323", d, d_nfc);
	expect_same("10044 0300 0301", e);
	expect_same("20049 0301", f);
	expect("0041 0300 10044 0323", g, g_nfc);
	expect("10044 0323 0044 0323", h, h_nfc);
	expect("Chakma 11131 11127", chakma, chakma_nfc);
	expect("Kaithi 11099 110BA", kaithi, kaithi_nfc);
	expect("Grantha 11347 1133E", grantha, grantha_nfc);
	expect("singleton 1D15E", music, music_nfc);
	expect("singleton 2F800", cjk, cjk_nfc);
}

static void test_bmp_and_empty(void)
{
	static const uint32_t a[] = { 0x41, 0x0300, END }, a_nfc[] = { 0xC0, END };
	static const uint32_t e[] = { 0x63, 0x61, 0x66, 0x65, 0x0301, 0x2E, 0x74, END };
	static const uint32_t e_nfc[] = { 0x63, 0x61, 0x66, 0xE9, 0x2E, 0x74, END };
	static const uint32_t hangul[] = { 0x1100, 0x1161, 0x11A8, END }, hangul_nfc[] = { 0xAC01, END };
	static const uint32_t ascii[] = { 0x6E, 0x6F, 0x74, 0x65, 0x73, END };
	static const uint32_t nfc[] = { 0xE9, 0x4E2D, 0x0627, END };
	static const uint32_t tib[] = { 0x0F73, END }, tib_nfc[] = { 0x0F71, 0x0F72, END };

	expect("A U+0300", a, a_nfc);
	expect("cafe U+0301", e, e_nfc);
	expect("Hangul jamo", hangul, hangul_nfc);
	expect_same("ASCII", ascii);
	expect_same("BMP NFC", nfc);
	expect("Tibetan U+0F73 (composition exclusion)", tib, tib_nfc);
	expect_bytes("empty", "", "");
}

static void test_unassigned_and_gaps(void)
{
	/* Not assigned in Unicode 17.0.0 (or noncharacters): kept, compose with nothing. */
	static const uint32_t u1[] = { 0x50000, 0x0301, END };
	static const uint32_t u2[] = { 0x1FAFA, 0x0323, END };
	static const uint32_t u3[] = { 0x61, 0x0378, 0x10000, END };
	static const uint32_t u4[] = { 0x10FFFF, 0x0301, END };
	static const uint32_t u5[] = { 0x1FFFE, END };
	/* Not assigned in the tables (ADR-023 amendment item 2), as CFStringNormalize on macOS 27. */
	static const uint32_t todhri1[] = { 0x105D2, 0x0307, END };
	static const uint32_t todhri2[] = { 0x105C9, END };
	static const uint32_t kirat1[] = { 0x16D68, END };
	static const uint32_t kirat2[] = { 0x16D67, 0x16D67, END };
	static const uint32_t kirat3[] = { 0x16D63, 0x16D67, END };
	/* Other names with supplementary code points. */
	static const uint32_t emoji1[] = { 0x1F600, 0x0301, END };
	static const uint32_t emoji2[] = { 0x1F468, 0x200D, 0x1F469, 0x2E, 0x74, 0x78, 0x74, END };
	static const uint32_t newer[] = { 0x61, 0x1FAE9, END };
	static const uint32_t pua[] = { 0xF0000, 0x0301, END };

	expect_same("unassigned U+50000 U+0301", u1);
	expect_same("unassigned U+1FAFA U+0323", u2);
	expect_same("unassigned U+0378", u3);
	expect_same("noncharacter U+10FFFF U+0301", u4);
	expect_same("noncharacter U+1FFFE", u5);
	expect_same("Todhri U+105D2 U+0307", todhri1);
	expect_same("Todhri U+105C9", todhri2);
	expect_same("Kirat Rai U+16D68", kirat1);
	expect_same("Kirat Rai U+16D67 U+16D67", kirat2);
	expect_same("Kirat Rai U+16D63 U+16D67", kirat3);
	expect_same("emoji U+0301", emoji1);
	expect_same("emoji ZWJ", emoji2);
	expect_same("Unicode 16.0 U+1FAE9", newer);
	expect_same("private use U+F0000 U+0301", pua);
}

/* units of a code point list in UTF-16 */
static size_t units(const uint32_t *cp)
{
	size_t n = 0;

	for (; *cp != END; cp++)
		n += *cp >= 0x10000 ? 2 : 1;
	return n;
}

/*
 * A name in NFD may have more than 255 UTF-16 units and fit after NFC; it must be normalised (it
 * was by CFStringNormalize before patch 0017). Inputs up to NTFSMAC_NFC_UTF8_MAX_BYTES bytes are
 * normalised, longer ones are returned unchanged.
 */
static void test_long_nfd(void)
{
	static uint32_t in[NTFSMAC_NFC_UTF8_MAX_BYTES + 8], want[NTFSMAC_NFC_UTF8_MAX_BYTES + 8];
	static char a[4 * (NTFSMAC_NFC_UTF8_MAX_BYTES + 8) + 1], b[4 * (NTFSMAC_NFC_UTF8_MAX_BYTES + 8) + 1];
	size_t i, n, m;
	char *got;

	/* e U+0301 x 130, U+1F600, ".txt": 266 units in, 136 after NFC (e-acute x 130). */
	n = m = 0;
	for (i = 0; i < 130; i++) {
		in[n++] = 0x65;
		in[n++] = 0x0301;
		want[m++] = 0xE9;
	}
	in[n++] = want[m++] = 0x1F600;
	in[n++] = want[m++] = 0x2E;
	in[n++] = want[m++] = 0x74;
	in[n++] = want[m++] = 0x78;
	in[n++] = want[m++] = 0x74;
	in[n] = want[m] = END;
	CHECK(units(in) == 266 && units(want) == 136);
	encode(in, a);
	encode(want, b);
	expect_bytes("e U+0301 x 130 + emoji: 266 units in, 136 out", a, b);

	/* Hangul jamo L V T x 100 (300 units, 900 bytes), U+1F600: 302 units in, 102 out. */
	n = m = 0;
	for (i = 0; i < 100; i++) {
		in[n++] = 0x1100 + (uint32_t)(i % 19);
		in[n++] = 0x1161 + (uint32_t)(i % 21);
		in[n++] = 0x11A8 + (uint32_t)(i % 27);
		want[m++] = 0xAC00 + ((uint32_t)(i % 19) * 21 + (uint32_t)(i % 21)) * 28 + 1 + (uint32_t)(i % 27);
	}
	in[n++] = want[m++] = 0x1F600;
	in[n] = want[m] = END;
	CHECK(units(in) == 302 && units(want) == 102);
	encode(in, a);
	encode(want, b);
	expect_bytes("Hangul jamo x 300 + emoji: 302 units in, 102 out", a, b);

	/* Exactly NTFSMAC_NFC_UTF8_MAX_BYTES bytes: U+1F600, then e U+0301 (3 bytes), then x to fill. */
	n = m = 0;
	in[n++] = want[m++] = 0x1F600;
	for (i = 4; i + 3 <= NTFSMAC_NFC_UTF8_MAX_BYTES; i += 3) {
		in[n++] = 0x65;
		in[n++] = 0x0301;
		want[m++] = 0xE9;
	}
	for (; i < NTFSMAC_NFC_UTF8_MAX_BYTES; i++)
		in[n++] = want[m++] = 0x78;
	in[n] = want[m] = END;
	CHECK(encode(in, a) == NTFSMAC_NFC_UTF8_MAX_BYTES);
	encode(want, b);
	expect_bytes("NTFSMAC_NFC_UTF8_MAX_BYTES bytes: normalised", a, b);

	/* One byte more: returned unchanged, as a new string. */
	in[n++] = 0x78;
	in[n] = END;
	CHECK(encode(in, a) == NTFSMAC_NFC_UTF8_MAX_BYTES + 1);
	expect_bytes("NTFSMAC_NFC_UTF8_MAX_BYTES + 1 bytes: unchanged", a, a);
	got = NULL;
	CHECK(ntfsmac_nfc_utf8(a, &got) == (int)strlen(a) && got != NULL && got != a);
	free(got);

	/* Above the cap and invalid as well: unchanged. */
	strcat(a, "\xC0\x80");
	expect_bytes("above the cap, invalid: unchanged", a, a);
}

static void test_invalid_and_long(void)
{
	static const char *const bad[] = {
		"\xF0\x90\x81\x84\xCC\xA3\xED\xA0\x80", /* U+10044 U+0323 and an encoded surrogate */
		"\xED\xB0\x80\xF0\x9F\x98\x80",         /* a low surrogate, then U+1F600 */
		"A\xCC\x80\xC0\x80",                    /* overlong NUL: A U+0300 must stay decomposed */
		"\xF4\x90\x80\x80\xCC\x81",             /* above U+10FFFF */
		"\xF5\x80\x80\x80",                     /* invalid lead byte */
		"A\xCC\x80\xF0\x90\x81",                /* cut 4-byte sequence */
		"\x80\xCC\x81",                         /* lone continuation byte */
		"\xE0\x80\xAF",                         /* overlong '/' */
		"\xF0\x8F\xBF\xBF",                     /* overlong U+FFFF */
	};
	static uint32_t big[300];
	size_t i;
	char *got;

	for (i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
		char what[32];

		snprintf(what, sizeof(what), "invalid UTF-8 #%zu", i);
		expect_bytes(what, bad[i], bad[i]); /* unchanged copy */
	}

	/* 126 x U+1F600 then A U+0300: 254 units, normalised (U+00C0). */
	for (i = 0; i < 126; i++)
		big[i] = 0x1F600;
	big[126] = 0x41;
	big[127] = 0x0300;
	big[128] = END;
	{
		static uint32_t want[130];

		memcpy(want, big, sizeof(uint32_t) * 126);
		want[126] = 0xC0;
		want[127] = END;
		expect("254 units", big, want);
	}
	/* 127 x U+1F600 then A U+0300: 256 units in and out; too long for a name, but NTFS-3G checks that. */
	for (i = 0; i < 127; i++)
		big[i] = 0x1F600;
	big[127] = 0x41;
	big[128] = 0x0300;
	big[129] = END;
	{
		static uint32_t want[130];

		memcpy(want, big, sizeof(uint32_t) * 127);
		want[127] = 0xC0;
		want[128] = END;
		expect("256 units", big, want);
	}

	test_long_nfd();

	/* The returned string is a new allocation also for an unchanged input. */
	got = NULL;
	CHECK(ntfsmac_nfc_utf8(bad[0], &got) == (int)strlen(bad[0]) && got != NULL && got != bad[0]);
	free(got);
}

static void test_has_supplementary(void)
{
	CHECK(ntfsmac_utf8_has_supplementary("") == 0);
	CHECK(ntfsmac_utf8_has_supplementary("abc.txt") == 0);
	CHECK(ntfsmac_utf8_has_supplementary("caf\xC3\xA9") == 0);
	CHECK(ntfsmac_utf8_has_supplementary("e\xCC\x81\xE4\xB8\xAD\xEF\xBF\xBF") == 0); /* up to U+FFFF */
	/*
	 * Encoded surrogates (CESU-8 of U+10044 U+0323) have no byte 0xF0: CF path, as before, on purpose.
	 * CFStringCreateWithCString refuses them (measured, macOS 27.2), so NTFS-3G keeps the name as given.
	 */
	CHECK(ntfsmac_utf8_has_supplementary("\xED\xA0\x80") == 0);
	CHECK(ntfsmac_utf8_has_supplementary("\xED\xA0\x80\xED\xB1\x84\xCC\xA3") == 0);
	CHECK(ntfsmac_utf8_has_supplementary("x\xF0\x90\x81\x84\xCC\xA3") == 1);
	CHECK(ntfsmac_utf8_has_supplementary("\xF0\x9F\x98\x80") == 1);
	CHECK(ntfsmac_utf8_has_supplementary("\xF5") == 1); /* invalid either way: input kept */
}

static int tool(void)
{
	char line[8192];

	while (fgets(line, sizeof(line), stdin)) {
		char in[4096], *got = NULL;
		size_t n = 0, i;
		int len;

		for (i = 0; line[i] && line[i] != '\n' && line[i + 1] && line[i + 1] != '\n'; i += 2) {
			unsigned v;

			if (n + 1 >= sizeof(in) || sscanf(line + i, "%2x", &v) != 1)
				return 2;
			in[n++] = (char)v;
		}
		in[n] = '\0';
		len = ntfsmac_nfc_utf8(in, &got);
		if (len < 0 || got == NULL || (size_t)len != strlen(got)) {
			puts("ERR");
		} else {
			for (i = 0; got[i]; i++)
				printf("%02X", (unsigned char)got[i]);
			putchar('\n');
		}
		free(got);
	}
	return 0;
}

int main(int argc, char **argv)
{
	if (argc == 2 && strcmp(argv[1], "--tool") == 0)
		return tool();
	test_measured_table();
	test_bmp_and_empty();
	test_unassigned_and_gaps();
	test_invalid_and_long();
	test_has_supplementary();
	if (failures) {
		fprintf(stderr, "%d failure(s)\n", failures);
		return 1;
	}
	printf("probe.nfc_utf8: all cases pass (tables Unicode %s)\n", ntfsmac_nfc_unicode_version());
	return 0;
}
