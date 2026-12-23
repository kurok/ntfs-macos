#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Every test script under tests/unit, and every selftest of tests/stress and tests/perf, must be run by ctest,
and the label `scripts` must be on the tests that need no program of the build, and on no other.

A test file that no CMakeLists.txt names is run by no stage: tests/unit/fetch/test_fetch_deps.sh was such a
file for months (T-M7-55). This lint walks REPO (read only). Only the CMakeLists.txt files that the build
reads count: REPO/CMakeLists.txt and those reached from it through add_subdirectory(DIR) (DIR relative to
the including file; a missing DIR is ignored), with their # comments removed. It reports:
  (a) a file test_*.sh, *_test.sh or test_*.py under tests/unit that is not registered. Registered means: its
      base name is in the text of one of those CMakeLists.txt files, or (test_*.py only) the CMakeLists.txt of
      its own directory is one of them and runs `unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}`
      (tests/unit/harness);
  (b) a file of (a) whose base name is also the base name of such a file in another directory: the base-name
      rule cannot tell which of the two is registered, so both are reported (rename one);
  (c) a .py file under tests/stress or tests/perf that handles a `selftest` argument (a quoted "selftest" in
      its text) whose path, relative to REPO, is in none of those CMakeLists.txt files (the _selftests list
      of tests/unit/ci/CMakeLists.txt).
With BUILD, a CMake build directory, it also reads the CTestTestfile.cmake files that CMake wrote there. The
sanitizer runs leave out the label `scripts` (ctest -LE scripts, T-M7-123): a sanitizer cannot see a script. A
compiled test with the label would lose its sanitizer run without a word, and a script test without it would run
again in each of them. So it reports:
  (d) a test with the label whose command or environment names a path below BUILD, which is a compiled program or
      a file of the build. BUILD itself may be named: a lint reads there what CMake wrote;
  (e) a test without the label that names no path below BUILD, or that is of the groups ci, harness, perf, stress.
It sees the tests of BUILD only. A test that gets a program of the build in some builds only must have the label in
the others only (probe.asan_reports).
Skipped while walking: every dot-directory, build, dist, third_party, __pycache__, and any directory below
REPO that holds its own .git (another checkout or worktree).
--self-test runs the lint on a small fixture tree in a temporary directory and checks that exactly the
fixture's unregistered, comment-only, unreachable and duplicate scripts, and its wrong labels, are reported.
Usage: check_tests_registered.py [--self-test] [REPO [BUILD]]   (at least one; exit 0 = ok, 1 = finding, 2 = usage)
"""
import os
import re
import sys
import tempfile

SKIP_DIRS = {"build", "dist", "third_party", "__pycache__"}

# Files that are deliberately not run by ctest: (path relative to REPO, reason). Every entry needs a reason.
ALLOW = [
]

UNIT_PATTERNS = (re.compile(r"^test_.*\.sh$"), re.compile(r"^.*_test\.sh$"), re.compile(r"^test_.*\.py$"))
SELFTEST_RE = re.compile(r"""["']selftest["']""")
DISCOVER_RE = re.compile(r"unittest\s+discover\s+-s\s+\$\{CMAKE_CURRENT_SOURCE_DIR\}")
SCRIPT_GROUPS = ("ci.", "harness.", "perf.", "stress.")
# a command of a CTestTestfile.cmake starts at the start of a line; the arguments of add_test can hold line ends
COMMAND_RE = re.compile(r"^(?=(?:add_test|set_tests_properties|subdirs)\()", re.MULTILINE)
# add_test("NAME" ...), or add_test([=[NAME]=] ...)
TEST_RE = re.compile(r'(add_test|set_tests_properties)\((?:"([^"]+)"|\[(=*)\[(.+?)\]\3\])(.*)', re.DOTALL)
LABELS_RE = re.compile(r'\sLABELS "([^"]*)"')
SUBDIR_RE = re.compile(r"""\badd_subdirectory\s*\(\s*"?([^\s")]+)""", re.IGNORECASE)


def walk(root):
    """Yield the paths (relative to root, with /) of all files, without the skipped directories."""
    for dirpath, dirnames, filenames in os.walk(root):
        keep = []
        for d in sorted(dirnames):
            if d.startswith(".") or d in SKIP_DIRS:
                continue
            if os.path.exists(os.path.join(dirpath, d, ".git")):
                continue
            keep.append(d)
        dirnames[:] = keep
        for f in sorted(filenames):
            yield os.path.relpath(os.path.join(dirpath, f), root).replace(os.sep, "/")


def read(path):
    with open(path, encoding="utf-8", errors="replace") as fh:
        return fh.read()


def strip_comments(text):
    """Drop each # comment of a CMake file: from a # outside a quoted string to the end of its line."""
    out = []
    for line in text.splitlines():
        quoted = False
        i = 0
        while i < len(line):
            c = line[i]
            if quoted and c == "\\":
                i += 2
                continue
            if c == '"':
                quoted = not quoted
            elif c == "#" and not quoted:
                line = line[:i]
                break
            i += 1
        out.append(line)
    return "\n".join(out)


def reachable_cmake(root):
    """Return {relative path: comment-free text} of the CMakeLists.txt files the build reads."""
    found = {}
    todo = ["CMakeLists.txt"]
    while todo:
        rel = todo.pop()
        if rel in found or not os.path.isfile(os.path.join(root, rel)):
            continue
        text = strip_comments(read(os.path.join(root, rel)))
        found[rel] = text
        base = os.path.dirname(rel)
        for sub in SUBDIR_RE.findall(text):
            path = os.path.normpath(os.path.join(base, sub, "CMakeLists.txt")).replace(os.sep, "/")
            if not path.startswith("../"):
                todo.append(path)
    return found


def named(text, name):
    return re.search(r"(?<![\w.-])" + re.escape(name) + r"(?![\w.-])", text) is not None


def check(root):
    """Return the sorted list of (relative path, reason) findings."""
    files = list(walk(root))
    cmake = reachable_cmake(root)
    alltext = "\n".join(cmake.values())
    allowed = {p for p, _ in ALLOW}
    unit = [r for r in files if r.startswith("tests/unit/")
            and any(p.match(os.path.basename(r)) for p in UNIT_PATTERNS)]
    dirs_of = {}
    for rel in unit:
        dirs_of.setdefault(os.path.basename(rel), []).append(rel)
    bad = []
    for rel in unit:
        if rel in allowed:
            continue
        base = os.path.basename(rel)
        if len(dirs_of[base]) > 1:
            bad.append((rel, "base name also used by " + ", ".join(r for r in dirs_of[base] if r != rel)))
            continue
        if named(alltext, base):
            continue
        own = os.path.dirname(rel) + "/CMakeLists.txt"
        if base.endswith(".py") and DISCOVER_RE.search(cmake.get(own, "")):
            continue
        bad.append((rel, "named by no CMakeLists.txt that the build reads"))
    for rel in files:
        if not (rel.startswith("tests/stress/") or rel.startswith("tests/perf/")) or not rel.endswith(".py"):
            continue
        if rel in allowed or not SELFTEST_RE.search(read(os.path.join(root, rel))):
            continue
        if not named(alltext, rel):
            bad.append((rel, "selftest named by no CMakeLists.txt that the build reads"))
    return sorted(bad)


def check_labels(build):
    """Return the sorted list of (test name, reason) findings for the label `scripts` in the build directory."""
    below = build.rstrip("/") + "/"
    compiled = {}
    labels = {}
    for rel in sorted(os.path.join(d, f) for d, _, names in os.walk(build) for f in names):
        if os.path.basename(rel) != "CTestTestfile.cmake":
            continue
        for part in COMMAND_RE.split(read(rel)):
            m = TEST_RE.match(part)
            if not m:
                continue
            name = m.group(2) or m.group(4)
            # what follows is where the test was registered, not what it uses
            text = m.group(5).split(" _BACKTRACE_TRIPLES ")[0]
            compiled[name] = compiled.get(name, False) or below in text
            found = LABELS_RE.search(text) if m.group(1) == "set_tests_properties" else None
            if found:
                labels[name] = found.group(1).split(";")
    if not compiled:
        return [(build, "no test found in this build directory")]
    bad = []
    for name in sorted(compiled):
        if "scripts" in labels.get(name, []):
            if compiled[name]:
                bad.append((name, "has the label scripts, but names a path of the build"))
        elif name.startswith(SCRIPT_GROUPS) or not compiled[name]:
            bad.append((name, "is a test of a script without the label scripts"))
    return bad


def self_test_labels():
    text = ('add_test("a.compiled" "/b/rel/a" "/src/corpus")\n'
            'set_tests_properties("a.compiled" PROPERTIES  TIMEOUT "9" _BACKTRACE_TRIPLES "/src/x;1;add_test;")\n'
            'add_test("a.script" "/bin/sh" "/src/x.sh")\n'
            'set_tests_properties("a.script" PROPERTIES  LABELS "ci;scripts" _BACKTRACE_TRIPLES "/b/rel/x;1;;")\n'
            'add_test([=[a.bracket]=] "/bin/sh" "-c" [=[echo "x"\nexit 0]=])\n'
            'set_tests_properties([=[a.bracket]=] PROPERTIES  LABELS "scripts" TIMEOUT "9")\n'
            'add_test("ci.reads_build" "/bin/sh" "/src/y.sh" "/b/rel")\n'
            'set_tests_properties("ci.reads_build" PROPERTIES  LABELS "ci;scripts")\n'
            # the bad ones
            'add_test("b.compiled_with_label" "/bin/sh" "/src/x.sh" "--tool=/b/rel/tool")\n'
            'set_tests_properties("b.compiled_with_label" PROPERTIES  LABELS "scripts")\n'
            'add_test("b.compiled_by_environment" "/bin/sh" "/src/x.sh")\n'
            'set_tests_properties("b.compiled_by_environment" PROPERTIES  ENVIRONMENT "T=/b/rel/t" LABELS "scripts")\n'
            'add_test("b.script_without_label" "/bin/sh" "/src/scripts/x.sh" "/b/release/x")\n'
            'set_tests_properties("b.script_without_label" PROPERTIES  LABELS "ci")\n'
            'add_test("ci.group_without_label" "/b/rel/tool")\n'
            'subdirs("sub")\n')
    want = ["b.compiled_by_environment", "b.compiled_with_label", "b.script_without_label", "ci.group_without_label"]
    with tempfile.TemporaryDirectory() as tmp:
        build = os.path.join(tmp, "rel")
        os.makedirs(os.path.join(build, "sub"))
        empty = check_labels(build)
        with open(os.path.join(build, "sub", "CTestTestfile.cmake"), "w", encoding="utf-8") as fh:
            fh.write(text.replace("/b/rel", build))
        got = [name for name, _ in check_labels(build)]
    if got != want or len(empty) != 1:
        print("check_tests_registered self-test FAILED: labels %r, want %r; no tests: %r" % (got, want, empty))
        return 1
    return 0


def self_test():
    fixture = {
        "CMakeLists.txt": "add_subdirectory(tests/unit/a)\nadd_subdirectory(tests/unit/h)\n"
                          "add_subdirectory(tests/unit/d1)\nadd_subdirectory(tests/unit/d2)\n"
                          "add_subdirectory(tests/unit/missing)\n"
                          "# add_subdirectory(tests/unit/u)\n",
        "tests/unit/a/CMakeLists.txt": "add_test(NAME a COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_ok.sh)\n"
                                       "add_test(NAME b COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/ok_test.sh)\n"
                                       "# test_comment.sh is only in this comment\n"
                                       "add_test(NAME c COMMAND sh -c \"echo \\\"#\\\" '#'\" "
                                       "${CMAKE_CURRENT_SOURCE_DIR}/test_quoted.sh) # trailing\n"
                                       "set(_selftests perf.tool=tests/perf/tool.py)\n",
        "tests/unit/a/test_ok.sh": "exit 0\n",
        "tests/unit/a/ok_test.sh": "exit 0\n",
        "tests/unit/a/test_quoted.sh": "exit 0\n",
        "tests/unit/a/helper.sh": "exit 0\n",
        # the base name of a registered file as a prefix must not register this one
        "tests/unit/a/test_ok_more.sh": "exit 0\n",
        # named only in a # comment: not registered
        "tests/unit/a/test_comment.sh": "exit 0\n",
        "tests/unit/h/CMakeLists.txt": "add_test(NAME h COMMAND python3 -m unittest discover -s "
                                       "${CMAKE_CURRENT_SOURCE_DIR})\n",
        "tests/unit/h/test_disc.py": "pass\n",
        # a CMakeLists.txt that no add_subdirectory reaches: neither its names nor its discover count
        "tests/unit/u/CMakeLists.txt": "add_test(NAME u COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_unreach.sh)\n"
                                       "add_test(NAME v COMMAND python3 -m unittest discover -s "
                                       "${CMAKE_CURRENT_SOURCE_DIR})\n",
        "tests/unit/u/test_unreach.sh": "exit 0\n",
        "tests/unit/u/test_udisc.py": "pass\n",
        # the same base name in two directories, registered once: both reported
        "tests/unit/d1/CMakeLists.txt": "add_test(NAME d COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_dup.sh)\n",
        "tests/unit/d1/test_dup.sh": "exit 0\n",
        "tests/unit/d2/test_dup.sh": "exit 0\n",
        "tests/perf/tool.py": "import sys\nif sys.argv[1:] == ['selftest']: pass\n",
        "tests/perf/plain.py": "pass\n",
        # skipped directories: never reported
        "build/tests/unit/x/test_built.sh": "",
        "third_party/tests/unit/test_vendor.sh": "",
        "tests/unit/a/__pycache__/test_cached.py": "",
        "tests/unit/.hidden/test_dot.sh": "",
        "tests/unit/wt/.git": "gitdir: elsewhere\n",
        "tests/unit/wt/test_worktree.sh": "",
    }
    with tempfile.TemporaryDirectory() as tmp:
        for rel, text in fixture.items():
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(text)
        got = [rel for rel, _ in check(tmp)]
        want = ["tests/unit/a/test_comment.sh", "tests/unit/a/test_ok_more.sh", "tests/unit/d1/test_dup.sh",
                "tests/unit/d2/test_dup.sh", "tests/unit/u/test_udisc.py", "tests/unit/u/test_unreach.sh"]
        if got != want:
            print("check_tests_registered self-test FAILED: got %r, want %r" % (got, want))
            return 1
    if self_test_labels() != 0:
        return 1
    print("check_tests_registered self-test: ok")
    return 0


def main(argv):
    args = argv[1:]
    selftest = "--self-test" in args
    rest = [a for a in args if a != "--self-test"]
    if len(rest) > 2 or (not rest and not selftest) or any(a.startswith("-") for a in rest):
        print(__doc__.strip().splitlines()[-1], file=sys.stderr)
        return 2
    if selftest and self_test() != 0:
        return 1
    if not rest:
        return 0
    root = rest[0]
    for path in rest:
        if not os.path.isdir(path):
            print("check_tests_registered: not a directory: %s" % path, file=sys.stderr)
            return 2
    bad = check(root)
    if bad:
        print("check_tests_registered: %d test file(s) run by no ctest test (register them in a "
              "CMakeLists.txt that the build reads, or add them to ALLOW with a reason):" % len(bad))
        for rel, why in bad:
            print("  %s  (%s)" % (rel, why))
    wrong = check_labels(rest[1]) if len(rest) > 1 else []
    if wrong:
        print("check_tests_registered: %d wrong label(s) (LABELS in the CMakeLists.txt of the test):" % len(wrong))
        for name, why in wrong:
            print("  %s  %s" % (name, why))
    if bad or wrong:
        return 1
    print("check_tests_registered: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
