#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""Harness CLI.

  run.py --env A|B|host [--cases ID,PATTERN..] [--out DIR] [--list]
         [--local] [--vm NAME] [--git-sha SHA --dirty true|false] [--host-os TEXT]
         [--time-limit SECONDS]

--local runs the cases on this machine (what executes inside the container or the guest).
Without --local, env A goes through vm/linux/run.sh and env B through the tart guest
agent (--vm NAME, the VM must be running); the result and evidence are copied back.
--time-limit ends the cases after SECONDS: the finished ones keep their records, the running one is an
error, the others are skipped with the reason. Without --local there is always a limit (default:
NTFSMAC_HARNESS_LIMIT, else 900 for env A and 4800 for env B). The temporary files of a run with a limit
are removed at its end, also when the limit, an error, Ctrl-C or SIGTERM ends it. When that could hang or reach a
mounted volume, or fails, the directory stays and its path is printed.
Exit: 0 no fail/error (skips allowed), 1 a case failed or errored, 2 usage or setup error.
"""

import argparse
import json
import os
import platform
import shlex
import shutil
import signal
import subprocess
import sys
import tarfile
import tempfile
import threading
import time

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(HERE)
REPO = os.path.dirname(TESTS)
sys.path.insert(0, TESTS)
os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")
sys.dont_write_bytecode = True

from harness import core, report, runner, transport, volume  # noqa: E402

DEFAULT_ROOTS = ("integration", "compatibility", "stress")
SHIP = ("harness",) + DEFAULT_ROOTS
# Seconds for the cases of a run in the container or the guest: about three times the longest measured time (90 s and
# about 1750 s, docs/TEST_STRATEGY.md section 9), at least 900. Above it, on this side, the time to stop the cases and to
# send the results back; the limit of the stage "integration" in vm/macos/run-suite.sh is above the sum.
TIME_LIMIT = {"A": 900, "B": 4800}
SEND_BACK = 300


def detect_os(t=None):
    t = t or transport.LocalTransport()
    r = t.run("sw_vers -productName 2>/dev/null && sw_vers -productVersion && sw_vers -buildVersion && uname -m")
    if r.rc == 0:
        n, v, b, a = r.out.decode().split()[:4]
        return "%s %s (%s) %s" % (n, v, b, a)
    try:
        with open("/etc/os-release", "r") as f:
            for line in f:
                if line.startswith("PRETTY_NAME="):
                    return line.split("=", 1)[1].strip().strip('"') + " " + platform.machine()
    except OSError:
        pass
    return "%s %s" % (platform.system(), platform.release())


def parse_args(argv):
    p = argparse.ArgumentParser(prog="run.py", description=__doc__.split("\n\n")[0])
    p.add_argument("--env", required=True, choices=core.ENVS)
    p.add_argument("--cases", default="", help="comma-separated ids or fnmatch patterns")
    p.add_argument("--out", default=os.path.join(TESTS, "results"), help="results directory")
    p.add_argument("--roots", default="", help="comma-separated case roots (default: integration,compatibility,stress)")
    p.add_argument("--list", action="store_true", help="list cases for the env and exit")
    p.add_argument("--local", action="store_true", help="run in this process")
    p.add_argument("--vm", default="", help="env B: VM name (already running)")
    p.add_argument("--git-sha", default=None)
    p.add_argument("--dirty", choices=("true", "false"), default=None)
    p.add_argument("--host-os", default=os.environ.get("NTFSMAC_HOST_OS"))
    p.add_argument("--tmp", default=None, help="scratch directory root (default: system temp)")
    p.add_argument("--quiet", action="store_true")
    p.add_argument("--time-limit", type=int, default=None, metavar="SECONDS", help="end the cases after SECONDS")
    p.add_argument("--run-suffix", default=None, help=argparse.SUPPRESS)
    # the child of a run with a time limit: write the records to a file, build no result
    p.add_argument("--records", default=None, help=argparse.SUPPRESS)
    p.add_argument("--run-id", default=None, help=argparse.SUPPRESS)
    args = p.parse_args(argv)
    if args.time_limit is None and not args.local and args.env in TIME_LIMIT:
        try:
            args.time_limit = int(os.environ.get("NTFSMAC_HARNESS_LIMIT") or TIME_LIMIT[args.env])
        except ValueError:
            p.error("NTFSMAC_HARNESS_LIMIT must be a number of seconds")
    if args.time_limit is not None and args.time_limit <= 0:
        p.error("the time limit must be a positive number of seconds")
    return args


def roots_of(args):
    names = [r for r in args.roots.split(",") if r] or list(DEFAULT_ROOTS)
    return [r if os.path.isabs(r) else os.path.join(TESTS, r) for r in names]


def run_child(args, cases):
    """The child of run_limited(): run the cases and append each record to a file as soon as it is known."""
    meta = {}
    with open(args.records, "a", encoding="utf-8") as f:
        def on_record(rec):
            f.write(json.dumps({"record": rec, "meta": meta}) + "\n")
            f.flush()

        runner.run_cases(cases, args.env, args.run_id, args.out, transport.LocalTransport(), tmp_root=args.tmp,
                         quiet=args.quiet, meta=meta, on_record=on_record)
    return 0


def kill_group(p):
    try:
        os.killpg(p.pid, signal.SIGKILL)
    except OSError:
        pass


def forward(fd):
    # os.write, not sys.stderr: this thread can still be blocked here when the interpreter ends
    while True:
        data = os.read(fd, 65536)
        if not data:
            return
        os.write(2, data)


def ended(p):
    """Wait for a killed process. False when it does not end: it hangs in the kernel, for example on a dead mount."""
    try:
        p.wait(timeout=10)
        return True
    except subprocess.TimeoutExpired:
        return False


def remove_work(work, has_ended):
    """Remove the directory of a run, which holds the folder of a case that did not end. It stays, and its path is printed,
    when the test process is still there or when something is mounted in it: a removal could hang, or delete files of the
    mounted volume."""
    why = "the test process has not ended"
    for wait in (1, 0) if has_ended else ():  # a command of the case that was killed with it can still be ending
        r = transport.LocalTransport().run("PATH=$PATH:/sbin:/usr/sbin mount", timeout=30)
        if r.rc != 0:
            why = "the mount table cannot be read"
            break
        if os.fsencode(" on " + os.path.realpath(work)) in r.out:
            why = "something is mounted in it"
            break
        shutil.rmtree(work, ignore_errors=True)
        if not os.path.lexists(work):
            return
        why = "it cannot be removed"
        time.sleep(wait)
    sys.stderr.write("run.py: left %s: %s\n" % (work, why))


def run_limited(args, cases, rid, results_dir, meta):
    """Run the cases in a child process under args.time_limit and return their records. It is a process of its own, because
    a case can hang in the kernel on a dead mount, where no signal and no exception ends it; and its stderr is a pipe of
    ours, so that such a process does not hold the stderr of the caller. Such a process cannot remove the folder of its
    case either: all temporary files of the run are in one directory, which is removed here."""
    # SIGTERM ends the run as Ctrl-C does: the test process is in a group of its own, which the signal does not reach
    before = signal.signal(signal.SIGTERM, lambda signum, frame: sys.exit(128 + signum))
    work = tempfile.mkdtemp(prefix="ntfsmac-run-", dir=args.tmp)
    journal = os.path.join(work, "records")
    with open(journal, "w"):
        pass
    cmd = [sys.executable, "-B", os.path.join(HERE, "run.py"), "--local", "--env", args.env, "--cases", args.cases,
           "--roots", args.roots, "--out", results_dir, "--run-id=" + rid, "--records", journal, "--tmp", work]
    if args.quiet:
        cmd += ["--quiet"]
    has_ended = True
    try:
        p = subprocess.Popen(cmd, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
                             start_new_session=True)
        has_ended = False
        out = threading.Thread(target=forward, args=(p.stderr.fileno(),), daemon=True)
        out.start()
        try:
            reason = "the test process ended with status %d" % p.wait(timeout=args.time_limit)
        except subprocess.TimeoutExpired:
            reason = "time limit of %d s" % args.time_limit
            kill_group(p)  # the case and the commands that it started
        except BaseException:
            kill_group(p)
            has_ended = ended(p)
            raise
        stopped = time.time()
        has_ended = ended(p)
        if not has_ended:
            sys.stderr.write("run.py: the test process does not end (it hangs in the kernel)\n")
        out.join(2)
        records = []
        with open(journal, "r", encoding="utf-8") as f:
            for line in f:
                try:
                    d = json.loads(line)
                except ValueError:  # the last line of a killed process
                    break
                records.append(d["record"])
                meta.update(d["meta"])
        last = os.path.getmtime(journal)  # the end of the last finished case
    finally:
        signal.signal(signal.SIGTERM, signal.SIG_IGN)  # nothing stops the removal half-way
        remove_work(work, has_ended)
        signal.signal(signal.SIGTERM, before)
    if len(records) < len(cases):
        records += runner.unfinished(cases[len(records):], rid, results_dir, round(max(0.0, stopped - last), 3), reason)
    return records


def run_local(args):
    cases = core.select(core.discover(roots_of(args)), args.cases, args.env)
    if args.list:
        for c in cases:
            print("%s\t%s\t%s" % (c.id, ",".join(c.envs), c.title))
        return 0
    if args.records:
        return run_child(args, cases)
    sha, dirty = report.git_info(REPO, args.git_sha, None if args.dirty is None else args.dirty == "true")
    started = report.utc_now()
    results_dir = os.path.abspath(args.out)
    os.makedirs(results_dir, exist_ok=True)
    suffix = args.run_suffix if args.run_suffix is not None else report.free_suffix(results_dir, started, sha, args.env)
    rid = report.run_id(started, sha, args.env, suffix)
    t = transport.LocalTransport()
    meta = {}
    # before the cases: a command can hang after a case that left a dead mount
    local_os = detect_os(t)
    macfuse = volume.detect_macfuse(t) if args.env in ("B", "host") else None
    ntfs3g = volume.detect_ntfs3g(t)
    if args.time_limit:
        records = run_limited(args, cases, rid, results_dir, meta)
    else:
        records = runner.run_cases(cases, args.env, rid, results_dir, t, tmp_root=args.tmp, quiet=args.quiet, meta=meta)
    finished = report.utc_now()
    if args.env == "host":
        host_os, guest_os = local_os, None
    else:
        host_os, guest_os = args.host_os or "unknown (--host-os not given)", local_os
    # Cases that drive another environment themselves (env host, e.g. C-REF-01) report what they used.
    guest_os = meta.get("guest_os", guest_os)
    macfuse = meta.get("macfuse_version", macfuse)
    ntfs3g = meta.get("ntfs3g_version", ntfs3g)
    doc = report.build_result(sha, dirty, args.env, host_os, guest_os, macfuse, ntfs3g, started, finished, records)
    path = report.write_result(doc, results_dir, rid)
    sys.stderr.write("result: %s\n" % path)
    print(path)
    return 1 if any(r["status"] in ("fail", "error") for r in records) else 0


def forwarded(args, sha, dirty, host_os):
    out = ["--local", "--env", args.env, "--git-sha", sha, "--dirty", "true" if dirty else "false",
           "--host-os", host_os, "--time-limit", str(args.time_limit)]
    if args.cases:
        out += ["--cases", args.cases]
    if args.roots:
        out += ["--roots", args.roots]
    if args.quiet:
        out += ["--quiet"]
    # The remote side writes into an empty directory, so the host picks the free run suffix.
    suffix = report.free_suffix(os.path.abspath(args.out), report.utc_now(), sha, args.env)
    out += ["--run-suffix=" + suffix]  # "=" form: the value starts with "-"
    return out


def collect(out_bytes, args):
    """Unpack the remote results tree into args.out, return path of the result JSON."""
    tmp = tempfile.mkdtemp(prefix="ntfsmac-collect-")
    try:
        transport.extract_tar(out_bytes, tmp)
        jsons = [f for f in os.listdir(tmp) if f.endswith(".json")]
        dest = os.path.abspath(args.out)
        os.makedirs(dest, exist_ok=True)
        for dp, _dn, fns in os.walk(tmp):
            for fn in fns:
                src = os.path.join(dp, fn)
                rel = os.path.relpath(src, tmp)
                dst = os.path.join(dest, rel)
                os.makedirs(os.path.dirname(dst), exist_ok=True)
                with open(src, "rb") as a, open(dst, "wb") as b:
                    b.write(a.read())
        return [os.path.join(dest, j) for j in jsons]
    finally:
        shutil.rmtree(tmp, ignore_errors=True)


def orchestrate(args):
    sha, dirty = report.git_info(REPO, args.git_sha, None if args.dirty is None else args.dirty == "true")
    host_os = args.host_os or detect_os()
    pyenv = "PYTHONDONTWRITEBYTECODE=1"
    if args.env == "A":
        t = transport.ContainerTransport(os.path.join(REPO, "vm", "linux", "run.sh"))
        remote_tests = "/work/tests"
        py = "python3"
    elif args.env == "B":
        if not args.vm:
            sys.stderr.write("env B without --local needs --vm NAME\n")
            return 2
        t = transport.VmTransport(args.vm, os.path.join(REPO, "vm", "macos", "tart.sh"))
        d = t.run("mktemp -d /tmp/ntfsmac-h.XXXXXX")
        if d.rc != 0:
            sys.stderr.write("cannot reach guest: %s\n" % d.err.decode("utf-8", "replace"))
            return 2
        remote_tests = d.out.decode().strip()
        t.put_tree(TESTS, SHIP, remote_tests)
        py = "$(if [ -x /usr/bin/python3 ]; then echo /usr/bin/python3; else echo python3; fi)"
        # The guest-built NTFS-3G (run-env-b.sh, scripts/build-ntfs3g.sh) lives under ~/ntfsmac/deps.
        pyenv += ' PATH="$HOME/ntfsmac/deps/bin:$HOME/ntfsmac/deps/sbin:$PATH"'
    else:
        sys.stderr.write("env host runs with --local only\n")
        return 2
    outdir = "/tmp/ntfsmac-out.$$"
    inner = " ".join(shlex.quote(a) for a in forwarded(args, sha, dirty, host_os))
    script = ("rm -rf %(o)s; mkdir -p %(o)s; rc=0; %(env)s %(py)s %(t)s/harness/run.py %(inner)s --out %(o)s 1>&2 || rc=$?; "
              "tar -cf - -C %(o)s . ; rm -rf %(o)s; exit $rc") % {
        "o": outdir, "env": pyenv, "py": py, "t": remote_tests, "inner": inner}
    # The run ends by itself at args.time_limit and sends its results; this limit is for a guest that does not answer.
    limit = args.time_limit + SEND_BACK
    r = t.run(script, stream_stderr=True, timeout=limit)
    if r.rc == 124:
        sys.stderr.write("run.py: the remote run did not end in %d s\n" % limit)
    if args.env == "B":
        t.run("rm -rf %s" % shlex.quote(remote_tests), timeout=60)
    if not r.out:
        sys.stderr.write("remote run produced no results (rc=%d)\n" % r.rc)
        return 2
    try:
        paths = collect(r.out, args)
    except tarfile.TarError as e:
        sys.stderr.write("run.py: the results of the remote run are not complete (rc=%d): %s\n" % (r.rc, e))
        return 2
    for p in paths:
        print(p)
    return 2 if r.rc == 124 else r.rc


def main(argv=None):
    args = parse_args(sys.argv[1:] if argv is None else argv)
    try:
        if args.local or args.list or args.env == "host":
            return run_local(args)
        return orchestrate(args)
    except (core.DiscoveryError, RuntimeError, ValueError) as e:
        sys.stderr.write("run.py: %s\n" % e)
        return 2


if __name__ == "__main__":
    sys.exit(main())
