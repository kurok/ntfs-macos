#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""result.py - turn the output of bench.py into a result document (ntfsmac-test-result/1), P-* cases (T-M5-07).

Usage: result.py --bench FILE --env A|B --out DIR [--repo DIR] [--started TS] [--bench-rc N] [--meta K=V]
       result.py selftest

Cases: P-RUN-01 (the run finished: every phase of every repetition, no error; carries the parameters),
P-SEQ-01/02 sequential write/read, P-RND-01/02 random write/read, P-SMALL-01..04 small files create, stat, read,
delete, P-DIR-01.. directory listing and listing plus stat per entry count (two cases per count), P-RES-01
worker (and macOS FSKit module) CPU seconds and peak RSS of every phase. A case passes when its phase finished in
every repetition with verified data; the numbers are in the note after `data=` as JSON (the report generator
reads them from there). A phase that did not finish is a fail, never a missing case. A phase declared not runnable
(bench.py --not-runnable) is a skip with the reason (data= holds the phase and `not_runnable`); P-RUN-01 and P-RES-01
do not count it. P-STALL-01: the remount stalls of the run (bench.py `stalls`; data= holds them as `stalls`): pass with
"no stall" or with the list when every stall recovered (the group ran again and finished with no error), fail when
one did not. A group that recovered after a stall counts for P-RUN-01 like any other (its failed attempt is not in the
samples); an attempt with a data error is never discarded, so its error still fails its case and P-RUN-01.
Exit: 0 every case passed, 1 a case failed, 2 usage or setup error.
"""
import argparse
import json
import os
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, os.path.join(REPO, "tests", "harness"))

FIXED = [("P-SEQ-01", "seq_write", "sequential write"), ("P-SEQ-02", "seq_read", "sequential read (cold)"),
         ("P-RND-01", "rnd_write", "random 4 KiB write"), ("P-RND-02", "rnd_read", "random 4 KiB read (cold)"),
         ("P-SMALL-01", "small_create", "small files create+write"), ("P-SMALL-02", "small_stat", "small files stat"),
         ("P-SMALL-03", "small_read", "small files read (cold)"), ("P-SMALL-04", "small_delete", "small files delete")]


def case_list(doc):
    out = list(FIXED)
    for k, n in enumerate(doc["params"]["dir_entries"]):
        out.append(("P-DIR-%02d" % (2 * k + 1), "dir_%d_list" % n, "directory of %d entries, readdir (cold)" % n))
        out.append(("P-DIR-%02d" % (2 * k + 2), "dir_%d_stat" % n, "directory of %d entries, readdir + stat (cold)" % n))
    k = 0
    for t in doc.get("raw_targets", []):
        for ph, what in (("seq_write", "sequential write"), ("seq_read", "sequential read"),
                         ("rnd_write", "random 4 KiB write"), ("rnd_read", "random 4 KiB read")):
            k += 1
            out.append(("P-RAW-%02d" % k, "raw_%s_%s" % (t, ph), "baseline %s, %s" % (t, what)))
    return out


def build_cases(doc, rc=0):
    reps = doc["params"]["reps"]
    cases = []
    ph = doc["phases"]
    for cid, name, what in case_list(doc):
        p = ph.get(name)
        if p is not None and p.get("not_runnable"):
            d = {"phase": name, "unit": p.get("unit"), "count": p.get("count"), "not_runnable": p["not_runnable"]}
            cases.append({"id": cid, "status": "skip", "duration_s": 0.0, "evidence": ["bench.json"],
                          "note": "%s: not runnable in this environment, not run: %s; data=%s" % (
                              what, p["not_runnable"], json.dumps(d, separators=(",", ":")))})
            continue
        if p is None or p.get("n") != reps:
            n = 0 if p is None else p.get("n")
            err = "; ".join((p or {}).get("errors", [])[:2]) or "no result"
            cases.append({"id": cid, "status": "fail", "duration_s": 0.0, "evidence": ["bench.json"],
                          "note": "%s: only %s of %d repetitions finished (%s)" % (what, n, reps, err)})
            continue
        d = {"phase": name, "unit": p["unit"], "median": p["median"], "min": p["min"], "max": p["max"], "n": p["n"],
             "count": p["count"], "secs_median": p["secs_median"], "fsync_s": p.get("fsync_s"),
             "coarse_cpu": p["secs_median"] < 0.5}
        for kk in ("worker_cpu_s", "module_cpu_s", "helper_cpu_s", "sys_cpu_s"):
            d[kk] = p.get(kk)
        txt = "%s: median %s %s (min %s, max %s, n=%d), %.3f s per run" % (what, p["median"], p["unit"], p["min"], p["max"],
                                                                         p["n"], p["secs_median"])
        cases.append({"id": cid, "status": "pass", "duration_s": round(p["secs_median"] * p["n"], 3),
                      "evidence": ["bench.json"], "note": txt + "; data=" + json.dumps(d, separators=(",", ":"))})
    res = {}
    missing = []
    for _cid, name, _w in case_list(doc):
        if name.startswith("raw_"):
            continue
        p = ph.get(name) or {}
        if p.get("not_runnable"):
            continue
        r = {k: p.get(k) for k in ("worker_cpu_s", "worker_rss_kib", "module_cpu_s", "module_rss_kib", "helper_cpu_s",
                                   "helper_rss_kib", "sys_cpu_s", "secs_median")}
        res[name] = r
        if r["worker_cpu_s"] is None or r["worker_rss_kib"] is None:
            missing.append(name)
    what = "worker CPU seconds (user+sys, median of runs) and peak RSS per phase"
    if doc["platform"]["system"] != "Linux":
        what += " and the same for the macFUSE FSKit module processes"
    cases.append({"id": "P-RES-01", "status": "fail" if missing else "pass", "duration_s": 0.0, "evidence": ["bench.json"],
                  "note": what + "; " + ("no worker sample for: " + ", ".join(missing) if missing else "recorded for every phase")
                  + "; data=" + json.dumps(res, separators=(",", ":"))})
    bad = list(doc.get("errors", []))
    if doc.get("aborted"):
        bad.insert(0, "the run was aborted: %s" % doc["aborted"])
    if rc not in (0, 1):
        bad.append("the benchmark ended with status %d" % rc)
    if not doc.get("complete", True):
        bad.append("the result is partial: the run did not finish (deadline, kill or stop at the wall limit)")
    run = {"raw_targets": doc.get("raw_targets", []), "raw_skipped": doc.get("raw_skipped", []), "params": doc["params"], "platform": doc["platform"], "meta": doc.get("meta", {}), "wall_s": doc.get("wall_s"), "aborted": doc.get("aborted"),
           "label": doc.get("label", "")}
    cases.append({"id": "P-RUN-01", "status": "fail" if bad else "pass", "duration_s": float(doc.get("wall_s") or 0),
                  "evidence": ["bench.json"],
                  "note": ("; ".join(bad[:4]) if bad else "every phase of every repetition finished with verified data")
                  + "; data=" + json.dumps(run, separators=(",", ":"))})
    cases.append(stall_case(doc))
    for i, (nm, why) in enumerate(doc.get("raw_skipped", [])):
        cases.append({"id": "P-RAW-" + "".join(c for c in nm.upper() if c.isalnum()), "status": "skip", "duration_s": 0.0,
                      "evidence": ["bench.json"], "note": "baseline target %s not available: %s" % (nm, why or "no reason given")})
    return cases


def stall_text(st):
    return "rep %s %s waited %.0f s%s" % (st.get("rep"), st.get("group"), st.get("wait_s") or 0,
                                          "" if st.get("recovered") else " (NOT recovered: %s)" % st.get("no_retry", "?"))


def stall_case(doc):
    """P-STALL-01 from the `stalls` of bench.py (the discarded samples stay in bench.json only)"""
    sts = doc.get("stalls") or []
    keep = ("rep", "group", "phase", "error", "hook_s", "wait_s", "settled", "settle_rounds", "remount_failures", "attempt",
            "retry", "discarded", "recovered", "no_retry")
    d = {"stalls": [{k: st[k] for k in keep if k in st} for st in sts]}
    bad = [st for st in sts if not st.get("recovered")]
    if not sts:
        txt = "no stall"
    elif bad:
        txt = "%d stall(s), %d not recovered: %s" % (len(sts), len(bad), ", ".join(stall_text(st) for st in sts))
    else:
        txt = "%d stall(s), all recovered: %s" % (len(sts), ", ".join(stall_text(st) for st in sts))
    return {"id": "P-STALL-01", "status": "fail" if bad else "pass", "duration_s": 0.0, "evidence": ["bench.json"],
            "note": "remount stalls (the group waited for the volume and ran again): " + txt + "; data="
            + json.dumps(d, separators=(",", ":"))}


def main(argv):
    ap = argparse.ArgumentParser()
    ap.add_argument("--bench")
    ap.add_argument("--env")
    ap.add_argument("--out")
    ap.add_argument("--repo", default=REPO)
    ap.add_argument("--started")
    ap.add_argument("--bench-rc", type=int, default=0)
    ap.add_argument("--meta", action="append", default=[], help="KEY=VALUE added to the run's metadata")
    a = ap.parse_args(argv)
    if not (a.bench and a.env and a.out) or a.env not in ("A", "B"):
        ap.error("--bench, --env A|B and --out are required")
    import report
    import inputs
    with open(a.bench, "r", encoding="utf-8") as f:
        doc = json.load(f)
    os.makedirs(a.out, exist_ok=True)
    dest = os.path.join(a.out, "bench.json")
    if os.path.abspath(a.bench) != os.path.abspath(dest):
        with open(dest, "w", encoding="utf-8") as f:
            json.dump(doc, f, indent=1)
            f.write("\n")
    doc.setdefault("meta", {}).update(dict(m.split("=", 1) for m in a.meta if "=" in m))
    cases = build_cases(doc, a.bench_rc)
    if os.path.isfile(os.path.join(a.out, "provenance.txt")):
        for c in cases:
            c["evidence"].append("provenance.txt")
    inputs.annotate(cases, a.out)
    meta = doc["meta"]
    sha, dirty, pnotes = report.run_state(a.out, a.repo)
    if pnotes:  # before the data= block, which report.py reads to the end of the note
        head, sep, tail = cases[0]["note"].partition("; data=")
        cases[0]["note"] = head + "; provenance: " + "; ".join(pnotes) + sep + tail
    now = report.utc_now()
    r = report.build_result(sha, dirty, a.env, meta.get("host_os") or doc["platform"]["system"], meta.get("guest_os"),
                            meta.get("macfuse") or None, meta.get("ntfs3g") or None, a.started or doc.get("started") or now,
                            now, cases)
    errs = report.validate(r)
    if errs:
        raise RuntimeError("result is invalid: " + "; ".join(errs))
    with open(os.path.join(a.out, "result.json"), "w", encoding="utf-8") as f:
        json.dump(r, f, indent=1)
        f.write("\n")
    lines = ["%s %s  %s" % (c["id"], c["status"].upper(), c["note"].split("; data=")[0]) for c in cases]
    with open(os.path.join(a.out, "summary.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    print("\n".join(lines))
    return 0 if all(c["status"] == "pass" for c in cases) else 1


def selftest():
    py = sys.executable
    small = ["--reps", "2", "--seq-mib", "4", "--rnd-ops", "40", "--small-files", "20", "--dir-entries", "30,60"]
    bench = os.path.join(HERE, "bench.py")
    with tempfile.TemporaryDirectory() as t:
        os.makedirs(os.path.join(t, "w"))
        os.makedirs(os.path.join(t, "empty"))
        # the image step: the pre-built directories of the directory phases
        subprocess.run([py, "-I", bench, "make-dirs", os.path.join(t, "w"), "30,60"], check=True, stderr=subprocess.DEVNULL)
        cnt = [0]

        def run(extra, where="w"):
            cnt[0] += 1
            out = os.path.join(t, "b%d.json" % cnt[0])
            r = subprocess.run([py, "-I", bench, "--dir", os.path.join(t, where), "--out", out]
                               + small + extra, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            with open(out) as f:
                return r.returncode, json.load(f)

        def tree(d):
            return sorted((os.path.relpath(r, d), sorted(fs)) for r, _ds, fs in os.walk(os.path.join(d, "perfdirs")))

        before = tree(os.path.join(t, "w"))
        rc, doc = run([])
        assert rc == 0, rc
        assert doc["params"]["dirs_mode"] == "prebuilt", doc["params"]
        # the directory phases only read: the pre-built directories are the same afterwards
        assert tree(os.path.join(t, "w")) == before and len(before[1][1]) == 30, before[:2]
        cs = {c["id"]: c for c in build_cases(doc)}
        assert all(c["status"] == "pass" for c in cs.values() if c["id"] != "P-RES-01"), cs
        # no worker pid in the plain-directory mode: P-RES-01 must say so, not pass
        assert cs["P-RES-01"]["status"] == "fail", cs["P-RES-01"]
        assert set(cs) >= {"P-SEQ-01", "P-RND-02", "P-SMALL-04", "P-DIR-01", "P-DIR-02", "P-DIR-03", "P-DIR-04", "P-RUN-01",
                           "P-RAW-01", "P-RAW-04"}, sorted(cs)
        assert "fsync_s" in cs["P-SEQ-01"]["note"] and doc["complete"] is True
        assert "data=" in cs["P-SEQ-01"]["note"]
        expect = {"corrupt-read": ["P-SEQ-02", "P-RND-02", "P-SMALL-03", "P-RAW-02", "P-RAW-04"], "short-read": ["P-SEQ-02"],
                  "drop-entry": ["P-DIR-01", "P-DIR-02", "P-DIR-03", "P-DIR-04"]}
        for fault, ids in expect.items():
            rc, doc = run(["--fault", fault])
            assert rc == 1, (fault, rc)
            cs = {c["id"]: c for c in build_cases(doc, rc)}
            for i in ids:
                assert cs[i]["status"] == "fail", (fault, i, cs[i])
            assert cs["P-RUN-01"]["status"] == "fail", fault
            assert cs["P-SEQ-01"]["status"] == "pass", fault  # the write phase is not what the fault touches
        # an error while a directory phase makes its files (perf B at ac5cf2b: `dir100000: [Errno 2] No such file or
        # directory`, which named neither the call nor the file) names the step and the file; the next directory runs
        rc, doc = run(["--fault", "dir-setup", "--dirs-in-run"])
        assert rc == 1, rc
        assert doc["params"]["dirs_mode"] == "in-run", doc["params"]
        msg = [e for e in doc["errors"] if "dir30" in e]
        assert msg and "dir30 setup: create e0000029 (30 of 30): [Errno 2]" in msg[0], doc["errors"]
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert cs["P-DIR-01"]["status"] == "fail" and cs["P-DIR-03"]["status"] == "pass", (cs["P-DIR-01"], cs["P-DIR-03"])
        assert cs["P-RUN-01"]["status"] == "fail"
        # the old way still passes on its own (diagnosis only), and leaves the pre-built directories alone
        rc, doc = run(["--dirs-in-run"])
        assert rc == 0 and tree(os.path.join(t, "w")) == before, rc
        # an image without the pre-built directories: every P-DIR case fails and says why; nothing is made
        rc, doc = run([], where="empty")
        assert rc == 1, rc
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        for i in ("P-DIR-01", "P-DIR-02", "P-DIR-03", "P-DIR-04", "P-RUN-01"):
            assert cs[i]["status"] == "fail", (i, cs[i])
        assert "pre-built directory perfdirs/dir30 is missing" in cs["P-DIR-01"]["note"], cs["P-DIR-01"]
        assert cs["P-SEQ-01"]["status"] == "pass" and not os.path.exists(os.path.join(t, "empty", "perfdirs"))
        # a phase declared not runnable: its case is a skip with the reason, it is never run, nothing else changes
        why = "stalls the module's unmount"
        rc, doc = run(["--not-runnable", "dir_60_stat", "--not-runnable-reason-hex", why.encode().hex()])
        assert rc == 0, rc
        assert doc["params"]["not_runnable"] == {"dir_60_stat": why}, doc["params"]
        assert not [r for r in doc["samples"] if r["phase"] == "dir_60_stat" and "secs" in r], "the phase ran"
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert cs["P-DIR-04"]["status"] == "skip" and why in cs["P-DIR-04"]["note"], cs["P-DIR-04"]
        assert all(c["status"] == "pass" for i, c in cs.items() if i not in ("P-DIR-04", "P-RES-01")), cs
        assert "dir_60_stat" not in cs["P-RES-01"]["note"]
        # an unknown phase, a phase of another kind or no reason is a usage error
        for bad in (["--not-runnable", "dir_61_stat", "--not-runnable-reason", "x"],
                    ["--not-runnable", "seq_write", "--not-runnable-reason", "x"], ["--not-runnable", "dir_60_stat"]):
            r = subprocess.run([py, "-I", bench, "--dir", os.path.join(t, "w"), "--out", os.path.join(t, "u.json")] + small
                               + bad, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
            assert r.returncode == 2, (bad, r.returncode)
        # not runnable and the pre-built directory missing: only that phase is not run, the other phase of the
        # directory still fails with the missing-directory message
        rc, doc = run(["--not-runnable", "dir_30_stat", "--not-runnable-reason", "x"], where="empty")
        assert rc == 1, rc
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert cs["P-DIR-02"]["status"] == "skip" and cs["P-DIR-01"]["status"] == "fail", (cs["P-DIR-01"], cs["P-DIR-02"])
        assert "pre-built directory perfdirs/dir30 is missing" in cs["P-DIR-01"]["note"], cs["P-DIR-01"]
        # run.sh checks the not-runnable names and the reason before any work (--check-args: no image, container or guest)
        run_sh = os.path.join(HERE, "run.sh")
        env = dict(os.environ, PYTHON=py)
        for extra, want in ((["--not-runnable", "dir_100000_stat", "--not-runnable-reason", "a 'b' \"c\""], 0),
                            (["--not-runnable", "dir_1';touch " + os.path.join(t, "x") + ";'_stat", "--not-runnable-reason", "x"], 2),
                            (["--not-runnable", "dir_1*_stat", "--not-runnable-reason", "x"], 2),
                            (["--not-runnable", "dir_100_stat", "--not-runnable-reason", "x"], 2),
                            (["--not-runnable", "seq_write", "--not-runnable-reason", "x"], 2),
                            (["--not-runnable", "dir_100000_stat", "--not-runnable-reason", " \t"], 2),
                            (["--not-runnable", "dir_100000_stat"], 2),
                            (["--not-runnable-reason", "x"], 2)):
            r = subprocess.run(["sh", run_sh, "--env", "B", "--out", os.path.join(t, "never"), "--check-args"] + extra,
                               stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, env=env, universal_newlines=True)
            assert r.returncode == want, (extra, r.returncode)
            if want == 0:
                hx = "a 'b' \"c\"".encode().hex()
                assert "--not-runnable dir_100000_stat --not-runnable-reason-hex %s" % hx in r.stdout, r.stdout
        assert not os.path.exists(os.path.join(t, "x")) and not os.path.exists(os.path.join(t, "never"))
        # --not-runnable is for B only: A is the reference and runs every phase
        r = subprocess.run(["sh", run_sh, "--env", "A", "--out", os.path.join(t, "never"), "--check-args",
                            "--not-runnable", "dir_100000_stat", "--not-runnable-reason", "x"],
                           stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, env=env, universal_newlines=True)
        assert r.returncode == 2 and "--env B only" in r.stderr, (r.returncode, r.stderr)
        assert not os.path.exists(os.path.join(t, "never"))

        # remount stalls, with a fake hook (no mount: --fake-mounts lets its directory stand for the mount point).
        # Remounts of repetition 1 are numbered: 1 before seq_read, 2 rnd_read, 3 small_read, 4 dir_30_list,
        # 5 dir_30_stat, 6 dir_60_list, 7 dir_60_stat; after a stall the remount after the settle takes the next number.
        hook_sh = """#!/bin/sh
d='%s'
case $1 in
mount) : >"$d/vol/.fake-mount"; echo "$d/vol" ;;
remount)
	n=$(($(cat "$d/remounts" 2>/dev/null || echo 0) + 1))
	echo "$n" >"$d/remounts"
	fail=0
	for k in $(cat "$d/fail-at"); do [ "$k" != "$n" ] || fail=1; done
	[ ! -f "$d/fail-from" ] || [ "$n" -lt "$(cat "$d/fail-from")" ] || fail=1
	if [ "$fail" = 1 ]; then
		[ ! -f "$d/fail-sleep" ] || sleep "$(cat "$d/fail-sleep")"
		echo "hook: not Appeared after 90 s (state Mounted)" >&2
		exit 1
	fi
	: >"$d/vol/.fake-mount"
	echo "$d/vol" ;;
unmount)
	echo x >>"$d/unmounts"
	[ ! -f "$d/raw.bin" ] || : >"$d/raw-at-unmount"
	[ ! -f "$d/unmount-sleep" ] || { : >"$d/in-unmount"; sleep "$(cat "$d/unmount-sleep")"; } ;;
pids)
	# the volume goes away at the start of the timed phase number N (its directory and files stay, as on a real disk)
	n=$(($(cat "$d/pids" 2>/dev/null || echo 0) + 1))
	echo "$n" >"$d/pids"
	[ "$(cat "$d/vanish-at" 2>/dev/null)" != "$n" ] || rm -f "$d/vol/.fake-mount"
	# the hook call at the start of the timed phase number N hangs (a signal is sent meanwhile)
	[ "$(cat "$d/hang-at" 2>/dev/null)" != "$n" ] || { : >"$d/in-phase"; sleep 60; } ;;
settle)
	echo "$2" >>"$d/settle-arg"
	[ ! -f "$d/settle-sleep" ] || sleep "$(cat "$d/settle-sleep")"
	[ ! -f "$d/settle-fails" ] || exit 1
	[ ! -f "$d/settle-rm-seq" ] || rm -f "$d/vol/perfbench/seq.bin"
	: >"$d/vol/.fake-mount"
	echo "settled 0" ;;
raw) echo "TARGET file $d/raw.bin" ;;
rawdone) rm -f "$d/raw.bin" ;;
*) exit 2 ;;
esac
"""

        sent = {}

        def hook_run(name, fail_at, settle_ok=True, extra=(), files=None, sig_at=()):
            hd = os.path.join(t, name)
            os.makedirs(os.path.join(hd, "vol"))
            subprocess.run([py, "-I", bench, "make-dirs", os.path.join(hd, "vol"), "30,60"], check=True,
                           stderr=subprocess.DEVNULL)
            with open(os.path.join(hd, "fail-at"), "w") as f:
                f.write(" ".join(str(x) for x in fail_at) + "\n")
            if not settle_ok:
                open(os.path.join(hd, "settle-fails"), "w").close()
            for k, v in (files or {}).items():
                with open(os.path.join(hd, k), "w") as f:
                    f.write(v + "\n")
            hook = os.path.join(hd, "hook.sh")
            with open(hook, "w") as f:
                f.write(hook_sh % hd)
            out = os.path.join(hd, "bench.json")
            args = ["--stall-wait", "30", "--stall-backoff", "0.2,0.2"] + list(extra)
            # SIGINT as the bench gets it from a terminal, even when this self-test runs with SIGINT ignored
            p = subprocess.Popen([py, "-I", bench, "--hook", "sh " + hook, "--fake-mounts", "--out", out] + small + args,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, universal_newlines=True,
                                 preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
            for marker, sig in sig_at:
                # the signal while the bench waits in the hook call that makes the marker file (the bench reads the
                # hook's pipe meanwhile)
                for _i in range(600):
                    if os.path.exists(os.path.join(hd, marker)):
                        break
                    time.sleep(0.05)
                time.sleep(0.3)
                sent["at"] = time.time()
                p.send_signal(sig)
            try:
                err = p.communicate(timeout=100)[1]
            except subprocess.TimeoutExpired:
                p.kill()
                p.communicate()
                raise
            sent["end"] = time.time()
            with open(out) as f:
                return p.returncode, json.load(f), err, hd

        def settle_args(hd):
            p = os.path.join(hd, "settle-arg")
            if not os.path.exists(p):
                return []
            with open(p) as f:
                return [int(x) for x in f.read().split()]

        def cases_of(doc, rc):
            return {c["id"]: c for c in build_cases(doc, rc)}

        def one_retry(name, fail_at, group, phase, discarded, extra=()):
            rc, doc, err, hd = hook_run(name, fail_at, extra=extra)
            assert rc == 0, (name, rc, doc["errors"], err)
            assert len(doc["stalls"]) == 1, (name, doc["stalls"])
            st = doc["stalls"][0]
            assert (st["rep"], st["group"], st["phase"], st["settled"], st["attempt"], st["retry"], st["recovered"]) == (
                1, group, phase, True, 1, 1, True), (name, st)
            assert st["discarded"] == discarded and len(st["discarded_samples"]) == len(discarded), (name, st)
            assert doc["errors"] == [] and not doc["aborted"], (name, doc["errors"])
            cs = cases_of(doc, rc)
            assert cs["P-RUN-01"]["status"] == "pass" and cs["P-STALL-01"]["status"] == "pass", (name, cs["P-RUN-01"])
            assert all(c["status"] == "pass" for i, c in cs.items() if i != "P-RES-01"), (name, cs)
            return doc, err, hd

        # one stall (the remount before rnd_read of repetition 1), the volume settles: the group runs again, the
        # failed attempt's rnd_write is discarded, every case passes and P-STALL-01 lists the stall
        doc, err, hd = one_retry("stall1", [2], "rnd", "rnd_read", ["rnd_write"])
        assert doc["params"]["stall_wait"] == 30 and doc["params"]["stall_retries"] == 2, doc["params"]
        assert len(settle_args(hd)) == 1 and 28 <= settle_args(hd)[0] <= 30, settle_args(hd)
        st = doc["stalls"][0]
        assert "hook remount failed" in st["error"] and st["hook_s"] is not None and st["settle_rounds"] == 1, st
        assert "perf: rep 1 rnd: STALL in rnd_read" in err and "perf: rep 1 rnd: retry 1 after" in err, err
        rw = [r for r in doc["samples"] if r["phase"] == "rnd_write"]
        assert len(rw) == 2 and all("error" not in r for r in rw), rw
        assert doc["phases"]["rnd_write"]["n"] == 2 and doc["phases"]["rnd_read"]["n"] == 2
        assert "1 stall(s), all recovered: rep 1 rnd waited" in cases_of(doc, 0)["P-STALL-01"]["note"]
        # the other groups: seq (seq.bin removed before the retry), small (an empty `small`), a directory group, and a
        # directory made in the run (--dirs-in-run: removed before the retry)
        one_retry("stall-seq", [1], "seq", "seq_read", ["seq_write"])
        one_retry("stall-small", [3], "small", "small_read", ["small_create", "small_stat"])
        one_retry("stall-dir", [4], "dir30", "dir_30_list", [])
        one_retry("stall-dir-stat", [5], "dir30", "dir_30_stat", ["dir_30_list"])
        one_retry("stall-inrun", [5], "dir30", "dir_30_stat", ["dir_30_list"], extra=["--dirs-in-run"])
        # the remount right after the settle fails too: the stall goes on, so it settles again without using a retry
        doc, err, hd = one_retry("resettle", [2, 3], "rnd", "rnd_read", ["rnd_write"])
        st = doc["stalls"][0]
        assert st["settle_rounds"] == 2 and len(st["remount_failures"]) == 1 and len(settle_args(hd)) == 2, st
        # the wall limit cuts the wait
        doc, err, hd = one_retry("wallcut", [2], "rnd", "rnd_read", ["rnd_write"], extra=["--stall-wait", "100",
                                                                                         "--max-wall", "60"])
        assert settle_args(hd) and 0 < settle_args(hd)[0] <= 60, settle_args(hd)
        # no stall: P-STALL-01 passes with "no stall"
        rc, doc, err, hd = hook_run("nostall", [])
        assert rc == 0 and doc["stalls"] == [] and "no stall" in cases_of(doc, rc)["P-STALL-01"]["note"], rc

        def aborted(doc, rc, why):
            assert rc == 1 and doc["aborted"] and why in doc["aborted"], (rc, doc["aborted"])
            assert any(e.endswith("skipped: the run was aborted") for e in doc["errors"]), doc["errors"]
            assert any(e.startswith("repetitions 2..2 skipped") for e in doc["errors"]), doc["errors"]
            cs = cases_of(doc, rc)
            assert cs["P-STALL-01"]["status"] == "fail" and "NOT recovered" in cs["P-STALL-01"]["note"], cs["P-STALL-01"]
            assert cs["P-RUN-01"]["status"] == "fail" and cs["P-RND-02"]["status"] == "fail", cs["P-RUN-01"]
            return doc

        # the volume does not settle: no retry, the run is aborted (the rest is skipped), the result is still written
        rc, doc, err, hd = hook_run("nosettle", [2], settle_ok=False)
        aborted(doc, rc, "did not settle")
        # the volume stayed mounted: the bench directory of the repetition was cleaned, nothing was made after the abort
        assert not os.path.exists(os.path.join(hd, "vol", "perfbench")), os.listdir(os.path.join(hd, "vol"))
        st = doc["stalls"][0]
        assert not st["settled"] and not st["recovered"] and st["retry"] == 0, st
        # the remount fails on and on after every settle: bounded by --stall-wait, aborted
        rc, doc, err, hd = hook_run("nocomeback", [], extra=["--stall-wait", "13"], files={"fail-from": "2"})
        aborted(doc, rc, "did not come back within the 13 s of --stall-wait")
        assert "(the next back-off would pass it)" in doc["aborted"], doc["aborted"]
        st = doc["stalls"][0]
        assert st["settle_rounds"] >= 1 and len(st["remount_failures"]) == st["settle_rounds"], st
        assert 0.5 <= st["wait_s"] < 13, st  # it ends once a 0.2 s back-off would not leave 12 s: after about 1 s
        # the first retry stalls again, the second one finishes: both stalls recovered, no reason left open
        rc, doc, err, hd = hook_run("stall-twice", [2, 4])
        assert rc == 0 and [(x["attempt"], x["retry"], x["recovered"], "no_retry" in x) for x in doc["stalls"]] == [
            (1, 1, True, False), (2, 2, True, False)], (rc, doc["stalls"], doc["errors"])
        # the retries are used up (the retry stalls again): two stalls, neither recovered, aborted
        rc, doc, err, hd = hook_run("exhausted", [2, 4], extra=["--stall-retries", "1"])
        aborted(doc, rc, "retries are used up")
        assert [(s["retry"], s["recovered"]) for s in doc["stalls"]] == [(1, False), (0, False)], doc["stalls"]
        assert doc["stalls"][0]["no_retry"] == "the retry stalled again", doc["stalls"]
        assert "?" not in cases_of(doc, rc)["P-STALL-01"]["note"].split("; data=")[0], cases_of(doc, rc)["P-STALL-01"]
        # no wall time left when the stall comes: no settle at all, aborted
        rc, doc, err, hd = hook_run("nowall", [2], extra=["--max-wall", "1"], files={"fail-sleep": "1.5"})
        aborted(doc, rc, "no wall time left to wait")
        assert "back-off" not in doc["aborted"], doc["aborted"]
        assert settle_args(hd) == [] and doc["stalls"][0]["hook_s"] >= 1.4, doc["stalls"]
        # the volume goes away between groups (at the start of seq_read; the phase still runs on the files that stay):
        # the next group's untimed setup sees it before writing and stalls; the settle brings it back, the group runs
        # again (the rnd retry checks seq.bin and reads it once, untimed)
        rc, doc, err, hd = hook_run("vanish-rnd", [], files={"vanish-at": "2"})
        assert rc == 0 and [(x["group"], x["phase"], x["recovered"]) for x in doc["stalls"]] == [("rnd", "rnd_write", True)], \
            (rc, doc["stalls"], doc["errors"])
        assert doc["errors"] == [] and len(doc["stalls"][0]["discarded"]) == 0, doc["errors"]
        rc, doc, err, hd = hook_run("vanish-small", [], files={"vanish-at": "4"})
        assert rc == 0 and [(x["group"], x["phase"]) for x in doc["stalls"]] == [("small", "small_create")], doc["stalls"]
        # before a directory group with the pre-built directories: a stall, not "the image lacks the directory"
        rc, doc, err, hd = hook_run("vanish-dir", [], files={"vanish-at": "8"})
        assert rc == 0 and [(x["group"], x["phase"], x["recovered"]) for x in doc["stalls"]] == [("dir30", "dir30", True)], \
            (rc, doc["stalls"], doc["errors"])
        rc, doc, err, hd = hook_run("vanish-inrun", [], files={"vanish-at": "8"}, extra=["--dirs-in-run"])
        assert rc == 0 and [(x["group"], x["phase"]) for x in doc["stalls"]] == [("dir30", "dir30 setup")], doc["stalls"]
        # gone and not back: aborted, and the setup made nothing below the mount point that is gone
        rc, doc, err, hd = hook_run("vanish-abort", [], settle_ok=False, files={"vanish-at": "4"})
        aborted(doc, rc, "did not settle")
        assert not os.path.exists(os.path.join(hd, "vol", "perfbench", "small")), os.listdir(os.path.join(hd, "vol", "perfbench"))
        assert "the run was aborted: rep 1 small" in cases_of(doc, rc)["P-RUN-01"]["note"], cases_of(doc, rc)["P-RUN-01"]
        # seq.bin is gone after the stall: the rnd retry is a data error (not a sparse file), the attempt is kept
        rc, doc, err, hd = hook_run("rnd-lost", [2], files={"settle-rm-seq": "1"})
        assert rc == 1 and not doc["aborted"] and len(doc["stalls"]) == 1, (rc, doc["stalls"])
        assert doc["stalls"][0]["retry"] == 1 and not doc["stalls"][0]["recovered"], doc["stalls"]
        assert any("rnd retry: the file of the sequential phase is gone" in e for e in doc["errors"]), doc["errors"]
        assert doc["stalls"][0]["no_retry"].startswith("the retry failed: rep 1 rnd_write: rnd retry: the file"), doc["stalls"]
        # both phases of that repetition say why they have no number
        assert [r["phase"] for r in doc["samples"] if r["rep"] == 1 and r["phase"].startswith("rnd_") and "error" in r] == [
            "rnd_write", "rnd_read"], doc["samples"]
        assert "?" not in cases_of(doc, rc)["P-STALL-01"]["note"].split("; data=")[0], cases_of(doc, rc)["P-STALL-01"]
        cs = cases_of(doc, rc)
        assert cs["P-RND-01"]["status"] == "fail" and cs["P-STALL-01"]["status"] == "fail", cs["P-RND-01"]
        # SIGTERM while it waits for a stall: the hook call is killed, the run is aborted, the final unmount, the
        # baseline clean-up and the result write still run, exit 130
        rc, doc, err, hd = hook_run("sigterm", [2], files={"settle-sleep": "60"},
                                     sig_at=[("settle-arg", signal.SIGTERM)])
        assert rc == 130 and sent["end"] - sent["at"] < 8, (rc, sent["end"] - sent["at"], err)
        assert [x.get("no_retry") for x in doc["stalls"]] == ["interrupted by a signal"], doc["stalls"]
        assert "?" not in cases_of(doc, rc)["P-STALL-01"]["note"].split("; data=")[0], cases_of(doc, rc)["P-STALL-01"]
        assert doc["aborted"] == "interrupted by a signal" and doc["stalls"], (doc["aborted"], doc["stalls"])
        assert os.path.exists(os.path.join(hd, "unmounts")) and not os.path.exists(os.path.join(hd, "raw.bin")), hd
        assert cases_of(doc, rc)["P-RUN-01"]["status"] == "fail"
        # SIGINT in a phase, then a second SIGINT in the final unmount (the first one restored the original handler,
        # which raises): the unmount ends (its hook call is killed), the baseline clean-up still runs, the result is
        # written, exit 130
        rc, doc, err, hd = hook_run("sigint-twice", [], files={"hang-at": "2", "unmount-sleep": "60"},
                                    sig_at=[("in-phase", signal.SIGINT), ("in-unmount", signal.SIGINT)])
        assert rc == 130 and sent["end"] - sent["at"] < 8, (rc, sent["end"] - sent["at"], err)
        assert doc["aborted"] == "interrupted by a signal", doc["aborted"]
        assert "unmount: interrupted by a signal" in doc["errors"], doc["errors"]
        assert os.path.exists(os.path.join(hd, "raw-at-unmount")), os.listdir(hd)
        assert not os.path.exists(os.path.join(hd, "raw.bin")), os.listdir(hd)
        # a wait below what a settle needs is refused
        r = subprocess.run([py, "-I", bench, "--dir", os.path.join(t, "w"), "--out", os.path.join(t, "u.json"),
                            "--stall-wait", "11"] + small, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        assert r.returncode == 2, r.returncode
        # a data error and a stall in the same attempt (dir_30_list lists wrong names, then the remount before
        # dir_30_stat fails): the attempt is kept with its error, not retried; the run goes on (the volume settled)
        rc, doc, err, hd = hook_run("data-and-stall", [5], extra=["--fault", "drop-entry"])
        assert rc == 1 and not doc["aborted"] and len(doc["stalls"]) == 1, (rc, doc["aborted"], doc["stalls"])
        st = doc["stalls"][0]
        assert st["no_retry"] == "a data error in the same attempt" and st["retry"] == 0 and not st["recovered"], st
        assert [r for r in doc["samples"] if r["rep"] == 1 and r["phase"] == "dir_30_list" and "error" in r], doc["samples"]
        cs = cases_of(doc, rc)
        assert cs["P-DIR-01"]["status"] == "fail" and cs["P-RUN-01"]["status"] == "fail", cs["P-DIR-01"]
        assert cs["P-STALL-01"]["status"] == "fail" and cs["P-SEQ-01"]["status"] == "pass", cs["P-STALL-01"]
        # wrong data is not a stall: never retried
        rc, doc, err, hd = hook_run("corrupt", [], extra=["--fault", "corrupt-read"])
        assert rc == 1 and doc["stalls"] == [] and "retry" not in err, (rc, doc["stalls"])
        assert cases_of(doc, rc)["P-SEQ-02"]["status"] == "fail"

        # the generated hooks: the guest hook (an unquoted heredoc of perf_guest.sh) expanded the way the guest does it,
        # `sh -n` on it and on env_a.sh's hook, and a dry `settle` against a stub ntfsmac CLI
        gd = os.path.join(t, "guest")
        os.makedirs(gd)
        with open(os.path.join(HERE, "perf_guest.sh")) as f:
            body = f.read().split('cat >"$work/hook.sh" <<HOOK\n', 1)[1].split("\nHOOK\n", 1)[0]
        with open(os.path.join(gd, "gen.sh"), "w") as f:
            f.write("work='%s'\nCLI='%s/cli'\nINSTALL=/nonexistent\ncat >\"$work/hook.sh\" <<HOOK\n%s\nHOOK\n" % (gd, gd, body))
        subprocess.run(["sh", os.path.join(gd, "gen.sh")], check=True)
        with open(os.path.join(HERE, "env_a.sh")) as f:
            ahook = f.read().split("<<'HOOK'\n", 1)[1].split("\nHOOK\n", 1)[0]
        with open(os.path.join(gd, "a-hook.sh"), "w") as f:
            f.write(ahook + "\n")
        for h in ("hook.sh", "a-hook.sh"):
            assert subprocess.run(["sh", "-n", os.path.join(gd, h)]).returncode == 0, h
        with open(os.path.join(gd, "bsd"), "w") as f:
            f.write("disk9\n")
        with open(os.path.join(gd, "cli"), "w") as f:
            f.write("#!/bin/sh\necho \"  state: $(cat '%s/state')\"\necho \"  mountpoint: /nowhere-%d\"\n" % (gd, os.getpid()))
        os.chmod(os.path.join(gd, "cli"), 0o755)

        def guest_settle(state, secs):
            with open(os.path.join(gd, "state"), "w") as f:
                f.write(state + "\n")
            return subprocess.run(["sh", os.path.join(gd, "hook.sh"), "settle", str(secs)], stdout=subprocess.PIPE,
                                  stderr=subprocess.DEVNULL, universal_newlines=True)

        r = guest_settle("Appeared", 20)
        assert r.returncode == 0 and r.stdout.startswith("settled "), (r.returncode, r.stdout)
        assert int(r.stdout.split()[1]) >= 9, r.stdout  # 10 checks, 1 s apart
        # Mounted, but its mount point is not in the mount table (a stalled unmount): not settled
        r = guest_settle("Mounted", 2)
        assert r.returncode == 1 and r.stdout == "", (r.returncode, r.stdout)

        # a partial result (killed run) must fail P-RUN-01
        doc["complete"] = False
        assert {c["id"]: c for c in build_cases(doc)}["P-RUN-01"]["status"] == "fail"
    print("result.py selftest ok")
    return 0


if __name__ == "__main__":
    if len(sys.argv) > 1 and sys.argv[1] == "selftest":
        sys.exit(selftest())
    try:
        sys.exit(main(sys.argv[1:]))
    except (RuntimeError, ValueError, OSError) as e:
        print("result.py: %s" % e, file=sys.stderr)
        sys.exit(2)
