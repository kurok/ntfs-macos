#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Every stress entry that starts its guest through dmn_vm.sh makes the images that the named suite needs.

dmn_vm.sh refuses to start when an image of a suite is missing (fixtures_for()). The soak, parallel and disconnect
entries name a suite only to get a guest (--keep) and make one image themselves, so an image added to that suite
stopped them from 2026-12-09 to 2026-12-15 without any quick test noticing.
Usage: check_stress_fixtures.py REPO    (exit 0 = every entry has its images, 1 = one lacks an image, 2 = usage)
"""
import os
import re
import sys

CALL = re.compile(r'^[^#\n]*dmn_vm\.sh"(?:[^\n]*\\\n)*[^\n]*', re.M)
MADE = re.compile(r'fixtures/gen/\w+\.sh"? --only ([\w-]+)')


def suite_images(dmn_vm):
    """{suite: [image, ...]} from the fixed `echo` lists of fixtures_for()."""
    body = dmn_vm[dmn_vm.index("fixtures_for() {"):]
    body = body[:body.index("\n}")]
    out = {}
    for names, images in re.findall(r'^\t([\w| -]+)\) echo "([\w .-]*)" ;;', body, re.M):
        for name in names.split("|"):
            out[name.strip()] = images.split()
    return out


def main():
    if len(sys.argv) != 2:
        print(__doc__, file=sys.stderr)
        return 2
    repo = sys.argv[1]
    with open(os.path.join(repo, "tests/integration/daemon/dmn_vm.sh"), encoding="utf-8") as f:
        suites = suite_images(f.read())
    bad = calls = 0
    top = os.path.join(repo, "tests/stress")
    for d, _, files in sorted(os.walk(top)):
        for name in sorted(files):
            if not name.endswith(".sh"):
                continue
            path = os.path.join(d, name)
            rel = os.path.relpath(path, repo)
            with open(path, encoding="utf-8") as f:
                text = f.read()
            made = set(MADE.findall(text))
            for call in CALL.findall(text):
                words = [w for w in re.sub(r'\\\n', " ", call).split() if w in suites]
                if not words:
                    print("FAIL: %s: no known suite in: %s" % (rel, call.strip()))
                    bad += 1
                    continue
                calls += 1
                for suite in words:
                    lacks = [i for i in suites[suite] if i not in made]
                    if lacks:
                        print("FAIL: %s names the suite %s, which needs %s; it makes only %s"
                              % (rel, suite, " ".join(lacks), " ".join(sorted(made)) or "nothing"))
                        bad += 1
    if calls < 3:
        print("FAIL: only %d dmn_vm.sh call(s) found under tests/stress, expected at least 3" % calls)
        bad += 1
    print("check_stress_fixtures: %d call(s), %d problem(s)" % (calls, bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
