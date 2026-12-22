#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests of asan_reports.py (T-M7-84): a test finds the sanitizer reports of its own child processes and no others.

Usage: test_asan_reports.py [--bad PROGRAM]
PROGRAM (asan_bad.c, built only with AddressSanitizer) makes a real report; without it a stand-in writes the file
that the last log_path names, as a sanitizer does.
"""
import contextlib
import io
import os
import subprocess
import sys
import tempfile
import unittest

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asan_reports  # noqa: E402

BAD = None
STAND_IN = ("import os; p = [o[9:] for o in os.environ['ASAN_OPTIONS'].split(':') if o.startswith('log_path=')][-1]; "
            "open('%s.%d' % (p, os.getpid()), 'w').write('ERROR: AddressSanitizer: stand-in')")


def bad_child():
    cmd = [BAD] if BAD else [sys.executable, "-I", "-c", STAND_IN]
    subprocess.run(cmd, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, check=False)


class OwnReports(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.base = tmp.name
        saved = dict(os.environ)
        self.addCleanup(lambda: (os.environ.clear(), os.environ.update(saved)))
        os.environ["NTFS_ASAN"] = "1"
        os.environ["ASAN_OPTIONS"] = "detect_leaks=0:abort_on_error=0:log_path=" + os.path.join(self.base, "asan")
        os.environ["UBSAN_OPTIONS"] = "print_stacktrace=1:log_path=" + os.path.join(self.base, "ubsan")

    def found(self, path):
        err = io.StringIO()
        with contextlib.redirect_stderr(err):
            got = asan_reports.found(path)
        return got, err.getvalue()

    def test_a_report_of_another_test_is_not_found(self):
        bad_child()  # another test, before this one: in the shared directory
        self.assertEqual(len(os.listdir(self.base)), 1)
        own = asan_reports.own_reports("t", self.base)
        with open(os.path.join(self.base, "asan.1"), "w") as fh:  # and one beside it
            fh.write("ERROR: AddressSanitizer: of another test")
        self.assertEqual(self.found(own), (False, ""))
        self.assertFalse(os.path.exists(own))  # an empty directory would look like a report to the stage
        self.assertEqual(len(os.listdir(self.base)), 2)  # the stage still finds both reports

    def test_a_report_of_an_own_child_is_found_and_printed(self):
        own = asan_reports.own_reports("t", self.base)
        bad_child()
        got, err = self.found(own)
        self.assertTrue(got)
        self.assertIn("ERROR: AddressSanitizer", err)
        self.assertIn(own, err)
        self.assertEqual(os.listdir(self.base), [os.path.basename(own)])  # the stage finds it too

    def test_the_other_options_stay(self):
        asan_reports.own_reports("t", self.base)
        self.assertTrue(os.environ["ASAN_OPTIONS"].startswith("detect_leaks=0:abort_on_error=0:"))
        self.assertTrue(os.environ["UBSAN_OPTIONS"].startswith("print_stacktrace=1:"))

    def test_nothing_changes_without_a_sanitizer_run(self):
        before = os.environ["ASAN_OPTIONS"]
        self.assertIsNone(asan_reports.own_reports("t", os.path.join(self.base, "none")))
        os.environ["NTFS_ASAN"] = "0"
        self.assertIsNone(asan_reports.own_reports("t", self.base))
        self.assertEqual((os.environ["ASAN_OPTIONS"], os.listdir(self.base)), (before, []))
        self.assertEqual(self.found(None), (False, ""))


if __name__ == "__main__":
    if sys.argv[1:2] == ["--bad"]:
        BAD = sys.argv[2]
        del sys.argv[1:3]
    unittest.main()
