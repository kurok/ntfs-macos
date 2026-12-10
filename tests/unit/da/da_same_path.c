/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * U-DMN-DA-07 (T-M7-59): ntfsmac_da_same_path(), the path comparison that binds macFUSE's disk of a
 * mount to its session (rule 3 of the clean-session proof, ARCHITECTURE section 7). A path with a
 * code point at or above U+10000 is compared by the probe's NFC tables, as patch 0017 does in the
 * worker; CFStringNormalize composes a supplementary starter with a following mark as if it were
 * its low 16 bits, so two different mount points compared equal before the fix. macOS only: on
 * other hosts the function is a byte comparison and the test exits 77 (skipped).
 */
#include "check.h"
#include "internal.h"

#include <stdio.h>

#if defined(__APPLE__)

#define MP "/Volumes/x"
#define U10044 "\xF0\x90\x81\x84" /* a Linear B letter (low 16 bits 0x0044, `D`) */
#define U20049 "\xF0\xA0\x81\x89" /* a CJK ideograph of plane 2 (low 16 bits 0x0049, `I`) */
#define U0301 "\xCC\x81"          /* COMBINING ACUTE ACCENT, ccc 230 */
#define U0323 "\xCC\xA3"          /* COMBINING DOT BELOW, ccc 220 */
#define U1E0C "\xE1\xB8\x8C"      /* LATIN CAPITAL LETTER D WITH DOT BELOW */
#define U00CD "\xC3\x8D"          /* LATIN CAPITAL LETTER I WITH ACUTE */
#define U00E9 "\xC3\xA9"          /* LATIN SMALL LETTER E WITH ACUTE */

int main(void)
{
	/* the defect: different mount points that CFStringNormalize made equal */
	CHECK(!ntfsmac_da_same_path(MP U10044 U0323, MP U1E0C));
	CHECK(!ntfsmac_da_same_path(MP U1E0C, MP U10044 U0323));
	CHECK(!ntfsmac_da_same_path(MP U20049 U0301, MP U00CD));
	CHECK(!ntfsmac_da_same_path(MP U00CD, MP U20049 U0301));

	/* a supplementary path is still the same as itself: the byte shortcut and the own NFC */
	CHECK(ntfsmac_da_same_path(MP U10044 U0323, MP U10044 U0323));
	CHECK(ntfsmac_da_same_path(MP U10044 U0323 U0301, MP U10044 U0301 U0323)); /* canonical order */
	CHECK(ntfsmac_da_same_path(MP U10044 U0301 U0323, MP U10044 U0323 U0301));
	CHECK(!ntfsmac_da_same_path(MP U10044 U0323, MP U10044 U0301));

	/* BMP paths keep CFStringNormalize: NFD and NFC of one name are the same path */
	CHECK(ntfsmac_da_same_path(MP "e" U0301, MP U00E9));
	CHECK(ntfsmac_da_same_path(MP U00E9, MP "e" U0301));
	CHECK(ntfsmac_da_same_path(MP "\xE1\x84\x80\xE1\x85\xA1", MP "\xEA\xB0\x80")); /* U+1100 U+1161, U+AC00 */
	CHECK(ntfsmac_da_same_path(MP "\xEA\xB0\x80", MP "\xE1\x84\x80\xE1\x85\xA1"));

	/* different paths stay different; NULL is never the same */
	CHECK(!ntfsmac_da_same_path("/Volumes/a", "/Volumes/b"));
	CHECK(!ntfsmac_da_same_path(MP U00E9, MP "e"));
	CHECK(!ntfsmac_da_same_path(NULL, MP));
	CHECK(!ntfsmac_da_same_path(MP, NULL));
	CHECK(!ntfsmac_da_same_path(NULL, NULL));

	/* input the own NFC cannot normalise (invalid UTF-8 with a byte 0xF0 or above) is compared as given */
	CHECK(ntfsmac_da_same_path(MP "\xF5" "a", MP "\xF5" "a"));
	CHECK(!ntfsmac_da_same_path(MP "\xF5" "a", MP "\xF5" "b"));
	CHECK(!ntfsmac_da_same_path(MP "\xF0\x90", MP));

	if (g_failures != 0) {
		fprintf(stderr, "%d failure(s)\n", g_failures);
		return 1;
	}
	return 0;
}

#else /* !__APPLE__ */

int main(void)
{
	(void)g_failures;
	puts("skipped: ntfsmac_da_same_path() is a byte comparison without CoreFoundation");
	return 77;
}

#endif /* __APPLE__ */
