#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""probe.nfc_utf8_python: the UTF-8 wrapper of patch 0017 (src/probe/nfc_utf8.c) against Python's NFC.

Strings with code points at or above U+10000 (the names patch 0017 sends to the wrapper instead of
CFStringNormalize, issue #72) are given to `test_nfc_utf8 --tool` as UTF-8 and the result is compared
with unicodedata.normalize("NFC"):
  - every assigned supplementary code point followed by U+0323, and by U+0301 U+0323,
  - every canonical decomposition that holds a supplementary code point, in both orders and with a mark,
  - random sequences of supplementary starters, BMP starters and combining marks of different classes.
Inputs that touch the code points of src/common/unicode_pin.py MACOS_GAPS are left out: there the
tables follow CoreFoundation, not Unicode (test_nfc_utf8.c checks them).
Needs a Python whose unicodedata has the tables' Unicode version (src/common/unicode_pin.py); with any
other Python it exits 77 (skipped), as probe.nfc_full_python does off macOS.
"""
import argparse
import os
import random
import subprocess
import sys
import unicodedata

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "..", "src", "common"))
import unicode_pin  # noqa: E402

MARKS = [0x0300, 0x0301, 0x0307, 0x0316, 0x031B, 0x0323, 0x0327, 0x0334, 0x0345, 0x05B0, 0x093C, 0x0E48,
         0x302A, 0x3099, 0x1D165, 0x1D16E, 0x1D167, 0x11127, 0x110BA, 0x1133E, 0x1E000, 0x16FF0]


def run_tool(tool, strings):
    data = "".join(s.encode("utf-8").hex().upper() + "\n" for s in strings)
    r = subprocess.run([tool, "--tool"], input=data.encode(), capture_output=True, check=True)
    out = r.stdout.decode().splitlines()
    assert len(out) == len(strings), (len(out), len(strings))
    return out


def touches_gap(s):
    return any(unicode_pin.macos_gap(ord(c)) for c in s + unicodedata.normalize("NFC", s))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    args = ap.parse_args()
    if unicodedata.unidata_version != unicode_pin.UNICODE_VERSION:
        print("SKIP: this Python (%s) has Unicode %s, the tables %s; the comparison needs %s"
              % (sys.version.split()[0], unicodedata.unidata_version, unicode_pin.UNICODE_VERSION,
                 unicode_pin.PYTHON_HINT))
        return 77

    supp = [cp for cp in range(0x10000, 0x110000)
            if unicodedata.category(chr(cp)) != "Cn" and not unicode_pin.macos_gap(cp)]
    cases = []
    for cp in supp:
        cases.append(chr(cp) + "̣")
        cases.append(chr(cp) + "̣́")
    for cp in range(0x110000):
        if 0xD800 <= cp <= 0xDFFF:
            continue
        d = unicodedata.decomposition(chr(cp))
        if d and not d.startswith("<"):
            parts = [int(x, 16) for x in d.split()]
            if cp >= 0x10000 or any(p >= 0x10000 for p in parts):
                s = "".join(chr(p) for p in parts)
                cases += [chr(cp), s, s[::-1], s + "̣", s + "́", "a" + s + "́.txt"]
    rng = random.Random(72)
    starters = [0x41, 0x44, 0x61, 0x49, 0xC5, 0x1E0C, 0x1100, 0x1161, 0xAC00, 0x4E3D]
    pool = supp[::97] + [0x10044, 0x10041, 0x20049, 0x11131, 0x11099, 0x11347, 0x1D157, 0x1D158, 0x1F600]
    for _ in range(60000):
        seq = [rng.choice(pool)]
        for _ in range(rng.randint(1, 7)):
            r = rng.random()
            seq.append(rng.choice(MARKS) if r < 0.5 else rng.choice(starters) if r < 0.75 else rng.choice(pool))
        if rng.random() < 0.3:
            rng.shuffle(seq)
        if not any(c >= 0x10000 for c in seq):
            seq.append(rng.choice(pool))
        cases.append("".join(chr(c) for c in seq))

    cases = [s for s in cases if not touches_gap(s)]
    got = run_tool(args.tool, cases)
    bad = []
    for s, g in zip(cases, got):
        want = unicodedata.normalize("NFC", s).encode("utf-8").hex().upper()
        if g != want:
            bad.append((" ".join("%04X" % ord(c) for c in s), g, want))
    print("probe.nfc_utf8_python: %d strings with supplementary code points compared with Python %s "
          "(Unicode %s); %d differ" % (len(cases), sys.version.split()[0], unicodedata.unidata_version, len(bad)))
    for b in bad[:10]:
        print("  DIFF input %s: got %s, want %s" % b)
    return 1 if bad or len(cases) < 300000 else 0


if __name__ == "__main__":
    sys.exit(main())
