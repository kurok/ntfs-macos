#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""U-PROBE-GATE-01 (T-M7-81): a verdict as the probe writes it, through the daemon's parser and policy.

gate_tool is what test_probe.py uses behind the real probe (Environment A). This test runs on every
host: it gives the tool JSON verdicts made here, so the way from the text NAMES_TIMED_OUT to the
answer of both repair gates is tested without a probe. An unknown code, as an older daemon sees the
new one, makes the parser refuse the whole verdict, and then nothing is allowed.
"""
import argparse
import json
import subprocess
import sys

BASE = {
    "schema": 1, "is_ntfs": True, "ntfs_version": "3.1", "label": "DATA", "serial": "0x1A2B3C4D5E6F7788",
    "total_sectors": 131071, "cluster_size": 4096, "sector_size": 512, "volume_flags": [], "logfile": "clean",
    "logfile_lsn": "0x0000000001A2B3C4", "hiberfile": "absent", "bitlocker": False, "state": "clean",
    "reason_codes": [], "nonnfc_count": 0, "nonnfc_paths": [],
}
NO_DIRTY, NO_SPLIT = "probe_not_dirty_flag", "probe_not_mirror_split"
CASES = [  # state, codes, parsed, decision, --clear-dirty, --sync-mirror
    ("clean", [], "ok", "rw", NO_DIRTY, NO_SPLIT),
    ("unknown", ["NAMES_TIMED_OUT"], "ok", "ro", NO_DIRTY, NO_SPLIT),
    ("dirty_flag", ["FLAG_DIRTY"], "ok", "ro", "allowed", NO_SPLIT),
    ("dirty_flag", ["FLAG_DIRTY", "NAMES_TIMED_OUT"], "ok", "ro", "allowed", NO_SPLIT),
    ("dirty_flag", ["FLAG_DIRTY", "CHECK_FAILED"], "ok", "ro", NO_DIRTY, NO_SPLIT),
    ("dirty_flag", ["FLAG_DIRTY", "CHECK_FAILED", "NAMES_TIMED_OUT"], "ok", "ro", NO_DIRTY, NO_SPLIT),
    ("mirror_split", ["MFTMIRR_STALE", "NAMES_TIMED_OUT"], "ok", "refuse", NO_DIRTY, "allowed"),
    ("mirror_split", ["MFTMIRR_STALE", "FLAG_DIRTY", "NAMES_TIMED_OUT"], "ok", "refuse", NO_DIRTY, "allowed"),
    ("mirror_split", ["MFTMIRR_STALE", "CHECK_FAILED"], "ok", "refuse", NO_DIRTY, NO_SPLIT),
    ("dirty_flag", ["FLAG_DIRTY", "NAMES_TIMED_OUT_2"], "refused", "ro", NO_DIRTY, NO_SPLIT),
    ("mirror_split", ["MFTMIRR_STALE", "names_timed_out"], "refused", "ro", NO_DIRTY, NO_SPLIT),
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tool", required=True)
    tool = ap.parse_args().tool
    bad = 0
    for state, codes, parsed, decision, clear, sync in CASES:
        doc = dict(BASE, state=state, reason_codes=codes, volume_flags=["DIRTY"] if "FLAG_DIRTY" in codes else [])
        r = subprocess.run([tool], input=json.dumps(doc).encode(), capture_output=True)
        want = "parse=%s decision=%s clear_dirty=%s sync_mirror=%s\n" % (parsed, decision, clear, sync)
        if r.returncode != 0 or r.stdout.decode() != want:
            print("FAIL %s %s: %r, want %r" % (state, codes, r.stdout, want), file=sys.stderr)
            bad += 1
    print("%d verdicts, %d wrong" % (len(CASES), bad))
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
