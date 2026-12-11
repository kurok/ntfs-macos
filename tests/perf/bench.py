#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""bench.py - the one benchmark tool of the performance report (T-M5-07, P-*), used identically in
Environment A (NTFS-3G on Linux) and Environment B (this product in the macOS guest).

Python 3.6+, standard library only. Never run it on a physical disk: it writes into a directory it creates
(`perfbench`) below the mount point that the hook returns, or below --dir in the self-test.

Usage: bench.py --out FILE (--hook CMD | --dir DIR) [--label TEXT] [--reps N] [--seq-mib N] [--block-kib N]
                [--rnd-mib N] [--rnd-ops N] [--small-files N] [--small-kib N] [--dir-entries N,N] [--seed N]
                [--dirs-in-run] [--not-runnable PHASE ... --not-runnable-reason TEXT]
                [--stall-wait SECONDS] [--stall-retries N] [--stall-backoff FIRST,MAX]
                [--fault corrupt-read|short-read|drop-entry|dir-setup]
       bench.py make-dirs ROOT N,N    make the pre-built directories ROOT/perfdirs/dirN (the image step of run.sh)

The hook is a command line, called as `CMD VERB`:
  mount     make sure the volume is mounted read-write, print the mount point (last line of stdout)
  remount   unmount, then mount again (the cold-cache step), print the mount point
  unmount   unmount
  settle S  wait up to S seconds until the volume is in a stable state for 10 checks in a row, 1 s apart (B: the daemon's
            state Appeared, or Mounted with its mount in the mount table; A: not mounted with no ntfs-3g left, or
            mounted with its ntfs-3g running), print `settled N` (the seconds waited); exit 0 when it settled, 1 when not
  pids      print the process ids of the worker (ntfs-3g), one per line
Cold cache: before every read phase the volume is unmounted and mounted again. That empties the file system level
caches (the kernel's cache of the volume, the worker's inode and cluster caches). It does not empty the cache of
the image FILE (the host side of the virtual disk, or the Linux page cache of the loop-less image file): neither
environment can do that without dropping caches system wide, which is not used.

Phases and units (every phase is repeated --reps times; median, min and max are reported):
  seq_write    write --seq-mib in blocks of --block-kib, fsync at the end            MiB/s
  seq_read     cold read of the same file, every block checked                       MiB/s
  rnd_write    --rnd-ops writes of 4 KiB at distinct random aligned offsets, fsync   ops/s
  rnd_read     cold read of the same offsets in another order, content checked       ops/s
  small_create --small-files files of --small-kib KiB (create, write, close), fsync of the directory   files/s
  small_stat   stat of every file (warm)                                             files/s
  small_read   cold read of every file, content checked                              files/s
  small_delete unlink of every file, fsync of the directory                          files/s
  dir_N_list   cold readdir of a directory with N empty files, names checked          entries/s
  dir_N_stat   cold readdir plus stat of every entry                                  entries/s
The directories of the directory phases are pre-built in the image (`perfdirs/dirN` at the root of the volume,
the names of dir_names(N)), written by NTFS-3G in Environment A before the image is saved (`make-dirs`), so A and B
list the same on-disk directories. The phases only read them: no create, no unlink, no rmdir. A pre-built directory
that is missing fails its phases (it is never made here). --dirs-in-run is the old way, for diagnosis and for a
volume made elsewhere (the hardware protocol), not the criterion run: the N
files are made in `perfbench/dirN` (with an fsync of the directory) and removed outside the timed phases; their rate
is printed (`dirN setup`, `dirN teardown`), and an error there names the step, the file and whether the volume is
still mounted (--fault dir-setup fails the last create of the first directory, for the self-test). The mode is in
the parameters of the result (`dirs_mode`: prebuilt or in-run).
--not-runnable PHASE (repeatable; directory phases only, dir_N_list or dir_N_stat of a size in --dir-entries) with
--not-runnable-reason TEXT (one reason for all of them; --not-runnable-reason-hex HEX is the same text as hex of its
UTF-8 bytes, which run.sh uses so that the text survives the argument strings of the container and the guest): the
phase is never run, in no repetition, and neither is the remount before it. The result records it in the parameters
(`not_runnable`: phase -> reason) and in the phase (`not_runnable`: the reason), and it is not an error.
Resources per phase: CPU seconds (user+sys) and peak resident set of the worker (and, in the macOS guest, the
sum of all macFUSE FSKit module processes), sampled while the phase runs. CPU of a process that starts during
the phase counts from its first sample.
Every read is verified (a checksum or a name list), so a phase that returns wrong data is an error, not a number.
Remount stalls (macFUSE 5.5.0, docs/LIMITATIONS.md): a phase group is one call of seq, rnd, small, dirN or one baseline
target for one repetition. When the hook fails in a group (mount, remount, unmount or pids fails or does not return
within 1800 s, prints no mount point, or the volume is not mounted when a phase starts), the bench records a stall and
calls `settle` (the hook's wait for a stable volume), then remounts. In B `settle` also accepts the stalled volume
(state Mounted with its mount still in the table), so a settle does not mean the stall has cleared: a remount that
fails again right after a settle means the stall goes on, and the bench backs off (--stall-backoff FIRST,MAX, default
60,300 s), settles and remounts again, without counting a retry. All of that waiting is bounded by --stall-wait
(default 3600 s) for the stall and by the wall limit (--max-wall); less than 12 s left is no time left. When the volume is back, the whole group
of that repetition runs again (reset_group first: no seq.bin for seq, an empty small or in-run directory; an rnd retry
fails as a data error when seq.bin is gone or shorter than written, and reads it once untimed, warm as after
seq_read), at most
--stall-retries times (default 2); a retry never starts after the wall limit has passed. The samples and errors of the
failed attempt are discarded (kept only in the stall record), unless the attempt also had an error that is not the
hook's (wrong data, a failed step): then it is kept and not retried (no_retry "a data error in the same attempt"). A
phase that fails for another reason without a stall is never retried. A stall whose volume does not come back, or whose
retries are used up, aborts the run: the remaining groups and repetitions are recorded as skipped errors and the result
is written. The first mount and the final unmount are not retried. Every stall is in the result (`stalls`: rep,
group, phase, error, hook_s (how long the failed hook step took), wait_s, settled, settle_rounds, remount_failures,
attempt, retry, discarded, recovered (the retry finished with no error), no_retry) and on stderr (`perf: rep N GROUP:
STALL ...`, `perf: rep N GROUP: retry K after S s`); the result file is rewritten after every change of a stall record.
Exit: 0 every phase of every repetition finished, 1 otherwise (the output file is written either way), 2 usage, 130
interrupted: on SIGINT or SIGTERM the hook call in progress is killed (its process group), the run is aborted, and the
final unmount, the baseline clean-up and the result write still run (a signal during one of those steps ends that step,
and the next one runs). The first signal restores the original handlers, so a second SIGTERM ends the bench at once
(a hook call then running is left behind) and a second SIGINT behaves as its original handler says.
"""
import argparse
import errno
import json
import os
import platform
import random
import shutil
import signal
import statistics
import subprocess
import sys
import threading
import time
import zlib

SCHEMA = "ntfsmac-perf/1"
MIB = 1 << 20
IS_LINUX = sys.platform.startswith("linux")
PREBUILT = "perfdirs"  # the pre-built directories, at the root of the volume (outside `perfbench`, which is removed)


def dir_names(n):
    """The names of the N empty files of a directory phase (pre-built and in-run alike)."""
    return ["e%07d" % i for i in range(n)]


def make_dirs(root, sizes):
    """The image step: ROOT/perfdirs/dirN with the files dir_names(N), an fsync of each directory. Refuses a
    directory that is already there (an image is made once)."""
    for n in sizes:
        d = os.path.join(root, PREBUILT, "dir%d" % n)
        os.makedirs(d)
        t0 = time.perf_counter()
        for nm in dir_names(n):
            os.close(os.open(os.path.join(d, nm), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644))
        fd = os.open(d, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)
        if sorted(os.listdir(d)) != dir_names(n):
            raise PhaseError("%s: the listing differs from the names made" % d)
        secs = time.perf_counter() - t0
        sys.stderr.write("perf: make-dirs %s: %d files in %.1f s\n" % (d, n, secs))


class PhaseError(Exception):
    pass


class HookError(RuntimeError):
    """The mount hook failed, or the volume is not mounted where it should be: the cue for the stall recovery. `phase`
    is the phase the failed step was for (the phase after a remount), when known."""

    def __init__(self, msg, phase=None, hook_s=None):
        RuntimeError.__init__(self, msg)
        self.phase = phase
        self.hook_s = hook_s  # how long the failed hook step took (None: no hook call, e.g. the mount check)


def parse_cpu(s):
    """ps time field [[DD-]HH:]MM:SS[.cc] -> seconds"""
    days = 0.0
    if "-" in s:
        d, s = s.split("-", 1)
        days = float(d)
    t = 0.0
    for part in s.split(":"):
        t = t * 60 + float(part)
    return days * 86400 + t


class Sampler(object):
    """Samples CPU and RSS while a phase runs: the worker pids, on macOS also the FSKit module processes and the
    diskimages-helper that serves the virtual disk, and the whole system (Linux: /proc/stat busy time of all CPUs of
    the container VM; macOS: the CPU time of every process, so a process that exits during the phase is missed)."""

    def __init__(self, interval):
        self.interval = interval
        self.pids = []
        self.stop_ev = threading.Event()
        self.th = None
        self.data = {}

    def _sample(self):
        out = {}
        if IS_LINUX:
            tck = float(os.sysconf("SC_CLK_TCK"))
            try:
                with open("/proc/stat") as f:
                    v = [int(x) for x in f.readline().split()[1:]]
                # user nice system idle iowait irq softirq steal
                busy = v[0] + v[1] + v[2] + v[5] + v[6] + (v[7] if len(v) > 7 else 0)
                out[("sys", 0)] = (busy / tck, 0)
            except (OSError, ValueError, IndexError):
                pass
            for p in self.pids:
                try:
                    with open("/proc/%d/stat" % p) as f:
                        rest = f.read().rsplit(")", 1)[1].split()
                    cpu = (int(rest[11]) + int(rest[12])) / tck
                    rss = 0
                    with open("/proc/%d/status" % p) as f:
                        for line in f:
                            if line.startswith("VmRSS:"):
                                rss = int(line.split()[1])
                    out[("worker", p)] = (cpu, rss)
                except (OSError, IndexError, ValueError):
                    pass
            return out
        try:
            txt = subprocess.run(["ps", "-axo", "pid=,rss=,time=,comm="], stdout=subprocess.PIPE,
                                 stderr=subprocess.DEVNULL, timeout=20).stdout.decode("utf-8", "replace")
        except (OSError, subprocess.SubprocessError):
            return out
        for line in txt.splitlines():
            f = line.split(None, 3)
            if len(f) < 4:
                continue
            try:
                pid, rss, cpu = int(f[0]), int(f[1]), parse_cpu(f[2])
            except ValueError:
                continue
            out[("sys", pid)] = (cpu, 0)
            if pid in self.pids:
                out[("worker", pid)] = (cpu, rss)
            elif "fsmodule.macfuse" in f[3]:
                out[("module", pid)] = (cpu, rss)
            elif "diskimages-helper" in f[3]:
                out[("helper", pid)] = (cpu, rss)
        return out

    def _merge(self, s):
        for k, (cpu, rss) in s.items():
            e = self.data.get(k)
            if e is None:
                self.data[k] = [cpu, cpu, rss]
            else:
                e[1] = cpu
                e[2] = max(e[2], rss)

    def _run(self):
        while not self.stop_ev.wait(self.interval):
            self._merge(self._sample())

    def start(self, pids):
        self.pids = list(pids)
        self.data = {}
        self.stop_ev.clear()
        self._merge(self._sample())
        self.th = threading.Thread(target=self._run)
        self.th.daemon = True
        self.th.start()

    def stop(self):
        self.stop_ev.set()
        self.th.join()
        self._merge(self._sample())
        res = {}
        for kind in ("worker", "module", "helper"):
            es = [v for k, v in self.data.items() if k[0] == kind]
            res[kind + "_cpu_s"] = round(sum(e[1] - e[0] for e in es), 3) if es else None
            res[kind + "_rss_kib"] = sum(e[2] for e in es) if es else None
        es = [v for k, v in self.data.items() if k[0] == "sys"]
        res["sys_cpu_s"] = round(sum(e[1] - e[0] for e in es), 3) if es else None
        return res


class Env(object):
    """The mount through the hook, or a plain directory (self-test)."""

    def __init__(self, hook, plain, fake_mounts=False):
        self.hook = hook
        self.plain = plain
        # self-test only (--fake-mounts): a directory with the file .fake-mount stands for a mount point, so a fake hook
        # can make the volume "go away" (remove the file) while the directory and its files stay, as a real mount point
        # does on the local disk
        self.ismount = (lambda d: os.path.exists(os.path.join(d, ".fake-mount"))) if fake_mounts else os.path.ismount
        self.last_s = None

    # a bound on every hook call: the hook's own waits are at most 90 s per step (mount, unmount), the baseline files
    # are written with dd; a call that hangs past this is killed (its whole process group) and is a hook failure
    TIMEOUT = 1800

    def _call(self, verb, timeout=None):
        t0 = time.time()
        p = None
        try:
            # SIGINT and SIGTERM wait while the hook starts, so none lands between the fork and `p =` (a hook that
            # nobody kills); the hook itself starts with the old mask (a child inherits the mask)
            old = signal.pthread_sigmask(signal.SIG_BLOCK, (signal.SIGINT, signal.SIGTERM))
            try:
                p = subprocess.Popen(self.hook + " " + verb, shell=True, stdout=subprocess.PIPE,
                                     universal_newlines=True, start_new_session=True,
                                     preexec_fn=lambda: signal.pthread_sigmask(signal.SIG_SETMASK, old))
            finally:
                signal.pthread_sigmask(signal.SIG_SETMASK, old)
            out = p.communicate(timeout=timeout or self.TIMEOUT)[0]
        except subprocess.TimeoutExpired:
            self._kill(p)
            raise HookError("hook %s did not finish within %d s" % (verb, timeout or self.TIMEOUT),
                            hook_s=round(time.time() - t0, 1))
        except BaseException:  # a signal or an interrupt: the hook must not outlive the bench
            if p is not None:
                self._kill(p)
            raise
        self.last_s = round(time.time() - t0, 1)
        if p.returncode != 0:
            raise HookError("hook %s failed with status %d" % (verb, p.returncode), hook_s=self.last_s)
        return out

    @staticmethod
    def _kill(p):
        """Kill the hook's whole process group; a group member that keeps the pipe open past 10 s is left behind."""
        try:
            os.killpg(p.pid, signal.SIGKILL)
        except OSError:
            pass
        try:
            p.communicate(timeout=10)
        except subprocess.TimeoutExpired:
            p.stdout.close()

    def mount(self, verb="mount", timeout=None):
        if self.plain:
            return self.plain
        lines = [x for x in self._call(verb, timeout).splitlines() if x.strip()]
        if not lines or not self.ismount(lines[-1].strip()):
            raise HookError("hook %s printed no mount point, or it is not a mount" % verb, hook_s=self.last_s)
        return lines[-1].strip()

    def settle(self, secs):
        """True when the volume is in a stable state within secs (the hook's `settle`: in B the daemon's state is
        Appeared, or Mounted with its mount in the mount table; in A not mounted with no ntfs-3g left, or mounted with
        its ntfs-3g running; for 10 checks in a row, 1 s apart). A hook that fails or does not return within secs + 60
        s counts as not settled. Always True for a plain directory."""
        if self.plain:
            return True
        try:
            self._call("settle %d" % secs, timeout=secs + 60)
            return True
        except HookError:
            return False

    def remount(self, timeout=None):
        return self.mount("remount", timeout)

    def unmount(self):
        if not self.plain:
            self._call("unmount")

    def raw_targets(self, mib):
        """The baseline targets the hook prepares: [(name, path)], and [(name, reason)] for the ones it cannot make.
        The plain-directory mode has one target, a file in the directory."""
        if self.plain:
            return [("file", os.path.join(self.plain, "raw-file.bin"))], []
        ok, skipped = [], []
        for line in self._call("raw %d" % mib).splitlines():
            f = line.split(None, 2)
            if len(f) == 3 and f[0] == "TARGET":
                ok.append((f[1], f[2].strip()))
            elif len(f) >= 2 and f[0] == "SKIP":
                skipped.append((f[1], line.split(None, 2)[2].strip() if len(f) > 2 else ""))
        return ok, skipped

    def raw_done(self):
        if self.plain:
            try:
                os.unlink(os.path.join(self.plain, "raw-file.bin"))
            except OSError:
                pass
        else:
            self._call("rawdone")

    def pids(self):
        if self.plain:
            return []
        out = []
        for x in self._call("pids").split():
            if x.isdigit():
                out.append(int(x))
        return out


def block_pattern(seed, n):
    return random.Random(seed).getrandbits(8 * n).to_bytes(n, "little")


class Bench(object):
    def __init__(self, a):
        self.a = a
        self.env = Env(a.hook, a.dir, a.fake_mounts)
        self.sampler = Sampler(0.05 if IS_LINUX else 0.25)
        self.blk = a.block_kib * 1024
        self.base_block = block_pattern(a.seed, self.blk)
        self.rnd_buf = block_pattern(a.seed + 1, 4096)
        self.small_buf = block_pattern(a.seed + 2, a.small_kib * 1024)
        self.root = None
        self.seq_ok = False
        self.raw_names = []
        self.raw_skipped = []
        self.rep_secs = []
        self.on_rep = None
        self.results = []
        self.errors = []
        self.stalls = []
        self.aborted = None  # why the run stopped early (a stall that did not recover)
        self.retrying = False  # the group runs again after a stall
        self.interrupted = False
        self.orig_handlers = {}  # signal -> the handler before main's (restored on the first interrupt)

    # ---- helpers
    def path(self, *p):
        return os.path.join(self.root, *p)

    def mount_root(self, remount=False, phase=None, timeout=None):
        """phase: the phase the remount is for, named in a stall record when the hook fails; timeout: of the hook call
        (default Env.TIMEOUT). The makedirs after it is not bounded: on a stalled FUSE volume it can block."""
        try:
            mp = self.env.remount(timeout) if remount else self.env.mount(timeout=timeout)
        except HookError as e:
            e.phase = phase
            raise
        self.root = os.path.join(mp, "perfbench")
        os.makedirs(self.root, exist_ok=True)

    def block(self, i):
        return i.to_bytes(8, "little") + self.base_block[8:]

    def timed(self, rep, name, unit, count, fn, raw=False):
        """Run fn() once as phase `name` of repetition rep, with resource sampling. count is the amount of
        work in `unit` terms (MiB, ops, files, entries). fn may return the seconds its fsync took (fsync_s, part of
        the time). Errors become entries of the result, not exceptions."""
        rec = {"rep": rep, "phase": name, "unit": unit, "count": count}
        try:
            # never time a phase on the directory below a mount that is gone (it would measure the local disk)
            if not raw and not self.env.plain and not self.env.ismount(os.path.dirname(self.root)):
                raise HookError("the volume is not mounted at %s" % os.path.dirname(self.root))
            self.sampler.start([] if raw else self.env.pids())
            t0 = time.perf_counter()
            fs = fn()
            secs = time.perf_counter() - t0
            rec.update(self.sampler.stop())
            rec["secs"] = round(secs, 6)
            rec["rate"] = round(count / secs, 3) if secs > 0 else None
            if fs is not None:
                rec["fsync_s"] = round(fs, 6)
        except Exception as e:  # noqa: BLE001 - recorded, the run goes on to the next phase or repetition
            try:
                self.sampler.stop()
            except Exception:  # noqa: BLE001
                pass
            rec["error"] = "%s: %s" % (type(e).__name__, e)
            if isinstance(e, HookError):
                rec["hook_error"] = True
                rec["hook_s"] = e.hook_s
            self.errors.append("rep %d %s: %s" % (rep, name, rec["error"]))
        self.results.append(rec)
        sys.stderr.write("perf: rep %d %-22s %s\n" % (rep, name, ("ERROR " + rec["error"]) if "error" in rec else
                                                       "%.3f s (fsync %s s), %s %s, worker cpu %s s, sys cpu %s s" % (
                                                           rec["secs"], rec.get("fsync_s"), rec["rate"], unit,
                                                           rec.get("worker_cpu_s"), rec.get("sys_cpu_s"))))
        return "error" not in rec

    def fsync_timed(self, fd):
        t = time.perf_counter()
        os.fsync(fd)
        return time.perf_counter() - t

    def skipped(self, rep, name, unit, count, why):
        rec = {"rep": rep, "phase": name, "unit": unit, "count": count, "error": "skipped: " + why}
        self.results.append(rec)
        self.errors.append("rep %d %s: %s" % (rep, name, rec["error"]))

    def not_run(self, rep, name, unit, count):
        """A phase declared not runnable (--not-runnable): recorded with its reason, never run, not an error."""
        why = self.a.not_runnable[name]
        self.results.append({"rep": rep, "phase": name, "unit": unit, "count": count, "not_runnable": why})
        sys.stderr.write("perf: rep %d %-22s NOT RUNNABLE (not run): %s\n" % (rep, name, why))

    def failed(self, rep, name, unit, count, why):
        """A phase that cannot run (its input is missing): an error of the result, never a number."""
        rec = {"rep": rep, "phase": name, "unit": unit, "count": count, "error": why}
        self.results.append(rec)
        self.errors.append("rep %d %s: %s" % (rep, name, why))
        sys.stderr.write("perf: rep %d %-22s ERROR %s\n" % (rep, name, why))

    def dirsync(self, d):
        fd = os.open(d, os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def mount_state(self):
        """For an error message: whether the volume below the bench directory is still mounted."""
        if self.env.plain or not self.root:
            return ""
        mp = os.path.dirname(self.root)
        return "; %s is %s" % (mp, "still mounted" if self.env.ismount(mp) else "NOT mounted any more")

    def untimed(self, what, fn):
        """A step around a timed phase (making or removing its files): an OSError names the step and the mount
        state, not only the errno (`[Errno 2] No such file or directory` alone does not say which call failed)."""
        try:
            return fn()
        except OSError as e:
            raise PhaseError("%s: %s%s" % (what, e, self.mount_state()))

    def note(self, rep, what, count, secs):
        """The rate of an untimed step on stderr (not a phase of the result)."""
        sys.stderr.write("perf: rep %d %s in %.3f s, %.1f per second\n" % (
            rep, what, secs, count / secs if secs > 0 else float("inf")))

    # ---- phases
    def seq(self, rep):
        a = self.a
        nblk = a.seq_mib * MIB // self.blk
        f = self.path("seq.bin")
        expect = 0
        for i in range(nblk):
            expect = zlib.crc32(self.block(i), expect)

        def write():
            fd = os.open(f, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o644)
            try:
                for i in range(nblk):
                    b = self.block(i)
                    if os.write(fd, b) != len(b):
                        raise PhaseError("short write")
                return self.fsync_timed(fd)
            finally:
                os.close(fd)

        def read():
            crc = 0
            fd = os.open(f, os.O_RDONLY)
            try:
                total = 0
                while True:
                    b = os.read(fd, self.blk)
                    if not b:
                        break
                    if a.fault == "corrupt-read" and total == 0:
                        b = bytes([b[0] ^ 1]) + b[1:]
                    if a.fault == "short-read" and total >= self.blk and total + len(b) >= nblk * self.blk // 2:
                        break
                    crc = zlib.crc32(b, crc)
                    total += len(b)
            finally:
                os.close(fd)
            if total != nblk * self.blk:
                raise PhaseError("read %d bytes, wrote %d" % (total, nblk * self.blk))
            if crc != expect:
                raise PhaseError("checksum of the data read differs from the data written")

        ok = self.timed(rep, "seq_write", "MiB/s", nblk * self.blk / float(MIB), write)
        self.seq_ok = ok
        if not ok:
            self.skipped(rep, "seq_read", "MiB/s", nblk * self.blk / float(MIB), "seq_write failed")
            return False
        self.mount_root(True, "seq_read")
        return self.timed(rep, "seq_read", "MiB/s", nblk * self.blk / float(MIB), read)

    def rnd(self, rep):
        a = self.a
        f = self.path("seq.bin")
        nblk = a.seq_mib * MIB // 4096 if a.rnd_mib is None else a.rnd_mib * MIB // 4096
        ops = min(a.rnd_ops, nblk)
        if not self.seq_ok:
            self.skipped(rep, "rnd_write", "ops/s", ops, "seq_write failed, the file of the random phases is missing")
            self.skipped(rep, "rnd_read", "ops/s", ops, "seq_write failed, the file of the random phases is missing")
            return False
        rng = random.Random(a.seed + 10 + rep)
        offs = [o * 4096 for o in rng.sample(range(nblk), ops)]
        rorder = list(range(ops))
        rng.shuffle(rorder)

        def buf(i):
            return i.to_bytes(8, "little") + self.rnd_buf[8:]

        def write():
            fd = os.open(f, os.O_RDWR)
            try:
                for i, o in enumerate(offs):
                    if os.pwrite(fd, buf(i), o) != 4096:
                        raise PhaseError("short write")
                return self.fsync_timed(fd)
            finally:
                os.close(fd)

        def read():
            fd = os.open(f, os.O_RDONLY)
            try:
                for i in rorder:
                    b = os.pread(fd, 4096, offs[i])
                    if a.fault == "corrupt-read" and i == rorder[0]:
                        b = bytes([b[0] ^ 1]) + b[1:]
                    if b != buf(i):
                        raise PhaseError("content at offset %d differs from what was written" % offs[i])
            finally:
                os.close(fd)

        self.need_mount("rnd_write")
        if self.retrying:
            # a retry after a stall: the file seq_write wrote must still be there (a loss would be hidden by the
            # truncate below, and rnd_write would run on a sparse file), and it is read once, untimed, so that the retry
            # starts warm like a normal rnd_write after seq_read
            try:
                size = os.path.getsize(f)
                why = None if size >= a.seq_mib * MIB else (
                    "rnd retry: the file of the sequential phase has %d bytes after the stall, %d were written" % (
                        size, a.seq_mib * MIB))
            except OSError as e:
                why = "rnd retry: the file of the sequential phase is gone after the stall: %s" % e
            if why:
                # a data error of this repetition: both phases say why they have no number (never a sparse file)
                self.failed(rep, "rnd_write", "ops/s", ops, why)
                self.failed(rep, "rnd_read", "ops/s", ops, why)
                return False

            def warm():
                with open(f, "rb") as fh:
                    while fh.read(self.blk):
                        pass

            self.untimed("rnd retry: warm read of seq.bin", warm)
        # the file of the sequential phase is the file of the random phases (it is rewritten in place)
        if not os.path.exists(f):
            with open(f, "wb") as fh:
                fh.truncate(nblk * 4096)
        elif os.path.getsize(f) < nblk * 4096:
            os.truncate(f, nblk * 4096)
        ok = self.timed(rep, "rnd_write", "ops/s", ops, write)
        if not ok:
            return False
        self.mount_root(True, "rnd_read")
        f = self.path("seq.bin")
        return self.timed(rep, "rnd_read", "ops/s", ops, read)

    def small(self, rep):
        a = self.a
        n = a.small_files
        d = self.path("small")
        self.need_mount("small_create")
        os.makedirs(d, exist_ok=True)

        def content(i):
            return i.to_bytes(8, "little") + self.small_buf[8:]

        def dirsync():
            fd = os.open(d, os.O_RDONLY)
            try:
                return self.fsync_timed(fd)
            finally:
                os.close(fd)

        def create():
            for i in range(n):
                fd = os.open(os.path.join(d, "f%06d" % i), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
                try:
                    b = content(i)
                    if os.write(fd, b) != len(b):
                        raise PhaseError("short write")
                finally:
                    os.close(fd)
            return dirsync()

        def stat():
            for i in range(n):
                st = os.stat(os.path.join(d, "f%06d" % i))
                if st.st_size != len(self.small_buf):
                    raise PhaseError("size of f%06d is %d" % (i, st.st_size))

        def read():
            for i in range(n):
                with open(os.path.join(d, "f%06d" % i), "rb") as fh:
                    b = fh.read()
                if a.fault == "corrupt-read" and i == 0:
                    b = bytes([b[0] ^ 1]) + b[1:]
                if b != content(i):
                    raise PhaseError("content of f%06d differs" % i)

        def delete():
            for i in range(n):
                os.unlink(os.path.join(d, "f%06d" % i))
            fs = dirsync()
            if os.listdir(d):
                raise PhaseError("files left after the delete")
            return fs

        if not self.timed(rep, "small_create", "files/s", n, create):
            self.skipped(rep, "small_stat", "files/s", n, "small_create failed")
            self.skipped(rep, "small_read", "files/s", n, "small_create failed")
            self.skipped(rep, "small_delete", "files/s", n, "small_create failed")
            return False
        if not self.timed(rep, "small_stat", "files/s", n, stat):
            return False
        self.mount_root(True, "small_read")
        d = self.path("small")
        ok = self.timed(rep, "small_read", "files/s", n, read)
        if not ok:
            return False
        ok = self.timed(rep, "small_delete", "files/s", n, delete)
        os.rmdir(d)
        return ok

    def dirs(self, rep, n):
        if self.a.dirs_in_run:
            return self.dirs_in_run(rep, n)

        def where():
            return os.path.join(os.path.dirname(self.root), PREBUILT, "dir%d" % n)

        self.need_mount("dir%d" % n)  # a gone volume is a stall, not a directory missing in the image
        d = where()
        if not os.path.isdir(d):
            msg = ("the pre-built directory %s/dir%d is missing in the image: use an image made by tests/perf/run.sh "
                   "without --image (either --env, with these --dir-entries), or --dirs-in-run for a volume made "
                   "elsewhere (e.g. the hardware protocol)" % (PREBUILT, n))
            for ph in ("dir_%d_list" % n, "dir_%d_stat" % n):
                if ph in self.a.not_runnable:
                    self.not_run(rep, ph, "entries/s", n)
                else:
                    self.failed(rep, ph, "entries/s", n, msg)
            return False
        return self.list_phases(rep, n, where)

    def list_phases(self, rep, n, where):
        """The two timed phases of a directory of N entries, each after a remount (cold); where() is the path of the
        directory below the current mount. They only read: the directory is the same afterwards."""
        a = self.a
        want = dir_names(n)
        d = None

        def lst():
            got = os.listdir(d)
            if a.fault == "drop-entry":
                got = got[1:]
            if sorted(got) != want:
                raise PhaseError("listing has %d names, expected %d (or the names differ)" % (len(got), n))

        def lst_stat():
            got = os.listdir(d)
            if a.fault == "drop-entry":
                got = got[1:]
            for nm in got:
                os.stat(os.path.join(d, nm))
            if len(got) != n:
                raise PhaseError("listing has %d names, expected %d" % (len(got), n))

        oks = []
        for ph, fn in (("dir_%d_list" % n, lst), ("dir_%d_stat" % n, lst_stat)):
            if ph in a.not_runnable:
                self.not_run(rep, ph, "entries/s", n)
                continue
            self.mount_root(True, ph)
            d = where()
            oks.append(self.timed(rep, ph, "entries/s", n, fn))
        return all(oks)

    def dirs_in_run(self, rep, n):
        """--dirs-in-run (diagnosis only): make the N files, list, remove them."""
        a = self.a
        d = self.path("dir%d" % n)
        names = dir_names(n)
        t0 = time.perf_counter()
        self.need_mount("dir%d setup" % n)
        self.untimed("dir%d setup: mkdir" % n, lambda: os.makedirs(d, exist_ok=True))

        def mk(nm):
            if a.fault == "dir-setup" and n == a.dir_entries[0] and nm == names[-1]:
                raise OSError(errno.ENOENT, os.strerror(errno.ENOENT))
            os.close(os.open(os.path.join(d, nm), os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644))

        for i, nm in enumerate(names):
            self.untimed("dir%d setup: create %s (%d of %d)" % (n, nm, i + 1, n), lambda: mk(nm))
        self.untimed("dir%d setup: fsync of the directory" % n, lambda: self.dirsync(d))
        self.note(rep, "dir%d setup: %d files made" % (n, n), n, time.perf_counter() - t0)
        ok = self.list_phases(rep, n, lambda: self.path("dir%d" % n))
        d = self.path("dir%d" % n)
        t0 = time.perf_counter()
        for i, nm in enumerate(names):
            self.untimed("dir%d teardown: unlink %s (%d of %d)" % (n, nm, i + 1, n),
                         lambda: os.unlink(os.path.join(d, nm)))
        self.untimed("dir%d teardown: rmdir" % n, lambda: os.rmdir(d))
        self.note(rep, "dir%d teardown: %d files removed" % (n, n), n, time.perf_counter() - t0)
        return ok

    def clean_root(self):
        if self.root and os.path.isdir(self.root):
            shutil.rmtree(self.root, ignore_errors=True)

    # ---- the baseline: the same block sizes on what the file system sits on (a scratch target the hook makes; the
    # image of the file system is never written). Read phases are best-effort cold: posix_fadvise(DONTNEED) on Linux,
    # F_NOCACHE on macOS; the device or image file below keeps its own cache.
    def raw(self, rep, name, path):
        a = self.a
        nblk = a.seq_mib * MIB // self.blk
        expect = 0
        for i in range(nblk):
            expect = zlib.crc32(self.block(i), expect)
        nr = a.seq_mib * MIB // 4096 if a.rnd_mib is None else a.rnd_mib * MIB // 4096
        ops = min(a.rnd_ops, nr)
        rng = random.Random(a.seed + 10 + rep)
        offs = [o * 4096 for o in rng.sample(range(nr), ops)]
        rorder = list(range(ops))
        rng.shuffle(rorder)

        def buf(i):
            return i.to_bytes(8, "little") + self.rnd_buf[8:]

        def cold(fd):
            try:
                if IS_LINUX:
                    os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
                else:
                    import fcntl
                    fcntl.fcntl(fd, 48, 1)  # F_NOCACHE
            except (OSError, AttributeError, ImportError):
                pass

        def seq_write():
            fd = os.open(path, os.O_WRONLY | os.O_CREAT)
            try:
                for i in range(nblk):
                    b = self.block(i)
                    if os.write(fd, b) != len(b):
                        raise PhaseError("short write")
                return self.fsync_timed(fd)
            finally:
                os.close(fd)

        def seq_read():
            fd = os.open(path, os.O_RDONLY)
            try:
                cold(fd)
                crc = 0
                for i in range(nblk):
                    b = os.read(fd, self.blk)
                    if a.fault == "corrupt-read" and i == 0:
                        b = bytes([b[0] ^ 1]) + b[1:]
                    crc = zlib.crc32(b, crc)
                    if len(b) != self.blk:
                        raise PhaseError("short read")
            finally:
                os.close(fd)
            if crc != expect:
                raise PhaseError("checksum of the data read differs from the data written")

        def rnd_write():
            fd = os.open(path, os.O_RDWR)
            try:
                for i, o in enumerate(offs):
                    if os.pwrite(fd, buf(i), o) != 4096:
                        raise PhaseError("short write")
                return self.fsync_timed(fd)
            finally:
                os.close(fd)

        def rnd_read():
            fd = os.open(path, os.O_RDONLY)
            try:
                cold(fd)
                for i in rorder:
                    b = os.pread(fd, 4096, offs[i])
                    if a.fault == "corrupt-read" and i == rorder[0]:
                        b = bytes([b[0] ^ 1]) + b[1:]
                    if b != buf(i):
                        raise PhaseError("content at offset %d differs from what was written" % offs[i])
            finally:
                os.close(fd)

        mb = nblk * self.blk / float(MIB)
        pre = "raw_%s_" % name
        if self.timed(rep, pre + "seq_write", "MiB/s", mb, seq_write, raw=True):
            self.timed(rep, pre + "seq_read", "MiB/s", mb, seq_read, raw=True)
        else:
            self.skipped(rep, pre + "seq_read", "MiB/s", mb, "seq_write failed")
        if self.timed(rep, pre + "rnd_write", "ops/s", ops, rnd_write, raw=True):
            self.timed(rep, pre + "rnd_read", "ops/s", ops, rnd_read, raw=True)
        else:
            self.skipped(rep, pre + "rnd_read", "ops/s", ops, "rnd_write failed")

    def reset_group(self, name):
        """Before a retry, untimed and after the remount: put back the state a normal repetition starts the group from.
        seq: no seq.bin (a normal repetition starts from an empty perfbench). small, and dirN with --dirs-in-run: no
        directory (its files are made with O_EXCL). rnd keeps seq.bin: the failed attempt wrote the same blocks at the
        same offsets as the retry will (same seed per repetition), so the file is in the state rnd_write starts from;
        removing it would leave a sparse file and change what rnd_write measures. Only below `perfbench`; the pre-built
        directories are never touched."""
        if name == "seq":
            try:
                os.unlink(self.path("seq.bin"))
            except FileNotFoundError:
                pass
        if name == "small" or (name.startswith("dir") and self.a.dirs_in_run):
            d = self.path(name)
            if os.path.isdir(d):
                shutil.rmtree(d)

    def mounted(self):
        """Whether the volume below the bench directory is mounted (always for a plain directory)."""
        return self.env.plain or (self.root is not None and self.env.ismount(os.path.dirname(self.root)))

    def need_mount(self, phase):
        """Before an untimed step that writes (a setup of a group): never write below a mount point that is gone."""
        if not self.mounted():
            raise HookError("the volume is not mounted at %s" % os.path.dirname(self.root), phase=phase)

    def save(self):
        if self.on_rep:
            self.on_rep(False)

    def on_interrupt(self):
        """SIGINT or SIGTERM (main makes SIGTERM raise KeyboardInterrupt): the original handlers come back first, so a
        second signal acts as it would without the bench (SIGTERM: the process ends at once, a hook call then running
        is left behind); the run is aborted, and every stall record that is still open says why."""
        if not self.interrupted:
            self.interrupted = True
            for sig, h in self.orig_handlers.items():
                signal.signal(sig, h)
        if not self.aborted:
            self.abort("interrupted by a signal")
        for st in self.stalls:
            if not st.get("recovered") and "no_retry" not in st:
                st["no_retry"] = "interrupted by a signal"

    def abort(self, why):
        self.aborted = why
        self.errors.append("run aborted: %s" % why)
        sys.stderr.write("perf: run aborted: %s\n" % why)

    def wait_back(self, st, t_start):
        """After a stall: settle, then remount. In B `settle` also accepts the stalled volume (state Mounted, its mount
        still in the table: criterion run 1), so "settled" does not mean the stall has cleared; a remount that fails
        again right after a settle means it goes on: back off (--stall-backoff: first FIRST s, then MAX s, never past
        the time left), settle again, remount again; this is not a retry. Bounded by --stall-wait for this stall and
        by --max-wall; less than 12 s left (a settle needs 10) is no time left, and a back-off that would not leave those
        12 s ends the wait at once.
        The remount after a settle gets max(time left, 120 s). Returns None when the volume is back
        and mounted, or why not."""
        a = self.a
        t0 = time.time()
        first, most = a.stall_backoff

        def left():
            x = a.stall_wait - (time.time() - t0)
            if a.max_wall:
                x = min(x, a.max_wall - (time.time() - t_start))
            return x

        def done(why):
            st["wait_s"] = round(time.time() - t0, 1)
            return why

        def out_of_time(backoff=False):
            # the message names the limit that binds: the wall limit when it leaves no more than --stall-wait does;
            # backoff: some time is still left, but not enough for the next back-off and a settle
            more = " (the next back-off would pass it)" if backoff else ""
            if a.max_wall and a.max_wall - (time.time() - t_start) <= a.stall_wait - (time.time() - t0):
                return done("no wall time left to wait" + more)
            return done("the volume did not come back within the %d s of --stall-wait%s" % (a.stall_wait, more))

        while True:
            if left() < 12:
                return out_of_time()
            st["settle_rounds"] += 1
            secs = int(left())
            ok = self.env.settle(secs)
            st["wait_s"] = round(time.time() - t0, 1)
            if not ok:
                st["settled"] = False
                return done("the volume did not settle within %d s" % secs)
            st["settled"] = True
            try:
                self.mount_root(True, "remount after the settle", timeout=min(Env.TIMEOUT, max(int(left()), 120)))
                return done(None)
            except (HookError, OSError) as e:
                st["remount_failures"].append("%s: %s (%s s)" % (type(e).__name__, e, getattr(e, "hook_s", None)))
                # a full back-off must leave the 12 s a settle needs; when it does not, the wait is over now (a
                # shorter pause would only end the same way after it)
                pause = first if len(st["remount_failures"]) == 1 else most
                if pause > left() - 12:
                    return out_of_time(True)
                st["wait_s"] = round(time.time() - t0, 1)
                sys.stderr.write("perf: the remount after the settle failed (%s): the stall goes on; next settle in "
                                 "%.0f s\n" % (e, pause))
                self.save()
                time.sleep(pause)

    def group(self, rep, name, fn, t_start):
        """One phase group of a repetition, with the stall recovery of the module text."""
        a = self.a
        attempt = 0
        while True:
            attempt += 1
            mark, emark = len(self.results), len(self.errors)
            stall = None
            other = False
            self.retrying = attempt > 1
            try:
                if attempt > 1:
                    self.reset_group(name)
                fn(rep)
            except HookError as e:
                stall = (e.phase or "?", "%s: %s" % (type(e).__name__, e), e.hook_s)
                self.errors.append("rep %d %s: %s" % (rep, name, stall[1]))
            except Exception as e:  # noqa: BLE001 - recorded, the run goes on with the next group
                other = True
                self.errors.append("rep %d %s: %s: %s" % (rep, name, type(e).__name__, e))
                sys.stderr.write("perf: rep %d %s: %s\n" % (rep, name, e))
            if stall is None:
                for r in self.results[mark:]:
                    if r.get("hook_error"):
                        stall = (r["phase"], r["error"], r.get("hook_s"))
                        break
            if stall is None:
                if attempt > 1:
                    for st in self.stalls:
                        if st["rep"] == rep and st["group"] == name and st["retry"]:
                            st["recovered"] = len(self.errors) == emark
                            if not st["recovered"]:
                                st["no_retry"] = "the retry failed: " + self.errors[emark]
                            elif st.get("no_retry") == "the retry stalled again":
                                del st["no_retry"]  # a later retry of the group finished: it recovered
                    self.save()
                return
            # an error that is not the hook's (wrong data, a failed step): that attempt is never discarded
            data_err = other or any("error" in r and not r.get("hook_error") and not r["error"].startswith("skipped: ")
                                    for r in self.results[mark:])
            phase, err, hook_s = stall
            st = {"rep": rep, "group": name, "phase": phase, "error": err, "hook_s": hook_s, "wait_s": 0.0,
                  "settled": False, "settle_rounds": 0, "remount_failures": [], "attempt": attempt, "retry": 0,
                  "discarded": [], "recovered": False}
            for old in self.stalls:
                if old["rep"] == rep and old["group"] == name and old["retry"] and "no_retry" not in old:
                    old["no_retry"] = "the retry stalled again"
            self.stalls.append(st)
            sys.stderr.write("perf: rep %d %s: STALL in %s (attempt %d, hook step %s s): %s\n" % (
                rep, name, phase, attempt, hook_s, err))
            if attempt > a.stall_retries and not data_err:
                st["no_retry"] = "the %d retries are used up" % a.stall_retries
                self.errors.append("rep %d %s: stall in %s not recovered: %s" % (rep, name, phase, st["no_retry"]))
                self.abort("rep %d %s: %s" % (rep, name, st["no_retry"]))
                self.save()
                return
            self.save()  # a kill during the wait keeps the stall record
            why = self.wait_back(st, t_start)
            if why is None and data_err:
                why = "a data error in the same attempt"
            elif why is None and a.max_wall and time.time() - t_start > a.max_wall:
                why = "the wall limit of %d s has passed" % a.max_wall
            if why:
                st["no_retry"] = why
                self.errors.append("rep %d %s: stall in %s not recovered: %s" % (rep, name, phase, why))
                sys.stderr.write("perf: rep %d %s: STALL not recovered after %.0f s: %s\n" % (rep, name, st["wait_s"], why))
                if why != "a data error in the same attempt":
                    self.abort("rep %d %s: %s" % (rep, name, why))
                self.save()
                return
            # the failed attempt is not a result: its samples and errors go to the stall record only
            st["retry"] = attempt
            st["discarded"] = [r["phase"] for r in self.results[mark:]]
            st["discarded_samples"] = self.results[mark:]
            st["discarded_errors"] = self.errors[emark:]
            del self.results[mark:]
            del self.errors[emark:]
            sys.stderr.write("perf: rep %d %s: retry %d after %.0f s (discarded: %s)\n" % (
                rep, name, attempt, st["wait_s"], ", ".join(st["discarded"]) or "nothing"))
            self.save()

    def fresh_root(self):
        """An empty bench directory, only on the mounted volume (never on the local disk below a mount point that is
        gone); a volume that is not mounted is mounted once (a failure is not retried: the run is aborted)."""
        if not self.mounted():
            try:
                self.mount_root()
            except Exception as e:  # noqa: BLE001
                self.abort("the volume is not mounted and the mount failed: %s" % e)
                return False
        try:
            self.clean_root()
            os.makedirs(self.root, exist_ok=True)
        except OSError as e:
            self.abort("the bench directory cannot be made: %s%s" % (e, self.mount_state()))
            return False
        return True

    def skip_rest(self, rep, names):
        for nm in names:
            self.errors.append("rep %d %s: skipped: the run was aborted" % (rep, nm))

    def run(self):
        a = self.a
        t_start = time.time()
        try:
            self.start_and_loop(t_start)
        except KeyboardInterrupt:  # SIGINT, or SIGTERM (main installs a handler that raises it)
            # limit: a second SIGINT inside on_interrupt (or an except body here) skips the clean-up below; main
            # still writes the result
            self.on_interrupt()
        except Exception as e:  # noqa: BLE001 - recorded; the unmount, the baseline clean-up and the result still run
            self.abort("unexpected %s: %s" % (type(e).__name__, e))
        # the clean-up: a signal during a step ends that step (its hook call is killed) and the next one runs
        for what, fn in (("unmount", self.env.unmount), ("rawdone", self.env.raw_done)):  # the unmount is not retried
            try:
                fn()
            except KeyboardInterrupt:
                self.on_interrupt()
                self.errors.append("%s: interrupted by a signal" % what)
            except Exception as e:  # noqa: BLE001
                self.errors.append("%s: %s" % (what, e))

    def start_and_loop(self, t_start):
        a = self.a
        mib = max(a.seq_mib, a.rnd_mib or 0) + 16
        try:
            targets, self.raw_skipped = self.env.raw_targets(mib)
        except Exception as e:  # noqa: BLE001
            targets = []
            self.errors.append("baseline targets: %s" % e)
        self.raw_names = [n for n, _p in targets]
        try:
            self.mount_root()  # the first mount is not retried
        except Exception as e:  # noqa: BLE001
            self.abort("the first mount failed: %s" % e)
        for rep in range(1, a.reps + 1):
            if self.aborted:
                self.errors.append("repetitions %d..%d skipped: the run was aborted" % (rep, a.reps))
                break
            t_rep = time.time()
            steps = [("raw_" + name, lambda r, name=name, path=path: self.raw(r, name, path)) for name, path in targets]
            steps.append(("prepare", None))
            steps += [("seq", self.seq), ("rnd", self.rnd), ("small", self.small)]
            for n in a.dir_entries:
                steps.append(("dir%d" % n, lambda r, n=n: self.dirs(r, n)))
            self.seq_ok = False
            for k, (nm, fn) in enumerate(steps):
                if self.aborted:
                    self.skip_rest(rep, [x for x, _f in steps[k:] if x != "prepare"])
                    break
                if fn is None:
                    self.fresh_root()
                    continue
                self.group(rep, nm, fn, t_start)
                try:
                    if nm == "rnd":
                        os.unlink(self.path("seq.bin"))
                except OSError:
                    pass
            if self.mounted():
                self.clean_root()
            self.rep_secs.append(time.time() - t_rep)
            done = time.time() - t_start
            if rep == 1:
                sys.stderr.write("perf: repetition 1 took %.0f s; estimate for %d repetitions: %.0f s\n" % (
                    self.rep_secs[0], a.reps, self.rep_secs[0] * a.reps))
            self.save()
            if not self.aborted and a.max_wall and rep < a.reps and done / rep * (rep + 1) > a.max_wall:
                self.errors.append("stopped after %d of %d repetitions: the next would pass the wall limit of %d s" % (
                    rep, a.reps, a.max_wall))
                sys.stderr.write("perf: %s\n" % self.errors[-1])
                break


def summarize(results, reps, expect_phases):
    phases = {}
    for name in expect_phases:
        nr = [r for r in results if r["phase"] == name and "not_runnable" in r]
        rs = [r for r in results if r["phase"] == name and "error" not in r and "not_runnable" not in r]
        errs = [r for r in results if r["phase"] == name and "error" in r]
        p = {"unit": None, "n": len(rs), "reps": reps, "errors": [r["error"] for r in errs]}
        if nr:
            p["unit"] = nr[0]["unit"]
            p["count"] = nr[0]["count"]
            p["not_runnable"] = nr[0]["not_runnable"]
        if rs:
            p["unit"] = rs[0]["unit"]
            rates = [r["rate"] for r in rs]
            secs = [r["secs"] for r in rs]
            p["count"] = rs[0]["count"]
            p["median"] = round(statistics.median(rates), 3)
            p["min"] = min(rates)
            p["max"] = max(rates)
            p["secs_median"] = round(statistics.median(secs), 4)
            fv = [r["fsync_s"] for r in rs if r.get("fsync_s") is not None]
            p["fsync_s"] = round(statistics.median(fv), 4) if fv else None
            for k in ("worker_cpu_s", "module_cpu_s", "helper_cpu_s", "sys_cpu_s"):
                v = [r[k] for r in rs if r.get(k) is not None]
                p[k] = round(statistics.median(v), 3) if v else None
            for k in ("worker_rss_kib", "module_rss_kib", "helper_rss_kib"):
                v = [r[k] for r in rs if r.get(k) is not None]
                p[k] = max(v) if v else None
        phases[name] = p
    return phases


def parse_args(argv):
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out", required=True)
    ap.add_argument("--hook")
    ap.add_argument("--dir")
    ap.add_argument("--label", default="")
    ap.add_argument("--reps", type=int, default=5)
    ap.add_argument("--seq-mib", type=int, default=256)
    ap.add_argument("--block-kib", type=int, default=1024)
    ap.add_argument("--rnd-mib", type=int, default=None, help="size of the file of the random phases (default: --seq-mib)")
    ap.add_argument("--rnd-ops", type=int, default=16384)
    ap.add_argument("--small-files", type=int, default=2000)
    ap.add_argument("--small-kib", type=int, default=4)
    ap.add_argument("--dir-entries", default="10000")
    ap.add_argument("--seed", type=int, default=20260)
    ap.add_argument("--meta", action="append", default=[], help="KEY=VALUE recorded in the result (versions, image hash)")
    ap.add_argument("--max-wall", type=int, default=0, help="stop after a repetition when the next would pass this many seconds")
    ap.add_argument("--emit-json", action="store_true", help="print `PERF-JSON {...}` on stdout after every repetition")
    ap.add_argument("--dirs-in-run", action="store_true",
                    help="make and remove the directories of the directory phases in the run (diagnosis, or a volume "
                         "made elsewhere; the default lists the directories pre-built in the image)")
    ap.add_argument("--not-runnable", action="append", default=[], metavar="PHASE",
                    help="a directory phase (dir_N_list, dir_N_stat) that is never run, recorded as not runnable")
    ap.add_argument("--not-runnable-reason", help="why the --not-runnable phases cannot run (one text for all)")
    ap.add_argument("--not-runnable-reason-hex", help="the same text, hex of its UTF-8 bytes")
    ap.add_argument("--stall-wait", type=int, default=3600,
                    help="after a hook failure (a remount stall), wait up to this many seconds (at least 12) for the "
                         "volume to come back")
    ap.add_argument("--stall-retries", type=int, default=2,
                    help="run a phase group of a repetition again at most this many times after a stall")
    ap.add_argument("--stall-backoff", default="60,300", metavar="FIRST,MAX",
                    help="seconds to wait after the first and every later remount that fails after a settle")
    ap.add_argument("--fake-mounts", action="store_true", help=argparse.SUPPRESS)  # self-test: a directory is a mount
    ap.add_argument("--fault", choices=("corrupt-read", "short-read", "drop-entry", "dir-setup"))
    a = ap.parse_args(argv)
    if bool(a.hook) == bool(a.dir):
        ap.error("exactly one of --hook and --dir")
    if a.fault == "dir-setup" and not a.dirs_in_run:
        ap.error("--fault dir-setup needs --dirs-in-run")
    try:
        a.dir_entries = [int(x) for x in a.dir_entries.split(",") if x]
    except ValueError:
        ap.error("--dir-entries is a comma separated list of numbers")
    for k in ("reps", "seq_mib", "block_kib", "rnd_ops", "small_files", "small_kib", "stall_wait"):
        if getattr(a, k) < 1:
            ap.error("--%s must be positive" % k.replace("_", "-"))
    if a.stall_wait < 12:
        ap.error("--stall-wait must be at least 12 s (a settle needs 10 checks 1 s apart)")
    if a.stall_retries < 0:
        ap.error("--stall-retries must not be negative")
    try:
        a.stall_backoff = [float(x) for x in a.stall_backoff.split(",")]
        assert len(a.stall_backoff) == 2 and min(a.stall_backoff) >= 0
    except (ValueError, AssertionError):
        ap.error("--stall-backoff is FIRST,MAX in seconds")
    if a.seq_mib * MIB % (a.block_kib * 1024):
        ap.error("--seq-mib must be a multiple of the block size")
    why = a.not_runnable_reason
    if a.not_runnable_reason_hex is not None:
        if why is not None:
            ap.error("--not-runnable-reason and --not-runnable-reason-hex exclude each other")
        try:
            why = bytes.fromhex(a.not_runnable_reason_hex).decode("utf-8")
        except ValueError:
            ap.error("--not-runnable-reason-hex is not hex of UTF-8 text")
    allowed = set()
    for n in a.dir_entries:
        allowed.update(("dir_%d_list" % n, "dir_%d_stat" % n))
    for ph in a.not_runnable:
        if ph not in allowed:
            ap.error("--not-runnable %s: not a directory phase of this run (one of: %s)" % (ph, ", ".join(sorted(allowed))))
    if a.not_runnable and not (why or "").strip():
        ap.error("--not-runnable needs --not-runnable-reason")
    if why is not None and not a.not_runnable:
        ap.error("--not-runnable-reason without --not-runnable")
    a.not_runnable = {ph: why.strip() for ph in sorted(set(a.not_runnable))}
    return a


def build_doc(a, b, started, t0, complete):
    expect = ["seq_write", "seq_read", "rnd_write", "rnd_read", "small_create", "small_stat", "small_read",
              "small_delete"]
    for n in a.dir_entries:
        expect += ["dir_%d_list" % n, "dir_%d_stat" % n]
    for t in b.raw_names:
        expect += ["raw_%s_%s" % (t, k) for k in ("seq_write", "seq_read", "rnd_write", "rnd_read")]
    return {"schema": SCHEMA, "label": a.label, "started": started, "wall_s": round(time.time() - t0, 1),
            "complete": bool(complete),
            "platform": {"system": platform.system(), "release": platform.release(), "machine": platform.machine(),
                         "python": platform.python_version(), "cpus": os.cpu_count()},
            "params": {"reps": a.reps, "seq_mib": a.seq_mib, "block_kib": a.block_kib,
                       "rnd_mib": a.rnd_mib if a.rnd_mib is not None else a.seq_mib, "rnd_ops": a.rnd_ops,
                       "small_files": a.small_files, "small_kib": a.small_kib, "dir_entries": a.dir_entries,
                       "seed": a.seed, "fault": a.fault, "dirs_mode": "in-run" if a.dirs_in_run else "prebuilt",
                       "not_runnable": a.not_runnable, "stall_wait": a.stall_wait, "stall_retries": a.stall_retries,
                       "stall_backoff": a.stall_backoff},
            "raw_targets": b.raw_names, "raw_skipped": [list(x) for x in b.raw_skipped],
            "meta": dict(m.split("=", 1) for m in a.meta if "=" in m),
            "phases": summarize(b.results, a.reps, expect), "samples": b.results, "errors": b.errors,
            "stalls": b.stalls, "aborted": b.aborted}


def main(argv):
    a = parse_args(argv)
    b = Bench(a)
    started = time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime())
    t0 = time.time()

    def write(complete):
        doc = build_doc(a, b, started, t0, complete)
        tmp = a.out + ".tmp"
        with open(tmp, "w") as f:
            json.dump(doc, f, indent=1)
            f.write("\n")
        os.replace(tmp, a.out)
        if a.emit_json:
            sys.stdout.write("PERF-JSON " + json.dumps(doc, separators=(",", ":")) + "\n")
            sys.stdout.flush()
        return doc

    def on_term(_sig, _frame):
        raise KeyboardInterrupt("SIGTERM")

    # SIGTERM like Ctrl-C: the hook call in progress is killed (its process group), then the final unmount, the
    # baseline clean-up and the result write run. The first signal restores the original handlers: a second SIGTERM
    # ends the bench at once; a second SIGINT (when its handler raises) ends the step it hits and the clean-up goes on
    b.orig_handlers = {signal.SIGINT: signal.getsignal(signal.SIGINT), signal.SIGTERM: signal.getsignal(signal.SIGTERM)}
    signal.signal(signal.SIGTERM, on_term)
    b.on_rep = write
    try:
        b.run()
    except KeyboardInterrupt:  # between the steps of run(): handled the same way
        b.on_interrupt()
    # the result is written even when a signal hits the first write (the file is replaced whole, so it is written again)
    try:
        doc = write(not b.errors and len(set(r["rep"] for r in b.results)) == a.reps)
    except KeyboardInterrupt:
        b.on_interrupt()
        if a.emit_json:  # end a PERF-JSON line the signal cut, so the next one starts on a line of its own
            sys.stdout.write("\n")
            sys.stdout.flush()
        doc = write(False)
    ok = not b.errors and all(p["n"] == a.reps or "not_runnable" in p for p in doc["phases"].values())
    sys.stderr.write("perf: %s, %d error(s)\n" % ("done" if ok else "INCOMPLETE", len(b.errors)))
    if b.interrupted:
        return 130
    return 0 if ok else 1


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "make-dirs":
        if len(sys.argv) != 4 or not all(x.isdigit() for x in sys.argv[3].split(",") if x):
            sys.stderr.write("usage: bench.py make-dirs ROOT N,N\n")
            sys.exit(2)
        sizes = [int(x) for x in sys.argv[3].split(",") if x]
        if len(set(sizes)) != len(sizes):
            sys.stderr.write("bench.py make-dirs: a size is given twice: %s\n" % sys.argv[3])
            sys.exit(2)
        make_dirs(sys.argv[2], sizes)
        sys.exit(0)
    sys.exit(main(sys.argv[1:]))
