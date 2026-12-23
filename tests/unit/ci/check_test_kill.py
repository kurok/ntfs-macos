#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""No C file of tests/unit calls kill() or killpg() directly: the tests use test_kill() of check.h.

A failed CHECK does not end its case, so a process id can still be 0 (never read) or -1 (fork() failed) when
the case sends its signal. kill(0, SIGKILL) then ends ctest and all that it runs, and kill(-1, SIGKILL) goes to
every process of the user (T-M7-75). test_kill() (tests/common/check.h) refuses an id of 1 or less.
This lint reads every .c and .h file under REPO/tests/unit and REPO/tests/common and reports each `kill(` and
`killpg(` outside comments and strings, unless the line of the call has a comment that gives the reason, and no
second call:
    kill(getpid(), SIGKILL); /* kill-ok: REASON */
It does not see a call through a macro name or a function pointer.
--self-test runs the lint on a small fixture tree in a temporary directory and checks that exactly the bare
calls of the fixture are reported.
Usage: check_test_kill.py [--self-test] [REPO]   (at least one; exit 0 = ok, 1 = finding, 2 = usage)
"""
import os
import re
import sys
import tempfile

# also `(kill)(p, 9)` and a call that a backslash splits over two lines
CALL_RE = re.compile(r"\bkill(?:pg)?(?:\s|\\\n|\))*\(")
REASON_RE = re.compile(r"/\*\s*kill-ok:\s*[^\s*].*\*/")
# a comment, a string or a character constant; an apostrophe or a quote inside a comment opens nothing
NOT_CODE_RE = re.compile(r"""/\*.*?\*/|//[^\n]*|"(?:\\.|[^"\\\n])*"|'(?:\\.|[^'\\\n])*'""", re.DOTALL)


def blank(match):
    return re.sub(r"[^\n]", " ", match.group(0))


def c_files(top):
    for dirpath, dirnames, filenames in os.walk(top):
        dirnames.sort()
        for name in sorted(filenames):
            if name.endswith((".c", ".h")):
                yield os.path.join(dirpath, name)


def check(root):
    """Return (sorted list of (relative path, line, text) findings, number of files read)."""
    bad = []
    count = 0
    for top in ("unit", "common"):
        for path in c_files(os.path.join(root, "tests", top)):
            with open(path, encoding="utf-8", errors="replace") as fh:
                text = fh.read()
            count += 1
            lines = text.split("\n")
            code = NOT_CODE_RE.sub(blank, text)
            numbers = [code.count("\n", 0, m.start()) + 1 for m in CALL_RE.finditer(code)]
            for number in numbers:
                line = lines[number - 1]
                if numbers.count(number) > 1 or not REASON_RE.search(line):
                    bad.append((os.path.relpath(path, root).replace(os.sep, "/"), number, line.strip()))
    return sorted(bad), count


def self_test():
    fixture = {
        "tests/unit/a/bad.c": "void f(int pid)\n{\n"
                              "\tkill(pid, SIGKILL);\n"
                              "\t(void)kill (pid, 0); /* the orphan is gone */\n"
                              "\tkillpg(pid, SIGTERM);\n"
                              "\tkill(pid, SIGKILL); /* kill-ok: */\n"
                              "\tkill\n\t(pid, SIGKILL);\n"
                              "\tputs(\"it's\"); kill(pid, 9);\n"
                              "\tkill \\\n\t(pid, 9);\n"
                              "\t(kill)(pid, 9);\n"
                              "\tkill(pid, 9); kill(0, 9); /* kill-ok: one reason for two calls */\n"
                              "}\n",
        "tests/unit/a/bad.h": "static inline void g(int p) { kill(p, 9); }\n",
        "tests/unit/a/good.c": "/* kill(0, SIGKILL) ends the test run;\n * kill(-1, SIGKILL) is worse */\n"
                               "void f(int pid)\n{\n"
                               "\ttest_kill(pid, SIGKILL); // not kill(pid, SIGKILL)\n"
                               "\tkill(getpid(), SIGKILL); /* kill-ok: it kills itself */\n"
                               "\tkill_child(1);\n\tntfsmac_child_kill_group(&c);\n"
                               "\tputs(\"kill(pid, 9) \\\" kill(pid, 9)\");\n"
                               "}\n",
        "tests/common/bad.h": "static inline void h(int p) { kill(p, 9); }\n",
        # not C files of the unit tests
        "tests/unit/a/note.txt": "kill(pid, SIGKILL)\n",
        "src/daemon/x.c": "void f(int p) { kill(p, 9); }\n",
    }
    with tempfile.TemporaryDirectory() as tmp:
        for rel, text in fixture.items():
            path = os.path.join(tmp, rel)
            os.makedirs(os.path.dirname(path), exist_ok=True)
            with open(path, "w", encoding="utf-8") as fh:
                fh.write(text)
        found, count = check(tmp)
        got = [(rel, number) for rel, number, _ in found]
        want = [("tests/common/bad.h", 1)]
        want += [("tests/unit/a/bad.c", n) for n in (3, 4, 5, 6, 7, 9, 10, 12, 13, 13)] + [("tests/unit/a/bad.h", 1)]
        if got != want or count != 4:
            print("check_test_kill self-test FAILED: got %r in %d files, want %r in 4" % (got, count, want))
            return 1
    print("check_test_kill self-test: ok")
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
    bad, count = check(rest[0])
    if count == 0:
        print("check_test_kill: no C file under %s/tests/unit" % rest[0], file=sys.stderr)
        return 2
    if bad:
        print("check_test_kill: %d direct call(s) of kill() or killpg(); use test_kill() of "
              "tests/common/check.h, or give the reason on the line as /* kill-ok: REASON */:" % len(bad))
        for rel, number, line in bad:
            print("  %s:%d: %s" % (rel, number, line))
        return 1
    print("check_test_kill: ok (%d files)" % count)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
