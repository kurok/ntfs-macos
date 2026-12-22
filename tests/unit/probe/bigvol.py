#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Run time of the probe on a volume with very many directory entries (T-M3-02 acceptance:
1,000,000 entries inside the daemon's 20 s probe limit) or very many directories (U-PROBE-BIG-02,
T-M7-39: the directory walk against the probe's 15 s budget).

Runs INSIDE Environment A (the container; vm/linux/run.sh), nothing on the host. It
  1. makes a sparse image file with mkntfs and mounts it with the pinned NTFS-3G (internal FUSE),
  2. creates N entries (empty files and directories) through the mount: layout "dirs" is 1000
     directories of N/1000 - 1 files each, layout "flat" one directory of N - 1 files, layout
     "manydirs" --dirs directories of 8 files each in a tree where no directory has more than 100
     sub-directories (most reads are then of directory records and indexes); half of the names are
     ASCII, half contain CJK characters (the NFC check then takes the table path),
  3. unmounts, hashes the image, runs the probe RUNS times (wall clock, peak memory of the children),
     hashes again,
  4. prints a JSON record and, with --out, writes it. The record holds the directories per second
     of the walk, from the probe's debug line ("name scan: N directories, ..., M ms").
--read-delay-us N passes the same option to the probe (probe_test only): N microseconds of sleep
for each libntfs-3g read that is not sequential, as a seek of a spinning disk. --expect unknown wants
the verdict `unknown` with NAMES_TIMED_OUT and no names, and a debug line that says the walk stopped
("not complete") after at least --min-dirs directories (the walk ran out of time).
Exit: 0 and the run time inside --limit-s, 1 over the limit or an unexpected verdict, 2 setup failure.
"""
import argparse
import hashlib
import json
import os
import re
import resource
import shutil
import subprocess
import sys
import time


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(8 << 20)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, **kw)
    return r.returncode, (r.stdout + r.stderr).decode(errors="replace").strip()


def name_for(i):
    # CJK on odd indexes, ASCII on even ones
    return ("文件-%06d.txt" if i % 2 else "file-%06d.txt") % i


MANYDIRS_FANOUT = 100  # sub-directories per directory at most
MANYDIRS_FILES = 8  # files per directory


def populate_manydirs(root, ndirs, log):
    # Directory k (0-based) is under the root for k < FANOUT, else under directory k // FANOUT - 1:
    # a breadth-first tree, each parent made before its children.
    t0 = time.monotonic()
    paths = []
    made = 0
    for k in range(ndirs):
        parent = root if k < MANYDIRS_FANOUT else paths[k // MANYDIRS_FANOUT - 1]
        d = os.path.join(parent, b"d%06d" % k)
        os.mkdir(d)
        paths.append(d)
        made += 1
        for i in range(MANYDIRS_FILES):
            os.close(os.open(os.path.join(d, name_for(i).encode()), os.O_CREAT | os.O_WRONLY, 0o644))
            made += 1
        if (k + 1) % 10000 == 0:
            log("created %d directories in %.0f s" % (k + 1, time.monotonic() - t0))
    return made, paths[-1] if paths else root


def populate(mnt, layout, n, log, ndirs=0):
    t0 = time.monotonic()
    root = os.fsencode(mnt)
    made = 0
    last = None
    if layout == "manydirs":
        made, last = populate_manydirs(root, ndirs, log)
    elif layout == "flat":
        d = os.path.join(root, b"flat")
        os.mkdir(d)
        last = d
        made += 1
        for i in range(n - 1):
            fd = os.open(os.path.join(d, name_for(i).encode()), os.O_CREAT | os.O_WRONLY, 0o644)
            os.close(fd)
            made += 1
            if made % 50000 == 0:
                log("created %d entries in %.0f s" % (made, time.monotonic() - t0))
    else:
        ndirs = 1000
        per = n // ndirs - 1
        for dno in range(ndirs):
            d = os.path.join(root, ("d%04d" % dno).encode())
            os.mkdir(d)
            last = d
            made += 1
            for i in range(per):
                fd = os.open(os.path.join(d, name_for(i).encode()), os.O_CREAT | os.O_WRONLY, 0o644)
                os.close(fd)
                made += 1
            if made % 50000 < per + 1:
                log("created %d entries in %.0f s" % (made, time.monotonic() - t0))
    return made, time.monotonic() - t0, last


def scan_numbers(line):
    """Directories listed, walk milliseconds and directories per second from the debug line."""
    m = re.search(r"name scan: (\d+) directories, .*, (\d+) ms$", line)
    if not m:
        return None, None, None
    dirs, ms = int(m.group(1)), int(m.group(2))
    return dirs, ms, round(dirs * 1000.0 / ms, 1) if ms > 0 else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--probe", required=True)
    ap.add_argument("--image", required=True, help="image file to create in the container")
    ap.add_argument("--layout", choices=["dirs", "flat", "manydirs"], default="dirs")
    ap.add_argument("--entries", type=int, default=1000000, help="layouts dirs and flat")
    ap.add_argument("--dirs", type=int, default=100000, help="layout manydirs: directories of 8 files")
    ap.add_argument("--read-delay-us", type=int, default=0, help="passed to the probe (probe_test only)")
    ap.add_argument("--expect", choices=["clean", "unknown"], default="clean",
                    help="unknown: the walk must run out of time (NAMES_TIMED_OUT, no names)")
    ap.add_argument("--min-dirs", type=int, default=0,
                    help="with --expect unknown: directories the walk must have listed before the budget ended")
    ap.add_argument("--size-gib", type=int, default=0, help="image size, default from the entry count")
    ap.add_argument("--runs", type=int, default=3)
    ap.add_argument("--limit-s", type=float, default=20.0)
    ap.add_argument("--keep", action="store_true")
    ap.add_argument("--plant-nfd", action="store_true", help="one NFD name in the last directory: the walk must find it")
    ap.add_argument("--out")
    a = ap.parse_args()

    def log(msg):
        print(msg, file=sys.stderr, flush=True)

    entries = a.dirs * (MANYDIRS_FILES + 1) if a.layout == "manydirs" else a.entries
    size = (a.size_gib or max(1, (entries * 6 // 1000000) + 1)) << 30
    mnt = a.image + ".mnt"
    os.makedirs(mnt, exist_ok=True)
    with open(a.image, "wb") as f:
        f.truncate(size)
    rc, msg = run(["mkntfs", "-F", "-Q", "-T", "-L", "bigvol", "-c", "4096", "-s", "512", a.image])
    if rc != 0:
        log(msg)
        return 2
    rc, msg = run(["ntfs-3g", a.image, mnt, "-o", "rw,norecover,big_writes,locale=C.UTF-8"])
    if rc != 0:
        log(msg)
        return 2
    try:
        made, secs, last = populate(mnt, a.layout, a.entries, log, a.dirs)
        if a.plant_nfd:
            # in the directory made last: the walk reaches it last
            name = "cafe\u0301-planted.txt".encode()
            os.close(os.open(os.path.join(last, name), os.O_CREAT | os.O_WRONLY, 0o644))
    finally:
        rc, msg = run(["umount", mnt])
        if rc != 0:
            log(msg)
    log("populated %d entries in %.0f s" % (made, secs))
    used = os.stat(a.image).st_blocks * 512
    h0 = sha256(a.image)
    runs = []
    verdict = None
    for r in range(a.runs):
        fd = os.open(a.image, os.O_RDONLY)
        cold = r % 2 == 0  # runs 1, 3, ...: the image's cached pages dropped first; run 2, ...: warm
        if cold:
            os.posix_fadvise(fd, 0, 0, os.POSIX_FADV_DONTNEED)
        t0 = time.monotonic()
        cmd = [a.probe, "--fd", str(fd), "--debug"]
        if a.read_delay_us:
            cmd += ["--read-delay-us", str(a.read_delay_us)]
        p = subprocess.run(cmd, pass_fds=(fd,), capture_output=True)
        dt = time.monotonic() - t0
        os.close(fd)
        rss = resource.getrusage(resource.RUSAGE_CHILDREN).ru_maxrss
        if p.returncode != 0:
            log("probe exit %d: %s" % (p.returncode, p.stderr[:200]))
            return 1
        verdict = json.loads(p.stdout)
        scan = [ln for ln in p.stderr.decode().splitlines() if "name scan:" in ln]
        dirs, walk_ms, dps = scan_numbers(scan[-1] if scan else "")
        runs.append({"seconds": round(dt, 3), "cold_cache": cold, "children_max_rss_kib": rss,
                     "scan": scan[-1] if scan else "", "dirs_listed": dirs, "walk_ms": walk_ms,
                     "dirs_per_second": dps})
        log("run %d (%s cache): %.2f s, state %s, %s directories per second"
            % (r + 1, "cold" if cold else "warm", dt, verdict["state"], dps))
    h1 = sha256(a.image)
    rec = {
        "layout": a.layout, "entries": made, "image_size_bytes": size, "image_allocated_bytes": used,
        "directories": a.dirs if a.layout == "manydirs" else None, "read_delay_us": a.read_delay_us,
        "populate_seconds": round(secs, 1), "runs": runs,
        "max_seconds": max(r["seconds"] for r in runs), "limit_seconds": a.limit_s,
        "dirs_per_second": min((r["dirs_per_second"] for r in runs if r["dirs_per_second"]), default=None),
        "image_sha256_before": h0, "image_sha256_after": h1, "image_unchanged": h0 == h1,
        "state": verdict["state"], "reason_codes": verdict["reason_codes"], "nonnfc_count": verdict["nonnfc_count"],
        "nonnfc_paths": verdict["nonnfc_paths"], "expect": a.expect, "min_dirs": a.min_dirs,
        "uname": os.uname().machine, "cpus": os.cpu_count(),
    }
    print(json.dumps(rec, indent=2, sort_keys=True))
    if a.out:
        with open(a.out, "w") as f:
            json.dump(rec, f, indent=2, sort_keys=True)
            f.write("\n")
    if not a.keep:
        os.unlink(a.image)
    shutil.rmtree(mnt, ignore_errors=True)
    if a.expect == "unknown":
        # a walk that ran out of time: never `clean` and never a partial name list. The walk itself
        # must have stopped (the debug line says "not complete") after at least --min-dirs directories,
        # so that a budget spent in the mount or the log check, or an I/O failure, does not pass.
        walk_stopped = all(" not complete, " in r["scan"] and r["dirs_listed"] is not None
                           and r["dirs_listed"] >= a.min_dirs for r in runs)
        verdict_ok = (verdict["state"] == "unknown" and verdict["reason_codes"] == ["NAMES_TIMED_OUT"]
                      and verdict["nonnfc_count"] == 0 and verdict["nonnfc_paths"] == [] and walk_stopped)
    else:
        verdict_ok = verdict["state"] == ("names_not_nfc" if a.plant_nfd else "clean")
    ok = h0 == h1 and rec["max_seconds"] <= a.limit_s and verdict_ok
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
