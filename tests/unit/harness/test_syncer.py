# SPDX-License-Identifier: GPL-2.0-or-later
"""Host-side tests of how I-MMAP-02 and I-SYNC-01 judge a trace in which the syncer of macOS comes at a bad moment (T-M7-143).
No VM: the cases themselves run here, against a made-up clock, worker log and set of system calls. The syncer writes the dirty
pages of every file each 30 s and sends FSYNC for every open file. Run: python3 -m unittest discover -s tests/unit/harness"""

import os
import sys
import tempfile
import types
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, HERE)
sys.path.insert(0, TESTS)
for sub in ("mmap", "sync"):
    sys.path.insert(0, os.path.join(TESTS, "integration", sub))

import i_mmap  # noqa: E402
import i_sync  # noqa: E402
import mmaplib  # noqa: E402
from harness import Fail  # noqa: E402
from test_mmap_mount import FakeCtx, FakeVol  # noqa: E402

LATE = 0.0014  # a request gets its time when its line is read: at most this much later in the recorded runs
FIRST = "ms-sync-4096.bin"
REAL_RUN = i_mmap.Run


class Clock(object):
    def __init__(self):
        self.now = 1000.0

    def time(self):
        return self.now

    def sleep(self, seconds):
        self.now += seconds


class Case(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.work = os.path.realpath(tmp.name)
        self.ctx = FakeCtx(self.work)
        self.clock = Clock()
        for m in (i_mmap, mmaplib, i_sync):
            self.patch(m, "time", self.clock)

    def patch(self, obj, name, value):
        p = mock.patch.object(obj, name, value)
        p.start()
        self.addCleanup(p.stop)

    def problems(self, func):
        """The problems of a case, "" when it passes."""
        try:
            func(self.ctx)
        except Fail as e:
            return str(e)
        return ""


# ---------------------------------------------------------------------------------------------
class MmapTool(object):
    """mmaptool on a file of the host. `ticks`: for each call of msync on FIRST, when the syncer writes, in seconds from the call.
    `broken`: for how many of these calls msync does nothing. `fsync` False: it is not the syncer that writes."""

    def __init__(self, test, w):
        self.test, self.w, self.dirty = test, w, 0

    def request(self, t, op, size=None):
        self.w.fuse.append({"t": t, "op": op, "node": 5, "size": size, "off": 0})

    def mput(self, _off, data):
        with open(self.path, "wb") as f:
            f.write(data)
        self.dirty = len(data)
        return "ok"

    def write_back(self, t):
        if self.dirty:
            self.request(t, "WRITE", self.dirty)
        self.dirty = 0

    def cmd(self, line, timeout=40):
        word = line.split()
        if word[0] == "open":
            self.path = word[1]
        if word[0] == "msync":
            t0, first = self.test.clock.now, os.path.basename(self.path) == FIRST
            tick = self.test.ticks.pop(0) if first and self.test.ticks else None
            works = not (first and self.test.broken)
            if not works:
                self.test.broken -= 1
            if works and (tick is None or tick >= 0.0005):
                self.write_back(t0 + 0.0005)
            if tick is not None:
                self.write_back(t0 + tick + self.test.late)
                if self.test.fsync:
                    self.request(t0 + tick + self.test.late + 0.01, "FSYNC")
            elif works:
                self.write_back(t0 + 0.0005)
            self.test.clock.now += 0.002
        return "ok"

    def quit(self):
        pass

    kill = quit


class MmapTests(Case):
    def setUp(self):
        Case.setUp(self)
        self.ticks, self.broken, self.late, self.fsync = [], 0, 0.0, True
        self.patch(i_mmap, "Run", self.run_on_host)
        self.patch(i_mmap, "blob", lambda tag, size: (tag.encode() * (size // len(tag) + 1))[:size])
        self.patch(i_mmap, "verify_image", self.verify)

    def run_on_host(self, ctx):
        r = REAL_RUN.__new__(REAL_RUN)
        r.ctx, r.obs, r.tools = ctx, {"steps": [], "notes": []}, []
        r.vol = FakeVol(self.work)
        r.w = mmaplib.Worker(ctx, r.vol, "t")
        os.makedirs(r.w.mnt, exist_ok=True)
        r.mount = lambda: None
        r.w.stop = lambda: None
        r.tool = lambda: MmapTool(self, r.w)
        return r

    def verify(self, _ctx, _vol, expected, _tag, alts):
        self.expected, self.alts = expected, alts
        return {"mount": "ok", "fsck_rc": 0, "files": {}}

    def test_a_write_just_before_the_call_is_not_a_write_during_it(self):
        w = mmaplib.Worker(self.ctx, FakeVol(self.work), "t")
        w.proc = types.SimpleNamespace(pid=42)
        with open(w.spy_log, "w") as f:
            f.write("999.990000 pwrite pid=42 fd=3 path=/x.img rc=0 errno=0\n")
        w.fuse = [{"t": 999.99, "op": "WRITE", "node": 5, "size": 4096, "off": 0}]
        s = mmaplib.summarize(w, 1000.0, 1001.0, tmark=1000.001)
        self.assertEqual((s["write_bytes_during"], s["write_bytes"], s["device_writes"], s["fuse"]), (0, 0, 0, []))

    def test_a_msync_that_does_nothing_fails_whenever_the_syncer_comes(self):
        hidden = []
        for tick in (None, -0.9, -0.05, -0.0201, -0.01, -0.001, -0.0001, 0.0, 0.0001, 0.001, 0.0019, 0.01, 0.9):
            for self.late in (0.0, LATE):
                self.ticks, self.broken = [tick], 3
                text = self.problems(i_mmap.i_mmap_02)
                if "%s: msync(MS_SYNC) returned with 0 of 4096 bytes" % FIRST not in text:
                    hidden.append((tick, self.late, text))
        self.assertEqual(hidden, [])

    def test_a_msync_that_does_nothing_once_fails_when_the_syncer_comes_after_it(self):
        for tick in (0.003, 0.01, 0.3, 0.9):
            for self.late in (0.0, LATE):
                self.ticks, self.broken = [tick], 1
                self.assertIn("%s: msync(MS_SYNC) returned with 0 of 4096 bytes" % FIRST, self.problems(i_mmap.i_mmap_02), tick)

    def test_bytes_that_were_written_before_the_call_are_not_those_of_msync(self):
        self.fsync = False  # for example the kernel needs memory, or another process reads the file
        for tick in (-0.9, -0.01):
            self.ticks, self.broken = [tick], 3
            self.assertIn("%s: msync(MS_SYNC) returned with 0 of 4096 bytes" % FIRST, self.problems(i_mmap.i_mmap_02), tick)

    def test_a_msync_that_writes_passes_whenever_the_syncer_comes(self):
        # guard: this was so before T-M7-143, and must stay so
        for tick in (None, -0.9, -0.05, -0.01, -0.0001, 0.0001, 0.001, 0.01, 0.9):
            for self.late in (0.0, LATE):
                self.ticks = [tick]
                self.assertEqual(self.problems(i_mmap.i_mmap_02), "", (tick, self.late))

    def test_a_run_that_cannot_tell_does_not_pass(self):
        for self.broken in (3, 0):
            self.ticks = [-0.01, 0.0001, -0.01]
            text = self.problems(i_mmap.i_mmap_02)
            self.assertIn("%s: not shown that msync(MS_SYNC) writes" % FIRST, text)

    def test_the_content_of_every_try_is_known_to_the_check_of_the_image(self):
        self.ticks = [-0.5, -0.5]
        self.assertEqual(self.problems(i_mmap.i_mmap_02), "")
        new = self.expected[FIRST]
        known = self.alts[FIRST]
        self.assertEqual(sorted(known), ["old", "try 1", "try 2", "try 3"])
        self.assertEqual(len(set(known.values())), 4)
        self.assertEqual(known["try 3"], new)
        self.assertEqual(sorted(self.alts["ms-sync-8388608.bin"]), ["old", "try 1"])


# ---------------------------------------------------------------------------------------------
class SyncWorker(object):
    """The worker of I-SYNC-01 with patch 0007, and the calls of the case that reach it. One mount for each object."""

    def __init__(self, test, dev, tag, ro=False, fail_fullfsync=False, fail=None):
        self.test, self.clock, self.kind, self.tag, self.ro = test, test.clock, dev.kind, tag, ro
        self.fail = "fullfsync" if fail_fullfsync else fail
        self.mnt, self.spy_log = "/mnt", "/nonexistent/spy.log"
        self.fuse, self.recs, self.lines = [], [], [(0.0, "DKIOCSYNCHRONIZE failed")] if fail else []
        self.writes = self.pwrites = 0
        self.is_open, self.busy = False, 0.0
        test.worker = self

    def start(self):
        if self.kind == "raw":
            e = i_sync.MountFailed("raw node")
            e.worker = self
            raise e

    def spy_records(self):
        return self.recs

    def device(self, ev, rc=0, errno=0):
        """A device call of 4 ms. Like syncspy.c, the record has the time of its end."""
        self.busy += 0.004
        self.recs.append({"t": self.busy, "ev": ev, "fd": 3, "path": "/dev/disk9", "rc": rc, "errno": errno, "us": 4000,
                          "writes": self.writes, "bytes": 4096 * self.writes})

    def device_sync(self, t, always=False):
        """From t on; the worker does one thing at a time."""
        self.busy = max(self.busy, t)
        if not (self.writes or always):
            return
        if self.kind == "file":
            bad = self.fail == "fullfsync"
            self.device("fullfsync", -1 if bad else 0, 25 if bad else 0)
            if bad:
                self.device("fsync")
        else:
            self.device("fsync")
            bad = self.fail == "dksync"
            self.device("dksync", -1 if bad else 0, 5 if bad else 0)
        self.writes = 0

    def syncer(self):
        """The syncer comes now; the log line of its request is read late."""
        if self.is_open:
            self.fuse.append((self.clock.now + self.test.late, "FSYNC", 5))
            self.device_sync(self.clock.now + 0.0001)
        self.clock.now += 0.0002

    def pwrite(self, _fd, data, _off):
        self.clock.now += 0.0002
        self.writes += 1
        self.pwrites += 1
        if (self.tag, self.pwrites) in self.test.ticks:
            self.syncer()
        return len(data)

    def call(self, name):
        """fsync, F_FULLFSYNC or sync(2)"""
        if self.is_open or name in self.test.broken:
            t = max(self.clock.now, self.busy) + 0.0001
            self.fuse.append((t, "FSYNC", 5))
            if name not in self.test.broken:
                self.device_sync(t + 0.0001)
            self.clock.now = max(t, self.busy)
        self.clock.now += 0.0001

    def stop(self):
        self.umount_t0 = self.clock.now
        self.fuse.append((self.clock.now + 0.001, "DESTROY", 1))
        if not self.ro:
            self.device_sync(self.clock.now + 0.002, always=True)
        self.clock.now = max(self.clock.now, self.busy) + 0.003
        self.umount_t1 = self.exit_t = self.clock.now
        self.umount_rc = 0


class SyncTests(Case):
    def setUp(self):
        Case.setUp(self)
        self.ticks, self.broken, self.late = [], (), 0.0
        self.patch(i_sync, "need_guest", lambda ctx: None)
        self.patch(i_sync, "build_spy", lambda ctx: "spy")
        self.patch(i_sync, "Dev", lambda ctx, kind, tag: types.SimpleNamespace(kind=kind))
        self.patch(i_sync, "verify_by_path", lambda ctx, dev, expected, tag: ([], 0, ""))
        self.patch(i_sync, "Worker", lambda ctx, dev, tag, spy=None, **kw: SyncWorker(self, dev, tag, **kw))

        def opened(value, ret):
            self.worker.is_open = value
            return ret

        self.patch(i_sync, "os", types.SimpleNamespace(**dict(
            vars(os), open=lambda *a: opened(True, 7), close=lambda fd: opened(False, None),
            pwrite=lambda *a: self.worker.pwrite(*a), fsync=lambda fd: self.worker.call("fsync"),
            sync=lambda: self.worker.call("sync(2)"))))
        self.patch(i_sync, "fcntl", types.SimpleNamespace(F_FULLFSYNC=51, fcntl=lambda fd, op: self.worker.call("F_FULLFSYNC") or 0))

    def test_a_request_just_before_the_call_is_not_one_of_the_step(self):
        w = SyncWorker(self, types.SimpleNamespace(kind="file"), "x")
        w.fuse = [(999.99, "FSYNC", 5)]
        w.writes = 1
        w.device_sync(999.991)
        p = i_sync.point(w, "sync(2)", 1000.0, 1000.001, None)
        self.assertEqual((p["fuse_fsync"], p["device_fullfsync"]), (0, 0))

    def test_the_syncer_just_before_the_step_with_no_open_file(self):
        for self.late in (0.0, LATE):
            for tag in ("file", "buf"):
                self.ticks = [(tag, 4)]  # after the last write, before the close
                self.assertEqual(self.problems(i_sync.i_sync_01), "", (self.late, tag))

    def test_a_worker_that_does_not_sync_fails_when_the_syncer_was_first(self):
        # F_FULLFSYNC reaches the worker, which does not sync its dirty device; the syncer has just done it
        self.broken = ("F_FULLFSYNC",)
        for self.late in (0.0, LATE):
            self.ticks = [("file", 2), ("buf", 2)]
            self.ctx.logs = []
            self.assertNotEqual(self.problems(i_sync.i_sync_01), "")
            found = [m for m in self.ctx.logs if m.startswith("PROBLEM ")]
            self.assertIn("PROBLEM file / F_FULLFSYNC after write: device_fullfsync = 0, expected 1", found)
            self.assertIn("PROBLEM buffered / F_FULLFSYNC after write: device_fsync = 0, expected 1", found)

    def test_the_syncer_between_a_write_and_its_call(self):
        # guard: without the 20 ms, and without a second try, the step would find a clean device
        for self.late in (0.0, LATE):
            for n in (1, 2, 3):
                self.ticks = [("file", n), ("buf", n)]
                self.assertEqual(self.problems(i_sync.i_sync_01), "", (self.late, n))

    def test_a_step_that_cannot_tell_does_not_pass(self):
        self.ticks = [("file", 1), ("file", 2), ("file", 3)]
        self.assertIn("fsync after write: not shown", self.problems(i_sync.i_sync_01))

    def test_a_sync_that_reaches_the_worker_with_no_open_file_fails(self):
        # it was an error of the case (TypeError), because a step without a device sync has no count of writes
        self.broken = ("sync(2)",)
        self.assertNotEqual(self.problems(i_sync.i_sync_01), "")
        self.assertIn("PROBLEM file / sync(2), written and closed, no file open: fuse_fsync = 1, expected 0", self.ctx.logs)


if __name__ == "__main__":
    unittest.main()
