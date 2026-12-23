#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""ADR-007 names the C standard of CMakeLists.txt and exactly the configure presets of CMakePresets.json (T-M7-130).

The ADR said C11 and listed a preset that did not exist for as long as nothing compared it with the tree. In the
section "## ADR-007" of docs/TECHNICAL_DECISIONS.md two lines are read:
    - C standard: C17, ...
    - Presets: `release` ..., `product` ...        (every word in backquotes is a preset)
The row of ADR-007 in the table at the top must name the same C standard. The old decision above the two lines may
say something else: it is a record. Hidden presets do not count.
--self-test runs the comparison on small texts with one fault each.
Usage: check_build_docs.py [--self-test] [REPO]   (at least one; exit 0 = ok, 1 = finding, 2 = usage)
"""
import json
import os
import re
import sys


def check(cmake, presets, adr):
    """Return the list of findings for the texts of the three files."""
    bad = []
    std = re.search(r"^\s*set\(CMAKE_C_STANDARD (\d+)\)", cmake, re.M)
    if not std:
        return ["CMakeLists.txt sets no CMAKE_C_STANDARD"]
    std = "C" + std.group(1)
    tree = {p["name"] for p in json.loads(presets)["configurePresets"] if not p.get("hidden")}

    row = re.search(r"^\| 007 \|.*$", adr, re.M)
    if not row or set(re.findall(r"\bC\d\d\b", row.group(0))) != {std}:
        bad.append("the table row of ADR-007 does not name %s as the only C standard" % std)
    section = re.search(r"^## ADR-007 .*?(?=^## |\Z)", adr, re.M | re.S)
    section = section.group(0) if section else ""
    named = re.findall(r"^- C standard: (C\d+)\b", section, re.M)
    if named != [std]:
        bad.append("ADR-007 names the C standard %s, CMakeLists.txt has %s" % (named, std))
    lines = re.findall(r"^- Presets: (.*)$", section, re.M)
    if len(lines) != 1:
        bad.append("ADR-007 has %d lines '- Presets: ...', not one" % len(lines))
        return bad
    words = set(re.findall(r"`([^`]+)`", lines[0]))
    for name in sorted(tree - words):
        bad.append("ADR-007 does not name the preset %s of CMakePresets.json" % name)
    for name in sorted(words - tree):
        bad.append("ADR-007 names the preset %s, which CMakePresets.json does not have" % name)
    return bad


def self_test():
    cmake = "project(x)\nset(CMAKE_C_STANDARD 17)\n"
    presets = json.dumps({"configurePresets": [{"name": "base", "hidden": True}, {"name": "a"}, {"name": "b"}]})
    adr = ("| 007 | Build | C17 only |\n## ADR-007 Build\nC11, presets `old`.\n- C standard: C17, strict\n"
           "- Presets: `a` (one), `b`\n## ADR-008 Next\n- Presets: `other`\n")
    cases = [
        ("no fault", cmake, presets, adr, 0),
        ("another standard in the tree", cmake.replace("17", "23"), presets, adr, 2),
        ("the old standard in the table", cmake, presets, adr.replace("C17 only", "C11 only"), 1),
        ("no line with the standard", cmake, presets, adr.replace("- C standard", "C standard"), 1),
        ("a preset more in the tree", cmake, presets.replace('"b"}', '"b"}, {"name": "c"}'), adr, 1),
        ("a preset less in the tree", cmake, presets.replace(', {"name": "b"}', ""), adr, 1),
        ("no line with the presets", cmake, presets, adr.replace("- Presets: `a`", "`a`"), 1),
    ]
    for name, c, p, a, want in cases:
        got = check(c, p, a)
        if len(got) != want:
            print("check_build_docs self-test FAILED: %s: %r, expected %d finding(s)" % (name, got, want))
            return 1
    print("check_build_docs self-test: ok")
    return 0


def main(argv):
    args = argv[1:]
    selftest = "--self-test" in args
    rest = [a for a in args if a != "--self-test"]
    if len(rest) > 1 or (not rest and not selftest) or any(a.startswith("-") for a in rest):
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    if selftest and self_test() != 0:
        return 1
    if not rest:
        return 0
    texts = []
    for rel in ("CMakeLists.txt", "CMakePresets.json", "docs/TECHNICAL_DECISIONS.md"):
        with open(os.path.join(rest[0], rel), encoding="utf-8") as fh:
            texts.append(fh.read())
    bad = check(*texts)
    for line in bad:
        print("check_build_docs: " + line)
    if not bad:
        print("check_build_docs: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
