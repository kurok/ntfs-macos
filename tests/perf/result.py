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
"no stall" or with the list when every stall recovered (the group ran again and finished), fail when one did not.
A group that recovered after a stall counts for P-RUN-01 like any other (its failed attempt is not in the samples).
Exit: 0 every case passed, 1 a case failed, 2 usage or setup error.
"""
import argparse
import json
import os
import subprocess
import sys
import tempfile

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
    if rc not in (0, 1):
        bad.append("the benchmark ended with status %d" % rc)
    if not doc.get("complete", True):
        bad.append("the result is partial: the run did not finish (deadline, kill or stop at the wall limit)")
    run = {"raw_targets": doc.get("raw_targets", []), "raw_skipped": doc.get("raw_skipped", []), "params": doc["params"], "platform": doc["platform"], "meta": doc.get("meta", {}), "wall_s": doc.get("wall_s"),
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
    keep = ("rep", "group", "phase", "error", "wait_s", "settled", "attempt", "retry", "discarded", "recovered", "no_retry")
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
    inputs.annotate(cases, a.out)
    meta = doc["meta"]
    sha, dirty = report.git_info(a.repo)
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
        # Remounts of repetition 1 are numbered: 1 before seq_read, 2 before rnd_read, 3.. after that.
        def hook_run(name, fail_at, settle_ok=True, extra=()):
            hd = os.path.join(t, name)
            os.makedirs(os.path.join(hd, "vol"))
            subprocess.run([py, "-I", bench, "make-dirs", os.path.join(hd, "vol"), "30,60"], check=True,
                           stderr=subprocess.DEVNULL)
            with open(os.path.join(hd, "fail-at"), "w") as f:
                f.write(" ".join(str(x) for x in fail_at) + "\n")
            if not settle_ok:
                open(os.path.join(hd, "settle-fails"), "w").close()
            hook = os.path.join(hd, "hook.sh")
            with open(hook, "w") as f:
                f.write("""#!/bin/sh
d='%s'
case $1 in
mount) echo "$d/vol" ;;
remount)
	n=$(($(cat "$d/remounts" 2>/dev/null || echo 0) + 1))
	echo "$n" >"$d/remounts"
	for k in $(cat "$d/fail-at"); do
		[ "$k" != "$n" ] || { echo "hook: not Appeared after 90 s (state Mounted)" >&2; exit 1; }
	done
	echo "$d/vol" ;;
unmount | pids) ;;
settle) echo "$2" >"$d/settle-arg"; [ ! -f "$d/settle-fails" ] || exit 1; echo "settled 0" ;;
raw) echo "TARGET file $d/raw.bin" ;;
rawdone) rm -f "$d/raw.bin" ;;
*) exit 2 ;;
esac
""" % hd)
            out = os.path.join(hd, "bench.json")
            r = subprocess.run([py, "-I", bench, "--hook", "sh " + hook, "--fake-mounts", "--out", out, "--stall-wait", "7"]
                               + small + list(extra), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                               universal_newlines=True)
            with open(out) as f:
                return r.returncode, json.load(f), r.stderr, hd

        # one stall (the remount before rnd_read of repetition 1), the volume settles: the group runs again, the
        # failed attempt's rnd_write is discarded, every case passes and P-STALL-01 lists the stall
        rc, doc, err, hd = hook_run("stall1", [2])
        assert rc == 0, (rc, doc["errors"], err)
        assert doc["params"]["stall_wait"] == 7 and doc["params"]["stall_retries"] == 2, doc["params"]
        with open(os.path.join(hd, "settle-arg")) as f:
            assert f.read().strip() == "7"
        assert len(doc["stalls"]) == 1, doc["stalls"]
        st = doc["stalls"][0]
        assert (st["rep"], st["group"], st["phase"], st["settled"], st["attempt"], st["retry"], st["recovered"]) == (
            1, "rnd", "rnd_read", True, 1, 1, True), st
        assert st["discarded"] == ["rnd_write"] and len(st["discarded_samples"]) == 1, st
        assert "hook remount failed" in st["error"], st
        assert "perf: rep 1 rnd: STALL in rnd_read" in err and "perf: rep 1 rnd: retry 1 after" in err, err
        rw = [r for r in doc["samples"] if r["phase"] == "rnd_write"]
        assert len(rw) == 2 and all("error" not in r for r in rw) and doc["errors"] == [], (rw, doc["errors"])
        assert doc["phases"]["rnd_write"]["n"] == 2 and doc["phases"]["rnd_read"]["n"] == 2
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert cs["P-RUN-01"]["status"] == "pass", cs["P-RUN-01"]
        assert cs["P-STALL-01"]["status"] == "pass" and "1 stall(s), all recovered: rep 1 rnd waited" in cs["P-STALL-01"]["note"], \
            cs["P-STALL-01"]
        assert all(c["status"] == "pass" for i, c in cs.items() if i != "P-RES-01"), cs
        # no stall: P-STALL-01 passes with "no stall"
        rc, doc, err, hd = hook_run("nostall", [])
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert rc == 0 and doc["stalls"] == [] and "no stall" in cs["P-STALL-01"]["note"], (rc, cs["P-STALL-01"])
        # the stall in the small group: the retry starts from an empty `small` (its files are made with O_EXCL)
        rc, doc, err, hd = hook_run("stall-small", [3])
        assert rc == 0 and [s["group"] for s in doc["stalls"]] == ["small"], (rc, doc["stalls"], doc["errors"])
        assert doc["stalls"][0]["discarded"] == ["small_create", "small_stat"], doc["stalls"]
        # the volume does not settle: no retry, an error as before, P-STALL-01 and P-RUN-01 fail
        rc, doc, err, hd = hook_run("nosettle", [2], settle_ok=False)
        assert rc == 1 and len(doc["stalls"]) == 1, (rc, doc["stalls"])
        st = doc["stalls"][0]
        assert not st["settled"] and not st["recovered"] and st["retry"] == 0 and "did not settle" in st["no_retry"], st
        cs = {c["id"]: c for c in build_cases(doc, rc)}
        assert cs["P-STALL-01"]["status"] == "fail" and "NOT recovered" in cs["P-STALL-01"]["note"], cs["P-STALL-01"]
        assert cs["P-RUN-01"]["status"] == "fail" and cs["P-RND-02"]["status"] == "fail", (cs["P-RUN-01"], cs["P-RND-02"])
        # the retries are used up (the remount before the retry stalls too): two stalls, neither recovered
        rc, doc, err, hd = hook_run("exhausted", [2, 3], extra=["--stall-retries", "1"])
        assert rc == 1 and [(s["retry"], s["recovered"]) for s in doc["stalls"]] == [(1, False), (0, False)], doc["stalls"]
        assert doc["stalls"][1]["phase"] == "remount before retry 1" and "used up" in doc["stalls"][1]["no_retry"], doc["stalls"]
        assert {c["id"]: c for c in build_cases(doc, rc)}["P-STALL-01"]["status"] == "fail"
        # wrong data is not a stall: never retried
        rc, doc, err, hd = hook_run("corrupt", [], extra=["--fault", "corrupt-read"])
        assert rc == 1 and doc["stalls"] == [] and "retry" not in err, (rc, doc["stalls"])
        assert {c["id"]: c for c in build_cases(doc, rc)}["P-SEQ-02"]["status"] == "fail"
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
