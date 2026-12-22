# SPDX-License-Identifier: GPL-2.0-or-later
"""Sanitizer reports of one test, in a directory of its own.

The container stages with AddressSanitizer send every report to files in /tmp/asan (log_path in ASAN_OPTIONS and
UBSAN_OPTIONS, tests/unit/{probe,volmark}/inner.sh). A test that looked for reports there also found those of the
tests that ran before it or beside it, and failed for a defect that was not its own. A test that calls own_reports()
sends the reports of its child processes to a new directory below /tmp/asan and looks only there. The stage still
looks at the whole of /tmp/asan at its end.

    reports = asan_reports.own_reports("probe.run")      # before the first child process
    ...
    if asan_reports.found(reports): return 1
"""
import os
import sys
import tempfile

BASE = "/tmp/asan"
MAX_BYTES = 20000  # of each report, in the output of the test


def own_reports(name, base=BASE):
    """Return the new directory, or None when this is not a run with sanitizer reports (NTFS_ASAN, set by inner.sh)."""
    if os.environ.get("NTFS_ASAN") != "1" or not os.path.isdir(base):
        return None
    path = tempfile.mkdtemp(prefix=name + ".", dir=base)
    # a sanitizer reads its options from left to right and the last value wins; each one adds .PID to the name
    for var, tool in (("ASAN_OPTIONS", "asan"), ("UBSAN_OPTIONS", "ubsan")):
        old = os.environ.get(var)
        os.environ[var] = (old + ":" if old else "") + "log_path=" + os.path.join(path, tool)
    return path


def found(path):
    """Print the reports in path and return True, or remove the empty directory and return False."""
    if path is None:
        return False
    names = sorted(os.listdir(path))
    if not names:
        os.rmdir(path)  # the stage takes anything that is left in /tmp/asan for a report
        return False
    print("sanitizer reports of this test in %s: %s" % (path, ", ".join(names)), file=sys.stderr)
    for name in names:
        with open(os.path.join(path, name), "rb") as fh:
            data = fh.read(MAX_BYTES + 1)
        text = data[:MAX_BYTES].decode("utf-8", errors="replace")
        print("---- %s\n%s%s" % (name, text, "\n(cut)" if len(data) > MAX_BYTES else ""), file=sys.stderr)
    return True
