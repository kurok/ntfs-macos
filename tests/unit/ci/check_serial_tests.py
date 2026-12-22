#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The tests that must run alone have RUN_SERIAL in the generated CTestTestfile.cmake files.

ctest runs with -j (T-M7-84). Some tests check times that other tests on the same processors change, so they carry
RUN_SERIAL TRUE. A property that is lost (a renamed test, an edited set_tests_properties line) shows only on a loaded
machine, as a test that fails now and then. This check reads what CMake generated, so it also finds a property that
is set on the wrong name.
Usage: check_serial_tests.py BUILD_DIR NAME...   and   check_serial_tests.py --self-test
NAME? (with a question mark) is a test that this build may leave out: checked only when it is registered.
Exit 0 = ok, 1 = a finding, 2 = usage.
"""
import os
import re
import sys
import tempfile

# one line for each: add_test("NAME" ...) or add_test([=[NAME]=] ...), then set_tests_properties of the same form
NAME = r'(?:"(?P<q>[^"]+)"|\[(?P<eq>=*)\[(?P<b>.+?)\](?P=eq)\]|(?P<w>[^\s()"\[]+))'
ADD_RE = re.compile(r"^add_test\(" + NAME)
PROP_RE = re.compile(r"^set_tests_properties\(" + NAME + r"\s+PROPERTIES\s(?P<props>.*)$")
SERIAL_RE = re.compile(r'(?:^|\s)RUN_SERIAL "(?:TRUE|ON|YES|1)"(?:[\s)]|$)')


def name_of(match):
    return match.group("q") or match.group("b") or match.group("w")


def read(build_dir):
    """Return {test name: True when it has RUN_SERIAL} from every CTestTestfile.cmake below build_dir."""
    tests = {}
    for dirpath, dirnames, filenames in os.walk(build_dir):
        dirnames.sort()
        if "CTestTestfile.cmake" not in filenames:
            continue
        with open(os.path.join(dirpath, "CTestTestfile.cmake"), encoding="utf-8") as fh:
            for line in fh:
                m = ADD_RE.match(line)
                if m:
                    tests.setdefault(name_of(m), False)
                m = PROP_RE.match(line)
                if m and SERIAL_RE.search(m.group("props")):
                    tests[name_of(m)] = True
    return tests


def check(build_dir, names):
    """Return the list of findings."""
    tests = read(build_dir)
    bad = []
    for name in names:
        optional = name.endswith("?")
        name = name.rstrip("?")
        if name not in tests:
            if not optional:
                bad.append("%s is not registered" % name)
        elif not tests[name]:
            bad.append("%s has no RUN_SERIAL" % name)
    return bad


def self_test():
    text = ('add_test("a.serial" "/bin/sh" "-c" "x")\n'
            'set_tests_properties("a.serial" PROPERTIES  LABELS "ci" RUN_SERIAL "TRUE" TIMEOUT "9" _B "p;1;add_test")\n'
            'add_test([=[a.bracket]=] "/bin/true")\n'
            'set_tests_properties([=[a.bracket]=] PROPERTIES  RUN_SERIAL "TRUE")\n'
            'add_test("a.plain" "/bin/true" "RUN_SERIAL")\n'
            'set_tests_properties("a.plain" PROPERTIES  TIMEOUT "9")\n'
            'add_test("a.off" "/bin/true")\n'
            'set_tests_properties("a.off" PROPERTIES  RUN_SERIAL "FALSE")\n')
    with tempfile.TemporaryDirectory() as tmp:
        os.makedirs(os.path.join(tmp, "sub"))
        with open(os.path.join(tmp, "sub", "CTestTestfile.cmake"), "w", encoding="utf-8") as fh:
            fh.write(text)
        got = check(tmp, ["a.serial", "a.bracket", "a.serial?", "a.none?", "a.plain", "a.off?", "a.none"])
    want = ["a.plain has no RUN_SERIAL", "a.off has no RUN_SERIAL", "a.none is not registered"]
    if got != want:
        print("check_serial_tests: self-test FAILED: %r, expected %r" % (got, want))
        return 1
    print("check_serial_tests: self-test ok")
    return 0


def main(argv):
    if argv == ["--self-test"]:
        return self_test()
    if len(argv) < 2 or argv[0].startswith("-"):
        print(__doc__.strip(), file=sys.stderr)
        return 2
    rc = self_test()
    bad = check(argv[0], argv[1:])
    for line in bad:
        print("check_serial_tests: " + line)
    if not bad:
        print("check_serial_tests: ok (%s)" % ", ".join(argv[1:]))
    return 1 if bad or rc else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
