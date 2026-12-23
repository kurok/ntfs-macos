# SPDX-License-Identifier: GPL-2.0-or-later
"""Unit tests for the harness itself. Run: python3 -m unittest discover -s tests/unit/harness"""

import copy
import importlib.util
import io
import json
import os
import shutil
import subprocess
import sys
import tempfile
import textwrap
import time
import unittest
from unittest import mock

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(os.path.dirname(HERE))
sys.path.insert(0, TESTS)

from harness import core, report, run, runner, transport  # noqa: E402

SHA = "0123456789abcdef0123456789abcdef01234567"


def good_doc():
    return report.build_result(
        SHA, True, "A", "macOS 27.2 (26B123) arm64", "Debian 13", None, "2026.9.28",
        "2026-11-14T10:00:00Z", "2026-11-14T10:00:05Z",
        [
            {"id": "I-INT-01", "status": "pass", "duration_s": 1.5, "evidence": ["evidence/x/I-INT-01.log"], "note": None},
            {"id": "I-INT-02", "status": "skip", "duration_s": 0.0, "evidence": [], "note": "not installed"},
        ],
    )


def write_case_module(root, name, body):
    path = os.path.join(root, name)
    with open(path, "w", encoding="utf-8") as f:
        f.write("from harness import case, Skip, Fail\n" + textwrap.dedent(body))
    return path


class DiscoveryTests(unittest.TestCase):
    def test_discover_select_and_errors(self):
        with tempfile.TemporaryDirectory() as d:
            write_case_module(d, "a.py", """
                @case("X-ONE-01", envs=("A",))
                def one(ctx): pass
                @case("X-ONE-02", envs=("A", "B"), title="two")
                def two(ctx): pass
            """)
            with open(os.path.join(d, "plain.py"), "w") as f:
                f.write("raise SystemExit('must not be imported: no case marker')\n")
            cases = core.discover([d])
            self.assertEqual([c.id for c in cases], ["X-ONE-01", "X-ONE-02"])
            self.assertEqual(cases[1].title, "two")
            self.assertEqual([c.id for c in core.select(cases, "", "B")], ["X-ONE-02"])
            self.assertEqual([c.id for c in core.select(cases, "X-ONE-*", "A")], ["X-ONE-01", "X-ONE-02"])
            with self.assertRaises(core.DiscoveryError):
                core.select(cases, "NOPE-01", "A")

    def test_duplicate_id_rejected(self):
        with tempfile.TemporaryDirectory() as d:
            write_case_module(d, "a.py", '@case("X-DUP-01")\ndef f(ctx): pass\n')
            write_case_module(d, "b.py", '@case("X-DUP-01")\ndef g(ctx): pass\n')
            with self.assertRaises(core.DiscoveryError):
                core.discover([d])

    def test_bad_id_rejected(self):
        with self.assertRaises(core.DiscoveryError):
            core.case("lower-case")

    def test_repo_cases_discoverable(self):
        ids = [c.id for c in core.discover([os.path.join(TESTS, "integration")])]
        self.assertIn("I-INT-01", ids)
        self.assertIn("I-INT-03", ids)
        self.assertIn("I-SMOKE-02", ids)


class SmokeCaseTests(unittest.TestCase):
    """I-SMOKE-02 (T-M7-132) with a stand-in for fd_pass.sh: which outputs of the script are a pass."""

    def record(self, script, limit=30):
        cases = core.discover([os.path.join(TESTS, "integration", "smoke")])
        self.assertEqual([c.id for c in core.select(cases, "", "B")], ["I-SMOKE-02"])
        self.assertEqual(core.select(cases, "", "A"), [])
        mod = sys.modules[cases[0].func.__module__]
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "fd_pass.sh")
            with open(path, "w", encoding="utf-8") as f:
                f.write(textwrap.dedent(script))

            def volume(ctx, size):
                img = os.path.join(ctx.work, "vol.img")
                with open(img, "wb") as f:
                    f.truncate(size)
                return mock.Mock(img=img, size=size)

            with mock.patch.object(mod, "SCRIPT", path), mock.patch.object(mod, "LIMIT", limit), \
                    mock.patch.object(mod, "guest_tool", lambda name: "/tools/" + name), \
                    mock.patch.object(core.Ctx, "volume", volume):
                rec = runner.run_cases(cases, "B", "rid", d, transport.LocalTransport(), quiet=True)[0]
            self.assertIn("evidence/rid/I-SMOKE-02.fd_pass.txt", rec["evidence"])
            with open(os.path.join(d, "evidence", "rid", "I-SMOKE-02.fd_pass.txt"), encoding="utf-8") as f:
                return rec, f.read()

    LINES = "i=0; while [ $i -lt %d ]; do echo \"PASS: check $i\"; i=$((i + 1)); done\n"

    def test_thirty_checks_and_exit_0_is_a_pass(self):
        rec, out = self.record('echo "args $# $2 $NTFS3G $NTFSFIX $(wc -c <"$1" | tr -d " ")"; echo note >&2\n' + self.LINES % 30)
        self.assertEqual(rec["status"], "pass", rec["note"])
        self.assertIn("args 2 67108864 /tools/ntfs-3g /tools/ntfsfix 67108864\n", out)
        self.assertIn("note\n", out)  # stderr is evidence too

    def test_another_number_of_checks_or_a_status_is_a_failure(self):
        for name, script, note in (
                ("a check is missing", self.LINES % 29, "29 PASS lines"),
                ("a check is new", self.LINES % 31, "31 PASS lines"),
                ("exit 1", self.LINES % 30 + "exit 1\n", "exit 1"),
                ("a failed check", self.LINES % 29 + 'echo "FAIL: wo: mount appeared"; exit 1\n', "FAIL: wo: mount appeared"),
                ("no output", "exit 0\n", "0 PASS lines")):
            with self.subTest(name):
                rec, _ = self.record(script)
                self.assertEqual(rec["status"], "fail")
                self.assertIn(note, rec["note"])

    def test_the_time_limit_is_a_failure(self):
        rec, out = self.record(self.LINES % 30 + "sleep 60\n", limit=1)
        self.assertEqual(rec["status"], "fail")
        self.assertIn("time limit of 1 s", rec["note"])
        self.assertIn("PASS: check 29\n", out)  # what the script wrote before is kept


class RunnerTests(unittest.TestCase):
    def test_statuses(self):
        with tempfile.TemporaryDirectory() as d:
            write_case_module(d, "m.py", """
                @case("X-RUN-01")
                def ok(ctx): ctx.log("hello")
                @case("X-RUN-02")
                def bad(ctx): raise Fail("nope")
                @case("X-RUN-03")
                def skipped(ctx): ctx.skip("because")
                @case("X-RUN-04")
                def skip_no_note(ctx): raise Skip("")
                @case("X-RUN-05")
                def boom(ctx): raise KeyError("k")
                @case("X-RUN-06")
                def assertion(ctx): assert 1 == 2, "math"
            """)
            cases = core.discover([d])
            res = os.path.join(d, "res")
            recs = runner.run_cases(cases, "host", "rid", res, transport.LocalTransport(), quiet=True)
            got = dict((r["id"], r) for r in recs)
            self.assertEqual([got["X-RUN-0%d" % i]["status"] for i in range(1, 7)],
                             ["pass", "fail", "skip", "error", "error", "fail"])
            self.assertEqual(got["X-RUN-03"]["note"], "because")
            self.assertIn("without a note", got["X-RUN-04"]["note"])
            self.assertEqual(got["X-RUN-01"]["evidence"], ["evidence/rid/X-RUN-01.log"])
            self.assertTrue(os.path.isfile(os.path.join(res, got["X-RUN-01"]["evidence"][0])))
            doc = report.build_result(SHA, False, "host", "h", None, None, None,
                                      "2026-11-14T10:00:00Z", "2026-11-14T10:00:01Z", recs)
            self.assertEqual(report.validate(doc), [])

    def test_cleanup_runs_after_failure(self):
        with tempfile.TemporaryDirectory() as d:
            marker = os.path.join(d, "cleaned")
            write_case_module(d, "m.py", """
                @case("X-CLN-01")
                def f(ctx):
                    ctx.add_cleanup(lambda: open(%r, "w").close())
                    raise Fail("x")
            """ % marker)
            recs = runner.run_cases(core.discover([d]), "host", "rid", os.path.join(d, "r"),
                                    transport.LocalTransport(), quiet=True)
            self.assertEqual(recs[0]["status"], "fail")
            self.assertTrue(os.path.exists(marker))


class TimeLimitTests(unittest.TestCase):
    """--time-limit of run.py, and the limit of a transport (T-M7-83)."""

    RUN = os.path.join(TESTS, "harness", "run.py")

    def base(self, roots, out):
        return [sys.executable, "-B", self.RUN, "--env", "host", "--roots", roots, "--out", out, "--git-sha", SHA,
                "--dirty", "true"]

    def run_cases(self, d, body, *args):
        roots = os.path.join(d, "cases")
        os.makedirs(roots)
        write_case_module(roots, "m.py", body)
        self.tmp = os.path.join(d, "tmp")
        os.makedirs(self.tmp)
        t0 = time.monotonic()
        r = subprocess.run(self.base(roots, os.path.join(d, "out")) + list(args), stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=60, env=dict(os.environ, TMPDIR=self.tmp))
        self.took = time.monotonic() - t0
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        self.left = os.listdir(self.tmp)
        with open(r.stdout.decode().strip()) as f:
            doc = json.load(f)
        self.assertEqual(report.validate(doc), [])
        return doc, r.stderr.decode()

    def test_the_finished_cases_are_kept_when_a_case_does_not_end(self):
        with tempfile.TemporaryDirectory() as d:
            # the hanging case ignores SIGTERM and has a child that holds stderr
            doc, err = self.run_cases(d, """
                import signal, subprocess, time
                @case("X-LIM-01", envs=("host",))
                def ok(ctx):
                    ctx.meta["ntfs3g_version"] = "from-the-case"
                @case("X-LIM-02", envs=("host",))
                def bad(ctx): ctx.fail("nope")
                @case("X-LIM-03", envs=("host",))
                def hangs(ctx):
                    ctx.log("a line before the hang")
                    signal.signal(signal.SIGTERM, signal.SIG_IGN)
                    subprocess.call(["sleep", "50"])
                @case("X-LIM-04", envs=("host",))
                def later(ctx): pass
                """, "--time-limit", "3")
            self.assertLess(self.took, 25)
            got = [(c["id"], c["status"]) for c in doc["cases"]]
            self.assertEqual(got, [("X-LIM-01", "pass"), ("X-LIM-02", "fail"), ("X-LIM-03", "error"), ("X-LIM-04", "skip")])
            self.assertEqual(doc["cases"][2]["note"], "time limit of 3 s: this case had not ended")
            self.assertGreater(doc["cases"][2]["duration_s"], 1)
            self.assertEqual(doc["cases"][3]["note"], "not run: time limit of 3 s in X-LIM-03")
            self.assertEqual(doc["ntfs3g_version"], "from-the-case")
            with open(os.path.join(d, "out", doc["cases"][2]["evidence"][0])) as f:
                log = f.read()
            self.assertIn("a line before the hang", log)
            self.assertIn("time limit of 3 s", log)
            self.assertIn("a line before the hang", err)  # forwarded while the cases run
            self.assertEqual(self.left, [])

    def test_a_test_process_that_dies_is_an_error_of_the_running_case(self):
        with tempfile.TemporaryDirectory() as d:
            doc, _err = self.run_cases(d, """
                import os
                @case("X-LIM-01", envs=("host",))
                def ok(ctx): pass
                @case("X-LIM-02", envs=("host",))
                def dies(ctx): os._exit(9)
                """, "--time-limit", "30")
            self.assertEqual([c["status"] for c in doc["cases"]], ["pass", "error"])
            self.assertIn("ended with status 9", doc["cases"][1]["note"])
            self.assertEqual(self.left, [])

    HANGS_WITH_A_FILE = """
        import os, time
        @case("X-LIM-01", envs=("host",))
        def hangs(ctx):
            with open(os.path.join(ctx.work, "f"), "w") as f:
                f.write("x")
            ctx.log("work " + ctx.work)
            time.sleep(50)
        """

    def test_the_files_of_a_stopped_case_are_removed_but_not_the_directory_of_the_caller(self):
        with tempfile.TemporaryDirectory() as d:
            mine = os.path.join(d, "mine")
            os.mkdir(mine)
            with open(os.path.join(mine, "keep"), "w"):
                pass
            doc, err = self.run_cases(d, self.HANGS_WITH_A_FILE, "--time-limit", "2", "--tmp", mine)
            self.assertEqual(doc["cases"][0]["status"], "error")
            self.assertIn("work " + mine, err)
            self.assertEqual((os.listdir(mine), self.left), (["keep"], []))
            self.assertTrue(os.path.isfile(os.path.join(d, "out", doc["cases"][0]["evidence"][0])))

    def test_a_directory_with_a_mount_in_it_stays_and_is_named(self):
        with tempfile.TemporaryDirectory() as d:
            # a mount table that names the volume of the case
            fake = os.path.join(d, "bin")
            os.mkdir(fake)
            with open(os.path.join(fake, "mount"), "w") as f:
                f.write('#!/bin/sh\nfor w in %s/tmp/*/*; do echo "/dev/disk9 on $w/mnt (macfuse, local, fskit)"; done\n'
                        % os.path.realpath(d))
            os.chmod(os.path.join(fake, "mount"), 0o755)
            with mock.patch.dict(os.environ, PATH=fake + os.pathsep + os.environ["PATH"]):
                _doc, err = self.run_cases(d, self.HANGS_WITH_A_FILE, "--time-limit", "2")
            self.assertEqual(len(self.left), 1)
            work = os.path.join(self.tmp, self.left[0])
            self.assertIn("left %s: " % work, err)
            self.assertIn("mounted", err)
            self.assertEqual([fns for _dp, _dn, fns in os.walk(work) if "f" in fns], [["f"]])

    def test_the_directory_of_a_process_that_hangs_in_the_kernel_stays_and_is_named(self):
        with tempfile.TemporaryDirectory() as d:
            roots, mine = os.path.join(d, "cases"), os.path.join(d, "mine")
            os.mkdir(roots)
            os.mkdir(mine)
            write_case_module(roots, "m.py", self.HANGS_WITH_A_FILE)
            with mock.patch.object(run, "ended", return_value=False), mock.patch.object(sys, "stdout", io.StringIO()), \
                    mock.patch.object(sys, "stderr", io.StringIO()) as err:
                rc = run.main(self.base(roots, os.path.join(d, "out"))[3:] + ["--time-limit", "2", "--tmp", mine])
            self.assertEqual((rc, len(os.listdir(mine))), (1, 1))
            self.assertIn("does not end (it hangs in the kernel)", err.getvalue())
            self.assertIn("left %s: " % os.path.join(mine, os.listdir(mine)[0]), err.getvalue())

    def test_a_mount_that_appears_after_a_failed_removal_is_not_removed_through(self):
        with tempfile.TemporaryDirectory() as d:
            table = [b"", os.fsencode("/dev/disk9 on %s/case/mnt (macfuse)\n" % os.path.realpath(d))]
            with mock.patch.object(transport.LocalTransport, "run", side_effect=lambda *a, **k: transport.Result(0, table.pop(0), b"")), \
                    mock.patch.object(run.shutil, "rmtree") as removal, mock.patch.object(run.time, "sleep"), \
                    mock.patch.object(sys, "stderr", io.StringIO()) as err:
                run.remove_work(d, True)
            self.assertEqual((table, removal.call_count), ([], 1))
            self.assertIn("left %s: something is mounted in it" % d, err.getvalue())

    def test_sigterm_ends_the_case_and_removes_its_files(self):
        with tempfile.TemporaryDirectory() as d:
            roots, tmp, pid = os.path.join(d, "cases"), os.path.join(d, "tmp"), os.path.join(d, "pid")
            os.mkdir(roots)
            os.mkdir(tmp)
            write_case_module(roots, "m.py", """
                import os, time
                @case("X-LIM-01", envs=("host",))
                def hangs(ctx):
                    with open(%r, "w") as f:
                        f.write(str(os.getpid()))
                    ctx.log("ready")
                    time.sleep(50)
                """ % pid)
            p = subprocess.Popen(self.base(roots, os.path.join(d, "out")) + ["--time-limit", "40"], stdout=subprocess.DEVNULL,
                                 stderr=subprocess.PIPE, env=dict(os.environ, TMPDIR=tmp))
            for line in p.stderr:
                if b"ready" in line:
                    break
            p.terminate()
            p.communicate(timeout=30)
            self.assertEqual((p.returncode, os.listdir(tmp)), (143, []))
            with open(pid) as f, self.assertRaises(ProcessLookupError):
                os.kill(int(f.read()), 0)

    def test_when_the_directory_of_a_run_stays(self):
        for ended, table, stays in ((True, b"/dev/disk1 on / (apfs)\n", False), (True, None, True), (False, b"", True)):
            with tempfile.TemporaryDirectory() as d:
                work = os.path.join(d, "ntfsmac-run-x")
                os.makedirs(os.path.join(work, "case"))
                r = transport.Result(0 if table is not None else 124, table or b"", b"")
                with mock.patch.object(transport.LocalTransport, "run", return_value=r) as table_read, \
                        mock.patch.object(sys, "stderr", io.StringIO()) as err:
                    run.remove_work(work, ended)
                self.assertEqual(os.path.exists(work), stays)
                self.assertEqual("left %s: " % work in err.getvalue(), stays)
                self.assertEqual(table_read.called, ended)

    def test_a_run_in_its_limit_is_the_same_as_without(self):
        with tempfile.TemporaryDirectory() as d:
            body = """
                @case("X-LIM-01", envs=("host",))
                def ok(ctx): ctx.add_result_note("seen")
                @case("X-LIM-02", envs=("host",))
                def bad(ctx): ctx.fail("nope")
                """
            docs = []
            for sub, args in (("a", ()), ("b", ("--time-limit", "30"))):
                os.mkdir(os.path.join(d, sub))
                doc = self.run_cases(os.path.join(d, sub), body, *args)[0]
                for c in doc["cases"]:
                    c["duration_s"] = 0
                docs.append(doc["cases"])
            self.assertEqual(docs[0], docs[1])

    def test_wrong_limits_are_refused(self):
        for args, env in ((["--time-limit", "0"], {}), ([], {"NTFSMAC_HARNESS_LIMIT": "x"}), ([], {"NTFSMAC_HARNESS_LIMIT": "-5"})):
            r = subprocess.run([sys.executable, "-B", self.RUN, "--env", "B"] + args, env=dict(os.environ, **env),
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.returncode, 2)
            self.assertIn("limit", r.stderr.decode().lower())

    def test_a_transport_limit_stops_what_the_command_started(self):
        # the command is a script: its child would keep the pipe open, and the call would wait for it
        t = transport.LocalTransport()
        t0 = time.monotonic()
        r = t.run("echo before; sleep 40; echo after", timeout=1)
        self.assertEqual((r.rc, r.out), (124, b"before\n"))
        self.assertIn(b"timeout", r.err)
        with tempfile.TemporaryDirectory() as d:
            f = os.path.join(d, "f")
            self.assertEqual(t.run_to_file("echo before; sleep 40; echo after", f, timeout=1).rc, 124)
            with open(f, "rb") as g:
                self.assertEqual(g.read(), b"before\n")
            self.assertEqual(t.run_from_file("cat; sleep 40; echo after", f, timeout=1).out, b"before\n")
        self.assertLess(time.monotonic() - t0, 25)

    def guest(self, d, script):
        """A stand-in of the guest: tart.sh exec runs the command here; returns the environment for run.py --env B."""
        repo = os.path.join(d, "repo")
        shutil.copytree(os.path.join(TESTS, "harness"), os.path.join(repo, "tests", "harness"),
                        ignore=shutil.ignore_patterns("__pycache__"))
        cases = os.path.join(repo, "tests", "integration")
        os.makedirs(cases)
        write_case_module(cases, "m.py", """
            import time
            @case("X-LIM-01", envs=("B",))
            def ok(ctx): pass
            @case("X-LIM-02", envs=("B",))
            def hangs(ctx): time.sleep(50)
            """)
        os.makedirs(os.path.join(repo, "vm", "macos"))
        os.makedirs(os.path.join(d, "bin"))
        for p, text in ((os.path.join(repo, "vm", "macos", "tart.sh"), script),
                        (os.path.join(d, "bin", "tart"), 'shift 3\nexec "$@"\n')):  # tart exec -i NAME CMD...
            with open(p, "w") as f:
                f.write("#!/bin/sh\n" + text)
            os.chmod(p, 0o755)
        # COPYFILE_DISABLE: the tar of this Mac would add ._ files for the attributes that it finds
        return repo, dict(os.environ, COPYFILE_DISABLE="1", PATH=os.path.join(d, "bin") + os.pathsep + os.environ["PATH"])

    def orchestrate(self, d, script, limit, **patch):
        repo, env = self.guest(d, script)
        env["TMPDIR"] = os.path.join(d, "tmp")
        os.mkdir(env["TMPDIR"])
        code = ("import sys; sys.path.insert(0, %r); import run\n" % os.path.join(repo, "tests", "harness")
                + "".join("run.%s = %r\n" % kv for kv in patch.items())
                + "sys.exit(run.main(sys.argv[1:]))")
        out = os.path.join(d, "out")
        t0 = time.monotonic()
        r = subprocess.run([sys.executable, "-B", "-c", code, "--env", "B", "--vm", "x", "--out", out, "--git-sha", SHA,
                            "--dirty", "true", "--time-limit", str(limit)], env=env, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=100)
        self.took = time.monotonic() - t0
        self.left = os.listdir(env["TMPDIR"])
        return r

    def test_a_guest_run_sends_the_finished_cases_back(self):
        with tempfile.TemporaryDirectory() as d:
            r = self.orchestrate(d, '[ "$1 $3" = "exec --" ] || exit 2\nexec /bin/sh -c "$4"\n', 3)
            self.assertEqual(r.returncode, 1, r.stderr.decode())
            self.assertLess(self.took, 40)
            with open(r.stdout.decode().strip()) as f:
                doc = json.load(f)
            self.assertEqual([(c["id"], c["status"]) for c in doc["cases"]], [("X-LIM-01", "pass"), ("X-LIM-02", "error")])
            self.assertTrue(os.path.isfile(os.path.join(d, "out", doc["cases"][0]["evidence"][0])))
            self.assertEqual(self.left, [])

    def test_a_guest_that_does_not_answer_ends_at_the_limit_of_the_host(self):
        with tempfile.TemporaryDirectory() as d:
            # the agent does not answer the run; its client has a child that holds the pipe
            r = self.orchestrate(d, 'case $4 in mktemp* | "rm -rf /tmp/ntfsmac-h."*) exec /bin/sh -c "$4" ;; esac\n'
                                    'sleep 50\nexit 0\n', 1, SEND_BACK=1)
            self.assertEqual(r.returncode, 2, r.stderr.decode())
            self.assertIn("did not end in 2 s", r.stderr.decode())
            self.assertLess(self.took, 40)


class SchemaTests(unittest.TestCase):
    def test_valid(self):
        self.assertEqual(report.validate(good_doc()), [])

    def _bad(self, mutate, needle):
        doc = good_doc()
        mutate(doc)
        errs = report.validate(doc)
        self.assertTrue(any(needle in e for e in errs), "%r not in %r" % (needle, errs))

    def test_rejections(self):
        self._bad(lambda d: d.pop("git_sha"), "missing key: git_sha")
        self._bad(lambda d: d.update(extra=1), "unexpected key: extra")
        self._bad(lambda d: d.update(git_sha="abc"), "git_sha")
        self._bad(lambda d: d.update(dirty_tree="yes"), "dirty_tree")
        self._bad(lambda d: d.update(env="C"), "env")
        self._bad(lambda d: d.update(host_os=""), "host_os")
        self._bad(lambda d: d.update(started="yesterday"), "started")
        self._bad(lambda d: d.update(finished="2026-11-14T09:00:00Z"), "before started")
        self._bad(lambda d: d["cases"][0].update(status="passed"), "status")
        self._bad(lambda d: d["cases"][0].update(duration_s=-1), "duration_s")
        self._bad(lambda d: d["cases"][0].update(duration_s=True), "duration_s")
        self._bad(lambda d: d["cases"][0].update(evidence=["/abs/x"]), "evidence path")
        self._bad(lambda d: d["cases"][0].update(evidence=["a/../b"]), "evidence path")
        self._bad(lambda d: d["cases"][1].update(id="I-INT-01"), "duplicate id")
        self._bad(lambda d: d["cases"][0].pop("note"), "missing key note")

    def test_skip_without_note_is_error(self):
        for note in (None, "", "   "):
            doc = good_doc()
            doc["cases"][1]["note"] = note
            errs = report.validate(doc)
            self.assertTrue(any("skip needs a non-empty note" in e for e in errs), (note, errs))
        doc = good_doc()
        doc["cases"][0]["note"] = None  # a pass may have no note
        self.assertEqual(report.validate(doc), [])

    def test_write_result_name_and_refusal(self):
        with tempfile.TemporaryDirectory() as d:
            path = report.write_result(good_doc(), d)
            self.assertEqual(os.path.basename(path), "2026-11-14-0123456-A.json")
            with open(path) as f:
                self.assertEqual(report.validate(json.load(f)), [])
            bad = good_doc()
            bad["cases"][1]["note"] = ""
            with self.assertRaises(ValueError):
                report.write_result(bad, d)
            self.assertEqual(os.listdir(d), ["2026-11-14-0123456-A.json"])

    def test_repeated_runs_get_a_free_suffix(self):
        doc = good_doc()
        args = (doc["started"], doc["git_sha"], doc["env"])
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(report.free_suffix(d, *args), "")
            report.write_result(doc, d)
            self.assertEqual(report.free_suffix(d, *args), "-run2")
            p = report.write_result(doc, d, report.run_id(*args, suffix="-run2"))
            self.assertEqual(os.path.basename(p), "2026-11-14-0123456-A-run2.json")
            os.makedirs(os.path.join(d, "evidence", "2026-11-14-0123456-A-run3"))
            self.assertEqual(report.free_suffix(d, *args), "-run4")


class TransportTests(unittest.TestCase):
    def test_local_run_and_tree_roundtrip(self):
        t = transport.LocalTransport()
        r = t.run("printf abc; printf err >&2; exit 3")
        self.assertEqual((r.rc, r.out, r.err), (3, b"abc", b"err"))
        self.assertEqual(t.run("cat", input=b"\x00\xffbin").out, b"\x00\xffbin")
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "src")
            os.makedirs(os.path.join(src, "pkg", "__pycache__"))
            for rel, data in (("pkg/a.txt", b"A"), ("pkg/__pycache__/x.pyc", b"junk"), ("top.bin", b"\x00\x01")):
                with open(os.path.join(src, rel), "wb") as f:
                    f.write(data)
            t.put_tree(src, ["pkg", "top.bin"], os.path.join(d, "remote"))
            self.assertTrue(os.path.isfile(os.path.join(d, "remote", "pkg", "a.txt")))
            self.assertFalse(os.path.exists(os.path.join(d, "remote", "pkg", "__pycache__")))
            t.get_tree(os.path.join(d, "remote"), os.path.join(d, "back"))
            with open(os.path.join(d, "back", "top.bin"), "rb") as f:
                self.assertEqual(f.read(), b"\x00\x01")

    def test_extract_refuses_escape(self):
        import tarfile

        buf = io.BytesIO()
        with tarfile.open(fileobj=buf, mode="w") as tf:
            ti = tarfile.TarInfo("../evil")
            ti.size = 1
            tf.addfile(ti, io.BytesIO(b"x"))
        with tempfile.TemporaryDirectory() as d:
            with self.assertRaises(RuntimeError):
                transport.extract_tar(buf.getvalue(), d)


class RemountHashLogicTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = os.path.join(TESTS, "integration", "integrity", "remount_hash.py")
        spec = importlib.util.spec_from_file_location("remount_hash_under_test", path)
        cls.m = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.m)

    def test_sizes_cover_range_and_are_deterministic(self):
        s = self.m.plan_sizes(1, 100)
        self.assertEqual(len(s), 100)
        self.assertEqual((s[0], s[1]), (1024, 64 * 1024 * 1024))
        self.assertTrue(all(1024 <= x <= 64 * 1024 * 1024 for x in s))
        self.assertEqual(s, self.m.plan_sizes(1, 100))
        self.assertNotEqual(s, self.m.plan_sizes(2, 100))

    def test_compare_catches_each_kind_of_difference(self):
        with tempfile.TemporaryDirectory() as d:
            exp = self.m.write_files(d, 7, [1024, 5000, 3 * 1024 * 1024 + 17])
            self.assertEqual(self.m.compare(exp, self.m.hash_tree(d)), [])
            victim = os.path.join(d, self.m.rel_name(1))
            with open(victim, "r+b") as f:
                f.seek(100)
                b = f.read(1)
                f.seek(100)
                f.write(bytes([b[0] ^ 1]))
            bad = self.m.compare(exp, self.m.hash_tree(d))
            self.assertEqual(len(bad), 1)
            self.assertIn("sha256", bad[0])
            os.remove(os.path.join(d, self.m.rel_name(0)))
            with open(os.path.join(d, "extra.bin"), "wb") as f:
                f.write(b"x")
            bad = self.m.compare(exp, self.m.hash_tree(d))
            self.assertTrue(any("missing" in b for b in bad))
            self.assertTrue(any("extra" in b for b in bad))


class StreamingTransportTests(unittest.TestCase):
    def test_run_to_file_and_from_file(self):
        t = transport.LocalTransport()
        with tempfile.TemporaryDirectory() as d:
            src = os.path.join(d, "src.bin")
            dst = os.path.join(d, "dst.bin")
            data = bytes(range(256)) * 5000
            with open(src, "wb") as f:
                f.write(data)
            r = t.run_to_file("cat %s" % src, dst)
            self.assertEqual(r.rc, 0)
            with open(dst, "rb") as f:
                self.assertEqual(f.read(), data)
            r = t.run_from_file("wc -c", src)
            self.assertEqual(r.rc, 0)
            self.assertEqual(int(r.out.strip()), len(data))
            self.assertEqual(t.run_to_file("exit 3", dst).rc, 3)

    def test_vm_and_container_argv(self):
        vm = transport.VmTransport("x", "/t/tart.sh")
        self.assertEqual(vm._argv("c", False), ["/t/tart.sh", "exec", "x", "--", "c"])
        self.assertEqual(vm._argv("c", True), ["tart", "exec", "-i", "ntfsmac-x", "/bin/sh", "-c", "c"])
        ct = transport.ContainerTransport("/r/run.sh")
        self.assertEqual(ct._argv("c", True), ["/r/run.sh", "run", "--", "sh", "-c", "c"])


class CrossReadLogicTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        path = os.path.join(TESTS, "compatibility", "cross_read.py")
        spec = importlib.util.spec_from_file_location("cross_read_under_test", path)
        cls.m = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(cls.m)

    def docs(self):
        files = {"d00/f000.bin": [1024, "aa"], "uni/caf\u00e9.txt": [3, "bb"]}
        td = "d\td00\nf\td00/f000.bin\t1024\taa\nd\t.fseventsd\nf\t.fseventsd/uuid\t36\tcc\n"
        manifest = {"expected": files, "readback": dict(files), "dirs": ["d00", "uni"], "treedump": td,
                    "image_sha256": "11"}
        a = {"files": dict(files), "dirs": ["d00", "uni", ".other"], "treedump": td.replace("cc", "dd"),
             "image_sha256": "11", "ntfsfix": {"rc": 0, "out": ""}}
        return manifest, a

    def test_equal_inputs_pass(self):
        m, a = self.docs()
        bad, counts = self.m.judge(m, a, "11")
        self.assertEqual(bad, [])
        self.assertEqual(counts["files_linux"], 2)

    def test_each_kind_of_difference_is_reported(self):
        m, a = self.docs()
        a["files"]["d00/f000.bin"] = [1024, "zz"]
        a["files"]["extra"] = [1, "q"]
        a["dirs"] = ["d00"]
        a["treedump"] += "f\tx\t1\tq\n"
        a["ntfsfix"]["rc"] = 1
        a["image_sha256"] = "22"
        bad, _ = self.m.judge(m, a, "33")
        text = "\n".join(bad)
        for needle in ("sha256 zz", "unexpected extra file", "directory missing: uni", "treedump differs",
                       "ntfsfix -n", "guest and host copy", "guest and Linux copy"):
            self.assertIn(needle, text)

    def test_treedump_filter_only_drops_root_fseventsd(self):
        t = "d\t.fseventsd\nf\t.fseventsd/u\t1\tx\nd\tsub/.fseventsd\nf\ta\t1\ty\n"
        self.assertEqual(self.m.filter_treedump(t), "d\tsub/.fseventsd\nf\ta\t1\ty\n")

    def test_nfd_names_from_macos_are_normalised_for_comparison(self):
        import unicodedata
        nfc = "caf\u00e9"
        nfd = unicodedata.normalize("NFD", nfc)
        self.assertNotEqual(nfc, nfd)
        out, changed = self.m.nfc_keys({nfd + ".txt": 1, "plain": 2})
        self.assertEqual(out, {nfc + ".txt": 1, "plain": 2})
        self.assertEqual(changed, [nfd + ".txt"])
        self.assertEqual(self.m.filter_treedump("f\t" + nfd + "\t1\tx\n"), "f\t" + nfc + "\t1\tx\n")

    def test_extras_are_deterministic_nfc_and_listed(self):
        with tempfile.TemporaryDirectory() as d, tempfile.TemporaryDirectory() as e:
            x, dirs = self.m.write_extras(d, 5)
            y, _ = self.m.write_extras(e, 5)
            self.assertEqual(x, y)
            self.assertEqual(x["zero-length"][0], 0)
            self.assertEqual(self.m.hash_tree(d), {k: tuple(v) for k, v in x.items()})
            self.assertEqual(set(dirs) - set(self.m.list_dirs(d)), set())

    def test_case_skips_without_vm(self):
        with tempfile.TemporaryDirectory() as d:
            old = os.environ.pop("NTFSMAC_B_VM", None)
            try:
                r = subprocess.run([sys.executable, "-B", os.path.join(TESTS, "harness", "run.py"), "--env", "host",
                                    "--cases", "C-REF-01", "--out", d, "--git-sha", SHA, "--dirty", "true", "--quiet"],
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            finally:
                if old is not None:
                    os.environ["NTFSMAC_B_VM"] = old
            self.assertEqual(r.returncode, 0, r.stderr.decode())
            with open(r.stdout.decode().strip()) as f:
                doc = json.load(f)
            self.assertEqual(doc["cases"][0]["status"], "skip")
            self.assertEqual(report.validate(doc), [])


class CliTests(unittest.TestCase):
    def test_host_run_writes_valid_result_and_exit_codes(self):
        with tempfile.TemporaryDirectory() as d:
            roots = os.path.join(d, "cases")
            os.makedirs(roots)
            write_case_module(roots, "m.py", """
                @case("X-CLI-01", envs=("host",))
                def ok(ctx): pass
                @case("X-CLI-02", envs=("host",))
                def sk(ctx): ctx.skip("no hardware")
            """)
            out = os.path.join(d, "out")
            base = [sys.executable, "-B", os.path.join(TESTS, "harness", "run.py"), "--env", "host", "--roots", roots,
                    "--out", out, "--git-sha", SHA, "--dirty", "true", "--quiet"]
            r = subprocess.run(base, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.returncode, 0, r.stderr.decode())
            path = r.stdout.decode().strip()
            with open(path) as f:
                doc = json.load(f)
            self.assertEqual(report.validate(doc), [])
            self.assertTrue(doc["dirty_tree"])
            self.assertEqual([c["status"] for c in doc["cases"]], ["pass", "skip"])
            self.assertEqual(doc["guest_os"], None)
            r = subprocess.run(base + ["--cases", "NOPE-*"], stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.returncode, 2)
            write_case_module(roots, "n.py", '@case("X-CLI-03", envs=("host",))\ndef f(ctx): raise Fail("x")\n')
            r = subprocess.run(base, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.returncode, 1)


if __name__ == "__main__":
    unittest.main()
