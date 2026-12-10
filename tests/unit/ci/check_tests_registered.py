#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Every test script under tests/unit, and every selftest of tests/stress and tests/perf, must be run by ctest.

A test file that no CMakeLists.txt names is run by no stage: tests/unit/fetch/test_fetch_deps.sh was such a
file for months (T-M7-55). This lint walks REPO (read only) and reports:
  (a) a file test_*.sh, *_test.sh or test_*.py under tests/unit that is not registered. Registered means: its
      base name is in the text of a CMakeLists.txt of the tree, or (test_*.py only) the CMakeLists.txt of its
      own directory runs `unittest discover -s ${CMAKE_CURRENT_SOURCE_DIR}` (tests/unit/harness);
  (b) a .py file under tests/stress or tests/perf that handles a `selftest` argument (a quoted "selftest" in
      its text) whose path, relative to REPO, is in no CMakeLists.txt (the _selftests list of
      tests/unit/ci/CMakeLists.txt).
Skipped while walking: .git, build, dist, third_party, __pycache__, .claude (agent worktrees) and any
directory below REPO that holds its own .git (another checkout or worktree).
--self-test runs the lint on a small fixture tree in a temporary directory, with one unregistered script,
and checks that exactly that script is reported.
Usage: check_tests_registered.py [--self-test] [REPO]   (at least one; exit 0 = ok, 1 = finding, 2 = usage)
"""
import os
import re
import sys
import tempfile

SKIP_DIRS = {".git", "build", "dist", "third_party", "__pycache__", ".claude"}

# Files that are deliberately not run by ctest: (path relative to REPO, reason). Every entry needs a reason.
ALLOW = [
]

UNIT_PATTERNS = (re.compile(r"^test_.*\.sh$"), re.compile(r"^.*_test\.sh$"), re.compile(r"^test_.*\.py$"))
SELFTEST_RE = re.compile(r"""["']selftest["']""")
DISCOVER_RE = re.compile(r"unittest\s+discover\s+-s\s+\$\{CMAKE_CURRENT_SOURCE_DIR\}")


def walk(root):
    """Yield the paths (relative to root, with /) of all files, without the skipped directories."""
    for dirpath, dirnames, filenames in os.walk(root):
        keep = []
        for d in sorted(dirnames):
            if d in SKIP_DIRS:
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


def named(text, name):
    return re.search(r"(?<![\w.-])" + re.escape(name) + r"(?![\w.-])", text) is not None


def check(root):
    """Return the sorted list of unregistered files (relative paths)."""
    files = list(walk(root))
    cmake = {}
    for rel in files:
        if os.path.basename(rel) == "CMakeLists.txt":
            cmake[rel] = read(os.path.join(root, rel))
    alltext = "\n".join(cmake.values())
    allowed = {p for p, _ in ALLOW}
    bad = []
    for rel in files:
        base = os.path.basename(rel)
        if rel.startswith("tests/unit/") and any(p.match(base) for p in UNIT_PATTERNS):
            if named(alltext, base):
                continue
            own = os.path.dirname(rel) + "/CMakeLists.txt"
            if base.endswith(".py") and DISCOVER_RE.search(cmake.get(own, "")):
                continue
            if rel not in allowed:
                bad.append(rel)
        elif (rel.startswith("tests/stress/") or rel.startswith("tests/perf/")) and base.endswith(".py"):
            if not SELFTEST_RE.search(read(os.path.join(root, rel))):
                continue
            if named(alltext, rel):
                continue
            if rel not in allowed:
                bad.append(rel)
    return sorted(bad)


def self_test():
    fixture = {
        "CMakeLists.txt": "add_subdirectory(tests/unit/a)\n",
        "tests/unit/a/CMakeLists.txt": "add_test(NAME a COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/test_ok.sh)\n"
                                       "add_test(NAME b COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/ok_test.sh)\n",
        "tests/unit/a/test_ok.sh": "exit 0\n",
        "tests/unit/a/ok_test.sh": "exit 0\n",
        "tests/unit/a/helper.sh": "exit 0\n",
        # the base name of a registered file as a prefix must not register this one
        "tests/unit/a/test_ok_more.sh": "exit 0\n",
        "tests/unit/h/CMakeLists.txt": "add_test(NAME h COMMAND python3 -m unittest discover -s "
                                       "${CMAKE_CURRENT_SOURCE_DIR})\n",
        "tests/unit/h/test_disc.py": "pass\n",
        "tests/perf/tool.py": "import sys\nif sys.argv[1:] == ['selftest']: pass\n",
        "tests/perf/plain.py": "pass\n",
        # skipped directories: never reported
        "build/tests/unit/x/test_built.sh": "",
        "third_party/tests/unit/test_vendor.sh": "",
        "tests/unit/a/__pycache__/test_cached.py": "",
        "tests/unit/wt/.git": "gitdir: elsewhere\n",
        "tests/unit/wt/test_worktree.sh": "",
    }
    with tempfile.TemporaryDirectory() as tmp:
        for rel, text in fixture.items():
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(text)
        # tests/perf/tool.py is registered by path, as in the _selftests list
        with open(os.path.join(tmp, "tests/unit/a/CMakeLists.txt"), "a", encoding="utf-8") as fh:
            fh.write("set(_selftests perf.tool=tests/perf/tool.py)\n")
        got = check(tmp)
        want = ["tests/unit/a/test_ok_more.sh"]
        if got != want:
            print("check_tests_registered self-test FAILED: got %r, want %r" % (got, want))
            return 1
    print("check_tests_registered self-test: ok")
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
    root = rest[0]
    if not os.path.isdir(root):
        print("check_tests_registered: not a directory: %s" % root, file=sys.stderr)
        return 2
    bad = check(root)
    if bad:
        print("check_tests_registered: %d test file(s) run by no ctest test (register them in a "
              "CMakeLists.txt or add them to ALLOW with a reason):" % len(bad))
        for rel in bad:
            print("  " + rel)
        return 1
    print("check_tests_registered: ok")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
