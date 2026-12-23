#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""U-PROBE-*, U-PROBE-MIRROR-01..03 and 05, U-PROBE-NAMES-01..08 (stdlib only).

Runs the built ntfsmac-probe over the fixture images (Environment A: tests/unit/probe/run.sh
makes them in the container with tests/fixtures/gen/*.sh and runs this test there).

Every probe run in this file goes through run_probe(), which
  - opens the image O_RDONLY and passes it as the inherited descriptor,
  - checks the image SHA-256 before and after (no write, ever),
  - requires exit status 0 and an empty stderr,
  - parses the output strictly (no duplicate key, at most 64 KiB), validates it against
    docs/schemas/probe.schema.json with the validator of tests/unit/contracts, and checks the
    cross-field rules of ARCHITECTURE.md section 3.1 that the schema cannot express.

Tests marked @waits run beside the others, each in a process of its own; with an argument of
unittest (-k PATTERN, Probe.NAME) the chosen tests run here, one after the other.
"""
import argparse
import hashlib
import importlib.util
import json
import os
import random
import re
import shutil
import signal
import struct
import subprocess
import sys
import tempfile
import time
import unicodedata
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import asan_reports  # noqa: E402
from ntfsrec import (FILE_ATTR_I30_INDEX_PRESENT, FILE_ATTR_SYSTEM, add_unnamed_data,  # noqa: E402
                     clear_record_flags, damage_directory_record, damage_index_block,
                     directory_record_offset, directory_records, edit_protected, find_attr, geometry,
                     hide_index_block, index_blocks, index_root_entries, mft_free_record_offset,
                     mutate_record, set_key_attributes, set_name_type, set_volume_flags,
                     set_volume_version, synth_split)

ARGS = None
FIX = {}        # fixture name -> image path
LISTS = {}      # fixture name -> directory holding NAME.nonnfc and NAME.all
MANIFEST = {}
SCHEMA = None
CONTRACT = None
TMP = None

def waits(test):
    """Mark a test that spends its time in simulated seeks: main() runs it in a process of its own, beside
    the others (they would add up to ten minutes one after the other, and use almost no processor)."""
    test.waits = True
    return test


def load_contract():
    spec = importlib.util.spec_from_file_location("probe_schema_test", ARGS.contract)
    mod = importlib.util.module_from_spec(spec)
    sys.modules["probe_schema_test"] = mod
    spec.loader.exec_module(mod)
    return mod


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1 << 20)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


class Verdict(dict):
    raw = b""  # what the probe wrote, for gates()


def cross_field(v):
    """The rules of ARCHITECTURE.md section 3.1 beyond the schema."""
    errs = []
    if (v["state"] == "clean") != (len(v["reason_codes"]) == 0):
        errs.append("state clean iff no reason code")
    if (v["logfile_lsn"] is None) != (v["logfile"] == "unreadable"):
        errs.append("logfile_lsn null iff logfile unreadable")
    has = "NAMES_NOT_NFC" in v["reason_codes"]
    if (v["nonnfc_count"] > 0) != has:
        errs.append("nonnfc_count > 0 iff NAMES_NOT_NFC")
    if len(v["nonnfc_paths"]) != min(v["nonnfc_count"], 16):
        errs.append("nonnfc_paths has min(count, 16) entries")
    for p in v["nonnfc_paths"]:
        if len(p.encode("utf-8")) > 512 or "\x00" in p:
            errs.append("path longer than 512 bytes or with NUL")
    if len(v["label"].encode("utf-8")) > 512 or "\x00" in v["label"]:
        errs.append("label too long or with NUL")
    if len(v["reason_codes"]) != len(set(v["reason_codes"])):
        errs.append("duplicate reason code")
    return errs


def run_raw(img, tool=None, extra=(), check_hash=True, stderr_ok=False):
    tool = tool or ARGS.probe
    before = sha256(img) if check_hash else None
    fd = os.open(img, os.O_RDONLY)
    try:
        r = subprocess.run([tool, "--fd", str(fd)] + list(extra), pass_fds=(fd,), capture_output=True)
    finally:
        os.close(fd)
    if check_hash:
        assert sha256(img) == before, "the probe changed %s" % img
    if not stderr_ok:
        assert r.stderr == b"", "stderr: %r" % r.stderr[:200]
    return r


def run_probe(img, tool=None, extra=(), rc=0):
    r = run_raw(img, tool, extra)
    assert r.returncode == rc, "exit %d: %r" % (r.returncode, r.stderr[:200])
    if rc != 0:
        return None
    assert len(r.stdout) <= 64 * 1024
    text = r.stdout.decode("utf-8")  # UTF-8 only
    assert "\\u0000" not in text
    v = Verdict(CONTRACT.loads_strict(text))
    errs = CONTRACT.validate(v, SCHEMA)
    assert not errs, errs
    errs = cross_field(v)
    assert not errs, errs
    v.raw = r.stdout
    return v


def missing_fixture(case, what):
    """A fixture the run needs is absent. With a configured fixture directory (--images) that is a
    failure; only a run without any (or with NTFSMAC_PROBE_ALLOW_MISSING_FIXTURES=1, the
    --quick-fixtures development mode of inner.sh) skips, and it says so."""
    if ARGS.images and os.environ.get("NTFSMAC_PROBE_ALLOW_MISSING_FIXTURES") != "1":
        case.fail("%s (fixture directory configured: %s)" % (what, ", ".join(ARGS.images)))
    case.skipTest(what)


def fx(name):
    if name not in FIX:  # a missing fixture is a failure: nothing is skipped silently
        raise AssertionError("fixture %s not present (tests/unit/probe/run.sh makes them)" % name)
    return FIX[name]


class Probe(unittest.TestCase):
    def verdict(self, name, **kw):
        return run_probe(fx(name), **kw)

    def assertVerdict(self, v, state, reasons, **fields):
        self.assertEqual(v["state"], state, v)
        self.assertEqual(sorted(v["reason_codes"]), sorted(reasons), v)
        for k, want in fields.items():
            self.assertEqual(v[k], want, "%s: %r" % (k, v))

    # ---- every fixture with an expected verdict in the manifest --------------------------
    def test_manifest_fixtures(self):
        n = 0
        for e in MANIFEST["fixtures"]:
            name = e["name"]
            exp = e.get("probe")
            if exp is None or name not in FIX:
                continue
            with self.subTest(fixture=name):
                v = run_probe(FIX[name])
                self.assertEqual(v["state"], exp["state"], v)
                self.assertEqual(sorted(v["reason_codes"]), sorted(exp["reason_codes"]), v)
                for k in ("logfile", "hiberfile", "logfile_lsn", "bitlocker"):
                    if k in exp:
                        self.assertEqual(v[k], exp[k], "%s of %s" % (k, name))
                if "volume_flags" in exp:
                    self.assertEqual(sorted(v["volume_flags"]), sorted(exp["volume_flags"]), name)
                if "nonnfc_count" in exp:
                    self.assertEqual(v["nonnfc_count"], exp["nonnfc_count"], name)
                if "nonnfc_path_count" in exp:
                    self.assertEqual(len(v["nonnfc_paths"]), exp["nonnfc_path_count"], name)
                n += 1
        self.assertGreater(n, 20)

    # ---- U-PROBE: the classes of TEST_STRATEGY 3.2 ----------------------------------------
    def test_clean_fixtures(self):
        names = [e["name"] for e in MANIFEST["fixtures"] if e["generator"] == "clean" and e["name"] in FIX]
        if not names:
            missing_fixture(self, "no clean fixture")
        for name in names:
            with self.subTest(fixture=name):
                v = run_probe(FIX[name])
                self.assertVerdict(v, "clean", [], logfile="clean", hiberfile="absent", is_ntfs=True,
                                   nonnfc_count=0, nonnfc_paths=[], volume_flags=[], bitlocker=False)
                self.assertEqual(v["ntfs_version"], "3.1")
                e = next(x for x in MANIFEST["fixtures"] if x["name"] == name)
                self.assertEqual(v["cluster_size"], e["cluster_size"])
                self.assertEqual(v["sector_size"], e["sector_size"])
                self.assertEqual(v["total_sectors"] * v["sector_size"] // 1, e["size_bytes"] - v["sector_size"])

    def test_hibernation_variants(self):
        # U19: the root is listed and matched ignoring case; a subdirectory does not count.
        self.assertVerdict(self.verdict("hiber-case"), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        self.assertVerdict(self.verdict("hiber-subdir"), "clean", [], hiberfile="absent")
        self.assertVerdict(self.verdict("hiber-wake"), "hibernated", ["HIBER_WAKE"], hiberfile="hibernated")
        self.assertVerdict(self.verdict("hiber-unknown"), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        self.assertVerdict(self.verdict("hiber-short"), "hibernated", ["HIBER_SHORT"], hiberfile="hibernated")
        self.assertVerdict(self.verdict("hiber-inactive"), "clean", [], hiberfile="inactive")
        self.assertVerdict(self.verdict("hiber-lower"), "hibernated", ["HIBER_SIGNATURE"])
        self.assertVerdict(self.verdict("hiber-upper"), "hibernated", ["HIBER_SIGNATURE"])

    def name_scan(self, img, extra=()):
        """(directories, names, hiberfil.sys records, how the scan ended) from the probe's debug line."""
        r = run_raw(img, tool=ARGS.probe_test if extra else None, extra=["--debug"] + list(extra), stderr_ok=True)
        self.assertEqual(r.returncode, 0, r.stderr[:200])
        m = re.search(r"name scan: (\d+) directories, (\d+) names, (\d+) hiberfil\.sys records, "
                      r"(complete|not complete|left out), \d+ ms\n", r.stderr.decode())
        self.assertIsNotNone(m, r.stderr[:400])
        return int(m.group(1)), int(m.group(2)), int(m.group(3)), m.group(4)

    def hiber_records(self, img):
        """The number of root records with a hiberfil.sys name."""
        _, _, n, end = self.name_scan(img)
        self.assertIn(end, ("complete", "left out"))
        return n

    def test_hibernation_dos_namespace(self):
        # T-M7-18: a hiberfil.sys that is only a DOS (8.3) name counts, as it does for
        # ntfs_volume_check_hiberfile() (the engine and volmark look the name up by collation).
        self.assertVerdict(self.verdict("hiber-dos"), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        self.assertEqual(self.hiber_records(fx("hiber-dos")), 1)
        # the only name of hiber-lower's file made a DOS name (attribute and index key)
        img = os.path.join(TMP, "hiber-dosonly.img")
        shutil.copy(fx("hiber-lower"), img)
        self.assertEqual(set_name_type(img, "hiberfil.sys", "dos"), 2)
        self.assertVerdict(run_probe(img), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        self.assertEqual(self.hiber_records(img), 1)
        os.unlink(img)

    def test_hibernation_win32_and_dos_names_are_one_record(self):
        # T-M7-18: one record with a Win32 and a DOS name: both entries match, one candidate
        self.assertVerdict(self.verdict("hiber-pair"), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        img = os.path.join(TMP, "hiber-win32dos.img")
        shutil.copy(fx("hiber-pair"), img)
        self.assertEqual(set_name_type(img, "hiberfil.sys", "win32"), 2)
        self.assertEqual(set_name_type(img, "HIBERFIL.SYS", "dos"), 2)
        self.assertVerdict(run_probe(img), "hibernated", ["HIBER_SIGNATURE"], hiberfile="hibernated")
        self.assertEqual(self.hiber_records(img), 1)
        os.unlink(img)
        self.assertEqual(self.hiber_records(fx("hiber-lower")), 1)
        self.assertEqual(self.hiber_records(fx("hiber-inactive")), 1)
        self.assertEqual(self.hiber_records(fx("hiber-subdir")), 0)

    def test_truncated_images(self):
        # truncated-60 mounts in the engine; the device-size part of check 2 makes it corrupt,
        # and checks 3 to 5 still run.
        v = self.verdict("truncated-60")
        self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], logfile="clean", hiberfile="absent",
                           logfile_lsn="0x0000000000000000")
        v = self.verdict("truncated")
        self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], logfile="unreadable", logfile_lsn=None,
                           hiberfile="unreadable")

    def test_size_check_edges(self):
        src = fx("log-init")
        total = None
        v = run_probe(src)
        total = v["total_sectors"] * v["sector_size"]
        for cut, state in ((total, "clean"), (total - 512, "corrupt"), (total + 4096, "clean")):
            with self.subTest(size=cut):
                img = os.path.join(TMP, "size.img")
                shutil.copy(src, img)
                os.truncate(img, cut)
                v = run_probe(img)
                self.assertEqual(v["state"], state, v)
                os.unlink(img)

    def test_informational_flags(self):
        self.assertVerdict(self.verdict("chkdsk-flag"), "clean", [], volume_flags=["MODIFIED_BY_CHKDSK"])
        self.assertVerdict(self.verdict("dirty-chkdsk-flag"), "dirty_flag", ["FLAG_DIRTY"],
                           volume_flags=["DIRTY", "MODIFIED_BY_CHKDSK"])

    def test_flag_bits(self):
        # Each bit of check 3, set in $Volume of a scratch copy of log-init through raw edit
        # is not possible without the tool: use setvolflags when it is given.
        if not ARGS.setvolflags:
            self.skipTest("no --setvolflags")
        cases = [
            ("MOUNTED_ON_NT4", "clean", [], ["MOUNTED_ON_NT4"]),
            ("RESIZE_LOG_FILE", "dirty_flag", ["FLAG_PENDING_WORK"], ["RESIZE_LOG_FILE"]),
            ("UPGRADE_ON_MOUNT", "dirty_flag", ["FLAG_PENDING_WORK"], ["UPGRADE_ON_MOUNT"]),
            ("DELETE_USN_UNDERWAY", "dirty_flag", ["FLAG_PENDING_WORK"], ["DELETE_USN_UNDERWAY"]),
            ("REPAIR_OBJECT_ID", "dirty_flag", ["FLAG_PENDING_WORK"], ["REPAIR_OBJECT_ID"]),
            ("CHKDSK_UNDERWAY", "dirty_flag", ["FLAG_CHKDSK_UNDERWAY"], ["CHKDSK_UNDERWAY"]),
            ("DIRTY,CHKDSK_UNDERWAY,RESIZE_LOG_FILE", "dirty_flag",
             ["FLAG_DIRTY", "FLAG_CHKDSK_UNDERWAY", "FLAG_PENDING_WORK"],
             ["DIRTY", "CHKDSK_UNDERWAY", "RESIZE_LOG_FILE"]),
        ]
        for flags, state, reasons, listed in cases:
            with self.subTest(flags=flags):
                img = os.path.join(TMP, "flags.img")
                shutil.copy(fx("clean-64m-4k" if "clean-64m-4k" in FIX else "log-init"), img)
                subprocess.run([ARGS.setvolflags, img, "--set", flags], check=True, capture_output=True)
                v = run_probe(img)
                self.assertVerdict(v, state, reasons)
                self.assertEqual(sorted(v["volume_flags"]), sorted(listed))
                os.unlink(img)

    def test_unknown_flag_bits(self):
        # Raw edit of the flags word in $Volume's $VOLUME_INFORMATION, in both copies:
        # a bit outside VOLUME_FLAGS_MASK (0xc03f) gives dirty_flag and FLAG_UNKNOWN_BITS.
        img = os.path.join(TMP, "unknownbits.img")
        shutil.copy(fx("log-init"), img)
        set_volume_flags(img, 0x0100)
        v = run_probe(img)
        self.assertVerdict(v, "dirty_flag", ["FLAG_UNKNOWN_BITS"], volume_flags=["UNKNOWN_BITS"])
        set_volume_flags(img, 0x0100 | 0x8000)
        v = run_probe(img)
        self.assertVerdict(v, "dirty_flag", ["FLAG_UNKNOWN_BITS"])
        self.assertEqual(sorted(v["volume_flags"]), ["MODIFIED_BY_CHKDSK", "UNKNOWN_BITS"])
        os.unlink(img)

    def test_ntfs_version(self):
        # Only 3.1, 3.0 and 1.2 are known (T-M7-40); anything else is check 6: unknown, with
        # VERSION_UNKNOWN and no version.
        for major, minor, version in ((3, 1, "3.1"), (3, 0, "3.0"), (1, 2, "1.2"),
                                      (3, 2, None), (3, 9, None), (1, 0, None), (1, 1, None), (1, 3, None),
                                      (2, 0, None), (0, 0, None), (4, 0, None), (3, 10, None), (255, 255, None)):
            with self.subTest(version="%d.%d" % (major, minor)):
                img = os.path.join(TMP, "version.img")
                shutil.copy(fx("log-init"), img)
                set_volume_version(img, major, minor)
                v = run_probe(img)
                if version:
                    self.assertVerdict(v, "clean", [], ntfs_version=version)
                else:
                    self.assertVerdict(v, "unknown", ["VERSION_UNKNOWN"], ntfs_version=None, logfile="clean")
                os.unlink(img)

    def test_log_variants(self):
        v = self.verdict("log-v2")
        self.assertVerdict(v, "fast_startup", ["LOG_V2"], logfile="v2_fast_startup",
                           logfile_lsn="0x0000000000100400")
        v = self.verdict("unclean-log")
        self.assertVerdict(v, "unclean_log", ["LOG_UNCLEAN"], logfile="unclean")
        a = self.verdict("log-init")["logfile_lsn"]
        b = self.verdict("log-bumped")["logfile_lsn"]
        self.assertEqual((a, b), ("0x0000000000100400", "0x0000000000180400"))

    def test_not_ntfs_and_tiny_images(self):
        cases = {
            "exfat": b"\xeb\x76\x90EXFAT   " + b"\0" * (1 << 20),
            "zeros": b"\0" * (1 << 20),
            "short": b"NTFS    ",
            "empty": b"",
            "random": random.Random(3).randbytes(1 << 16),
        }
        for name, data in cases.items():
            with self.subTest(image=name):
                img = os.path.join(TMP, "not-ntfs.img")
                with open(img, "wb") as f:
                    f.write(data)
                v = run_probe(img)
                self.assertVerdict(v, "unsupported", ["NOT_NTFS"], is_ntfs=False, bitlocker=False,
                                   ntfs_version=None, logfile="unreadable", logfile_lsn=None,
                                   hiberfile="unreadable", nonnfc_count=0, nonnfc_paths=[])
                os.unlink(img)

    def test_ntfs_oem_with_garbage_geometry(self):
        img = os.path.join(TMP, "garbage.img")
        with open(img, "wb") as f:
            f.write(b"\xeb\x52\x90NTFS    " + b"\xff" * 500 + b"\0" * (1 << 20))
        v = run_probe(img)
        self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], is_ntfs=True)
        os.unlink(img)

    def test_bitlocker_flag(self):
        v = self.verdict("bitlocker-sig")
        self.assertVerdict(v, "unsupported", ["BITLOCKER"], bitlocker=True, is_ntfs=False)

    # ---- hostile label ----------------------------------------------------------------------
    def test_label_is_escaped_not_interpreted(self):
        if not shutil.which("ntfslabel"):
            self.skipTest("no ntfslabel")
        for label in ['X,remove_hiberfile', 'q"uote\\back', "tab\there", "nl\nx", "‮evil", "é" * 128, ""]:
            with self.subTest(label=label):
                img = os.path.join(TMP, "label.img")
                shutil.copy(fx("log-init"), img)
                r = subprocess.run(["ntfslabel", "-f", img, label], capture_output=True)
                if r.returncode != 0:
                    self.skipTest("ntfslabel refused %r: %s" % (label, r.stderr))
                v = run_probe(img)
                self.assertEqual(v["label"], label)
                os.unlink(img)

    # ---- U-PROBE-MIRROR-01..03, 05 ------------------------------------------------------------
    def test_mirror_01_split(self):
        v = self.verdict("mirror-split")
        self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE"], logfile="clean", hiberfile="absent",
                           volume_flags=[], is_ntfs=True)
        self.assertEqual(v["label"], "mirror-split")  # read through the overlay view

    def test_mirror_02_not_split(self):
        for name in ("mirror-newer", "mirror-torn", "mirror-extra"):
            with self.subTest(fixture=name):
                v = self.verdict(name)
                self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], logfile="unreadable", logfile_lsn=None)

    def test_mirror_01_vmk_split(self):
        # Record 3 ($Volume): volmark's two writes cut between W1 and W2 (rule M4, k = 3). `set` leaves
        # VOLUME_IS_DIRTY in $MFT only, an interrupted `clear` leaves it in $MFTMirr only; the overlay
        # view reads the $MFT copy, so the flag of the verdict is that of $MFT.
        v = self.verdict("vmk-split")
        self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE", "FLAG_DIRTY"], logfile="clean",
                           hiberfile="absent", volume_flags=["DIRTY"], is_ntfs=True)
        v = self.verdict("vmk-split-clear")
        self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE"], logfile="clean", hiberfile="absent",
                           volume_flags=[], is_ntfs=True)

    def test_mirror_02_vmk_split_not_split(self):
        # Anything beyond the USN and the VOLUME_IS_DIRTY bit in record 3 is corrupt (rule M4), a
        # wrong USN order is corrupt (rule M5), and so is a record without a usable
        # $VOLUME_INFORMATION. run_probe() checks that the image is unchanged.
        def vi(rec):
            return find_attr(rec, 0x70)

        def extra_flag_bit(rec, usn):
            o = vi(rec) + struct.unpack_from("<H", rec, vi(rec) + 0x14)[0] + 10
            rec[o] |= 0x02
            return usn

        def other_byte(rec, usn):
            o = find_attr(rec, 0x10)
            rec[o + struct.unpack_from("<H", rec, o + 0x14)[0] + 2] ^= 0x01
            return usn

        def other_byte_beside_flags(rec, usn):
            rec[vi(rec) + struct.unpack_from("<H", rec, vi(rec) + 0x14)[0] + 9] ^= 0x01  # minor version
            return usn

        def usn_plus_one(rec, usn):
            return usn + 1

        def retype(rec, usn):  # no $VOLUME_INFORMATION: 0x70 becomes 0x78
            struct.pack_into("<I", rec, vi(rec), 0x78)
            return usn

        def short_value(rec, usn):
            struct.pack_into("<I", rec, vi(rec) + 0x10, 8)
            return usn

        def cut_inside(rec, usn):  # bytes in use end inside the attribute: the record is invalid
            struct.pack_into("<I", rec, 0x18, vi(rec) + 0x20)
            return usn

        def usn_same(rec, usn):
            return usn - 1

        cases = (("extra flag bit", [("mft", extra_flag_bit)]),
                 ("another byte changed in $MFT", [("mft", other_byte)]),
                 ("another byte changed in the mirror", [("mir", other_byte)]),
                 ("a byte next to the flags", [("mft", other_byte_beside_flags)]),
                 ("USN two ahead", [("mft", usn_plus_one)]),
                 ("USN equal", [("mft", usn_same)]),
                 ("attribute missing in both", [("mft", retype), ("mir", retype)]),
                 ("attribute missing in the mirror", [("mir", retype)]),
                 ("value too short in both", [("mft", short_value), ("mir", short_value)]),
                 ("attribute truncated in both", [("mft", cut_inside), ("mir", cut_inside)]))
        for src in ("vmk-split", "vmk-split-clear"):
            for name, edits in cases:
                with self.subTest(fixture=src, case=name):
                    img = os.path.join(TMP, "vmk-neg.img")
                    shutil.copy(fx(src), img)
                    for which, fn in edits:
                        mutate_record(img, which, 3, fn)
                    v = run_probe(img)
                    self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], logfile="unreadable", logfile_lsn=None)
                    os.unlink(img)
        # the same copies without the dirty bit difference: only the USN differs, which is not enough
        img = os.path.join(TMP, "vmk-neg.img")
        shutil.copy(fx("vmk-split"), img)

        def clear_flag(rec, usn):
            rec[vi(rec) + struct.unpack_from("<H", rec, vi(rec) + 0x14)[0] + 10] &= 0xFE
            return usn

        mutate_record(img, "mft", 3, clear_flag)
        self.assertVerdict(run_probe(img), "corrupt", ["MOUNT_FAILED"], logfile="unreadable", logfile_lsn=None)
        os.unlink(img)

    def test_mirror_02_record4_area_is_not_compared(self):
        # An mkntfs mirror holds four records: bytes at record index 4 and above of that cluster
        # are not part of $MFTMirr, the engine does not compare them and neither does the rule
        # (the in-memory test_mftmirr covers a larger mirror). The verdict stays mirror_split.
        img = os.path.join(TMP, "m4.img")
        shutil.copy(fx("mirror-split"), img)
        g = geometry(img)
        with open(img, "r+b") as f:
            f.seek(g["mir_off"] + 4 * g["rs"] + 100)
            f.write(b"\x5a" * 16)
        self.assertVerdict(run_probe(img), "mirror_split", ["MFTMIRR_STALE"])
        os.unlink(img)

    def test_mirror_03_other_findings_are_listed(self):
        v = self.verdict("mirror-split-dirty")
        self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE", "FLAG_DIRTY"], volume_flags=["DIRTY"])
        v = self.verdict("mirror-split-hiber")
        self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE", "HIBER_SIGNATURE"], hiberfile="hibernated")

    def test_mirror_03_split_with_names(self):
        # mirror_split beside NAMES_NOT_NFC and beside a dirty flag (ADR-021, ADR-023): a split made
        # from names-nfd by the same one-record step the sweep images show (USN + 1, $MFT data and
        # initialized size one record larger), since a split volume cannot be mounted to add names.
        for src, extra in (("names-nfd", ["NAMES_NOT_NFC"]), ("names-dirty", ["FLAG_DIRTY", "NAMES_NOT_NFC"])):
            with self.subTest(source=src):
                img = os.path.join(TMP, "synth.img")
                shutil.copy(fx(src), img)
                synth_split(img)
                v = run_probe(img)
                self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE"] + extra)
                self.assertGreaterEqual(v["nonnfc_count"], 1)
                self.assertEqual(len(v["nonnfc_paths"]), min(v["nonnfc_count"], 16))
                os.unlink(img)

    def test_mirror_64k_cluster_and_record_index_4_or_above(self):
        # On a 64 KiB-cluster volume the mirror holds 64 records and the engine compares 16, so a
        # difference at index 4 or above can exist (U-PROBE-MIRROR-02): corrupt, never mirror_split.
        # Without it the same split is recognised (the rule works for n > 4 records).
        for name in ("clean-64m-64k", "clean-64m-64k-ss4096"):
            if name not in FIX:
                continue
            with self.subTest(fixture=name):
                img = os.path.join(TMP, "split64.img")
                shutil.copy(FIX[name], img)
                synth_split(img)
                self.assertVerdict(run_probe(img), "mirror_split", ["MFTMIRR_STALE"])
                for k in (4, 5, 7, 15):
                    shutil.copy(FIX[name], img)
                    synth_split(img)

                    def flip(rec, usn):
                        off = find_attr(rec, 0x10)  # $STANDARD_INFORMATION: a time stamp byte
                        rec[off + struct.unpack_from("<H", rec, off + 0x14)[0] + 2] ^= 0x01
                        return usn

                    mutate_record(img, "mir", k, flip)
                    v = run_probe(img)
                    self.assertVerdict(v, "corrupt", ["MOUNT_FAILED"], logfile="unreadable")
                os.unlink(img)
        if not any(n in FIX for n in ("clean-64m-64k", "clean-64m-64k-ss4096")):
            missing_fixture(self, "no 64k fixture")

    def test_mirror_05_sweep_images(self):
        sweep = sorted(n for n in FIX if n.startswith("sweep-"))
        self.assertTrue(sweep, "no sweep image")
        cuts = MANIFEST_BY_NAME["mirror-sweep"]
        want = sum(len(v) for v in cuts["cuts_full"].values()) + sum(len(v) for v in cuts["cuts_short"].values())
        self.assertEqual(len(sweep), want, "sweep images present: %s" % sweep)
        for name in sweep:
            with self.subTest(image=name):
                v = run_probe(FIX[name])
                self.assertVerdict(v, "mirror_split", ["MFTMIRR_STALE"], logfile="clean", hiberfile="absent")

    # ---- U-PROBE-NAMES-01..03 -------------------------------------------------------------------
    def listed(self, name):
        path = os.path.join(LISTS[name], name + ".nonnfc")
        with open(path, encoding="utf-8") as f:
            return [ln.rstrip("\n") for ln in f if ln.rstrip("\n")]

    def test_names_01_nfd(self):
        v = self.verdict("names-nfd")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=22, logfile="clean",
                           hiberfile="absent")
        self.assertEqual(len(v["nonnfc_paths"]), 16)
        self.assertEqual(len(set(v["nonnfc_paths"])), 16)
        expected = set(self.listed("names-nfd"))
        self.assertEqual(len(expected), 22)
        for p in v["nonnfc_paths"]:
            self.assertIn(p, expected)
            self.assertTrue(p.startswith("/"))

    def test_names_01_paths_include_subdirectories_when_few(self):
        v = self.verdict("names-wide")
        self.assertEqual(v["nonnfc_count"], 22)
        for p in v["nonnfc_paths"]:
            self.assertIn(p, set(self.listed("names-wide")))
        v = self.verdict("names-longpath")
        self.assertEqual(v["nonnfc_count"], 1)
        p = v["nonnfc_paths"][0]
        raw = p.encode("utf-8")
        self.assertTrue(p.startswith("/" + "0" * 100 + "/" + "1" * 100 + "/"))
        self.assertLessEqual(len(raw), 512)
        self.assertGreater(len(raw), 500)  # cut, not dropped
        raw.decode("utf-8")  # a cut on a code point boundary: still valid UTF-8
        self.assertEqual(len(self.listed("names-longpath")), 1)

    def test_names_01_deep_tree_has_no_recursion_limit(self):
        v = self.verdict("names-deep")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=1)
        p = v["nonnfc_paths"][0]
        self.assertEqual(len(p.encode()), 512)
        self.assertTrue(p.startswith("/a/a/a/a/") and set(p.split("/")[1:]) == {"a"}, p[:20])

    def test_names_01_reparse_directory_is_walked(self):
        # A junction is a directory with an index of its own; the walk follows the on-disk index,
        # never the target, so the NFD name inside is found.
        v = self.verdict("names-reparse")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=1)
        self.assertEqual(v["nonnfc_paths"], self.listed("names-reparse"))
        self.assertTrue(v["nonnfc_paths"][0].startswith("/junc/"))

    def test_names_03_undecidable_entries_fail_the_scan(self):
        # A directory with the system attribute: its entry type comes from opening the record.
        self.assertVerdict(self.verdict("names-sysdir"), "clean", [], nonnfc_count=0)
        img = os.path.join(TMP, "sysdir-broken.img")
        shutil.copy(fx("names-sysdir"), img)
        self.assertTrue(damage_directory_record(img, "sysdir"), "record of the directory not found")
        # the entry sits in the root, whose listing is what failed: hiberfile cannot be answered either
        self.assertVerdict(run_probe(img), "unknown", ["CHECK_FAILED", "HIBER_UNREADABLE"], nonnfc_count=0)
        os.unlink(img)
        # the same for the reparse directory: its record cannot be opened
        shutil.copy(fx("names-reparse"), img)
        self.assertTrue(damage_directory_record(img, "junc"), "record of the directory not found")
        self.assertVerdict(run_probe(img), "unknown", ["CHECK_FAILED", "HIBER_UNREADABLE"], nonnfc_count=0)
        os.unlink(img)

    def test_names_02_clean_and_other_fixtures(self):
        v = self.verdict("names-nfc")
        self.assertVerdict(v, "clean", [], nonnfc_count=0, nonnfc_paths=[])
        for name in sorted(FIX):
            if name in ("names-nfd", "names-wide", "names-longpath", "names-deep", "names-dirty",
                        "names-reparse", "names-cutpath", "names-twin", "names-bitmap") or \
                    name.startswith("sweep-"):
                continue
            with self.subTest(fixture=name):
                v = run_probe(FIX[name])
                self.assertEqual(v["nonnfc_count"], 0, name)
                self.assertNotIn("NAMES_NOT_NFC", v["reason_codes"], name)
                self.assertEqual(v["nonnfc_paths"], [], name)

    def test_names_04_newer_code_points_are_nfc(self):
        # T-M7-24: names-nfc plus names with U+1FAE9 (Unicode 16.0) and U+20C1 (Unicode 17.0). Every
        # name is NFC; with tables of Unicode 15.1 the probe called them not NFC (read-only volume).
        fx("names-newer")  # a missing fixture is a failure with its name
        with open(os.path.join(LISTS["names-newer"], "names-newer.all"), encoding="utf-8") as f:
            paths = set(ln.rstrip("\n") for ln in f)
        for p in ("/notes \U0001fae9.txt", "/dir \U0001fae9", "/dir \U0001fae9/inside.txt", "/riyal \u20c1.txt"):
            self.assertIn(p, paths, "the generator did not write %r" % p)
        v = self.verdict("names-newer")
        self.assertVerdict(v, "clean", [], nonnfc_count=0, nonnfc_paths=[], logfile="clean", hiberfile="absent")
        self.assertNotIn("NAMES_NOT_NFC", v["reason_codes"])

    def test_names_05_cut_path_is_a_prefix(self):
        # T-M7-41: the 512-byte cut falls inside a run of 3-byte characters (510 bytes); nothing may
        # be appended behind it, so the entry is a prefix of the real path and does not end in "/".
        v = self.verdict("names-cutpath")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=1)
        real = self.listed("names-cutpath")
        self.assertEqual(len(real), 1)
        real = real[0].encode("utf-8")
        self.assertGreater(len(real), 1000)
        self.assertEqual(len(v["nonnfc_paths"]), 1)
        raw = v["nonnfc_paths"][0].encode("utf-8")
        raw.decode("utf-8")  # valid UTF-8
        self.assertLessEqual(len(raw), 512)
        self.assertTrue(real.startswith(raw), "not a prefix of the real path: ends %r" % raw[-12:])
        self.assertFalse(raw.endswith(b"/"), raw[-12:])
        self.assertEqual(len(raw), 510, raw[-12:])  # "/" + 253 + "/" + 85 characters of 3 bytes

    def test_names_06_supplementary_with_combining_mark(self):
        # T-M7-58 (#72): /data/<U+10044 U+0323>.txt is NFC by Unicode. CFStringNormalize composes it into
        # U+1E0C, the name of the other file in the directory, but patch 0017 of NTFS-3G normalises names
        # with a supplementary code point with the probe's own tables, so the worker reaches each file by
        # its name (I-NAME-10). Regression test: the probe calls this volume clean.
        supp = "/data/\U00010044\u0323.txt"
        fx("names-supplementary")
        with open(os.path.join(LISTS["names-supplementary"], "names-supplementary.all"), encoding="utf-8") as f:
            paths = set(ln.rstrip("\n") for ln in f)
        for p in (supp, "/data/\u1e0c.txt"):
            self.assertIn(p, paths, "the generator did not write %r" % p)
        self.assertEqual(self.listed("names-supplementary"), [])
        v = self.verdict("names-supplementary")
        self.assertVerdict(v, "clean", [], nonnfc_count=0, nonnfc_paths=[], logfile="clean", hiberfile="absent")

    # ---- U-PROBE-NAMES-07: "directory" is decided by the record, not by the key (T-M7-61, #97) ----------
    # Each case hides the top directory of names-longpath (or the directory of names-twin) from a walk
    # that trusts the type ntfs_readdir() takes from the parent's index key. The code before T-M7-61
    # queued an entry only if that type was DT_DIR (it re-checked the record for DT_UNKNOWN, DT_LNK and
    # DT_REPARSE only) and skipped every DOS name, so on each image below it listed no directory
    # below the root, found no NFD name and answered `clean` (the worker mounts read/write), where
    # these tests want `names_not_nfc` with the paths of the unchanged fixture.
    TOP = "0" * 100  # the top directory of names-longpath, an entry of the root's $I30

    def hidden_dir_case(self, fixture, tag, edit):
        """Copy `fixture`, apply edit(img), probe it: names_not_nfc with the fixture's own paths."""
        want = self.verdict(fixture)
        self.assertVerdict(want, "names_not_nfc", ["NAMES_NOT_NFC"])
        img = os.path.join(TMP, "%s-%s.img" % (fixture, tag))
        shutil.copy(fx(fixture), img)
        try:
            edit(img)
            v = run_probe(img)
            self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=want["nonnfc_count"],
                               nonnfc_paths=want["nonnfc_paths"], logfile="clean", hiberfile="absent")
        finally:
            os.unlink(img)

    def clear_i30(self, img, name):
        changed = set_key_attributes(img, name, clear_bits=FILE_ATTR_I30_INDEX_PRESENT)
        self.assertEqual(len(changed), 1, "key of %r: %r" % (name[:8], changed))
        self.assertTrue(changed[0][0] & FILE_ATTR_I30_INDEX_PRESENT, "the key had no I30 bit")

    def system_key(self, img, name):
        """The key with the system attribute and without the I30 bit: ntfs_readdir() then asks
        ntfs_interix_types(), which answers from the record's unnamed $DATA."""
        changed = set_key_attributes(img, name, set_bits=FILE_ATTR_SYSTEM, clear_bits=FILE_ATTR_I30_INDEX_PRESENT)
        self.assertEqual(len(changed), 1, "key of %r: %r" % (name[:8], changed))

    def test_names_07a_key_without_i30_bit(self):
        # The key of the top directory without FILE_ATTR_I30_INDEX_PRESENT: ntfs_readdir() says DT_REG.
        self.hidden_dir_case("names-longpath", "noi30", lambda img: self.clear_i30(img, self.TOP))

    def test_names_07b_system_key_fifo(self):
        # A system key without the I30 bit and an empty unnamed $DATA in the directory's record; the
        # record's $STANDARD_INFORMATION has no HIDDEN bit (the generator sets none): DT_FIFO.
        def edit(img):
            self.system_key(img, self.TOP)
            self.assertTrue(add_unnamed_data(img, self.TOP, b""), "record of the directory not found")
        self.hidden_dir_case("names-longpath", "fifo", edit)

    def test_names_07c_dos_only_directory(self):
        # The only name of the top directory made a DOS name (its attribute and the root's key). The
        # worker does not list it, but a path that names it opens it (the lookup has no namespace
        # filter), so its NFD name is reachable. The path is reported under the DOS name.
        def edit(img):
            self.assertEqual(set_name_type(img, self.TOP, "dos"), 2)
        self.hidden_dir_case("names-longpath", "dosonly", edit)

    def test_names_07d_system_key_interix_device(self):
        # A system key without the I30 bit and an Interix magic at the start of the directory's
        # unnamed $DATA (magic, major, minor): DT_BLK, and DT_CHR for the second magic.
        for tag, magic in (("blk", b"IntxBLK\x00"), ("chr", b"IntxCHR\x00")):
            with self.subTest(magic=tag):
                def edit(img, magic=magic):
                    self.system_key(img, self.TOP)
                    self.assertTrue(add_unnamed_data(img, self.TOP, magic + struct.pack("<QQ", 8, 1)),
                                    "record of the directory not found")
                self.hidden_dir_case("names-longpath", tag, edit)

    def test_names_07e_nfd_and_nfc_twin_in_a_hidden_directory(self):
        # names-twin: /twin/cafe\u0301.txt beside its NFC twin /twin/caf\u00e9.txt, the case where an
        # unlink of the listed NFD name deletes the other file (ADR-023). Hidden by each form above.
        want = self.listed("names-twin")
        self.assertEqual(want, ["/twin/" + unicodedata.normalize("NFD", "caf\u00e9.txt")])
        with open(os.path.join(LISTS["names-twin"], "names-twin.all"), encoding="utf-8") as f:
            self.assertIn("/twin/caf\u00e9.txt", set(ln.rstrip("\n") for ln in f))
        v = self.verdict("names-twin")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=1, nonnfc_paths=want)

        def fifo(img):
            self.system_key(img, "twin")
            self.assertTrue(add_unnamed_data(img, "twin", b""), "record of the directory not found")

        def dos(img):
            self.assertEqual(set_name_type(img, "twin", "dos"), 2)

        for tag, edit in (("noi30", lambda img: self.clear_i30(img, "twin")), ("fifo", fifo), ("dosonly", dos)):
            with self.subTest(form=tag):
                self.hidden_dir_case("names-twin", tag, edit)

    def test_names_07f_mft_read_error_fails_the_scan(self):
        # The $MFT pass of T-M7-61 reads every record of $MFT, used or free. A read error on a free
        # record, one the walk never opens (probe_test --read-error-at, a seam in devio.c), must end
        # the scan as `unknown`, never `clean`; the root is listed for check 5 before the pass, so
        # hiberfile is answered (at 9a9e27a it was `unreadable` with HIBER_UNREADABLE). Before T-M7-61
        # there was no pass and the verdict was the fixture's own. A hibernated volume needs no pass
        # (T-M7-81): the error is never met, and CHECK_FAILED is not reported beside the finding.
        for name, hiber in (("names-nfd", "absent"), ("names-nfc", "absent"), ("hiber-lower", "hibernated")):
            with self.subTest(fixture=name):
                plain = {"names-nfd": "caf\u00e9-nfc.txt", "names-nfc": "plain.txt"}.get(name)
                off = mft_free_record_offset(fx(name), file_name=plain)
                self.assertIsNotNone(off, "no free record of $MFT below its initialized size")
                v = run_probe(fx(name), tool=ARGS.probe_test, extra=["--read-error-at", str(off + 100)])
                want = ["HIBER_SIGNATURE"] if hiber == "hibernated" else ["CHECK_FAILED"]
                self.assertEqual(v["state"], "hibernated" if hiber == "hibernated" else "unknown", v)
                self.assertEqual(sorted(v["reason_codes"]), sorted(want), v)
                self.assertEqual(v["hiberfile"], hiber, v)
                self.assertEqual(v["nonnfc_count"], 0, v)
                self.assertEqual(v["nonnfc_paths"], [], v)
        # the seam itself: the same run without it keeps the fixture's verdict
        v = run_probe(fx("names-nfc"), tool=ARGS.probe_test, extra=["--read-error-at", str(1 << 50)])
        self.assertVerdict(v, "clean", [], nonnfc_count=0)
        for bad in ("-1", "x", "01"):
            with self.subTest(value=bad):
                r = subprocess.run([ARGS.probe_test, "--fd", "3", "--read-error-at", bad], capture_output=True,
                                   stdin=subprocess.DEVNULL)
                self.assertEqual(r.returncode, 2, r.stderr)

    def test_names_07g_directory_in_an_unlisted_index_block(self):
        # R1 of the re-verification of M7-F01: ntfs_readdir() lists an index allocation block only if
        # its bit in the index $BITMAP is set, but ntfs_inode_lookup_by_name() follows the sub-node VCN
        # and never reads the bitmap. names-bitmap: /big/a-dir holds the only NFD name and sits in the
        # leftmost leaf block of /big; with that block's bit cleared no listing shows a-dir, but
        # /big/a-dir/<name> still opens in the worker. After the walk, the probe finds the directory
        # record of a-dir in its $MFT map and not in the walk: unknown with CHECK_FAILED. Before this
        # check the walk never reached a-dir, found no NFD name and answered `clean` (rw).
        want = self.listed("names-bitmap")
        self.assertEqual(want, ["/big/a-dir/" + unicodedata.normalize("NFD", "caf\u00e9.txt")])
        v = self.verdict("names-bitmap")
        self.assertVerdict(v, "names_not_nfc", ["NAMES_NOT_NFC"], nonnfc_count=1, nonnfc_paths=want)
        img = os.path.join(TMP, "names-bitmap-hidden.img")
        shutil.copy(fx("names-bitmap"), img)
        try:
            self.assertIsNotNone(hide_index_block(img, "big", "a-dir"),
                                 "a-dir is not in a leaf index block of /big with its bit set")
            v = run_probe(img)
            self.assertVerdict(v, "unknown", ["CHECK_FAILED"], nonnfc_count=0, nonnfc_paths=[], logfile="clean",
                               hiberfile="absent")
        finally:
            os.unlink(img)

    def early_stop_cases(self):
        """(tag, image, state, codes): one volume for each finding of checks 2 to 6 that both repairs
        refuse. The edited ones are copies of names-nfd, so the walk would find names."""
        for name, state, code in (("hiber-lower", "hibernated", "HIBER_SIGNATURE"),
                                  ("hiber-wake", "hibernated", "HIBER_WAKE"),
                                  ("hiber-short", "hibernated", "HIBER_SHORT"),
                                  ("unclean-log", "unclean_log", "LOG_UNCLEAN"),
                                  ("log-v2", "fast_startup", "LOG_V2"),
                                  ("truncated-60", "corrupt", "MOUNT_FAILED")):
            yield name, fx(name), state, [code]
        yield "mirror-split-hiber", fx("mirror-split-hiber"), "mirror_split", ["MFTMIRR_STALE", "HIBER_SIGNATURE"]
        img = os.path.join(TMP, "early-stop.img")
        for tag, state, codes, edit in (
                ("version", "unknown", ["VERSION_UNKNOWN"], lambda i: set_volume_version(i, 4, 0)),
                ("chkdsk", "dirty_flag", ["FLAG_CHKDSK_UNDERWAY"], lambda i: set_volume_flags(i, 0x4000)),
                ("pending", "dirty_flag", ["FLAG_PENDING_WORK"], lambda i: set_volume_flags(i, 0x0002)),
                ("unknown-bit", "dirty_flag", ["FLAG_UNKNOWN_BITS"], lambda i: set_volume_flags(i, 0x0100)),
                ("dirty+chkdsk", "dirty_flag", ["FLAG_DIRTY", "FLAG_CHKDSK_UNDERWAY"],
                 lambda i: set_volume_flags(i, 0x4001))):
            shutil.copy(fx("names-nfd"), img)
            edit(img)
            yield tag, img, state, codes
            os.unlink(img)

    def test_names_08a_walk_left_out(self):
        # T-M7-81: a finding that both repairs refuse in any case ends the scan after check 5. No other
        # directory is listed, and the $MFT pass does not run: a read error in a free record, which
        # only that pass reads, changes nothing. Before, the walk ran to its end (or to its 15 s).
        for tag, img, state, codes in self.early_stop_cases():
            with self.subTest(case=tag):
                self.assertVerdict(run_probe(img), state, codes, nonnfc_count=0, nonnfc_paths=[])
                dirs, names, _, end = self.name_scan(img)
                self.assertEqual((dirs, names, end), (0, 0, "left out"))
                if tag == "truncated-60" or tag.startswith("mirror-"):
                    continue  # the helper reads whole, unsplit volumes only
                # records 16 to 23 are free on every volume (mkntfs), so there is always one
                off = mft_free_record_offset(img, first=16)
                self.assertIsNotNone(off, "no free record of $MFT below its initialized size")
                err = ["--read-error-at", str(off + 100)]
                self.assertVerdict(run_probe(img, tool=ARGS.probe_test, extra=err), state, codes)
                self.assertEqual(self.name_scan(img, extra=err)[3], "left out")
        # the other side: no finding, or only findings that a repair accepts, and the walk runs
        for name in ("names-nfc", "names-nfd", "names-dirty", "dirty-flag", "mirror-split", "mirror-split-dirty",
                     "hiber-inactive", "hiber-subdir", "log-init", "chkdsk-flag"):
            with self.subTest(walked=name):
                dirs, names, _, end = self.name_scan(fx(name))
                self.assertEqual(end, "complete")
                self.assertGreater(dirs, 0)

    def test_names_08b_a_repairable_volume_is_walked(self):
        # The walk is the only check that finds a damaged directory below the root, and `repair` must not
        # accept a volume with one. A dirty flag or a stale mirror alone therefore never ends the scan:
        # with a torn directory record, CHECK_FAILED stays beside it, and both repairs refuse.
        img = os.path.join(TMP, "dirty-damaged.img")
        for split in (False, True):
            with self.subTest(split=split):
                shutil.copy(fx("names-nfd"), img)
                set_volume_flags(img, 0x0001)
                self.assertTrue(damage_directory_record(img, "sub"), "record of the directory not found")
                if split:
                    synth_split(img)
                v = run_probe(img)
                self.assertVerdict(v, "mirror_split" if split else "dirty_flag",
                                   ["FLAG_DIRTY", "CHECK_FAILED"] + (["MFTMIRR_STALE"] if split else []),
                                   hiberfile="absent", nonnfc_count=0, nonnfc_paths=[])
                self.assertEqual(self.name_scan(img)[3], "not complete")
                self.assertEqual(self.gates(v), ("refuse" if split else "ro",) + self.REFUSED)
                os.unlink(img)

    def gates(self, v):
        """What the daemon's parser and policy say about the text of this verdict: (mount decision,
        `repair --clear-dirty`, `repair --sync-mirror`)."""
        g = subprocess.run([ARGS.gate_tool], input=v.raw, capture_output=True, check=True).stdout.decode()
        m = re.fullmatch(r"parse=ok decision=(\w+) clear_dirty=(\w+) sync_mirror=(\w+)\n", g)
        self.assertIsNotNone(m, g)
        return m.groups()

    def slow_scan(self, img, budget_ms, delay_ms, extra=()):
        """One run with a seek time and a time budget: (verdict, directories listed, how the scan ended,
        milliseconds of the scan)."""
        slow = ["--scan-budget-ms", str(budget_ms), "--read-delay-us", str(delay_ms * 1000)] + list(extra)
        r = run_raw(img, tool=ARGS.probe_test, extra=["--debug"] + slow, stderr_ok=True)
        self.assertEqual(r.returncode, 0, r.stderr[:200])
        m = re.search(r"name scan: (\d+) directories, (\d+) names, .*, (complete|not complete|left out), (\d+) ms\n",
                      r.stderr.decode())
        self.assertIsNotNone(m, r.stderr[:400])
        self.names_seen = int(m.group(2))
        v = Verdict(json.loads(r.stdout))
        v.raw = r.stdout
        return v, int(m.group(1)), m.group(3), int(m.group(4))

    def budgets_around_the_end(self, img, delay_ms, late, extra=()):
        """Time budgets in steps of half a seek, from above the time that the scan of this volume needs
        down past its end. The last read takes a whole seek, so at least one of them is over during that
        read. late() is the caller's number of runs that ended before that read: a few budgets after the
        first of them the round is over, however much too long a busy machine made the measured time.
        Five rounds, each with a new measurement and from further above it, because the runs can also be
        slower than the measured one; the caller stops when it has seen all it needs."""
        for n in range(1, 6):
            before, more = late(), 8
            ms = self.slow_scan(img, 60000, delay_ms, extra)[3]
            for budget in range(ms + n * 4 * delay_ms, 0, -(delay_ms // 2)):
                yield budget
                more -= late() > before
                if more == 0:
                    break

    REFUSED = ("probe_not_dirty_flag", "probe_not_mirror_split")

    @waits
    def test_names_08c_time_runs_out_after_the_root(self):
        # A slow volume: the root is listed for check 5, then the time runs out in the $MFT pass or in the
        # walk (names-deep: more than 10 reads of 100 ms against 700 ms). hiberfile keeps its answer, and
        # NAMES_TIMED_OUT says that nothing else ended the scan: the volume is still read-only (or
        # refused), but the repair of the damage that it does show is allowed, and only that one
        # (ADR-023, decision of the owner of 2026-12-22). Before, the code was CHECK_FAILED, and a large
        # or slow volume could not be repaired here at all.
        slow = ["--scan-budget-ms", "700", "--read-delay-us", "100000"]
        img = os.path.join(TMP, "slow-deep.img")
        for tag, dirty, split, state, codes, want in (
                ("clean", False, False, "unknown", [], ("ro",) + self.REFUSED),
                ("dirty", True, False, "dirty_flag", ["FLAG_DIRTY"], ("ro", "allowed", self.REFUSED[1])),
                ("split", False, True, "mirror_split", ["MFTMIRR_STALE"], ("refuse", self.REFUSED[0], "allowed")),
                ("split+dirty", True, True, "mirror_split", ["MFTMIRR_STALE", "FLAG_DIRTY"],
                 ("refuse", self.REFUSED[0], "allowed"))):
            with self.subTest(volume=tag):
                shutil.copy(fx("names-deep"), img)
                if dirty:
                    set_volume_flags(img, 0x0001)
                if split:
                    synth_split(img)
                v = run_probe(img, tool=ARGS.probe_test, extra=slow)
                self.assertVerdict(v, state, codes + ["NAMES_TIMED_OUT"], hiberfile="absent", logfile="clean",
                                   nonnfc_count=0, nonnfc_paths=[])
                self.assertEqual(self.gates(v), want)
                # the same volume with enough time: the walk finds the NFD names, and the same repair
                # is allowed
                v = run_probe(img)
                self.assertVerdict(v, "names_not_nfc" if tag == "clean" else state, codes + ["NAMES_NOT_NFC"])
                self.assertEqual(self.gates(v), want)
                os.unlink(img)
        # not only in the $MFT pass: with more time the walk is under way when it ends
        for budget in range(800, 3000, 100):
            v, dirs, end, _ = self.slow_scan(fx("names-deep"), budget, 100)
            if dirs > 0 or end == "complete":
                break
        self.assertEqual((v["reason_codes"], end), (["NAMES_TIMED_OUT"], "not complete"))
        self.assertGreater(dirs, 0)

    @waits
    def test_names_08d_time_runs_out_and_a_read_fails(self):
        # The new code is given only when the time limit was the whole cause. This volume is dirty and has a
        # record of $MFT that cannot be read (a free one, which only the $MFT pass reads); one of the runs
        # meets the fault in the very read that also uses up the time.
        delay = 25
        img = os.path.join(TMP, "slow-bad.img")
        shutil.copy(fx("names-nfd"), img)
        set_volume_flags(img, 0x0001)
        off = mft_free_record_offset(img, first=16)
        self.assertIsNotNone(off, "no free record of $MFT below its initialized size")
        extra = ["--read-error-at", str(off + 100)]
        late = met = both = 0
        for budget in self.budgets_around_the_end(img, delay, lambda: late, extra):
            v, _, end, ms = self.slow_scan(img, budget, delay, extra)
            self.assertEqual(end, "not complete")
            if v["reason_codes"] == ["FLAG_DIRTY", "NAMES_TIMED_OUT"]:
                late += 1  # the fault was not reached
                continue
            self.assertEqual(self.gates(v), ("ro",) + self.REFUSED)
            if "HIBER_UNREADABLE" in v["reason_codes"]:  # not even the root was listed
                self.assertIn("CHECK_FAILED", v["reason_codes"])
                continue
            self.assertEqual(v["reason_codes"], ["FLAG_DIRTY", "CHECK_FAILED"])
            met += 1
            both += ms >= budget
            if late and both and met > both:
                break
        self.assertGreater(late, 0)
        self.assertGreater(both, 0, "no run in which the time ran out at the fault")
        self.assertGreater(met, both)
        os.unlink(img)

    @waits
    def test_names_08e_time_runs_out_at_an_unlisted_directory(self):
        # The volume of 07g, dirty: every directory of the tree is listed, and the check for directories
        # that no listing shows has one in its hand when the time runs out. That is a finding that nobody
        # has looked into, not "nothing bad was found": CHECK_FAILED, and no repair.
        delay = 25
        img = os.path.join(TMP, "slow-bitmap.img")
        shutil.copy(fx("names-bitmap"), img)
        self.assertIsNotNone(hide_index_block(img, "big", "a-dir"),
                             "a-dir is not in a leaf index block of /big with its bit set")
        set_volume_flags(img, 0x0001)
        walked = self.name_scan(img)[0]
        seen = late = 0
        for budget in self.budgets_around_the_end(img, delay, lambda: late):
            v, dirs, end, ms = self.slow_scan(img, budget, delay)
            self.assertEqual(end, "not complete")
            if dirs == walked:
                self.assertEqual(v["reason_codes"], ["FLAG_DIRTY", "CHECK_FAILED"])
                self.assertEqual(self.gates(v), ("ro",) + self.REFUSED)
                seen += ms >= budget
            else:
                late += "NAMES_TIMED_OUT" in v["reason_codes"]
            if late and seen:
                break
        self.assertGreater(late, 0)
        self.assertGreater(seen, 0, "no run in which the time ran out after the last directory")
        os.unlink(img)

    def repairable(self, src, img, split):
        """A copy of the fixture `src` that shows one damage that a repair accepts: (codes, gates)."""
        shutil.copy(fx(src), img)
        if split:
            synth_split(img)
            return ["MFTMIRR_STALE"], ("refuse", self.REFUSED[0], "allowed")
        set_volume_flags(img, 0x0001)
        return ["FLAG_DIRTY"], ("ro", "allowed", self.REFUSED[1])

    def assertCodes(self, v, codes, msg=None):
        self.assertEqual(sorted(v["reason_codes"]), sorted(codes), msg)

    @waits
    def test_names_08f_damaged_entry_of_the_root_before_the_time_runs_out(self):
        # An entry of the root with the system attribute whose record cannot be opened: the listing for
        # check 5 has met it, and the walk would fail at it. Wherever the time ends after that, the codes
        # are those of the complete walk, and no repair is allowed.
        delay = 25
        img = os.path.join(TMP, "slow-root.img")
        for split in (False, True):
            codes, allowed = self.repairable("names-sysdir", img, split)
            end_ms = self.slow_scan(img, 60000, delay)[3]
            late = [b for b in range(delay, end_ms + delay, delay)
                    if "NAMES_TIMED_OUT" in self.slow_scan(img, b, delay)[0]["reason_codes"]]
            self.assertGreater(len(late), 0, "no budget that ends after the root")
            late = sorted({late[0], late[len(late) // 2], late[-1]})
            for tag in ("torn-record", "read-error", "free-record"):
                with self.subTest(split=split, fault=tag):
                    self.repairable("names-sysdir", img, split)
                    extra = []
                    if tag == "torn-record":
                        self.assertTrue(damage_directory_record(img, "sysdir"), "record not found")
                    elif tag == "read-error":
                        off = directory_record_offset(img, "sysdir")
                        self.assertIsNotNone(off, "record not found")
                        extra = ["--read-error-at", str(off + 100)]
                    else:
                        self.assertEqual(clear_record_flags(img, "sysdir", 1), 1)
                    for budget in late + [60000]:
                        v, _, end, _ = self.slow_scan(img, budget, delay, extra)
                        self.assertEqual(end, "not complete")
                        self.assertCodes(v, codes + ["HIBER_UNREADABLE", "CHECK_FAILED"], budget)
                        self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
            os.unlink(img)

    def test_names_08f_hibernation_comes_before_a_damaged_entry(self):
        # The root holds an entry whose record cannot be opened and a hiberfil.sys (here too short for one:
        # HIBER_SHORT). The answer of check 5 stays, alone, wherever the damaged entry is in the listing.
        img = os.path.join(TMP, "hiber-root.img")
        for bad, hib in ((0, 1), (1, 0)):
            with self.subTest(damaged=bad):
                self.repairable("names-nfc", img, False)
                name = "nfc-%02d-\u00fc.txt"
                self.assertTrue(set_key_attributes(img, name % hib, rename="hiberfil.sys"))
                self.assertCodes(run_probe(img), ["FLAG_DIRTY", "HIBER_SHORT"])
                self.assertTrue(set_key_attributes(img, name % bad, set_bits=FILE_ATTR_SYSTEM))
                self.assertEqual(clear_record_flags(img, name % bad, 1), 1)
                v = run_probe(img)
                self.assertCodes(v, ["FLAG_DIRTY", "HIBER_SHORT"])
                self.assertEqual(self.gates(v), ("ro",) + self.REFUSED)
        os.unlink(img)

    @waits
    def test_names_08g_damage_in_the_block_that_the_clock_ends(self):
        self.damage_in_the_block_that_the_clock_ends(split=False)

    @waits
    def test_names_08g_damage_in_the_block_that_the_clock_ends_split(self):
        self.damage_in_the_block_that_the_clock_ends(split=True)

    def damage_in_the_block_that_the_clock_ends(self, split):
        # The time runs out while an index block of /big is read. The clock is looked at between blocks
        # only, so that block is judged to its last entry. A run that says NAMES_TIMED_OUT has therefore not
        # started the block with the fault. The faults: the last entry of the block is a file with the
        # system attribute whose record is free, so that nobody can say what it is; its name is longer than
        # the entry; its length is zero. The other two: a directory in the first block whose record is
        # free, noted under a DOS name or queued under its own.
        # Before, the clock was read at every 256th entry, in the middle of a block, and what came after
        # it (at first also that entry) was dropped without a check.
        delay = 50
        img = os.path.join(TMP, "slow-entry.img")
        shutil.copy(fx("names-bitmap"), img)
        blocks = index_blocks(img, "big")
        self.assertGreater(len(blocks), 20)

        def long_name(k):
            off, names = blocks[k]
            edit_protected(img, off, 4096, lambda b: b.__setitem__(names[-1][0] + 16 + 0x40, 255))

        # The names that the walk has seen when it comes to a block, and the block with the 256th entry (the
        # entries of the root were counted twice).
        self.assertEqual(clear_record_flags(img, "$Extend", 2), 1)
        self.slow_scan(img, 60000, 0)
        root = self.names_seen
        shutil.copy(fx("names-bitmap"), img)
        long_name(0)
        self.slow_scan(img, 60000, 0)
        start = [self.names_seen - len(blocks[0][1]) + 1]
        for _, names in blocks:
            self.assertFalse([n for n in names if n[1] == 2], "a DOS name in /big")
            start.append(start[-1] + len(names))
        at = next(k for k in range(1, len(blocks)) if start[k + 1] > 256 - root)
        self.assertGreater(256 - root, start[at], "the 256th entry is the last of its block")
        shutil.copy(fx("names-bitmap"), img)
        long_name(at)
        self.slow_scan(img, 60000, 0)
        self.assertEqual(self.names_seen, start[at + 1] - 1, "the blocks are listed in another order")

        def volume(split):
            # The last file before the block gets the system attribute. Its record is opened then, so the
            # read of the block is not the next one on the disk: it takes a seek, in which the time ends.
            res = self.repairable("names-bitmap", img, split)
            self.assertTrue(set_key_attributes(img, blocks[at - 1][1][-1][2], set_bits=FILE_ATTR_SYSTEM))
            return res

        stops = set()
        codes, allowed = volume(split)
        end_ms = self.slow_scan(img, 60000, delay)[3]
        late = []
        for _ in range(5):  # more than once: a busy machine can miss the 50 ms of a block
            for budget in range(end_ms + 2 * delay, 0, -delay // 2):
                v, _, end, _ = self.slow_scan(img, budget, delay)
                if end == "complete" or self.names_seen > start[-1]:
                    continue
                if self.names_seen < start[0]:  # /big was not started
                    break
                self.assertCodes(v, codes + ["NAMES_TIMED_OUT"])
                stops.add(self.names_seen)
                if start[at] < self.names_seen <= start[at + 1]:
                    late.append(budget)
            if late and {start[0], start[at + 1]} <= stops:
                break
        late = sorted(set(late), reverse=True)
        self.assertGreater(len(late), 0, "no budget that ends in the block")
        for tag in ("entry", "long-name", "zero-length", "dos-directory", "directory"):
            with self.subTest(split=split, fault=tag):
                volume(split)
                off, names = blocks[at]
                fault = start[0] if tag.endswith("directory") else start[at]
                if tag == "entry":
                    self.assertTrue(set_key_attributes(img, names[-1][2], set_bits=FILE_ATTR_SYSTEM))
                    self.assertEqual(clear_record_flags(img, names[-1][2], 1), 1)
                elif tag == "long-name":
                    long_name(at)
                elif tag == "zero-length":
                    edit_protected(img, off, 4096, lambda b: struct.pack_into("<H", b, names[-1][0] + 8, 0))
                else:
                    if tag == "dos-directory":
                        self.assertTrue(set_name_type(img, "a-dir", "dos"))
                    self.assertEqual(clear_record_flags(img, "a-dir", 1), 1)
                self.assertCodes(self.slow_scan(img, 60000, 0)[0], codes + ["CHECK_FAILED"])
                met = 0
                # The budgets of the sound volume. This one can end some milliseconds before them, or a
                # busy machine moves the end: then look around them until the time ends in the block.
                around = range(late[0] + delay, late[-1] - 2 * delay, -delay // 4)
                for n, budget in enumerate(late + late + 3 * list(around)):
                    if met and n >= 2 * len(late):
                        break
                    v, _, end, ms = self.slow_scan(img, budget, delay)
                    self.assertEqual(end, "not complete")
                    if self.names_seen <= fault and "NAMES_TIMED_OUT" in v["reason_codes"]:
                        continue  # a busy machine: the time was over before that block
                    self.assertCodes(v, codes + ["CHECK_FAILED"], (budget, self.names_seen))
                    self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
                    met += ms >= budget
                self.assertGreater(met, 0, "no run in which the time was over in the block")
        self.assertEqual(stops - set(start), set(), "the clock was looked at inside a block")
        # after the index root of /big, before its first block, and after the block with the 256th entry
        self.assertEqual({start[0], start[at + 1]} - stops, set(), "the clock was not looked at there")
        os.unlink(img)

    @waits
    def test_names_08h_known_directory_that_is_damaged(self):
        # /sub is known from the listing of the root, and the $MFT pass has read its record: it is torn,
        # free, or not a directory. The walk has not come to it when the time ends. That is known damage,
        # not a part that was not read: only a run that ends before the pass has read the record may say
        # NAMES_TIMED_OUT.
        delay = 50
        img = os.path.join(TMP, "slow-known.img")
        for tag in ("torn", "free", "file"):
            with self.subTest(fault=tag):
                codes, allowed = self.repairable("names-nfd", img, False)
                if tag == "torn":
                    self.assertTrue(damage_directory_record(img, "sub"), "record not found")
                else:
                    self.assertEqual(clear_record_flags(img, "sub", 1 if tag == "free" else 2), 1)
                v, dirs, _, end_ms = self.slow_scan(img, 60000, delay)
                self.assertCodes(v, codes + ["CHECK_FAILED"])
                self.assertGreater(dirs, 1)
                seen = {}
                for budget in 2 * list(range(delay // 2, end_ms + delay, delay // 2)):
                    v, dirs, end, ms = self.slow_scan(img, budget, delay)
                    self.assertEqual(end, "not complete")
                    if "NAMES_TIMED_OUT" in v["reason_codes"]:
                        self.assertCodes(v, codes + ["NAMES_TIMED_OUT"])
                        self.assertEqual(dirs, 0, budget)
                        seen["unread"] = True
                        continue
                    self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
                    if "HIBER_UNREADABLE" in v["reason_codes"]:  # not even the root was listed
                        continue
                    self.assertCodes(v, codes + ["CHECK_FAILED"])
                    if ms >= budget:
                        seen["root" if dirs == 0 else "walk"] = True
                    if len(seen) == 3:
                        break
                # the time ended: before the record was read, before the root was walked, during the walk
                self.assertEqual(sorted(seen), ["root", "unread", "walk"])
                os.unlink(img)

    def late_budgets(self, img, codes, delay, before):
        """Up to three time budgets that end in the walk, after the $MFT pass, when it has listed at most
        `before` directories. The volume has no damage but the one that `codes` says."""
        end_ms = self.slow_scan(img, 60000, delay)[3]
        late = []
        for budget in 3 * list(range(delay, end_ms + delay, delay)):
            v, dirs, end, _ = self.slow_scan(img, budget, delay)
            if end == "not complete" and 0 < dirs <= before:
                self.assertCodes(v, codes + ["NAMES_TIMED_OUT"])
                late.append(budget)
            elif late:
                break
        self.assertGreater(len(late), 0, "no budget that ends there")
        return sorted({late[0], late[len(late) // 2], late[-1]})

    def late_or_any(self, late, img, delay, met):
        """The budgets `late`, twice. When a busy machine made them end elsewhere (met() is still 0), then
        every budget up to the end of the scan of `img`, in up to three rounds with a new measurement."""
        yield from late + late
        for _ in range(3):
            if met():
                return
            yield from range(delay, self.slow_scan(img, 60000, delay)[3] + delay, delay)

    # Damage in the structure of a directory record. The fix-ups are right, so the record can be read.
    # name: (part of the record, function on (record, offset of that attribute, offset of its value))
    RECORD_FAULTS = {
        "allocated-size": (None, lambda r, a, v: struct.pack_into("<I", r, 0x1C, 2 * len(r))),
        "attribute-length": (0x30, lambda r, a, v: struct.pack_into("<I", r, a + 4, 5000)),
        "index-root-length": (0x90, lambda r, a, v: struct.pack_into("<I", r, v + 0x14, 0xFFFF)),
        "index-block-size": (0x90, lambda r, a, v: struct.pack_into("<I", r, v + 8, 3000)),
        "no-$I30-root": (0x90, lambda r, a, v: struct.pack_into(
            "<H", r, a + struct.unpack_from("<H", r, a + 0x0A)[0] + 6, ord("1"))),
        "root-entry-zero": (0x90, lambda r, a, v: struct.pack_into("<H", r, v + 0x20 + 8, 0)),
        "root-entry-name": (0x90, lambda r, a, v: r.__setitem__(v + 0x20 + 0x10 + 0x40, 255)),
        "run-list": (0xA0, lambda r, a, v: r.__setitem__(a + struct.unpack_from("<H", r, a + 0x20)[0], 0xF0)),
        "bitmap-empty": (0xB0, lambda r, a, v: struct.pack_into("<I", r, a + 0x10, 0)),
    }

    def damage_record(self, img, name, fault):
        """Put the fault into the record of the directory `name` that has the part: the base record, or an
        extension record."""
        type_, fn = self.RECORD_FAULTS[fault]
        done = []

        def edit(rec):
            a = 0 if type_ is None else find_attr(rec, type_, unnamed=False)
            if a is not None and not done:
                fn(rec, a, a + struct.unpack_from("<H", rec, a + 0x14)[0])
                done.append(True)

        for off in directory_records(img, name):
            edit_protected(img, off, 1024, edit)
        self.assertTrue(done, "%s has no attribute 0x%x" % (name, type_ or 0))

    @waits
    def test_names_08i_damaged_record_of_an_unlisted_directory(self):
        # The $MFT pass has read the record of a directory, and the walk has not come to it when the time
        # ends. The pass makes the checks that the walk makes before it reads an index block, so the codes
        # are those of the complete walk. /wide has everything in its record. /big has its index root in an
        # extension record, as large directories have.
        # Before, only the magic and the fix-ups were judged: NAMES_TIMED_OUT, and a repair was allowed.
        delay = 25
        img = os.path.join(TMP, "slow-record.img")
        for src, name, faults in (("names-wide", "wide", tuple(self.RECORD_FAULTS)),
                                  ("names-bitmap", "big", ("allocated-size", "index-root-length"))):
            shutil.copy(fx(src), img)
            self.assertEqual(len(directory_records(img, name)), 2 if name == "big" else 1)
            self.damage_record(img, name, faults[0])
            before = self.slow_scan(img, 60000, 0)[1]  # the walk ends at the directory
            for split in (False, True):
                codes, allowed = self.repairable(src, img, split)
                late = self.late_budgets(img, codes, delay, before)
                for fault in faults:
                    with self.subTest(volume=src, split=split, fault=fault):
                        self.repairable(src, img, split)
                        self.damage_record(img, name, fault)
                        self.assertCodes(self.slow_scan(img, 60000, 0)[0], codes + ["CHECK_FAILED"])
                        met = 0
                        for budget in self.late_or_any(late, img, delay, lambda: met):
                            v, dirs, end, ms = self.slow_scan(img, budget, delay)
                            self.assertEqual(end, "not complete")
                            if dirs == 0:
                                continue  # a busy machine: perhaps not even the pass was made
                            self.assertCodes(v, codes + ["CHECK_FAILED"], budget)
                            self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
                            met += ms >= budget and dirs <= before
                            if met:
                                break
                        self.assertGreater(met, 0, "no run in which the time was over before the directory")
            os.unlink(img)

    @waits
    def test_names_08i_damaged_record_that_no_name_reaches(self):
        # A free record is made a directory in use, without any attribute. The library cannot open it, so no
        # path leads to it, and a complete walk says nothing of it, as before. When the time runs out, it
        # is a record that failed a check.
        delay = 25
        img = os.path.join(TMP, "slow-orphan.img")
        want = run_probe(fx("names-nfd"))
        # Not from the split: there the last free record is a new one, without the magic.
        off = mft_free_record_offset(fx("names-nfd"), first=16)
        self.assertIsNotNone(off, "no free record of $MFT below its initialized size")
        for split in (False, True):
            with self.subTest(split=split):
                codes, allowed = self.repairable("names-nfd", img, split)
                late = self.late_budgets(img, codes, delay, 2)

                def orphan(rec):
                    self.assertEqual(rec[:4], b"FILE")
                    first = struct.unpack_from("<H", rec, 0x14)[0]
                    struct.pack_into("<H", rec, 0x16, 3)
                    struct.pack_into("<I", rec, 0x18, first + 8)
                    struct.pack_into("<Q", rec, first, 0xFFFFFFFF)

                edit_protected(img, off, 1024, orphan)
                v, _, end, _ = self.slow_scan(img, 60000, 0)
                self.assertEqual(end, "complete")
                self.assertCodes(v, codes + ["NAMES_NOT_NFC"])
                self.assertEqual(v["nonnfc_paths"], want["nonnfc_paths"])
                self.assertEqual(self.gates(v), allowed)
                met = 0
                for budget in self.late_or_any(late, img, delay, lambda: met):
                    v, dirs, end, _ = self.slow_scan(img, budget, delay)
                    if dirs == 0 or end == "complete":
                        continue
                    self.assertCodes(v, codes + ["CHECK_FAILED"], budget)
                    self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
                    met += 1
                self.assertGreater(met, 0, "no run in which the time was over in the walk")
                os.unlink(img)

    @waits
    def test_names_08i_damage_behind_a_record_that_needs_a_read(self):
        # To list a directory, the library opens the record of an entry with the system attribute. The first
        # entry of /$Extend has it, and leads here to the record of /big, whose attribute list is outside the
        # record: the $MFT pass does not have it, and reads nothing for it. That is no damage, and it does
        # not hide damage in the next entries. $Extend is listed at once after the root, so the time has to
        # end in the pass; a run that ends before the pass says NAMES_TIMED_OUT in both cases.
        delay = 50
        img = os.path.join(TMP, "slow-refused.img")
        for split in (False, True):
            for damaged in (False, True):
                with self.subTest(split=split, damaged=damaged):
                    codes, allowed = self.repairable("names-bitmap", img, split)
                    with open(img, "rb") as f:
                        f.seek(directory_records(img, "big")[0])
                        big = f.read(1024)
                    ref = struct.unpack_from("<I", big, 0x2C)[0] | struct.unpack_from("<H", big, 0x10)[0] << 48

                    def edit(rec):
                        entries = index_root_entries(rec)
                        self.assertGreater(len(entries), 1)
                        self.assertTrue(struct.unpack_from("<I", rec, entries[0] + 0x48)[0] & FILE_ATTR_SYSTEM)
                        struct.pack_into("<Q", rec, entries[0], ref)
                        if damaged:
                            rec[entries[-1] + 0x50] = 255  # a name longer than the entry

                    edit_protected(img, directory_records(img, "$Extend")[0], 1024, edit)
                    self.assertCodes(self.slow_scan(img, 60000, 0)[0],
                                     codes + ["CHECK_FAILED" if damaged else "NAMES_NOT_NFC"])
                    found = timed_out = 0
                    for _ in range(3):
                        if timed_out and not damaged:
                            break
                        for budget in range(delay // 2, 20 * delay, delay // 2):
                            v, dirs, _, ms = self.slow_scan(img, budget, delay)
                            if dirs > 0 or found:
                                break  # the walk has started
                            if "HIBER_UNREADABLE" in v["reason_codes"]:
                                self.assertGreaterEqual(ms, budget)
                                continue  # a busy machine: not even the root was listed
                            if damaged and "CHECK_FAILED" in v["reason_codes"]:
                                self.assertCodes(v, codes + ["CHECK_FAILED"], budget)
                                self.assertEqual(self.gates(v), (allowed[0],) + self.REFUSED)
                                found = 1
                            else:
                                self.assertCodes(v, codes + ["NAMES_TIMED_OUT"], budget)
                                timed_out += 1
                    self.assertEqual(found, damaged, "no run in which the time was over in the pass")
                    self.assertGreater(timed_out, 0, "no run in which the time was over with nothing found")
                    os.unlink(img)

    @waits
    def test_names_08i_extension_record_that_says_directory(self):
        # The flag for a directory in the extension record of /big, as another driver may set it. The library
        # does not open such a record by its number, and that is no damage: nothing changes.
        img = os.path.join(TMP, "slow-extension.img")
        codes, allowed = self.repairable("names-bitmap", img, False)
        off = directory_records(img, "big")[1]

        def flag(rec):
            self.assertNotEqual(struct.unpack_from("<Q", rec, 0x20)[0], 0, "not an extension record")
            struct.pack_into("<H", rec, 0x16, struct.unpack_from("<H", rec, 0x16)[0] | 2)

        edit_protected(img, off, 1024, flag)
        v, _, end, _ = self.slow_scan(img, 60000, 0)
        self.assertEqual(end, "complete")
        self.assertCodes(v, codes + ["NAMES_NOT_NFC"])
        self.late_budgets(img, codes, 25, 2)  # NAMES_TIMED_OUT in each of them
        os.unlink(img)

    def test_names_02_dirty_with_nfd_name(self):
        v = self.verdict("names-dirty")
        self.assertVerdict(v, "dirty_flag", ["FLAG_DIRTY", "NAMES_NOT_NFC"], nonnfc_count=1,
                           volume_flags=["DIRTY"])
        self.assertEqual(v["nonnfc_paths"], self.listed("names-dirty"))

    def test_names_03_scan_cannot_finish(self):
        # (a) one directory unreadable, found after the root has listed its names;
        # (b) a time budget of zero. Both give unknown, never clean and never a partial name list.
        img = os.path.join(TMP, "names-broken.img")
        shutil.copy(fx("names-nfd"), img)
        self.assertTrue(damage_directory_record(img, "sub"), "record of the directory not found")
        v = run_probe(img)
        self.assertVerdict(v, "unknown", ["CHECK_FAILED"], nonnfc_count=0, nonnfc_paths=[], hiberfile="absent")
        os.unlink(img)
        for name in ("names-nfd", "names-nfc", "log-init"):
            with self.subTest(budget0=name):
                v = run_probe(fx(name), tool=ARGS.probe_test, extra=["--scan-budget-ms", "0"])
                self.assertEqual(v["state"], "unknown", v)
                self.assertEqual(sorted(v["reason_codes"]), ["CHECK_FAILED", "HIBER_UNREADABLE"])
                self.assertEqual(v["nonnfc_count"], 0)
                self.assertEqual(v["hiberfile"], "unreadable")

    def test_names_03_index_block_of_a_directory_unreadable(self):
        img = os.path.join(TMP, "wide-broken.img")
        shutil.copy(fx("names-wide"), img)
        block = damage_index_block(img, "w-007-with-a-long-name-to-fill-the-index-block.txt")
        self.assertIsNotNone(block, "index block of the wide directory not found")
        v = run_probe(img)
        # the root listed 22 names before the wide directory failed: dropped, the scan did not finish
        self.assertVerdict(v, "unknown", ["CHECK_FAILED"], nonnfc_count=0, nonnfc_paths=[], hiberfile="absent")
        os.unlink(img)

    def test_names_03_root_index_unreadable_is_a_mount_failure(self):
        # ntfs_mount itself reads the root index (it looks up $Extend): corrupt, check 2.
        img = os.path.join(TMP, "root-broken.img")
        shutil.copy(fx("names-nfd"), img)
        block = damage_index_block(img, unicodedata.normalize("NFD", "nfd-00-\u00fc.txt"))
        self.assertIsNotNone(block, "index block holding a root entry not found")
        self.assertVerdict(run_probe(img), "corrupt", ["MOUNT_FAILED"], nonnfc_count=0)
        os.unlink(img)

    def test_budget_default_is_not_zero(self):
        v = run_probe(fx("names-nfc"), tool=ARGS.probe_test, extra=["--scan-budget-ms", "60000"])
        self.assertEqual(v["state"], "clean")

    def test_read_delay_seam_keeps_the_verdict(self):
        # T-M7-39: probe_test's --read-delay-us only slows the reads (U-PROBE-BIG-02 uses it);
        # the installed probe refuses it (test_usage_errors)
        v = run_probe(fx("names-nfc"), tool=ARGS.probe_test, extra=["--read-delay-us", "100"])
        self.assertEqual(v["state"], "clean")
        for bad in ("-1", "x", "01", "1000001"):
            with self.subTest(value=bad):
                r = subprocess.run([ARGS.probe_test, "--fd", "3", "--read-delay-us", bad], capture_output=True,
                                   stdin=subprocess.DEVNULL)
                self.assertEqual(r.returncode, 2, r.stderr)

    # ---- command line, exit codes -------------------------------------------------------------------
    def test_usage_errors(self):
        for args in ([], ["--fd"], ["--fd", "x"], ["--fd", "0"], ["--fd", "1"], ["--fd", "2"], ["--fd", "007"],
                     ["--fd", "-3"], ["--fd", "3", "--bsd-name", "../x"], ["--fd", "3", "--bsd-name", "disk"],
                     ["--fd", "3", "--bsd-name", "disk1s"], ["--fd", "3", "--bsd-name", "diskxs1"],
                     ["--fd", "3", "--unknown"], ["--bsd-name", "disk2"], ["--fd", "3", "--fd", "4"],
                     ["--fd", "99999"], ["--fd", "3", "--scan-budget-ms", "0"], ["--fd", "3", "--no-alarm"],
                     ["--fd", "3", "--read-delay-us", "10000"], ["--fd", "3", "--read-error-at", "0"]):
            with self.subTest(args=args):
                r = subprocess.run([ARGS.probe] + args, capture_output=True, stdin=subprocess.DEVNULL,
                                   pass_fds=())
                self.assertEqual(r.returncode, 2, r.stderr)
                self.assertEqual(r.stdout, b"")

    def test_version_output_names_the_unicode_tables(self):
        r = subprocess.run([ARGS.probe, "--version"], capture_output=True)
        self.assertEqual(r.returncode, 0)
        self.assertRegex(r.stdout.decode(), r"^ntfsmac-probe schema 1, NFC tables Unicode \d+\.\d+\.\d+\n$")
        r = run_raw(fx("log-init"), extra=["--debug"], stderr_ok=True)
        self.assertRegex(r.stderr.decode(), r"NFC tables: Unicode \d+\.\d+\.\d+")

    def test_accepts_bsd_name(self):
        for name in ("disk2", "disk12s3", "disk0s100"):
            with self.subTest(name=name):
                v = run_probe(fx("log-init"), extra=["--bsd-name", name])
                self.assertEqual(v["state"], "clean")

    def test_descriptor_problems_exit_3(self):
        # not open
        r = subprocess.run([ARGS.probe, "--fd", "77"], capture_output=True)
        self.assertEqual(r.returncode, 3)
        self.assertEqual(r.stdout, b"")
        # a directory
        fd = os.open(TMP, os.O_RDONLY)
        r = subprocess.run([ARGS.probe, "--fd", str(fd)], pass_fds=(fd,), capture_output=True)
        os.close(fd)
        self.assertEqual(r.returncode, 3)
        # write-only
        path = os.path.join(TMP, "wo.img")
        with open(path, "wb") as f:
            f.write(b"x")
        fd = os.open(path, os.O_WRONLY)
        r = subprocess.run([ARGS.probe, "--fd", str(fd)], pass_fds=(fd,), capture_output=True)
        os.close(fd)
        self.assertEqual(r.returncode, 3)
        self.assertEqual(os.path.getsize(path), 1)
        os.unlink(path)
        # a pipe
        rfd, wfd = os.pipe()
        r = subprocess.run([ARGS.probe, "--fd", str(rfd)], pass_fds=(rfd,), capture_output=True)
        os.close(rfd)
        os.close(wfd)
        self.assertEqual(r.returncode, 3)

    def test_read_error_on_boot_sector_exit_3(self):
        # a directory-less way to get EIO is not available without privileges; a descriptor on a
        # regular file that is shorter than a sector gives a verdict (NOT_NTFS), not an error.
        img = os.path.join(TMP, "tiny.img")
        with open(img, "wb") as f:
            f.write(b"abc")
        v = run_probe(img)
        self.assertEqual(v["state"], "unsupported")
        os.unlink(img)

    def test_read_write_descriptor_is_refused(self):
        # Only an O_RDONLY descriptor is used: O_RDWR gives exit 3, no output, image untouched.
        img = os.path.join(TMP, "rw.img")
        shutil.copy(fx("hiber-lower"), img)
        before = sha256(img)
        fd = os.open(img, os.O_RDWR)
        r = subprocess.run([ARGS.probe, "--fd", str(fd)], pass_fds=(fd,), capture_output=True)
        os.close(fd)
        self.assertEqual(r.returncode, 3)
        self.assertEqual(r.stdout, b"")
        self.assertEqual(sha256(img), before)
        os.unlink(img)

    def test_the_library_never_tries_to_write(self):
        # The device layer refuses every write with EROFS; the count of refusals stays 0 on every
        # fixture, so no code path of the checks wants to write in the first place.
        n = 0
        for name in sorted(FIX):
            if name.startswith("sweep-") and n > 40:
                continue
            r = run_raw(FIX[name], extra=["--debug"], stderr_ok=True)
            self.assertEqual(r.returncode, 0, name)
            lines = [ln for ln in r.stderr.decode().splitlines() if "device writes refused" in ln]
            self.assertEqual(lines, ["ntfsmac-probe: device writes refused: 0"], name)
            n += 1
        self.assertGreater(n, 20)

    def test_output_is_one_object(self):
        r = run_raw(fx("log-init"))
        text = r.stdout.decode()
        self.assertTrue(text.startswith("{\n"))
        self.assertTrue(text.endswith("}\n"))
        self.assertEqual(text.count("\n}\n"), 1)
        keys = list(json.loads(text))
        self.assertEqual(keys, ["schema", "is_ntfs", "ntfs_version", "label", "serial", "total_sectors",
                                "cluster_size", "sector_size", "volume_flags", "logfile", "logfile_lsn",
                                "hiberfile", "bitlocker", "state", "reason_codes", "nonnfc_count",
                                "nonnfc_paths"])

    # ---- robustness: no crash on damaged images ---------------------------------------------------------
    def test_mutated_images_never_crash(self):
        rng = random.Random(2026)
        sources = [n for n in ("log-init", "names-nfd", "names-wide", "mirror-split", "hiber-lower", "dirty-flag")
                   if n in FIX]
        if not sources:
            missing_fixture(self, "no source image")
        count = int(os.environ.get("NTFSMAC_PROBE_MUTATIONS", "150"))
        img = os.path.join(TMP, "mut.img")
        stats = {}
        for i in range(count):
            src = FIX[rng.choice(sources)]
            shutil.copy(src, img)
            with open(img, "r+b") as f:
                for _ in range(rng.choice([1, 1, 2, 8, 64])):
                    zone = rng.choice(["boot", "mft", "mft", "log", "index", "any"])
                    if zone == "boot":
                        off = rng.randrange(0, 512)
                    elif zone == "mft":
                        off = 0x4000 + rng.randrange(0, 96 * 1024)
                    elif zone == "log":
                        off = rng.randrange(0, 1 << 22) + 0x300000
                    elif zone == "index":
                        off = rng.randrange(0x1fff000 - 0x400000, 0x1fff000)
                    else:
                        off = rng.randrange(0, os.path.getsize(img))
                    f.seek(off)
                    f.write(bytes([rng.randrange(256)]) if rng.random() < 0.7 else b"\x00" * rng.choice([4, 64, 1024]))
            before = sha256(img)
            r = run_raw(img, check_hash=False, stderr_ok=True)
            self.assertEqual(sha256(img), before)
            self.assertIn(r.returncode, (0, 3), "mutation %d of %s: exit %d" % (i, src, r.returncode))
            if r.returncode == 0:
                v = Verdict(CONTRACT.loads_strict(r.stdout.decode("utf-8")))
                self.assertEqual(CONTRACT.validate(v, SCHEMA), [])
                self.assertEqual(cross_field(v), [])
                stats[v["state"]] = stats.get(v["state"], 0) + 1
        print("mutations: %d runs, states %s" % (count, stats), file=sys.stderr)
        os.unlink(img)

    def test_truncated_at_every_stage_never_crashes(self):
        img = os.path.join(TMP, "cut.img")
        src = fx("names-wide")
        size = os.path.getsize(src)
        for frac in (0, 1, 3, 17, 33, 50, 51, 52, 64, 99):
            cut = size * frac // 100
            shutil.copy(src, img)
            os.truncate(img, cut)
            r = run_raw(img, stderr_ok=True)
            self.assertIn(r.returncode, (0, 3), (frac, r.returncode))
            if r.returncode == 0:
                v = Verdict(CONTRACT.loads_strict(r.stdout.decode("utf-8")))
                self.assertEqual(CONTRACT.validate(v, SCHEMA), [])
        os.unlink(img)

    # ---- no path is opened ---------------------------------------------------------------------------------
    def test_syscall_audit(self):
        if os.environ.get("NTFS_ASAN") == "1":
            self.skipTest("valgrind and AddressSanitizer do not run together; the release build is audited")
        if os.environ.get("NTFSMAC_COVERAGE_BUILD") == "1":
            self.skipTest("a coverage build opens its own counter files (*.gcda); the release build is audited")
        # A missing valgrind is a failure, not a skip: Environment A has it (vm/linux/Dockerfile).
        self.assertTrue(shutil.which("valgrind"), "valgrind is missing: the syscall audit cannot run")
        img = fx("mirror-split")
        fd = os.open(img, os.O_RDONLY)
        try:
            r = subprocess.run(["valgrind", "--trace-syscalls=yes", "--quiet", "--error-exitcode=99",
                                ARGS.probe, "--fd", str(fd)], pass_fds=(fd,), capture_output=True)
        finally:
            os.close(fd)
        self.assertEqual(r.returncode, 0, r.stderr[-400:])
        log = r.stderr.decode(errors="replace")
        # valgrind prints: SYSCALL[pid,tid](nr) sys_openat ( -100, 0xADDR(/path), flags ) --> ...
        events = []  # (kind, argument text) in order
        for m in re.finditer(r"SYSCALL\[\d+,\d+\]\( *\d+\) sys_(\w+) \( ([^)]*(?:\([^)]*\))?[^)]*)\)", log):
            events.append((m.group(1), m.group(2)))
        reads = [i for i, (k, a) in enumerate(events) if k == "pread64" and a.startswith("%d," % fd)]
        self.assertGreater(len(reads), 10, "no pread64 of the device in the trace: format not recognised")
        paths = []
        for i, (k, a) in enumerate(events):
            if k in ("open", "openat", "openat2", "creat"):
                paths.append(a.split("(", 1)[1] if "(" in a else a)
        self.assertGreater(len(paths), 0, "no open() in the trace: format not recognised")
        # only the dynamic loader, libc and valgrind's own preload libraries: no data path, no /dev/fd/N
        loose = [p for p in paths if not re.match(r"^(/etc/ld\.so\.|/lib/|/usr/lib/|/usr/libexec/valgrind/)", p)]
        self.assertEqual(loose, [], "paths opened: %s" % paths)
        dev = [(k, a) for k, a in events
               if k in ("write", "pwrite64", "writev", "pwritev", "ftruncate", "fallocate", "fsync", "fdatasync",
                        "ioctl", "lseek", "dup", "dup3") and re.match(r"(%d|0x%x)[,)]? ?" % (fd, fd), a)]
        self.assertEqual(dev, [], "write-type or position call on the device descriptor: %s" % dev)
        line = "syscall audit: %s; %d open() calls %s (loader, libc, valgrind preloads only); %d pread64 of the device; no write-type call on fd %d" % (
            subprocess.run(["valgrind", "--version"], capture_output=True).stdout.decode().strip(),
            len(paths), paths, len(reads), fd)
        print(line, file=sys.stderr)
        ev = os.environ.get("NTFSMAC_EVIDENCE_DIR")
        if ev:
            with open(os.path.join(ev, "syscall-audit.log"), "w") as f:
                f.write(line + "\n")


MANIFEST_BY_NAME = {}


def collect(dirs):
    for d in dirs:
        if not os.path.isdir(d):
            continue
        for fn in sorted(os.listdir(d)):
            if fn.endswith(".img"):
                FIX.setdefault(fn[:-4], os.path.join(d, fn))
                LISTS.setdefault(fn[:-4], d)


def start_waiting_tests():
    """Start each test marked with @waits in a process of its own: [(name, (process, output file))]. Their
    temporary directories are made in TMP, so that one that is killed leaves nothing."""
    beside = []
    env = dict(os.environ, TMPDIR=TMP)
    for name in unittest.TestLoader().getTestCaseNames(Probe):
        if getattr(getattr(Probe, name), "waits", False):
            out = tempfile.TemporaryFile()
            beside.append((name, (subprocess.Popen([sys.executable, "-B", os.path.abspath(__file__)] + sys.argv[1:]
                                                   + ["Probe." + name], stdout=out, stderr=out, env=env,
                                                   start_new_session=True), out)))
    return beside


def finish_waiting_tests(beside):
    """Print what each one said as soon as it ends, so that a test that hangs is the one that is missing;
    return (the names of those that failed or did not run, the names of those that were skipped)."""
    bad, skipped = [], []
    left = list(beside)
    while left:
        done = [b for b in left if b[1][0].poll() is not None]
        for name, (p, out) in done:
            out.seek(0)
            text = out.read().decode("utf-8", errors="replace")
            print("---- beside: %s (exit %d)\n%s" % (name, p.returncode, text), file=sys.stderr, flush=True)
            if p.returncode != 0 or not re.search(r"^Ran 1 test in ", text, re.M):
                bad.append(name)
            elif re.search(r"^OK \(.*skipped=", text, re.M):
                skipped.append(name)
        left = [b for b in left if b not in done]
        if left and not done:
            time.sleep(0.1)
    return bad, skipped


def main():
    global ARGS, SCHEMA, CONTRACT, TMP, MANIFEST
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", required=True)
    ap.add_argument("--probe-test", required=True)
    ap.add_argument("--images", action="append", default=[], help="directory of fixture images (repeatable)")
    ap.add_argument("--manifest", required=True)
    ap.add_argument("--schema", required=True)
    ap.add_argument("--contract", required=True, help="tests/unit/contracts/test_probe_schema.py")
    ap.add_argument("--setvolflags")
    ap.add_argument("--gate-tool", required=True, help="gate_tool: the parser and the policy of the daemon")
    ARGS, rest = ap.parse_known_args()
    CONTRACT = load_contract()
    with open(ARGS.schema, encoding="utf-8") as f:
        SCHEMA = CONTRACT.loads_strict(f.read())
    with open(ARGS.manifest, encoding="utf-8") as f:
        MANIFEST = json.load(f)
    for e in MANIFEST["fixtures"]:
        MANIFEST_BY_NAME[e["name"]] = e
    collect(ARGS.images)
    signal.signal(signal.SIGTERM, signal.default_int_handler)  # ends also a test, through the cleanup below
    TMP = tempfile.mkdtemp(prefix="probe-test-")
    reports = asan_reports.own_reports("probe.run")
    print("fixtures: %d images from %s" % (len(FIX), ", ".join(ARGS.images)), file=sys.stderr)
    beside, bad, skipped = [], [], []
    try:
        if not rest:
            beside = start_waiting_tests()
            rest = ["Probe." + n for n in unittest.TestLoader().getTestCaseNames(Probe) if n not in dict(beside)]
        res = unittest.main(argv=[sys.argv[0]] + rest, verbosity=2, exit=False)
        bad, skipped = finish_waiting_tests(beside)
    finally:
        for _, (p, out) in beside:
            if p.poll() is None:
                try:
                    os.killpg(p.pid, signal.SIGKILL)  # with the probe that it runs
                except (ProcessLookupError, PermissionError):
                    pass  # it has just ended (macOS says EPERM for a zombie)
                p.wait()
            out.close()
        shutil.rmtree(TMP, ignore_errors=True)
    if beside:
        print("%d tests here, %d beside them; failed beside them: %s; skipped beside them: %s"
              % (res.result.testsRun, len(beside), ", ".join(bad) or "none", ", ".join(skipped) or "none"),
              file=sys.stderr)
    if asan_reports.found(reports) or bad:
        return 1
    return 0 if res.result.wasSuccessful() else 1


if __name__ == "__main__":
    sys.exit(main())
