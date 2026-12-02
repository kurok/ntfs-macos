#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""NFC module of the probe (src/probe/nfc.c) against Python's unicodedata (stdlib only).

The tables of src/probe/nfc_data.h come from unicodedata (gen_nfc.py). This test runs
the C code over many inputs and compares the NFC form and the "is normalized" answer:
  - every code point alone (lone surrogates included),
  - every canonical composition pair, in both orders, and with a second combining mark,
  - random sequences of starters and combining marks of different classes (ordering),
  - Hangul syllables and jamo sequences,
  - the names of the fixtures, when --names-dir is given (names-nfd.all, names-nfc.all).
The full comparison needs a Python whose unicodedata has the tables' Unicode version (the pin of
src/common/unicode_pin.py: Python 3.15 for 17.0.0). tests/unit/probe/CMakeLists.txt looks for one
and passes --require-same-version, so a wrong table cannot pass there. With another Python (the
python3 3.13 of Environment A has 15.1.0) only the code points of the STABLE blocks that this
Python assigns are compared, and the test
prints a NOTE that says so; the ctest probe.nfc_full_python then shows the gap (skipped off macOS,
failed on a macOS host).
The code points of src/common/unicode_pin.py MACOS_GAPS are not assigned in the tables (the
macOS normaliser differs from Unicode there): inputs that hold one, or whose NFC holds one,
are left out of the comparison with Python and checked by test_macos_gaps.
"""
import argparse
import os
import random
import subprocess
import sys
import unicodedata
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "src", "common"))
import unicode_pin  # noqa: E402

ARGS = None
gap = unicode_pin.macos_gap


def to_units(cps):
    out = []
    for c in cps:
        if c >= 0x10000:
            c -= 0x10000
            out += [0xD800 + (c >> 10), 0xDC00 + (c & 0x3FF)]
        else:
            out.append(c)
    return out


def from_cps(cps):
    return "".join(chr(c) for c in cps)


def run_tool(cases):
    """cases: lists of code points -> list of (normalized, nfc code point list)."""
    data = "".join(" ".join("%X" % u for u in to_units(c)) + "\n" for c in cases)
    r = subprocess.run([ARGS.tool], input=data.encode(), capture_output=True, check=True)
    out = []
    for line in r.stdout.decode().splitlines():
        parts = line.split()
        out.append((int(parts[0]), [int(x, 16) for x in parts[1:]]))
    assert len(out) == len(cases), (len(out), len(cases))
    return out


def expected(cps):
    s = from_cps(cps)
    n = unicodedata.normalize("NFC", s)
    ok = n == s
    # a code point the tables' Unicode version does not assign is not trusted (fail closed);
    # lone surrogates and private use code points (category Co) are not "unassigned"
    if any(unicodedata.category(chr(c)) == "Cn" or gap(c) for c in cps):
        ok = False
    return (1 if ok else 0), [ord(c) for c in n]


def touches_gap(cps):
    """The input or its NFC (by Python) holds a code point of MACOS_GAPS."""
    return any(gap(c) for c in cps) or any(gap(ord(c)) for c in unicodedata.normalize("NFC", from_cps(cps)))


class Nfc(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.tool_version = subprocess.run([ARGS.tool, "--version"], capture_output=True,
                                          check=True).stdout.decode().strip()
        cls.same_version = cls.tool_version == unicodedata.unidata_version
        if cls.same_version:
            print("tables: Unicode %s; python %s: Unicode %s: FULL comparison" % (
                cls.tool_version, sys.version.split()[0], unicodedata.unidata_version), file=sys.stderr)
        else:
            print("NOTE: tables: Unicode %s; python %s: Unicode %s: PARTIAL comparison (only the STABLE "
                  "blocks); the full one needs %s" % (cls.tool_version, sys.version.split()[0],
                                                      unicodedata.unidata_version, unicode_pin.PYTHON_HINT),
                  file=sys.stderr)
            if ARGS.require_same_version:
                raise AssertionError("--require-same-version: this Python has Unicode %s, the tables %s"
                                     % (unicodedata.unidata_version, cls.tool_version))

    # Blocks that have been complete for many Unicode versions: with another version of Python only
    # these are compared, since the two versions assign different characters (the probe, fail
    # closed, calls a character the tables do not know not NFC). The full range is compared only
    # with a Python of the tables' version (see the module docstring).
    STABLE = ((0, 0x530), (0x590, 0x700), (0x900, 0x950), (0xE00, 0xE80), (0x1100, 0x1200), (0x1B00, 0x1B4E),
              (0x1DC0, 0x2000), (0x20D0, 0x2100), (0x3000, 0x3100), (0xAC00, 0xD7A4))

    def known(self, cp):
        if self.same_version:
            return True
        if not (0xD800 <= cp <= 0xDFFF) and unicodedata.category(chr(cp)) == "Cn":
            return False  # an older Python cannot judge a code point it does not know
        return any(a <= cp < b for a, b in self.STABLE)

    def compare(self, cases):
        cases = [c for c in cases if all(self.known(x) for x in c) and not touches_gap(c)]
        got = run_tool(cases)
        bad = [(c, g, expected(c)) for c, g in zip(cases, got) if g != expected(c)]
        self.assertEqual(bad[:5], [], "%d of %d cases differ" % (len(bad), len(cases)))
        return len(cases)

    def test_every_code_point(self):
        cases = [[cp] for cp in range(0x110000) if not (0xD800 <= cp <= 0xDFFF)]
        cases += [[cp] for cp in range(0xD800, 0xE000)]  # lone surrogates as units
        self.assertGreater(self.compare(cases), 1000000 if self.same_version else 10000)

    def test_composition_pairs(self):
        cases = []
        for cp in range(0x110000):
            if 0xD800 <= cp <= 0xDFFF:
                continue
            d = unicodedata.decomposition(chr(cp))
            if d and not d.startswith("<"):
                parts = [int(x, 16) for x in d.split()]
                cases.append(parts)
                cases.append(parts[::-1])
                cases.append(parts + [0x0323])  # a second mark of class 220
                cases.append(parts + [0x0301])
        self.assertGreater(self.compare(cases), 2000 if self.same_version else 300)

    def test_random_mark_sequences(self):
        rng = random.Random(15)
        marks = [cp for cp in range(0x300, 0x370)] + [0x0483, 0x05B0, 0x064B, 0x0E48, 0x1DC0, 0x3099, 0x302A, 0x20D0]
        starters = [0x41, 0x61, 0x6F, 0x75, 0xC5, 0x3B1, 0x438, 0x1100, 0x1161, 0xAC00, 0xAC01, 0x1E0C, 0x1EA0,
                    0x3046, 0x304B, 0x30AB, 0x0627, 0x0928, 0x1025, 0x1B05, 0x1B3A]
        cases = []
        for _ in range(60000):
            seq = []
            for _ in range(rng.randint(1, 8)):
                seq.append(rng.choice(marks) if rng.random() < 0.55 else rng.choice(starters))
            cases.append(seq)
        self.assertGreater(self.compare(cases), 50000 if self.same_version else 3000)

    def test_hangul(self):
        rng = random.Random(7)
        cases = []
        for _ in range(20000):
            seq = []
            for _ in range(rng.randint(1, 6)):
                kind = rng.randrange(4)
                if kind == 0:
                    seq.append(0x1100 + rng.randrange(19))
                elif kind == 1:
                    seq.append(0x1161 + rng.randrange(21))
                elif kind == 2:
                    seq.append(0x11A8 + rng.randrange(27))
                else:
                    seq.append(0xAC00 + rng.randrange(11172))
            cases.append(seq)
        self.assertGreaterEqual(self.compare(cases), 20000 if self.same_version else 1000)

    def test_noncharacters_and_unassigned_are_not_nfc(self):
        # Noncharacters can never be assigned: 0 in every Unicode version.
        for cp in (0xFDD0, 0xFDEF, 0xFFFE, 0xFFFF, 0x1FFFF, 0x10FFFE, 0x10FFFF):
            self.assertEqual(unicodedata.category(chr(cp)), "Cn", hex(cp))
            for seq in ([cp], [0x61, cp], [cp, 0x301], [0x65, 0x301, cp]):
                self.assertEqual(run_tool([seq])[0][0], 0, [hex(c) for c in seq])
        # Unassigned in the tables' version (fail closed for anything newer).
        for cp in (0x0378, 0x0380, 0x05FF, 0x2FE0, 0x1FAFA, 0xE0000, 0x50000):
            if self.same_version:
                self.assertEqual(unicodedata.category(chr(cp)), "Cn", hex(cp))
            for seq in ([cp], [0x61, cp], [cp, 0x301], [0x65, 0x301, cp]):
                self.assertEqual(run_tool([seq])[0][0], 0, [hex(c) for c in seq])
        for cp in (0xE000, 0xF8FF, 0xF0000, 0x10FFFD, 0xD800, 0xDFFF):
            self.assertEqual(run_tool([[cp]])[0][0], 1, hex(cp))  # private use, lone surrogate: neutral

    def test_newer_code_points_are_nfc(self):
        # T-M7-24: characters of Unicode 16.0 and 17.0 that macOS 27 knows; with 15.1 tables these were 0.
        for cp in (0x1FAE9, 0x1CC00, 0xA7CB, 0x20C1):
            got = run_tool([[0x61, cp]])[0]
            self.assertEqual(got, (1, [0x61, cp]), "a + U+%04X" % cp)

    def test_macos_gaps(self):
        # Todhri (U+105C0..U+105FF): not assigned in the tables, as CoreFoundation does not know it.
        for seq in ([0x61, 0x105C0], [0x105C9], [0x105D2, 0x307], [0x105C0, 0x61]):
            self.assertEqual(run_tool([seq])[0][0], 0, [hex(c) for c in seq])
        # Kirat Rai vowel signs AI, O, AU: not assigned; their decomposed forms are NFC here, as
        # CFStringNormalize does not compose them (Python's NFC would).
        for seq in ([0x16D68], [0x16D69], [0x16D6A], [0x61, 0x16D69]):
            self.assertEqual(run_tool([seq])[0][0], 0, [hex(c) for c in seq])
        for seq in ([0x16D67, 0x16D67], [0x16D63, 0x16D67], [0x16D63, 0x16D67, 0x16D67]):
            self.assertEqual(run_tool([seq])[0], (1, seq), [hex(c) for c in seq])

    def test_supplementary_with_combining_mark(self):
        # T-M7-58 (issue #72): a supplementary starter followed by a combining mark is NFC by Unicode
        # (CFStringNormalize composes its low 16 bits; patch 0017 keeps such names away from it), so
        # the probe calls it NFC; with the marks out of canonical order it is not NFC.
        for seq in ([0x10044, 0x0323], [0x20049, 0x0301], [0x10044, 0x0323, 0x0301], [0x1F600, 0x0301]):
            self.assertEqual(run_tool([seq])[0], (1, seq), [hex(c) for c in seq])
        self.assertEqual(run_tool([[0x10044, 0x0301, 0x0323]])[0], (0, [0x10044, 0x0323, 0x0301]))

    def test_longest_decomposition_and_length_limits(self):
        # U+FDFA decomposes to 18 code points in NFKD only; the canonical maximum is 4 here,
        # but a name of 255 units of the worst case must fit the buffers.
        worst = [0x1D160] * 63 + [0x0344] * 127  # 126 + 127 UTF-16 units
        self.compare([worst, [0x41] * 255, [0xAC00] * 255, [0x0344] * 255])
        data = " ".join(["41"] * 256) + "\n"
        r = subprocess.run([ARGS.tool], input=data.encode(), capture_output=True)
        self.assertEqual(r.returncode, 2)  # more than 255 units: refused, not truncated

    def test_fixture_names(self):
        if not ARGS.names_dir:
            self.skipTest("no --names-dir")
        total = 0
        for name, nonnfc in (("names-nfd", 22), ("names-nfc", 0)):
            path = os.path.join(ARGS.names_dir, name + ".all")
            if not os.path.exists(path):
                self.skipTest(path + " missing")
            comps = []
            for line in open(path, encoding="utf-8"):
                leaf = line.rstrip("\n").split("/")[-1]  # the stored name is the last component
                if leaf:
                    comps.append([ord(c) for c in leaf])
            self.compare(comps)
            got = [g[0] for g in run_tool(comps)]
            self.assertEqual(sum(1 for g in got if g == 0), nonnfc, name)
            total += len(comps)
        self.assertGreater(total, 50)


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    ap.add_argument("--names-dir")
    ap.add_argument("--require-same-version", action="store_true",
                    help="fail unless Python's Unicode version equals the tables' (full comparison)")
    ARGS, rest = ap.parse_known_args()
    unittest.main(argv=[sys.argv[0]] + rest, verbosity=2)
