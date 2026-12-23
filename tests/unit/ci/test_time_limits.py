#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The time limits of the scripts that run guests (T-M7-83), with stubs only: no VM.

Checked: scripts/lib/supervise.pl (the exit status of the command, 124 at the limit, 130 on a signal, KILL after the
grace time); tests/stress/leaks/run.sh with a stub guest that hangs, fails or passes (it ends by itself and deletes the
guest); every stage limit of vm/macos/run-suite.sh is above the limit that the stage has itself; the supervisor exists
once. The stage limits themselves: RunSuiteLanesTest in tests/unit/harness/test_aggregate.py.
Usage: tests/unit/ci/test_time_limits.py   (exit 0 = all pass)
"""
import os
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
SUPERVISE = os.path.join(REPO, "scripts", "lib", "supervise.pl")
PERL = shutil.which("perl")


def read(*rel):
    with open(os.path.join(REPO, *rel), "r", encoding="utf-8") as f:
        return f.read()


def put(path, text, mode=0o644):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    os.chmod(path, mode)


def wait_for(path, seconds=20):
    end = time.monotonic() + seconds
    while not (os.path.exists(path) and os.path.getsize(path)):
        if time.monotonic() > end:
            raise AssertionError("%s did not appear" % path)
        time.sleep(0.05)


def alive(pid):
    try:
        os.kill(pid, 0)
    except OSError:
        return False
    return True


@unittest.skipUnless(PERL, "perl is not installed")
class SuperviseTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name

    def path(self, name):
        return os.path.join(self.d, name)

    def argv(self, limit, script):
        return [PERL, SUPERVISE, str(limit), "sh", "-c", script, "x", self.d]

    def sup(self, limit, script, **env):
        t0 = time.monotonic()
        r = subprocess.run(self.argv(limit, script), env=dict(os.environ, **env), input=b"in\n", stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=60)
        self.took = time.monotonic() - t0
        return r

    def assert_gone(self, name):
        with open(self.path(name)) as f:
            pid = int(f.read())
        end = time.monotonic() + 5
        while alive(pid) and time.monotonic() < end:
            time.sleep(0.05)
        self.assertFalse(alive(pid), "the process of %s is alive" % name)

    def test_the_status_and_the_streams_are_those_of_the_command(self):
        for script, rc in (("exit 0", 0), ("exit 7", 7), ("kill -9 $$", 137)):
            self.assertEqual(self.sup(20, script).returncode, rc, script)
        r = self.sup(20, "cat; echo err >&2")
        self.assertEqual((r.returncode, r.stdout, r.stderr), (0, b"in\n", b"err\n"))

    def test_the_limit_is_124_and_the_trap_of_the_command_runs(self):
        # 3 s, here and in the next test: the command must have written its file by then, also on a busy machine
        r = self.sup(3, 'trap "echo cleaned; exit 143" TERM; sleep 30 & echo $! >"$1/child"; wait')
        self.assertEqual((r.returncode, r.stdout), (124, b"cleaned\n"))
        self.assertLess(self.took, 15)
        self.assert_gone("child")  # the whole process group

    def test_a_command_that_ignores_term_is_killed_after_the_grace_time(self):
        r = self.sup(3, 'trap "" TERM; echo $$ >"$1/cmd"; while :; do sleep 0.2; done', NTFSMAC_KILL_WAIT="1")
        self.assertEqual(r.returncode, 124)
        self.assertLess(self.took, 15)
        self.assert_gone("cmd")

    def test_the_last_lines_of_a_log_survive_the_limit(self):
        # dmn_vm.sh writes the log of the kill and the perf suite through tee, which is in the group that gets the TERM
        m = re.search(r"^\trun_all 2>&1 (\|.*)$", read("tests", "integration", "daemon", "dmn_vm.sh"), re.M)
        self.assertIsNotNone(m, "the line with the log in dmn_vm.sh")
        r = self.sup(3, 'out=$1/log; trap "exit 143" TERM\nrun_all() { trap "sleep 0.5; echo last; exit 1" TERM; echo first; '
                        'sleep 30 & wait; }\nrun_all ' + m.group(1))
        self.assertEqual((r.returncode, r.stdout), (124, b"first\nlast\n"))
        with open(self.path("log")) as f:
            self.assertEqual(f.read(), "first\nlast\n")

    def test_a_signal_is_130_and_the_command_gets_one_term(self):
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            for f in ("ready", "terms"):
                if os.path.exists(self.path(f)):
                    os.remove(self.path(f))
            # the trap only counts; the command ends about a second after the first TERM, so a second one is seen as well
            p = subprocess.Popen(self.argv(60, 'exec 2>/dev/null; trap "echo t >>\\"$1/terms\\"" TERM\necho $$ >"$1/ready"\n'
                                               'while [ ! -e "$1/terms" ]; do sleep 0.1; done\n'
                                               'i=0; while [ $i -lt 10 ]; do sleep 0.1; i=$((i + 1)); done'),
                                 preexec_fn=lambda: signal.signal(signal.SIGHUP, signal.SIG_DFL))  # this test can run under nohup
            self.addCleanup(p.wait)
            self.addCleanup(p.kill)
            wait_for(self.path("ready"))
            p.send_signal(sig)
            wait_for(self.path("terms"))
            p.send_signal(sig)  # a second TERM would break off the clean-up of the command
            self.assertEqual(p.wait(timeout=30), 130)
            with open(self.path("terms")) as f:
                self.assertEqual(f.read(), "t\n")
            self.assert_gone("ready")

    def test_an_ignored_hup_stays_ignored(self):
        # a run started with nohup goes on when its terminal is closed
        p = subprocess.Popen(self.argv(30, 'echo $$ >"$1/ready"; kill -HUP $$; sleep 1; exit 5'),
                             preexec_fn=lambda: signal.signal(signal.SIGHUP, signal.SIG_IGN))
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        wait_for(self.path("ready"))
        p.send_signal(signal.SIGHUP)
        self.assertEqual(p.wait(timeout=30), 5)

    def test_a_command_that_cannot_start_and_wrong_arguments(self):
        def run(*args, **env):
            return subprocess.run([PERL, SUPERVISE] + list(args), stderr=subprocess.DEVNULL, timeout=30,
                                  env=dict(os.environ, **env)).returncode

        self.assertEqual(run("5", self.path("no-such-command")), 127)
        for a in ((), ("5",), ("x", "true"), ("0", "true"), ("-5", "true"), ("9" * 20, "true")):
            self.assertEqual(run(*a), 2, a)
        self.assertEqual(run("5", "true", NTFSMAC_KILL_WAIT="x"), 2)


TART_SH = """#!/bin/sh
# a guest is the directory $STUB_DIR/guests/NAME
case $1 in
clone) mkdir -p "$STUB_DIR/guests/$2" ;;
run) ;;
delete) [ "$2" != --own ] || shift; echo "$2" >>"$STUB_DIR/deleted"; rmdir "$STUB_DIR/guests/$2" ;;
exec)
	[ -d "$STUB_DIR/guests/$2" ] || exit 1
	case $4 in
	*leaks_guest.sh*)
		echo "== in the guest"
		case $STUB_GUEST in
		hang) echo up >"$STUB_DIR/up"; sleep 60 ;; # a child that keeps the output open
		fail) exit 1 ;;
		esac ;;
	esac ;;
esac
"""
TART = """#!/bin/sh
case $2 in
-i) cat >/dev/null ;;
*) cd "$STUB_DIR/leakout" && tar -cf - . ;;
esac
"""


@unittest.skipUnless(PERL, "perl is not installed")
class LeaksRunTest(unittest.TestCase):
    """tests/stress/leaks/run.sh in a small copy of the tree; everything but run.sh and the supervisor is a stub."""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.d = tmp.name
        self.repo = os.path.join(self.d, "repo")
        self.out = os.path.join(self.d, "out")
        for rel in ("tests/stress/leaks/run.sh", "tests/stress/leaks/leaks_guest.sh", "src/options/options.c",
                    "third_party/deps.lock"):
            put(os.path.join(self.repo, rel), read(rel))
        if os.path.exists(SUPERVISE):
            put(os.path.join(self.repo, "scripts", "lib", "supervise.pl"), read("scripts", "lib", "supervise.pl"))
        for f in ("guest.sh", "deps.sh", "vm-driver.sh"):
            put(os.path.join(self.repo, "scripts", "lib", f), read("scripts", "lib", f))
        tarball = re.search(r"^ntfs-3g\s+\S+\s+\S*/(\S+)", read("third_party", "deps.lock"), re.M).group(1)
        put(os.path.join(self.repo, "third_party", "cache", tarball), "")
        for rel in ("third_party/patches/x", "src/probe/x", "scripts/build-ntfs3g.sh", "scripts/fetch-deps.sh"):
            put(os.path.join(self.repo, rel), "")
        put(os.path.join(self.repo, "tests", "harness", "report.py"), "import sys\nopen(sys.argv[3], 'w').close()\n")
        put(os.path.join(self.repo, "scripts", "run-inputs.sh"), 'echo "key=1" >>"$2"\n')
        put(os.path.join(self.repo, "tests", "stress", "leaks", "classify.py"), "")
        put(os.path.join(self.repo, "vm", "macos", "tart.sh"), TART_SH, 0o755)
        put(os.path.join(self.d, "bin", "tart"), TART, 0o755)
        put(os.path.join(self.d, "fx", "clean-64m-4k.img"), "x")
        put(os.path.join(self.d, "leakout", "partial.txt"), "written before the hang\n")

    def popen(self, guest, *args):
        env = dict(os.environ, PATH=os.path.join(self.d, "bin") + os.pathsep + os.environ["PATH"], STUB_DIR=self.d,
                   STUB_GUEST=guest, NTFSMAC_KILL_WAIT="2", PYTHON=sys.executable)
        return subprocess.Popen(["sh", os.path.join(self.repo, "tests", "stress", "leaks", "run.sh"), "--out", self.out,
                                 "--fixtures", os.path.join(self.d, "fx")] + list(args), env=env,
                                stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, start_new_session=True)

    def finish(self, p, timeout=45):
        def stop():
            try:
                os.killpg(p.pid, signal.SIGKILL)
            except OSError:
                pass

        self.addCleanup(stop)
        return p.communicate(timeout=timeout)[1].decode()

    def assert_guest_deleted(self, p):
        self.assertEqual(os.listdir(os.path.join(self.d, "guests")), [])
        with open(os.path.join(self.d, "deleted")) as f:
            self.assertEqual(f.read(), "ntfsmac-leaks-%d\n" % p.pid)

    def test_a_guest_that_hangs_ends_the_run_and_is_deleted(self):
        p = self.popen("hang", "--deadline", "2")
        err = self.finish(p)
        self.assertEqual(p.returncode, 2, err)
        self.assertIn("the guest script did not end within 2 s", err)
        with open(os.path.join(self.out, "guest.log")) as f:
            self.assertEqual(f.read(), "== in the guest\n")
        self.assertTrue(os.path.exists(os.path.join(self.out, "partial.txt")))  # what it wrote before is fetched
        self.assert_guest_deleted(p)

    def test_a_signal_ends_the_run_and_deletes_the_guest(self):
        p = self.popen("hang")
        wait_for(os.path.join(self.d, "up"))
        os.killpg(p.pid, signal.SIGTERM)  # as run-suite.sh: to the script and what it waits for
        err = self.finish(p)
        self.assertEqual(p.returncode, 130, err)
        self.assert_guest_deleted(p)

    def test_the_other_ends_are_as_before(self):
        for guest, rc in (("pass", 0), ("fail", 2)):
            p = self.popen(guest)
            err = self.finish(p)
            self.assertEqual(p.returncode, rc, err)
            self.assert_guest_deleted(p)
            os.remove(os.path.join(self.d, "deleted"))

    def test_wrong_limits_are_refused(self):
        for bad in ("0", "x", "-1"):
            p = self.popen("pass", "--deadline", bad)
            err = self.finish(p)
            self.assertEqual(p.returncode, 2)
            self.assertIn("--deadline", err)

    def test_every_call_into_the_guest_has_a_limit(self):
        text = read("tests", "stress", "leaks", "run.sh")
        body = text[text.index("vm_up=1\n"):].replace("\\\n", " ")
        calls = [ln for ln in body.splitlines() if re.search(r'(^|[^-\w])tart exec|"\$tart_sh" \w', ln) and not ln.startswith("#")]
        self.assertGreaterEqual(len(calls), 8)
        for ln in calls:
            self.assertRegex(ln, r'^\s*(lim [0-9]+ "|perl "\$root/scripts/lib/supervise\.pl" "\$deadline" )', ln)
        # these functions of scripts/lib/vm-driver.sh call the guest themselves, without a limit
        self.assertNotRegex(body, r"\bvmd_(guest|unpack|ntfs3g|run)\b", "a call without a limit")


class StageLimitsTest(unittest.TestCase):
    """Every stage limit is above the limits inside the stage, so that their own message and clean-up come first."""

    def ask(self, func, var, name, **env):
        """The variable `var` after the call of a function of run-suite.sh with the name of a stage."""
        text = read("vm", "macos", "run-suite.sh")
        m = re.search(r"^%s\(\) \{\n.*?^\}\n" % func, text, re.M | re.S)
        self.assertIsNotNone(m, "%s() not found in run-suite.sh" % func)
        e = {k: v for k, v in os.environ.items() if not k.startswith(("KILL_", "NTFSMAC_"))}
        e.update(env)
        r = subprocess.run(["sh", "-eu", "-c", '%s%s "$1"; echo "$%s"' % (m.group(0), func, var), "x", name], env=e,
                           stdout=subprocess.PIPE, check=True)
        return r.stdout.decode().rstrip("\n")

    def limit(self, name, **env):
        return int(self.ask("limit_of", "lo_s", name, **env))

    def shell_sum(self, rel, var, **values):
        """The value of the arithmetic that `rel` assigns to `var`, with these values of its variables."""
        m = re.search(r"\b%s=\$\(\((.*)\)\)" % var, read(*rel.split("/")))
        self.assertIsNotNone(m, "%s: no %s=$((...))" % (rel, var))
        expr = m.group(1)
        self.assertRegex(expr, r"^[\w\s+*()-]+$")
        return eval(expr, {"__builtins__": {}}, values)  # +, * and names only

    def test_the_measured_stages(self):
        # the longest times of the full run of 2026-12-16 (docs/TEST_STRATEGY.md section 9)
        for name, longest in (("guest-build", 74), ("integration", 1873), ("compat", 231), ("daemon", 2779),
                              ("stress-disconnect", 308), ("stress-kill", 269), ("stress-leaks", 77),
                              ("stress-parallel", 450), ("stress-soak", 725)):
            self.assertGreaterEqual(self.limit(name), max(900, 3 * longest), name)

    def test_the_stage_limit_is_above_the_limit_of_the_suite(self):
        room = 600  # the setup of the guest and the clean-up
        kill = "tests/stress/kill/run.sh"
        for env, reps, step, n in (({}, 2, 90, 4), ({"KILL_REPS": "25"}, 25, 90, 4),
                                   ({"KILL_STEP": "200", "KILL_TARGETS": "worker daemon"}, 2, 200, 2),
                                   ({"KILL_REPS": "x"}, 2, 90, 4), ({"KILL_STEP": "010"}, 2, 90, 4)):
            own = self.shell_sum(kill, "deadline", build_s=900, reps=reps, ntargets=n, step=step, control=1)
            self.assertGreaterEqual(self.limit("stress-kill", **env), own + room, env)
        own = self.shell_sum("tests/stress/disconnect/run.sh", "budget", nrep=14)
        self.assertGreaterEqual(self.limit("stress-disconnect"), own + 180 + room)
        for name, duration, ncyc in (("stress-soak", 600, 2), ("stress-parallel", 300, 3)):
            own = self.shell_sum("tests/stress/soak/mix_host.sh", "budget", duration=duration, ncyc=ncyc)
            self.assertGreaterEqual(self.limit(name), own + 300 + room, name)

    def test_the_limit_of_the_harness_is_below_the_stage(self):
        text = read("tests", "harness", "run.py")
        cases = int(re.search(r'^TIME_LIMIT = \{.*"B": (\d+)', text, re.M).group(1))
        back = int(re.search(r"^SEND_BACK = (\d+)", text, re.M).group(1))
        self.assertGreaterEqual(self.limit("integration"), cases + back + 500)

    def test_the_limit_of_the_leak_run_is_below_the_stage(self):
        text = read("tests", "stress", "leaks", "run.sh")
        default = int(re.search(r"^iter=(\d+)$", text, re.M).group(1))
        own = self.shell_sum("tests/stress/leaks/run.sh", "deadline", iter=default)
        self.assertGreaterEqual(self.limit("stress-leaks"), own + 300)

    def test_a_variable_changes_a_limit(self):
        v = {"NTFSMAC_STAGE_LIMITS": "daemon=10000,stress-soak=50"}
        self.assertEqual(self.limit("daemon", **v), 10000)
        self.assertEqual(self.limit("stress-soak", **v), 50)
        self.assertEqual(self.limit("compat", **v), self.limit("compat"))
        self.assertEqual(self.ask("limit_of", "lo_note", "daemon", **v), "stage limit set to 10000 s (default 8400 s)")
        self.assertEqual(self.ask("limit_of", "lo_note", "compat", **v), "")
        self.assertGreaterEqual(self.limit("stress-of-tomorrow"), 900)

    def test_the_kinds_of_guest_are_those_of_the_scripts(self):
        # run-suite.sh deletes only a guest of a kind that the stage makes: a kind that is not in its list would be left
        daemon = os.path.join(REPO, "tests", "integration", "daemon")
        scripts = {"guest-build": ["vm/macos/guest-build.sh"], "integration": ["tests/harness/run-env-b.sh"],
                   "compat": ["tests/harness/run-env-b.sh"],
                   "daemon": ["tests/integration/daemon/" + f for f in sorted(os.listdir(daemon)) if f.endswith(".sh")]}
        for e in sorted(os.listdir(os.path.join(REPO, "tests", "stress"))):
            envs = os.path.join(REPO, "tests", "stress", e, "ENVS")
            if os.path.exists(envs) and "B" in read("tests", "stress", e, "ENVS").split():
                scripts["stress-" + e] = ["tests/stress/%s/run.sh" % e]
        self.assertGreaterEqual(len(scripts), 9)
        for stage, files in scripts.items():
            kinds = []
            for rel in files:
                text = read(*rel.split("/"))
                tag = re.search(r"mix_host\.sh\" (\w+)", text)
                if tag:  # soak and parallel share a script, which takes the kind as an argument
                    self.assertIn("name=ntfsmac-$tag-$$", read("tests", "stress", "soak", "mix_host.sh"))
                    kinds.append(tag.group(1))
                kinds += re.findall(r"^\s*\w+=ntfsmac-([\w$-]+)-\$\$", text, re.M)
            self.assertTrue(kinds, stage)
            pattern = self.ask("kinds_of", "ki_out", stage)
            for k in kinds:
                k = re.sub(r"\$\w+", "7", k)  # share$share_n
                self.assertRegex(k, "^(%s)$" % pattern, "%s: add this kind to kinds_of in run-suite.sh" % stage)
            self.assertNotRegex("pkg", "^(%s)$" % pattern, stage)

    def test_the_supervisor_exists_once(self):
        found = []
        for top in ("scripts", "tests", "vm"):
            for dp, dn, fns in os.walk(os.path.join(REPO, top)):
                dn[:] = [d for d in dn if d not in ("results", "__pycache__")]
                for fn in fns:
                    if fn.endswith((".sh", ".pl")):
                        with open(os.path.join(dp, fn), "r", encoding="utf-8", errors="replace") as f:
                            if "setpgrp" in f.read():
                                found.append(os.path.relpath(os.path.join(dp, fn), REPO))
        self.assertEqual(found, ["scripts/lib/supervise.pl"])
        for rel in ("tests/stress/kill/run.sh", "tests/stress/leaks/run.sh", "tests/perf/run.sh"):
            self.assertIn('perl "$root/scripts/lib/supervise.pl" "$deadline"', read(*rel.split("/")), rel)


if __name__ == "__main__":
    unittest.main(verbosity=2)
