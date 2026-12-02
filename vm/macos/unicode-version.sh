#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# unicode-version.sh - which Unicode version does the macOS normaliser know? (T-M7-24, issue #33)
#
# Usage, in a disposable guest (Environment B; the script reads only and changes nothing):
#   tart exec -i ntfsmac-NAME /bin/sh -s <vm/macos/unicode-version.sh
# It also runs as `sh vm/macos/unicode-version.sh` on any Mac. No Xcode and no Command Line Tools:
# osascript (JavaScript for Automation) with the Objective-C bridge.
#
# The worker converts names with CFStringNormalize (NTFS-3G libntfs-3g/unistr.c,
# ntfs_macosx_normalize_utf8, nfconv), so that is the normaliser measured here, together with
# NSCharacterSet (the same CoreFoundation character data) and, for information, the ICU of the system.
# For each Unicode version (15.0 as a control, 15.1, 16.0, 17.0) it checks code points that are new in
# that version: assigned (not in illegalCharacterSet) and in the character set of their category, and,
# where the version has them, sequences whose NFC or NFD changes only when the normaliser knows the new
# combining class or canonical decomposition. The expected results come from Python 3.15 unicodedata
# (Unicode 17.0.0). Two controls must come out unknown: a noncharacter and a code point unassigned in 17.0.
# illegalCharacterSet is not a full list of the assigned code points (on macOS 27.2 it also leaves out the
# Tangut ideographs and some variation selectors, which are old), so only the code points named here count.
#
# Output: one line per check (ok / NO), one summary line per version, a conclusion line
#   conclusion: newest fully known Unicode version: X
# A last section, outside the version conclusion, shows a CFStringNormalize defect that does not depend on
# the Unicode version: a supplementary starter followed by a combining mark is composed as if the starter were
# its low 16 bits.
# Exit: 0 measured (whatever the result), 2 osascript failed.
set -eu

echo "== system"
sw_vers 2>/dev/null || echo "sw_vers: not available"
echo "arch: $(uname -m)"

out=$(/usr/bin/osascript -l JavaScript - 2>&1 <<'EOF'
ObjC.import('Foundation');
ObjC.bindFunction('CFStringNormalize', ['void', ['id', 'long']]);
var FORM = { D: 0, C: 2 }; // kCFStringNormalizationFormD, kCFStringNormalizationFormC
var lines = [];
function say(s) { lines.push(s); }
function hex(s) {
	return Array.from(s).map(function (c) { return c.codePointAt(0).toString(16).toUpperCase(); }).join(' ');
}
function cps(list) { return String.fromCodePoint.apply(null, list); }
function cfNormalize(str, form) {
	var m = $.NSMutableString.stringWithString($(str));
	$.CFStringNormalize(m, FORM[form]);
	return m.js;
}

// ICU of the system (information only: the worker does not call ICU).
try {
	ObjC.bindFunction('malloc', ['void *', ['int']]);
	ObjC.bindFunction('u_getVersion', ['void', ['void *']]);
	ObjC.bindFunction('u_getUnicodeVersion', ['void', ['void *']]);
	var p = $.malloc(4), q = $.malloc(4);
	$.u_getVersion(p);
	$.u_getUnicodeVersion(q);
	say('ICU (libicucore): ' + [p[0], p[1], p[2]].join('.') + ', its Unicode data: ' + [q[0], q[1], q[2]].join('.'));
} catch (e) {
	say('ICU version: not found (' + e + ')');
}

var SETS = {
	letter: $.NSCharacterSet.letterCharacterSet,
	symbol: $.NSCharacterSet.symbolCharacterSet,
	digit: $.NSCharacterSet.decimalDigitCharacterSet,
	upper: $.NSCharacterSet.uppercaseLetterCharacterSet
};
var ILLEGAL = $.NSCharacterSet.illegalCharacterSet;

// [code point, category in 17.0, set it must be in, name]
var CHARS = {
	'15.0': [[0x1FAE8, 'So', 'symbol', 'SHAKING FACE']],
	'15.1': [[0x2EBF0, 'Lo', 'letter', 'CJK UNIFIED IDEOGRAPH-2EBF0 (Extension I)'],
		[0x2FFC, 'So', 'symbol', 'IDEOGRAPHIC DESCRIPTION CHARACTER SURROUND FROM RIGHT'],
		[0x31EF, 'So', 'symbol', 'IDEOGRAPHIC DESCRIPTION CHARACTER SUBTRACTION']],
	'16.0': [[0x1FAE9, 'So', 'symbol', 'FACE WITH BAGS UNDER EYES'],
		[0x1CC00, 'So', 'symbol', 'UP-POINTING GO-KART'],
		[0xA7CB, 'Lu', 'upper', 'LATIN CAPITAL LETTER RAMS HORN'],
		[0x10D40, 'Nd', 'digit', 'GARAY DIGIT ZERO'],
		[0x105C0, 'Lo', 'letter', 'TODHRI LETTER A']],
	'17.0': [[0x20C1, 'Sc', 'symbol', 'SAUDI RIYAL SIGN'],
		[0xA7CE, 'Lu', 'upper', 'LATIN CAPITAL LETTER PHARYNGEAL VOICED FRICATIVE'],
		[0x11DE0, 'Nd', 'digit', 'TOLONG SIKI DIGIT ZERO']]
};
// [form, input code points, expected output (Unicode 17.0), what it shows]
var NORM = {
	'15.0': [['C', [0x61, 0x1E4EC, 0x323], [0x1EA1, 0x1E4EC], 'ccc 232 of U+1E4EC NAG MUNDARI SIGN MUHOR: reordered, a+U+0323 composes']],
	'15.1': [],
	'16.0': [['C', [0x11382, 0x113C9], [0x11383], 'composition TULU-TIGALARI LETTER II'],
		['D', [0x11383], [0x11382, 0x113C9], 'decomposition TULU-TIGALARI LETTER II'],
		['C', [0x1611E, 0x1611E], [0x16121], 'composition GURUNG KHEMA VOWEL SIGN U'],
		['C', [0x16D67, 0x16D67], [0x16D68], 'composition KIRAT RAI VOWEL SIGN AI'],
		['D', [0x16D68], [0x16D67, 0x16D67], 'decomposition KIRAT RAI VOWEL SIGN AI'],
		['C', [0x105D2, 0x307], [0x105C9], 'composition TODHRI LETTER EI'],
		['D', [0x105C9], [0x105D2, 0x307], 'decomposition TODHRI LETTER EI'],
		['C', [0x61, 0x10D6B, 0x323], [0x1EA1, 0x10D6B], 'ccc 230 of U+10D6B GARAY COMBINING DOT ABOVE'],
		['C', [0x61, 0x897, 0x323], [0x1EA1, 0x897], 'ccc 230 of U+0897 ARABIC PEPET']],
	'17.0': [['C', [0x61, 0x1ACF, 0x323], [0x1EA1, 0x1ACF], 'ccc 230 of U+1ACF COMBINING DOUBLE CARON'],
		['D', [0x61, 0x1ACF, 0x323], [0x61, 0x323, 0x1ACF], 'ccc 230 of U+1ACF COMBINING DOUBLE CARON (NFD)'],
		['C', [0x61, 0x1E6E6, 0x323], [0x1EA1, 0x1E6E6], 'ccc 230 of U+1E6E6 TAI YO SIGN AU']]
};

function u(cp) { return 'U+' + cp.toString(16).toUpperCase(); }

say('== controls (must be NOT assigned)');
var controlsOk = true;
[[0xFFFF, 'noncharacter'], [0xE0080, 'unassigned in 17.0']].forEach(function (c) {
	var illegal = ILLEGAL.longCharacterIsMember(c[0]);
	if (!illegal) controlsOk = false;
	say((illegal ? 'ok ' : 'NO ') + ' ' + u(c[0]) + ' ' + c[1] + ': ' + (illegal ? 'not assigned' : 'reported as assigned'));
});

var versions = ['15.0', '15.1', '16.0', '17.0'];
var full = {};
versions.forEach(function (v) {
	say('== Unicode ' + v);
	var n = 0, good = 0;
	CHARS[v].forEach(function (c) {
		var assigned = !ILLEGAL.longCharacterIsMember(c[0]);
		var inSet = SETS[c[2]].longCharacterIsMember(c[0]);
		n += 2;
		good += (assigned ? 1 : 0) + (inSet ? 1 : 0);
		say((assigned && inSet ? 'ok ' : 'NO ') + ' ' + u(c[0]) + ' ' + c[3] + ' (' + c[1] + '): ' +
			(assigned ? 'assigned' : 'NOT assigned') + ', ' + (inSet ? 'in ' : 'NOT in ') + c[2] + 'CharacterSet');
	});
	NORM[v].forEach(function (t) {
		var got = cfNormalize(cps(t[1]), t[0]);
		var want = cps(t[2]);
		var ok = got === want;
		n += 1;
		good += ok ? 1 : 0;
		say((ok ? 'ok ' : 'NO ') + ' NF' + t[0] + '(' + hex(cps(t[1])) + ') = ' + hex(got) +
			(ok ? '' : ', Unicode ' + v + ' gives ' + hex(want)) + ': ' + t[3]);
	});
	full[v] = good === n;
	say('Unicode ' + v + ': ' + good + '/' + n + ' checks ' + (good === n ? 'known' : good === 0 ? 'NOT known' : 'PARTLY known'));
});

// Not a version question: CFStringNormalize composes a supplementary starter followed by a combining
// mark as if the starter were its low 16 bits (U+10044 LINEAR B SYLLABLE B055 NU + U+0323 gives U+1E0C,
// D WITH DOT BELOW). Unicode says the sequence is already NFC. Shown for the record (ADR-023 residual).
say('== supplementary starter + combining mark (all Unicode versions; ok = left unchanged)');
[[[0x10044, 0x323], 'U+10044 LINEAR B + U+0323'], [[0x20049, 0x301], 'U+20049 CJK EXT B + U+0301'],
 [[0x1F600, 0x301], 'U+1F600 + U+0301']].forEach(function (t) {
	var got = cfNormalize(cps(t[0]), 'C');
	say((got === cps(t[0]) ? 'ok ' : 'NO ') + ' NFC(' + hex(cps(t[0])) + ') = ' + hex(got) + ': ' + t[1]);
});

var newest = 'older than 15.0';
for (var i = 0; i < versions.length && full[versions[i]]; i++) newest = versions[i];
var partial = versions.filter(function (v) { return !full[v]; });
say('== conclusion');
if (!controlsOk) say('WARNING: a control came out as assigned; the assigned checks prove nothing');
say('conclusion: newest fully known Unicode version: ' + newest);
if (partial.length) say('conclusion: not fully known: ' + partial.join(', ') + ' (see the NO lines)');
lines.join('\n');
EOF
) || {
	printf '%s\n' "$out" >&2
	echo "unicode-version: osascript failed" >&2
	exit 2
}
printf '%s\n' "$out"
