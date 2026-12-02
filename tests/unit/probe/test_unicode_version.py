#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The Unicode version of the generated tables is the same everywhere and not behind ADR-023 (T-M7-24).

Reads, without running a generator:
  - NTFSMAC_NFC_UNICODE_VERSION of src/probe/nfc_data.h (the probe's NFC tables),
  - NTFSMAC_LABEL_CP_UNICODE_VERSION of src/common/label_cp_data.h (the label allow-list),
  - UNICODE_VERSION of src/common/unicode_pin.py (the version both generators refuse to leave),
  - the version recorded in ADR-023 of docs/TECHNICAL_DECISIONS.md, the line
    "Pinned Unicode version of the NFC tables and the label allow-list: `X.Y.Z`".
Fails if the two headers differ, if either differs from unicode_pin.py, or if either is older than the
version in the ADR (a table left behind after the ADR moved on).
Usage: test_unicode_version.py REPO      (exit 0 pass, 1 fail)
"""
import os
import re
import sys

ADR_RE = re.compile(r"Pinned Unicode version of the NFC tables and the label allow-list: `(\d+\.\d+\.\d+)`")


def read(repo, rel):
    with open(os.path.join(repo, rel), encoding="utf-8") as f:
        return f.read()


def define(text, name):
    m = re.search(r'#define\s+%s\s+"(\d+\.\d+\.\d+)"' % name, text)
    return m.group(1) if m else None


def key(v):
    return tuple(int(x) for x in v.split("."))


def check(repo):
    errs = []
    nfc = define(read(repo, "src/probe/nfc_data.h"), "NTFSMAC_NFC_UNICODE_VERSION")
    label = define(read(repo, "src/common/label_cp_data.h"), "NTFSMAC_LABEL_CP_UNICODE_VERSION")
    pin = re.search(r'^UNICODE_VERSION = "(\d+\.\d+\.\d+)"', read(repo, "src/common/unicode_pin.py"), re.M)
    td = read(repo, "docs/TECHNICAL_DECISIONS.md")
    start = td.find("## ADR-023 ")
    end = td.find("\n## ADR-", start + 1)
    adr = ADR_RE.search(td[start:end if end > 0 else len(td)]) if start >= 0 else None
    for what, v in (("nfc_data.h", nfc), ("label_cp_data.h", label), ("unicode_pin.py", pin and pin.group(1)),
                    ("ADR-023", adr and adr.group(1))):
        if not v:
            errs.append("%s: no Unicode version found" % what)
    if errs:
        return errs, None
    pin, adr = pin.group(1), adr.group(1)
    if nfc != label:
        errs.append("nfc_data.h is Unicode %s, label_cp_data.h is %s: regenerate both" % (nfc, label))
    for what, v in (("nfc_data.h", nfc), ("label_cp_data.h", label)):
        if v != pin:
            errs.append("%s is Unicode %s, unicode_pin.py pins %s: regenerate it" % (what, v, pin))
        if key(v) < key(adr):
            errs.append("%s is Unicode %s, older than %s recorded in ADR-023" % (what, v, adr))
    return errs, (nfc, label, pin, adr)


def selftest():
    """The comparison itself: a version behind the ADR or a mismatch must be found."""
    assert key("15.1.0") < key("17.0.0") and key("17.0.0") >= key("17.0.0") and key("9.0.0") < key("17.0.0")
    assert ADR_RE.search("Pinned Unicode version of the NFC tables and the label allow-list: `17.0.0`.").group(1) == "17.0.0"


def main():
    if len(sys.argv) != 2:
        sys.stderr.write("usage: test_unicode_version.py REPO\n")
        return 2
    selftest()
    errs, got = check(sys.argv[1])
    for e in errs:
        print("FAIL: " + e)
    if errs:
        return 1
    print("unicode version: nfc_data.h %s, label_cp_data.h %s, unicode_pin.py %s, ADR-023 %s" % got)
    return 0


if __name__ == "__main__":
    sys.exit(main())
