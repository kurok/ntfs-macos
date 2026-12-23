#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""test_coverage.py - scripts/lib/coverage.py on small C programs (T-M7-120).

Usage: test_coverage.py [unittest options]
Each test makes a source tree and a "build" with cc in a temporary directory, and measures it. macOS only.
"""
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.realpath(__file__))
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
TOOL = os.path.join(ROOT, "scripts", "lib", "coverage.py")
FORK = os.path.join(ROOT, "cmake", "coverage_fork.c")
FLAGS = ["-fprofile-instr-generate", "-fcoverage-mapping", "-fprofile-update=atomic"]  # as in NtfsmacFlags.cmake

# in_child() runs only in a child that ends by a signal, which it sends to itself
FORK_C = """#include <signal.h>
#include <sys/wait.h>
#include <unistd.h>
static volatile int sink;
static void runs(void) { sink = 1; }
static void in_child(void) { sink = 2; }
void never(void);
void never(void) { sink = 3; }
int main(void)
{
	int st = 0;
	pid_t p;
	runs();
	p = fork();
	if (p == 0) {
		in_child();
		raise(SIGKILL);
	}
	return p > 0 && waitpid(p, &st, 0) == p && WIFSIGNALED(st) ? 0 : 1;
}
"""

# after the fork both processes go on. The lines of the parent have no counter of their own: their count is that of main()
# less that of the child. In both() the count of the else part is that of the function less that of the first part.
GO_ON_C = """#include <sys/wait.h>
#include <unistd.h>
static volatile int sink;
static void both(int x)
{
	if (x)
		sink = 1;
	else
		sink = 2; /* never */
}
int main(int argc, char **argv)
{
	int st = 0;
	pid_t p, q;
	(void)argv;
	p = fork();
	if (p == 0) {
		sink = 3; /* child */
		q = fork();
		if (q == 0) {
			sink = 4; /* grandchild */
			_exit(5);
		}
		if (q < 0 || waitpid(q, &st, 0) != q || WEXITSTATUS(st) != 5)
			_exit(1); /* never */
		sink = 5; /* child */
		both(1);
		_exit(7);
	}
	sink = 6; /* parent */
	if (p < 0) {
		sink = 7; /* never */
		return 1;
	}
	both(1);
	if (argc > 5)
		sink = 8; /* never */
	return waitpid(p, &st, 0) == p && WEXITSTATUS(st) == 7 ? 0 : 1; /* parent */
}
"""

# fork() inside a block: the child counts the first part once more, so the else part gets 1 - 2
BELOW_ZERO_C = """#include <sys/wait.h>
#include <unistd.h>
static volatile int sink;
int main(void)
{
	int st = 0;
	pid_t p = fork();
	if (p >= 0)
		sink = 1;
	else
		sink = 2; /* never */
	if (p == 0)
		_exit(0);
	return waitpid(p, &st, 0) == p ? 0 : 1;
}
"""

# one source, two programs: pick() is in both, with the same shape and another line
TWICE_C = """static volatile int sink;
#if defined(HOOKS)
void hook(void);
void hook(void) { sink = 9; }
#endif
int pick(int x);
int pick(int x)
{
	if (x == 7)
		return 7;
#if defined(HOOKS)
	hook();
	sink = 1;
#else
	sink = 2;
#endif
	return x;
}
int main(int argc, char **argv)
{
	(void)argv;
	return pick(argc) == argc ? 0 : 1;
}
"""


class CoverageTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="ntfsmac-coverage-test.")
        self.addCleanup(tmp.cleanup)
        self.d = os.path.realpath(tmp.name)
        self.build = os.path.join(self.d, "build")
        self.out = os.path.join(self.d, "out")
        self.commands = []
        for sub in ("src", "build"):
            os.mkdir(os.path.join(self.d, sub))

    def source(self, name, text):
        with open(os.path.join(self.d, "src", name), "w") as f:
            f.write(text)

    def compile(self, src, obj, *flags):
        path = os.path.join(self.d, "src", src)
        subprocess.run(["cc", *FLAGS, *flags, "-c", path, "-o", obj], cwd=self.build, check=True)
        self.commands.append({"directory": self.build, "file": path, "output": obj})

    def program(self, name, src, *flags, own_counters=True):
        self.compile(src, name + ".o", *flags)
        extra = []
        if own_counters:  # what the option NTFSMAC_COVERAGE links into each program
            extra = [name + "-fork.o"]
            subprocess.run(["cc", "-c", FORK, "-o", extra[0]], cwd=self.build, check=True)
        subprocess.run(["cc", FLAGS[0], name + ".o", *extra, "-o", name], cwd=self.build, check=True)
        return os.path.join(self.build, name)

    def measure(self, *cmd):
        with open(os.path.join(self.build, "compile_commands.json"), "w") as f:
            json.dump(self.commands, f)
        r = subprocess.run([sys.executable, "-I", "-B", TOOL, "--root", self.d, "--build", self.build, "--out", self.out,
                            "--", *cmd], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
        return r.returncode, r.stdout.decode()

    def never_run(self):
        with open(os.path.join(self.out, "never-run.txt")) as f:
            return [line.split()[1] for line in f]

    def lines(self, src):
        """{line: count} of one file"""
        found = {}
        with open(os.path.join(self.out, "coverage.lcov")) as f:
            for line in f:
                key, _, rest = line.strip().partition(":")
                if key == "SF":
                    name = rest
                elif key == "DA" and name == "src/" + src:
                    found.setdefault(int(rest.split(",")[0]), int(rest.split(",")[1]))
        return found

    @staticmethod
    def line_of(text, what):
        return next(n for n, line in enumerate(text.splitlines(), 1) if what in line)

    def test_a_child_that_ends_by_a_signal_is_counted(self):
        self.source("fork.c", FORK_C)
        rc, text = self.measure(self.program("fork", "fork.c"))
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.never_run(), ["never"], text)
        self.assertEqual(self.lines("fork.c")[self.line_of(FORK_C, "sink = 2")], 1)
        self.assertEqual(self.lines("fork.c")[self.line_of(FORK_C, "sink = 3")], 0)
        self.assertRegex(text, r"src/fork\.c .* 3 of +4 +75\.0%\n")

    def test_the_lines_of_a_parent_and_its_children_are_right(self):
        self.source("go_on.c", GO_ON_C)
        rc, text = self.measure(self.program("go_on", "go_on.c"))
        self.assertEqual(rc, 0, text)
        got = self.lines("go_on.c")
        for n, line in enumerate(GO_ON_C.splitlines(), 1):
            for what in ("/* never */", "/* child */", "/* grandchild */", "/* parent */"):
                if what in line:
                    self.assertEqual(got[n] > 0, what != "/* never */", "line %d: %s" % (n, line))
        self.assertGreater(got[self.line_of(GO_ON_C, "sink = 1;")], 0)
        self.assertNotIn("below zero", text)

    def test_a_count_below_zero_is_not_a_run(self):
        self.source("below.c", BELOW_ZERO_C)
        never = self.line_of(BELOW_ZERO_C, "/* never */")
        rc, text = self.measure(self.program("below", "below.c", own_counters=False))
        self.assertEqual(rc, 0, text)
        self.assertEqual(self.lines("below.c")[never], 0)
        self.assertRegex(text, r"\n\d+ counts below zero taken as 0")
        rc, text = self.measure(self.program("below", "below.c"))
        self.assertEqual(self.lines("below.c")[never], 0)
        self.assertNotIn("below zero", text)

    def test_a_source_in_two_programs_has_the_lines_of_both(self):
        self.source("twice.c", TWICE_C)
        plain, hooks = self.program("plain", "twice.c"), self.program("hooks", "twice.c", "-DHOOKS")
        first, second = self.line_of(TWICE_C, "sink = 1"), self.line_of(TWICE_C, "sink = 2")
        rc, text = self.measure("sh", "-c", '"$0" && "$1"', plain, hooks)
        self.assertEqual(rc, 0, text)
        got = self.lines("twice.c")
        self.assertEqual((got[first], got[second], got[self.line_of(TWICE_C, "return x;")]), (1, 1, 2), text)
        self.assertEqual(got[self.line_of(TWICE_C, "return 7;")], 0)
        self.assertEqual(self.never_run(), [])
        # only one of the two runs: its counters are not those of the other
        for prog, want in ((plain, (0, 1)), (hooks, (1, 0))):
            rc, text = self.measure(prog)
            self.assertEqual(rc, 0, text)
            got = self.lines("twice.c")
            self.assertEqual((got[first], got[second]), want, text)
            self.assertIn("2 programs, 1 of them started", text)

    def test_a_source_that_did_not_run_is_shown(self):
        self.source("fork.c", FORK_C)
        self.source("alone.c", "int alone(void);\nint alone(void) { return 1; }\n")
        self.source("other.c", "int other;\n")
        self.source("test_x.c", "int test_x(void);\nint test_x(void) { return 1; }\n")
        self.compile("alone.c", "alone.o")  # compiled, in no program
        self.compile("test_x.c", "test_x.o")
        rc, text = self.measure(self.program("fork", "fork.c"))
        self.assertEqual(rc, 0, text)
        self.assertRegex(text, r"src/alone\.c +0 of +1 +0\.0% ")
        self.assertRegex(text, r"\ntotal .* 3 of +5 +60\.0%\n")
        self.assertIn("alone", self.never_run())
        self.assertTrue(text.split("not in the totals:\n")[1].startswith("  src/other.c\nfunctions"), text)  # by name
        self.assertNotIn("test_x", text)  # a test is not the code that is measured

    def test_programs_that_cannot_be_told_apart_are_refused(self):
        self.source("fork.c", FORK_C)
        self.program("one", "fork.c")
        rc, text = self.measure(self.program("two", "fork.c", "-DOTHER"))
        self.assertEqual(rc, 1, text)
        self.assertIn("have the same functions", text)

    def test_a_failed_command_is_reported(self):
        self.source("fork.c", FORK_C)
        prog = self.program("fork", "fork.c")
        rc, text = self.measure("sh", "-c", '"$0"; exit 3', prog)
        self.assertEqual(rc, 1, text)
        self.assertIn("the command failed (status 3): the numbers may be too low", text)
        self.assertEqual(self.never_run(), ["never"])

    def test_the_counters_of_gcc(self):
        # a stand-in for gcov, which prints FILE.gcno: the form of gcc 14 and 16 (format_version 2)
        def obj(name, *files):
            for end in ("gcno", "gcda")[:1 if name == "idle" else 2]:
                with open(os.path.join(self.build, name + ".c." + end), "w") as f:
                    json.dump({"format_version": "2", "current_working_directory": self.build, "files": list(files)}, f)

        def file(path, start, name, runs, *lines):
            return {"file": path, "functions": [{"name": name, "start_line": start, "execution_count": runs}],
                    "lines": [{"line_number": n, "count": c, "branches": [{"count": b} for b in br]} for n, c, br in lines]}

        self.source("two.c", "")
        self.source("other.c", "")
        two = "../src/two.c"
        obj("one", file(two, 3, "pick", 1, (3, 1, ()), (4, 1, (1, 0)), (5, 0, ())), file("/usr/include/x.h", 1, "x", 1))
        obj("two", file(two, 3, "pick", 2, (3, 2, ()), (4, 2, (0, 0)), (9, 0, ())))
        obj("idle", file(self.d + "/src/idle.c", 7, "idle", 0, (7, 0, ())), file("../src/test_y.c", 1, "y", 0, (1, 0, ())))
        gcov = os.path.join(self.d, "gcov")
        with open(gcov, "w") as f:
            f.write('#!/bin/sh\n[ "$1 $2" = "--json-format --stdout" ] || exit 9\nfor f in "$@"; do :; done\ncat "$f"; echo\n')
        os.chmod(gcov, 0o755)
        r = subprocess.run([sys.executable, "-I", "-B", TOOL, "--gcov", "--files", "src/two", "--files", "src/idle", "--root", self.d,
                            "--build", self.build, "--out", self.out, "--", "true"], stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=100, env=dict(os.environ, PATH=self.d + ":" + os.environ["PATH"]))
        text = r.stdout.decode()
        self.assertEqual(r.returncode, 0, text)
        self.assertEqual(self.lines("two.c"), {3: 3, 4: 3, 5: 0, 9: 0})
        self.assertRegex(text, r"src/two\.c +2 of +4 +50\.0% +1 of +2 +50\.0% +1 of +1 100\.0%\n")
        self.assertRegex(text, r"\ntotal +2 of +5 ")
        self.assertEqual(self.never_run(), ["idle"])
        self.assertIn("3 object files, 2 of them in a program that ran", text)
        for name in ("test_y", "other.c", "x.h"):
            self.assertNotIn(name, text)

    def result(self, name, files):
        """An earlier result: {file: ({line: count}, {function: (line, count)}, {branch: count})}"""
        os.makedirs(os.path.join(self.d, name))
        with open(os.path.join(self.d, name, "coverage.lcov"), "w") as f:
            for path, (lines, funcs, branches) in files.items():
                f.write("SF:%s\n" % path)
                f.writelines("FN:%d,%s\nFNDA:%d,%s\n" % (at, fn, n, fn) for fn, (at, n) in funcs.items())
                f.writelines("BRDA:3,0,%d,%d\n" % b for b in branches.items())
                f.writelines("DA:%d,%d\n" % x for x in lines.items())
                f.write("end_of_record\n")
        return os.path.join(self.d, name)

    def join(self, host, linux):
        r = subprocess.run([sys.executable, "-I", "-B", TOOL, "--root", self.d, "--join", host, linux, "--out", self.out],
                           stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=100)
        return r.returncode, r.stdout.decode()

    def test_two_results_in_one_table(self):
        for name in ("host.c", "both.c", "linux.c", "nobody.c", "test_z.c"):
            self.source(name, "")
        host = self.result("h", {
            "src/host.c": ({1: 5, 2: 0}, {"h": (1, 5), "idle": (2, 0)}, {0: 1, 1: 0}),
            "src/both.c": ({3: 1, 4: 0, 5: 0, 6: 0}, {"b": (2, 1)}, {0: 1, 1: 0, 2: 0, 3: 0})})
        linux = self.result("l", {
            "src/both.c": ({3: 2, 4: 2}, {"b": (3, 2)}, {0: 1, 1: 0}),
            "src/linux.c": ({7: 1}, {"l": (7, 1)}, {})})
        rc, text = self.join(host, linux)
        self.assertEqual(rc, 0, text)
        rows = {line.split("  ")[0]: " ".join(line.split()) for line in text.splitlines()}
        self.assertEqual(rows["src/host.c"], "src/host.c 1 of 2 50.0% 1 of 2 50.0% 1 of 2 50.0% host")
        # one side only: neither the lines nor the branches of the two compilers are added
        self.assertEqual(rows["src/both.c"], "src/both.c 2 of 2 100.0% 1 of 2 50.0% 1 of 1 100.0% A")
        self.assertEqual(rows["src/linux.c"], "src/linux.c 1 of 1 100.0% 0 of 0 - 1 of 1 100.0% A")
        self.assertEqual(rows["total of host"], "total of host 1 of 2 50.0% 1 of 2 50.0% 1 of 2 50.0%")
        self.assertEqual(rows["total of A"], "total of A 3 of 3 100.0% 1 of 2 50.0% 2 of 2 100.0%")
        self.assertEqual(rows["total of both"], "total of both 4 of 5 80.0% 2 of 4 50.0% 3 of 4 75.0%")
        self.assertIn("Measured on both sides and taken from A: 1.\n", text)
        self.assertTrue(text.endswith("neither build compiles, so not measured and not in the totals:\n  src/nobody.c\n"), text)
        self.assertNotIn("that show 0 here", text)
        self.assertEqual(self.lines("both.c"), {3: 2, 4: 2})
        self.assertEqual(self.never_run(), ["idle"])

        # a zero that only the choice of the side makes is said; a list without a file says so
        os.unlink(os.path.join(self.d, "src", "nobody.c"))
        other = self.result("l2", {"src/both.c": ({3: 0, 4: 2}, {"b": (3, 2)}, {}), "src/linux.c": ({}, {}, {})})
        rc, text = self.join(host, other)
        self.assertEqual(rc, 0, text)
        self.assertIn("\nlines of the files from A that show 0 here but ran on the host: 1\n", text)
        self.assertTrue(text.endswith("not in the totals: none\n"), text)

        rc, text = self.join(host, os.path.join(self.d, "nothing"))
        self.assertEqual(rc, 1, text)
        self.assertIn("coverage: no result in ", text)

    def test_the_stage_of_ci_local(self):
        # the function coverage_stage of ci-local.sh and coverage.sh --all, with stand-ins for cmake, ninja, ctest and
        # the container
        for sub in ("bin", "build/coverage", "scripts/lib", "tests/unit/probe"):
            os.makedirs(os.path.join(self.d, sub))
        for name in ("coverage.sh", "lib/coverage.py", "lib/jobs.sh"):
            shutil.copy(os.path.join(ROOT, "scripts", name), os.path.join(self.d, "scripts", name))
        self.build = os.path.join(self.d, "build", "coverage")
        self.source("fork.c", FORK_C)
        self.source("linux.c", "")
        self.source("nobody.c", "")
        prog = self.program("fork", "fork.c")
        with open(os.path.join(self.build, "compile_commands.json"), "w") as f:
            json.dump(self.commands, f)
        for name, text in (("cmake", ""), ("ninja", ""), ("ctest", "'%s' && exit ${HOST_RC:-0}" % prog)):
            with open(os.path.join(self.d, "bin", name), "w") as f:
                f.write("#!/bin/sh\n%s\n" % text)
            os.chmod(os.path.join(self.d, "bin", name), 0o755)
        self.result("container", {"src/linux.c": ({7: 1}, {"l": (7, 1)}, {})})
        with open(os.path.join(self.d, "tests/unit/probe/run.sh"), "w") as f:
            f.write('[ "$1 $2" = "--coverage --out" ] && [ -z "${NO_CONTAINER:-}" ] || exit 2\nmkdir -p "$3/coverage"\n'
                    "cp '%s/container/coverage.lcov' \"$3/coverage/\"; echo table >\"$3/coverage/coverage.txt\"\n"
                    "exit ${LINUX_RC:-0}\n" % self.d)
        with open(os.path.join(ROOT, "scripts", "ci-local.sh")) as f:
            stage = re.search(r"^\tcoverage_stage\(\) \{\n.*?^\t\}\n", f.read(), re.M | re.S).group()

        def run(**more):
            env = dict(os.environ, PATH=self.d + "/bin:" + os.environ["PATH"], **more)
            script = "root=$1; here=$1/scripts; container_ready() { :; }\n%s\ncoverage_stage" % stage
            r = subprocess.run(["sh", "-eu", "-c", script, "sh", self.d], stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                               timeout=100, cwd=self.d, env=env)
            return r.returncode, r.stdout.decode()

        rc, text = run()
        self.assertEqual(rc, 0, text)
        self.assertRegex(text, r"\nsrc/linux\.c +1 of +1 100\.0% .* A\n")
        self.assertRegex(text, r"\nsrc/fork\.c .* 3 of +4 +75\.0%  host\n")
        self.assertIn("not in the totals:\n  src/nobody.c\nNOTE: ", text)
        note = text.splitlines()[-1]
        self.assertRegex(note, r"^NOTE: lines, branches, functions: total of host \d+ of \d+ .*; total of A 1 of 1 100\.0% 0 of 0 - "
                               r"1 of 1 100\.0%; total of both .*; table in build/coverage-all$")
        # a failed test: the table is there, and the last line says which side to doubt
        for env, side in (({"HOST_RC": "8"}, "host"), ({"LINUX_RC": "1"}, "Environment A"),
                          ({"HOST_RC": "8", "LINUX_RC": "1"}, "host and Environment A")):
            rc, text = run(**env)
            self.assertEqual(rc, 1, text)
            self.assertIn("\ntotal of both ", text)
            self.assertEqual(text.splitlines()[-1], "coverage.sh: a build, a test or a tool failed: %s. The numbers from "
                                                    "there may be too low." % side)
        # no container: no result of the run before is left, neither the joint one nor that of the side
        rc, text = run(NO_CONTAINER="1")
        self.assertEqual(rc, 1, text)
        self.assertRegex(text, r"coverage: no result in .*/linux/coverage: ")
        self.assertIn("tool failed: Environment A.", text.splitlines()[-1])
        for sub in ("", "linux/coverage"):
            for name in ("coverage.txt", "never-run.txt", "coverage.lcov"):
                self.assertFalse(os.path.exists(os.path.join(self.d, "build/coverage-all", sub, name)), (sub, name))


if __name__ == "__main__":
    unittest.main()
