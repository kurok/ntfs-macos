# SPDX-License-Identifier: GPL-2.0-or-later
"""Unit tests for result aggregation, the README status table, scripts/test-all.sh and
vm/macos/run-suite.sh (T-M5-01). Nothing here starts a VM, a container or a build: the external
commands are stubs on PATH. Run: python3 -m unittest discover -s tests/unit/harness"""

import glob
import gzip
import json
import os
import re
import shutil
import signal
import stat
import subprocess
import sys
import tempfile
import time
import unittest

sys.dont_write_bytecode = True
HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(os.path.dirname(HERE))
REPO = os.path.dirname(TESTS)
sys.path.insert(0, TESTS)

from harness import report  # noqa: E402

# A read-only checkout in a container has no usable git state. The stubbed runs put a `git` stub on
# PATH (GIT_STUB); nothing here sets variables in os.environ.
GIT_STUB = 'case "$*" in *rev-parse*) echo 1111111111111111111111111111111111111111 ;; esac; exit 0'

SHA = "0123456789abcdef0123456789abcdef01234567"
SHA2 = "fedcba9876543210fedcba9876543210fedcba98"
STARTED = "2026-11-20T10:00:00Z"


def mkcase(cid, status="pass", note=None, evidence=None):
    return {"id": cid, "status": status, "duration_s": 1.0, "evidence": evidence or [], "note": note}


def write_doc(d, name, env, cases, started="2026-11-14T10:00:00Z", dirty=False, sha=SHA):
    os.makedirs(d, exist_ok=True)
    doc = report.build_result(sha, dirty, env, "macOS 27", None, None, None, started, started, cases)
    with open(os.path.join(d, name), "w", encoding="utf-8") as f:
        json.dump(doc, f)
    return doc


def put(path, data):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb" if isinstance(data, bytes) else "w") as f:
        f.write(data)


class AggregateBase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.work = os.path.join(self.tmp.name, "work")
        self.out = os.path.join(self.tmp.name, "res", "2026-11-20-0123456-B.json")
        put(os.path.join(self.work, "stages.tsv"), "build\tpass\t3\tdone\tlogs/build.log\n")
        put(os.path.join(self.work, "logs", "build.log"), "compiling in %s/x and /Users/someone/y\n" % REPO)

    def agg(self, **kw):
        args = dict(works=[self.work], env="B", repo=REPO, out_path=self.out, sha=SHA, dirty=False, started=STARTED)
        args.update(kw)
        return report.aggregate(**args)

    def evidence_file(self, rel):
        return os.path.join(os.path.dirname(self.out), rel)


class AggregateTest(AggregateBase):
    def setUp(self):
        super().setUp()
        put(os.path.join(self.work, "stages.tsv"),
            "build\tpass\t3\tdone\tlogs/build.log\nstress\tskip\t0\tnone registered\t\ndaemon\tfail\t7\texit 1\t\n")
        put(os.path.join(self.work, "results", "evidence", "sub-B", "I-X-01.log"), "ok /private/tmp/abc\n")
        write_doc(os.path.join(self.work, "results"), "sub-B.json", "B",
                  [mkcase("I-X-01", evidence=["evidence/sub-B/I-X-01.log"]), mkcase("I-X-02", "skip", "no")])

    def test_aggregate_merges_stages_and_cases(self):
        doc = self.agg()
        self.assertEqual(report.validate(doc), [])
        ids = [c["id"] for c in doc["cases"]]
        self.assertEqual(ids, ["STAGE-B-BUILD", "STAGE-B-STRESS", "STAGE-B-DAEMON", "I-X-01", "I-X-02"])
        by = {c["id"]: c for c in doc["cases"]}
        self.assertEqual(by["STAGE-B-DAEMON"]["status"], "fail")
        self.assertEqual(by["STAGE-B-STRESS"]["note"], "none registered")
        text, ok = report.summarize(doc)
        self.assertFalse(ok)
        self.assertIn("STAGE-B-DAEMON", text)

    def test_evidence_copied_and_scrubbed(self):
        doc = self.agg()
        by = {c["id"]: c for c in doc["cases"]}
        for rel in by["STAGE-B-BUILD"]["evidence"] + by["I-X-01"]["evidence"]:
            self.assertTrue(rel.startswith("evidence/2026-11-20-0123456-B/"), rel)
            self.assertTrue(os.path.isfile(self.evidence_file(rel)), rel)
        with open(self.evidence_file(by["STAGE-B-BUILD"]["evidence"][0])) as f:
            log = f.read()
        self.assertNotIn("/Users/", log)
        self.assertIn("<repo>/x", log)
        with open(self.evidence_file(by["I-X-01"]["evidence"][0])) as f:
            self.assertIn("<tmp>/abc", f.read())

    def test_duplicate_case_ids_refused(self):
        write_doc(os.path.join(self.work, "results"), "other.json", "B", [mkcase("I-X-01")])
        with self.assertRaises(ValueError):
            self.agg()

    def test_bad_stage_line_refused(self):
        with open(os.path.join(self.work, "stages.tsv"), "a") as f:
            f.write("oops\tmaybe\t1\t\t\n")
        with self.assertRaises(ValueError):
            self.agg()

    def test_cli_exit_codes(self):
        cli = [sys.executable, "-B", os.path.join(TESTS, "harness", "report.py")]
        r = subprocess.run(cli + ["aggregate", "--env", "B", "--work", self.work, "--out", self.out,
                                  "--git-sha", SHA, "--dirty", "true"], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
        self.assertEqual(r.returncode, 1, r.stderr)  # the daemon stage failed
        with open(self.out) as f:
            self.assertTrue(json.load(f)["dirty_tree"])
        self.assertEqual(subprocess.run(cli + ["validate", self.out], stdout=subprocess.PIPE).returncode, 0)
        self.assertEqual(subprocess.run(cli + [self.out], stdout=subprocess.PIPE).returncode, 0)  # old interface


class ProvenanceTest(AggregateBase):
    """Review finding 1: a merged result that is dirty or from another commit taints the aggregate."""

    def test_dirty_sub_result_marks_aggregate_dirty(self):
        write_doc(os.path.join(self.work, "results"), "sub.json", "B", [mkcase("I-X-01")], dirty=True)
        doc = self.agg(dirty=False)
        self.assertTrue(doc["dirty_tree"])
        prov = [c for c in doc["cases"] if c["id"] == "STAGE-B-PROVENANCE"]
        self.assertEqual(len(prov), 1)
        self.assertIn("dirty", prov[0]["note"])

    def test_other_commit_marks_aggregate_dirty(self):
        write_doc(os.path.join(self.work, "results"), "sub.json", "B", [mkcase("I-X-01")], sha=SHA2)
        doc = self.agg(dirty=False)
        self.assertTrue(doc["dirty_tree"])
        note = [c for c in doc["cases"] if c["id"] == "STAGE-B-PROVENANCE"][0]["note"]
        self.assertIn(SHA2[:7], note)

    def cli_aggregate(self, dirty, tag):
        out = os.path.join(os.path.dirname(self.out), "2026-11-20-0123456-B-%s.json" % tag)
        cli = [sys.executable, "-B", os.path.join(TESTS, "harness", "report.py"), "aggregate", "--env", "B", "--work",
               self.work, "--out", out, "--git-sha", SHA, "--dirty", dirty]
        return subprocess.run(cli, stdout=subprocess.PIPE, stderr=subprocess.PIPE).returncode

    def test_aggregate_exit_status_for_a_dirty_or_foreign_result(self):
        """M5-F12: all stages passed, but the result is dirty or holds a sub-result of another commit: exit 3, not 0."""
        self.assertEqual(self.cli_aggregate("false", "clean"), 0)  # clean, no sub-result
        self.assertEqual(self.cli_aggregate("true", "dirty"), report.EXIT_DIRTY)
        write_doc(os.path.join(self.work, "results"), "sub.json", "B", [mkcase("I-X-01")], sha=SHA2)
        self.assertEqual(self.cli_aggregate("false", "foreign"), report.EXIT_DIRTY)  # sub-result from another commit
        self.assertEqual(report.EXIT_DIRTY, 3)

    def test_clean_same_commit_stays_clean(self):
        write_doc(os.path.join(self.work, "results"), "sub.json", "B", [mkcase("I-X-01")])
        doc = self.agg(dirty=False)
        self.assertFalse(doc["dirty_tree"])
        self.assertFalse([c for c in doc["cases"] if c["id"] == "STAGE-B-PROVENANCE"])


class ScrubTest(AggregateBase):
    """Review finding 4 and the LOW scrub items."""

    def test_non_utf8_log_is_scrubbed_on_bytes(self):
        put(os.path.join(self.work, "logs", "build.log"), b"bad \xff byte /Users/someone/secret\n")
        doc = self.agg()
        with open(self.evidence_file(doc["cases"][0]["evidence"][0]), "rb") as f:
            data = f.read()
        self.assertNotIn(b"/Users/", data)
        self.assertIn(b"\xff", data)
        self.assertIn(b"<home>/secret", data)

    def test_archives_are_not_stored_and_listed(self):
        put(os.path.join(self.work, "artifacts", "build", "keep.txt"), "see /Users/z/q\n")
        put(os.path.join(self.work, "artifacts", "build", "dump.bin"), gzip.compress(b"/Users/z/q"))
        put(os.path.join(self.work, "artifacts", "build", "disk.img"), b"\0" * 16)
        doc = self.agg()
        case = doc["cases"][0]
        self.assertFalse([e for e in case["evidence"] if e.endswith("dump.bin") or e.endswith("disk.img")])
        self.assertIn("dump.bin", case["note"])
        self.assertIn("disk.img", case["note"])
        self.assertTrue([e for e in case["evidence"] if e.endswith("keep.txt")])
        for dp, _dn, fns in os.walk(os.path.dirname(self.out)):
            for fn in fns:
                self.assertNotIn(fn, ("dump.bin", "disk.img"))

    def test_artifact_cap_is_noted(self):
        for i in range(report.MAX_ARTIFACTS_PER_STAGE + 3):
            put(os.path.join(self.work, "artifacts", "build", "f%03d.txt" % i), "x")
        case = self.agg()["cases"][0]
        self.assertIn("capped", case["note"])

    def test_stress_entry_result_cases_are_merged(self):
        """artifacts/<stage>/result.json of a stress entry: its cases appear next to the stage case, with evidence."""
        art = os.path.join(self.work, "artifacts", "stress-leaks")
        put(os.path.join(art, "summary.txt"), "at /Users/z/q\n")
        write_doc(art, "result.json", "B", [mkcase("S-LEAK-01", evidence=["summary.txt", "gone.txt"]),
                                           mkcase("S-LEAK-01-CONTROL")])
        doc = self.agg()
        self.assertEqual(report.validate(doc), [])
        cases = {c["id"]: c for c in doc["cases"]}
        self.assertIn("S-LEAK-01", cases)
        self.assertIn("S-LEAK-01-CONTROL", cases)
        self.assertIn("evidence not stored: gone.txt", cases["S-LEAK-01"]["note"])
        ev = cases["S-LEAK-01"]["evidence"]
        self.assertEqual(len(ev), 1)
        with open(self.evidence_file(ev[0])) as f:
            self.assertNotIn("/Users/", f.read())

    def test_stress_entry_failing_case_is_kept(self):
        art = os.path.join(self.work, "artifacts", "stress-leaks")
        write_doc(art, "result.json", "B", [mkcase("S-LEAK-01", "fail", "project leak")])
        c = [c for c in self.agg()["cases"] if c["id"] == "S-LEAK-01"][0]
        self.assertEqual(c["status"], "fail")

    def test_missing_sub_evidence_is_noted(self):
        write_doc(os.path.join(self.work, "results"), "sub.json", "B",
                  [mkcase("I-X-01", evidence=["evidence/sub/gone.log"])])
        case = [c for c in self.agg()["cases"] if c["id"] == "I-X-01"][0]
        self.assertIn("evidence not stored", case["note"])
        self.assertIn("gone.log", case["note"])

    def test_tmp_and_hostname_scrubbed(self):
        self.assertEqual(report.scrub_text("x /tmp/ntfsmac-out.1/a y"), "x <tmp>/ntfsmac-out.1/a y")
        self.assertEqual(report.scrub_text("at /private/tmp/q"), "at <tmp>/q")
        orig = report._hostnames
        report._hostnames = lambda: ["Testhost-7"]
        try:
            self.assertEqual(report.scrub_text("run on testhost-7 now"), "run on <host> now")
        finally:
            report._hostnames = orig


class AtomicEvidenceTest(AggregateBase):
    """Review finding 5: no evidence directory without a result file."""

    def test_failed_write_leaves_nothing(self):
        with self.assertRaises(ValueError):
            self.agg(started="not-a-timestamp")
        base = os.path.dirname(self.out)
        self.assertEqual([n for n in os.listdir(base)] if os.path.isdir(base) else [], [])

    def test_success_has_json_and_evidence_and_no_temp(self):
        self.agg()
        base = os.path.dirname(self.out)
        self.assertTrue(os.path.isfile(self.out))
        self.assertTrue(os.path.isdir(os.path.join(base, "evidence", "2026-11-20-0123456-B")))
        self.assertEqual(sorted(os.listdir(base)), ["2026-11-20-0123456-B.json", "evidence"])

    def test_existing_result_not_overwritten(self):
        self.agg()
        with self.assertRaises(ValueError):
            self.agg()


class NothingVerifiedTest(AggregateBase):
    """Review finding 2: a run in which nothing passed is not a success."""

    def test_all_skipped_is_not_ok(self):
        put(os.path.join(self.work, "stages.tsv"), "a\tskip\t0\tn\t\nb\tskip\t0\tn\t\n")
        text, ok = report.summarize(self.agg())
        self.assertFalse(ok)
        self.assertIn("nothing verified", text)

    def test_cli_exit_one_when_nothing_passed(self):
        put(os.path.join(self.work, "stages.tsv"), "a\tskip\t0\tn\t\n")
        cli = [sys.executable, "-B", os.path.join(TESTS, "harness", "report.py")]
        r = subprocess.run(cli + ["aggregate", "--env", "B", "--work", self.work, "--out", self.out,
                                  "--git-sha", SHA, "--dirty", "false"], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
        self.assertEqual(r.returncode, 1)
        self.assertIn(b"nothing verified", r.stderr)


FEATURES = [
    {"id": "f1", "name": "Feature one", "cases": ["I-A-*"]},
    {"id": "f2", "name": "Feature two", "cases": ["I-B-01"]},
    {"id": "f3", "name": "Feature three", "cases": ["I-C-01"]},
    {"id": "f4", "name": "Feature four", "cases": ["I-D-01"]},
    {"id": "f5", "name": "Feature five", "cases": ["I-E-01"]},
]


class FeatureStateTest(unittest.TestCase):
    """Review finding 7."""

    F = {"id": "f", "name": "F", "cases": ["I-*"]}

    def st(self, vm, linux=None, hw=()):
        return report.feature_state(self.F, vm, linux or {}, set(hw))[0]

    def test_verified_needs_every_case(self):
        self.assertEqual(self.st({"I-1": "pass", "I-2": "pass"}), "Verified (VM)")
        self.assertEqual(self.st({"I-1": "pass", "I-2": "skip"}), "Partial (VM)")

    def test_failure_beats_pass_and_hardware(self):
        self.assertEqual(self.st({"I-1": "pass", "I-2": "fail"}), "Failing (VM)")
        self.assertEqual(self.st({"I-1": "error"}, hw=["f"]), "Failing (VM)")
        self.assertEqual(self.st({}, {"I-1": "fail"}, hw=["f"]), "Failing (Linux)")

    def test_linux_states(self):
        self.assertEqual(self.st({}, {"I-1": "pass"}), "Linux only")
        self.assertEqual(self.st({}, {"I-1": "pass", "I-2": "fail"}), "Failing (Linux)")
        self.assertEqual(self.st({"I-1": "skip"}, {"I-1": "pass"}), "Linux only")

    def test_hardware_and_untested(self):
        self.assertEqual(self.st({}, hw=["f"]), "Verified (hardware)")
        self.assertEqual(self.st({}), "Untested")


def make_git_repo(d):
    """A throwaway repository: main has commits C1 <- C2 (HEAD); side has C3 off C1 (not an ancestor of
    HEAD). Returns (repo, C1, C2, C3), or None when the git binary is absent (any other git error is a failure)."""
    if shutil.which("git") is None:
        return None
    repo = os.path.join(d, "repo")
    os.makedirs(repo)

    def g(*a):
        r = subprocess.run(("git", "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "commit.gpgsign=false",
                            "-C", repo) + a, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        if r.returncode != 0:
            raise AssertionError("git %s failed: %s" % (" ".join(a), r.stderr.decode()[:200]))
        return r.stdout.decode().strip()
    g("init", "-q", "-b", "main")
    out = []
    for name in ("one", "two"):
        with open(os.path.join(repo, name), "w") as f:
            f.write(name)
        g("add", name)
        g("commit", "-q", "-m", name)
        out.append(g("rev-parse", "HEAD"))
    g("checkout", "-q", "-b", "side", out[0])
    with open(os.path.join(repo, "three"), "w") as f:
        f.write("three")
    g("add", "three")
    g("commit", "-q", "-m", "three")
    c3 = g("rev-parse", "HEAD")
    g("checkout", "-q", "main")
    return repo, out[0], out[1], c3


class ReadmeTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.tmp.name
        self.git = make_git_repo(d)  # None: no git binary; the tests that need it skip with that reason
        self.sha = self.git[2] if self.git else SHA
        self.res = os.path.join(d, "results")
        os.makedirs(os.path.join(self.res, "hardware"))
        self.feat = os.path.join(d, "features.json")
        with open(self.feat, "w") as f:
            json.dump(FEATURES, f)
        write_doc(self.res, "a.json", "B", [mkcase("I-A-01"), mkcase("I-A-02"), mkcase("I-B-01", "fail")],
                  "2026-11-14T10:00:00Z", sha=self.sha)
        # a newer B run re-runs I-B-01 (now passes) and only skips I-A-01: a skip never hides a pass
        write_doc(self.res, "b.json", "B", [mkcase("I-B-01"), mkcase("I-A-01", "skip", "n")], "2026-11-15T10:00:00Z",
                  sha=self.sha)
        write_doc(self.res, "lin.json", "A", [mkcase("I-C-01")], "2026-11-15T10:00:00Z", sha=self.sha)
        write_doc(self.res, "dirty.json", "B", [mkcase("I-D-01")], "2026-11-16T10:00:00Z", dirty=True, sha=self.sha)
        with open(os.path.join(self.res, "hardware", "2026-11-17-%s.md" % self.sha[:7]), "w") as f:
            f.write("Hardware-verified: f5\n")
        self.readme = os.path.join(d, "README.md")
        with open(self.readme, "w") as f:
            f.write("intro\n\n<!-- status-table:begin -->\nold\n<!-- status-table:end -->\n\ntail\n")

    def states(self):
        out = {}
        for line in report.render_table(self.res, self.feat).splitlines():
            parts = [p.strip() for p in line.strip("|").split("|")]
            if parts[0].startswith("Feature "):
                out[parts[0]] = parts[1]
        return out

    def test_states(self):
        s = self.states()
        self.assertEqual(s["Feature one"], "Verified (VM)")  # the later skip of I-A-01 does not hide its pass
        self.assertEqual(s["Feature two"], "Verified (VM)")
        self.assertEqual(s["Feature three"], "Linux only")
        self.assertEqual(s["Feature four"], "Untested")  # its only pass is from a dirty tree
        self.assertEqual(s["Feature five"], "Verified (hardware)")

    def test_table_names_no_result_files(self):
        self.assertNotIn(".json", report.render_table(self.res, self.feat))

    def need_git(self):
        if self.git is None:
            self.skipTest("the git binary is not installed")

    def run_cli(self, *extra):
        self.need_git()
        cli = [sys.executable, "-B", os.path.join(TESTS, "harness", "report.py"), "--repo", self.git[0], "readme",
               "--readme", self.readme, "--results-dir", self.res, "--features", self.feat]
        return subprocess.run(cli + list(extra), stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def rows(self, **kw):
        out = {}
        for line in report.render_table(self.res, self.feat, **kw).splitlines():
            parts = [p.strip() for p in line.strip("|").split("|")]
            if len(parts) > 1 and parts[0] != "Feature" and not parts[0].startswith("---"):
                out[parts[0]] = parts[1:]
        return out

    def test_row_shows_the_commit_of_the_newest_result(self):
        self.need_git()
        _repo, c1, c2, _c3 = self.git
        # f1: I-A-01, I-A-02 come from a.json (c2); a newer run on c2 re-runs I-B-01 only
        r = self.rows(repo=self.git[0])
        self.assertEqual(r["Feature one"][-1], c2[:7])
        self.assertEqual(r["Feature four"][-1], "-")  # no clean result
        self.assertEqual(r["Feature five"][-1], c2[:7])  # the commit in the hardware file name
        # a newer result on an older commit still counts as the newest result of the row
        write_doc(self.res, "c.json", "B", [mkcase("I-A-01")], "2026-11-18T10:00:00Z", sha=c1)
        self.assertEqual(self.rows(repo=self.git[0])["Feature one"][-1], c1[:7])

    def test_commit_is_that_of_the_side_that_decided_the_state(self):
        self.need_git()
        _repo, c1, c2, _c3 = self.git
        # (a) a hardware sign-off (c2) and a newer VM failure (c1): Failing (VM), the failure's commit
        write_doc(self.res, "f.json", "B", [mkcase("I-E-01", "fail")], "2026-11-19T10:00:00Z", sha=c1)
        r = self.rows(repo=self.git[0])["Feature five"]
        self.assertEqual((r[0], r[-1]), ("Failing (VM)", c1[:7]))
        # (b) the Linux case fails (c1, newest) while a VM pass exists (c2): Failing (Linux), the Linux commit
        write_doc(self.res, "vm.json", "B", [mkcase("I-C-01")], "2026-11-19T11:00:00Z", sha=c2)
        write_doc(self.res, "lf.json", "A", [mkcase("I-C-01", "fail")], "2026-11-19T12:00:00Z", sha=c1)
        r = self.rows(repo=self.git[0])["Feature three"]
        self.assertEqual((r[0], r[-1]), ("Failing (Linux)", c1[:7]))

    def test_result_of_a_commit_that_is_not_an_ancestor_is_ignored(self):
        self.need_git()
        _repo, _c1, _c2, c3 = self.git
        write_doc(self.res, "side.json", "B", [mkcase("I-D-01")], "2026-11-19T10:00:00Z", sha=c3)
        write_doc(self.res, "gone.json", "B", [mkcase("I-A-01", "fail")], "2026-11-19T11:00:00Z", sha="0" * 40)
        self.assertEqual(self.rows()["Feature four"][0], "Verified (VM)")  # unfiltered: counted
        self.assertEqual(self.rows()["Feature one"][0], "Failing (VM)")
        r = self.rows(repo=self.git[0])
        self.assertEqual(r["Feature four"][0], "Untested")  # filtered: the side branch and the unknown commit do not count
        self.assertEqual(r["Feature one"][0], "Verified (VM)")

    def test_hardware_line_is_bound_to_the_commit_in_the_file_name(self):
        self.need_git()
        _repo, _c1, _c2, c3 = self.git
        hw = os.path.join(self.res, "hardware")
        os.unlink(os.path.join(hw, "2026-11-17-%s.md" % self.sha[:7]))
        for name in ("2026-11-17.md", "notes.md", "2026-11-17-%s.md" % c3[:7]):  # no commit, no date, not an ancestor
            with open(os.path.join(hw, name), "w") as f:
                f.write("Hardware-verified: f5\n")
        self.assertEqual(self.rows(repo=self.git[0])["Feature five"][0], "Untested")
        with open(os.path.join(hw, "2026-11-18-%s.md" % self.git[1][:7]), "w") as f:
            f.write("Hardware-verified: f5\n")
        self.assertEqual(self.rows(repo=self.git[0])["Feature five"], ["Verified (hardware)", "hardware run", self.git[1][:7]])

    def test_short_results_never_decide_a_row(self):
        write_doc(self.res, "s.json", "B", [mkcase("I-D-01-SHORT")], "2026-11-19T10:00:00Z", sha=self.sha)
        f = [{"id": "x", "name": "X", "cases": ["I-D-*", "I-D-01"]}]
        with open(self.feat, "w") as fh:
            json.dump(f, fh)
        self.assertEqual(self.rows()["X"][0], "Untested")  # a -SHORT pass is not a pass of the row
        write_doc(self.res, "t.json", "B", [mkcase("I-D-01"), mkcase("I-D-01-SHORT", "fail")], "2026-11-20T10:00:00Z",
                  sha=self.sha)
        self.assertEqual(self.rows()["X"][0], "Verified (VM)")  # and a -SHORT failure is not a failure of it

    def test_idempotent_and_check(self):
        self.assertEqual(self.run_cli("--check").returncode, 1)  # stale
        self.assertEqual(self.run_cli().returncode, 0)
        with open(self.readme) as f:
            first = f.read()
        self.assertTrue(first.startswith("intro\n"))
        self.assertTrue(first.endswith("\ntail\n"))
        self.assertEqual(self.run_cli().returncode, 0)
        with open(self.readme) as f:
            self.assertEqual(f.read(), first)
        self.assertEqual(self.run_cli("--check").returncode, 0)
        # a new result that changes no status leaves the table current (it names no files)
        write_doc(self.res, "same.json", "B", [mkcase("I-B-01")], "2026-11-18T10:00:00Z", sha=self.sha)
        self.assertEqual(self.run_cli("--check").returncode, 0)
        write_doc(self.res, "d.json", "B", [mkcase("I-B-01", "fail")], "2026-11-18T11:00:00Z", sha=self.sha)
        self.assertEqual(self.run_cli("--check").returncode, 1)

    def test_readme_without_resolvable_head_exits_2(self):
        self.need_git()
        empty = os.path.join(self.tmp.name, "empty")
        os.makedirs(empty)
        env = dict(os.environ, GIT_CEILING_DIRECTORIES=self.tmp.name)  # git must not find a repository above
        r = subprocess.run([sys.executable, "-B", os.path.join(TESTS, "harness", "report.py"), "--repo", empty,
                            "readme", "--print", "--results-dir", self.res, "--features", self.feat],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE, env=env)
        self.assertEqual(r.returncode, 2)
        self.assertIn(b"cannot resolve", r.stderr)

    def test_missing_markers(self):
        with open(self.readme, "w") as f:
            f.write("no markers\n")
        self.assertEqual(self.run_cli().returncode, 2)


# ---------------------------------------------------------------------------------------------
# scripts/test-all.sh and vm/macos/run-suite.sh
# ---------------------------------------------------------------------------------------------

def plan_lines(text):
    """[(name, rest)] of the numbered plan lines (the nested run-suite plan included), in order."""
    out = []
    for line in text.splitlines():
        m = re.match(r"^\s*\d+\s+(\S+)\s+(.*)$", line)
        if m:
            out.append((m.group(1), m.group(2)))
    return out


class DryRunTest(unittest.TestCase):
    def run_all(self, *args):
        # never the real default VM slot directory (~/.cache/ntfsmac-vm/slots, T-M7-56)
        with tempfile.TemporaryDirectory() as d:
            e = dict(os.environ, NTFSMAC_VM_SLOT_DIR=os.path.join(d, "slots"))
            return subprocess.run(["sh", os.path.join(REPO, "scripts", "test-all.sh")] + list(args),
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, cwd=REPO, env=e)

    def names(self, *args):
        r = self.run_all(*args, "--dry-run")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertIn("nothing was run", r.stdout.decode())
        return plan_lines(r.stdout.decode())

    def test_plans_name_every_stage_in_order(self):
        self.assertEqual([n for n, _ in self.names("--env", "host")],
                         ["build-release", "unit-release", "product-build", "build-asan", "unit-asan", "harness",
                          "stress"])
        self.assertEqual([n for n, _ in self.names("--env", "A")],
                         ["preflight", "selftest", "unit-probe", "unit-volmark", "harness", "stress-crashsweep"])
        self.assertEqual([n for n, _ in self.names("--env", "B")],
                         ["preflight", "build-release", "fixtures", "guest-build", "integration", "compat", "daemon",
                          "stress-disconnect", "stress-kill", "stress-leaks", "stress-parallel", "stress-soak"])

    def test_host_never_runs_the_vm_cases(self):
        d = dict(self.names("--env", "host"))
        self.assertTrue(d["harness"].endswith("]"))

    def test_quick_states(self):
        d = dict(self.names("--env", "A", "--quick"))
        self.assertTrue(d["unit-probe"].endswith("[skipped by --quick]"))
        self.assertTrue(d["unit-volmark"].endswith("[skipped by --quick]"))
        self.assertTrue(d["stress-crashsweep"].endswith("[skipped by --quick]"))
        self.assertNotIn("[", d["selftest"])
        self.assertIn("--cases I-INT-*", d["harness"])
        db = dict(self.names("--env", "B", "--quick"))
        self.assertTrue(db["compat"].endswith("[skipped by --quick]"))
        self.assertTrue(db["daemon"].endswith("[skipped by --quick]"))

    def test_cases_runs_only_harness(self):
        d = dict(self.names("--env", "A", "--cases", "I-INT-*"))
        for n in ("selftest", "unit-probe", "unit-volmark", "stress-crashsweep"):
            self.assertTrue(d[n].endswith("[not selected by --cases]"), n)
        self.assertIn("--env A --cases I-INT-*", d["harness"])
        self.assertNotIn("[", d["harness"])

    def test_dry_run_writes_nothing(self):
        with tempfile.TemporaryDirectory() as d:
            out = os.path.join(d, "r.json")
            self.assertEqual(self.run_all("--env", "host", "--dry-run", "--out", out).returncode, 0)
            self.assertFalse(os.path.exists(out))

    def test_usage_errors(self):
        self.assertEqual(self.run_all().returncode, 2)
        self.assertEqual(self.run_all("--env", "C").returncode, 2)
        self.assertEqual(self.run_all("--env", "A", "--bogus").returncode, 2)

    def test_stress_registry(self):
        r = self.run_all("--list-stress", "A")
        self.assertEqual(r.returncode, 0)
        self.assertIn("crashsweep", r.stdout.decode())
        self.assertEqual(self.run_all("--list-stress", "B").stdout.decode().split(), ["disconnect", "kill", "leaks", "parallel", "soak"])

    def test_usage_text_states_three_commands(self):
        r = subprocess.run(["sh", os.path.join(REPO, "scripts", "test-all.sh"), "--help"], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
        self.assertIn("THREE commands", r.stderr.decode())

    def test_help_prints_the_whole_header(self):
        # the header up to the line before `set -eu`, whatever its length (it grew and was cut before)
        r = subprocess.run(["sh", os.path.join(REPO, "scripts", "test-all.sh"), "--help"], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
        t = r.stderr.decode()
        self.assertIn("must accept 3 itself", t.splitlines()[-1])
        self.assertNotIn("set -eu", t)
        r = subprocess.run(["sh", os.path.join(REPO, "vm", "macos", "run-suite.sh"), "--help"], stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
        self.assertEqual(r.returncode, 0)
        t = r.stdout.decode()
        for opt in ("--slot-dir DIR", "--no-guest-build", "--dry-run"):
            self.assertIn(opt, t)
        self.assertTrue(t.splitlines()[-1].startswith("Exit: 0"), t.splitlines()[-1])
        self.assertNotIn("set -eu", t)


def make_stubs(d, scripts):
    bindir = os.path.join(d, "bin")
    os.makedirs(bindir, exist_ok=True)
    scripts = dict(scripts)
    scripts.setdefault("git", GIT_STUB)
    for name, body in scripts.items():
        p = os.path.join(bindir, name)
        with open(p, "w") as f:
            f.write("#!/bin/sh\n" + body + "\n")
        os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR)
    return bindir


# vm/macos/tart.sh refuses to run on another system than an Apple silicon Mac; these tests run in the Linux container too
UNAME_MAC = 'case $1 in -s) echo Darwin ;; -m) echo arm64 ;; *) exit 2 ;; esac'
# a tart whose list fails: the first STUB_LIST_FAILS times, or always
LIST_FAILS = ('n=$(($(cat "$STUB_DIR/lists" 2>/dev/null || echo 0) + 1)); echo "$n" >"$STUB_DIR/lists"\n'
              '[ "$n" -gt "${STUB_LIST_FAILS:-99}" ] || { printf "no answer\\nat all\\n" >&2; exit 1; }\necho ntfsmac-golden')

HOST_STUBS = {
    "cmake": "exit 0",
    "ctest": 'echo "100% tests passed, 0 tests failed out of 3"; exit ${STUB_CTEST_RC:-0}',
}


class TestAllStubbedTest(unittest.TestCase):
    """scripts/test-all.sh really running, with stub cmake/ctest/docker on PATH."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.d = self.tmp.name
        os.makedirs(os.path.join(self.d, "tmp"))

    def run_all(self, stubs, *args, **env):
        bindir = make_stubs(self.d, stubs)
        e = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"], TMPDIR=os.path.join(self.d, "tmp"))
        e.update(env)
        return subprocess.run(["sh", os.path.join(REPO, "scripts", "test-all.sh")] + list(args), cwd=REPO, env=e,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def result(self, name="r.json"):
        with open(os.path.join(self.d, name)) as f:
            doc = json.load(f)
        self.assertEqual(report.validate(doc), [])
        return doc, {c["id"]: c for c in doc["cases"]}

    def leftovers(self):
        return glob.glob(os.path.join(self.d, "tmp", "ntfsmac-test-all.*"))

    def test_host_quick_passes(self):
        out = os.path.join(self.d, "r.json")
        r = self.run_all(HOST_STUBS, "--env", "host", "--quick", "--out", out)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        doc, by = self.result()
        self.assertEqual(by["STAGE-HOST-UNIT-RELEASE"]["status"], "pass")
        self.assertIn("100% tests passed", by["STAGE-HOST-UNIT-RELEASE"]["note"])
        self.assertEqual(by["STAGE-HOST-BUILD-ASAN"]["status"], "skip")
        self.assertEqual(self.leftovers(), [])  # the work directory is removed after a good run

    def test_unit_stages_run_ctest_in_parallel(self):
        """T-M7-84: both unit stages give ctest -j with the number of processors, at most 12, and keep the preset
        (its outputOnFailure names a failed test with its output). T-M7-123: only the sanitizer stage leaves the
        tests of scripts out, and only its note says so. Between them the product build runs one test: its daemon
        refuses the test options (T-M7-118)."""
        log = os.path.join(self.d, "ctest.log")
        for cpus, jobs in (("5", "5"), ("64", "12")):
            put(log, "")
            stubs = dict(HOST_STUBS, nproc="echo " + cpus, ctest='echo "$*" >>"%s"; %s' % (log, HOST_STUBS["ctest"]))
            r = self.run_all(stubs, "--env", "host", "--out", os.path.join(self.d, "r%s.json" % cpus))
            self.assertEqual(r.returncode, 0, r.stderr.decode())
            with open(log) as f:
                calls = f.read().splitlines()
            self.assertEqual(calls, ["--preset release -j " + jobs,
                                     r"--test-dir build/product -R ^daemon\.options$ --no-tests=error --output-on-failure",
                                     "--preset asan -LE scripts -j " + jobs])
            _doc, by = self.result("r%s.json" % cpus)
            self.assertEqual(by["STAGE-HOST-UNIT-RELEASE"]["note"], "100% tests passed, 0 tests failed out of 3")
            self.assertEqual(by["STAGE-HOST-UNIT-ASAN"]["note"], "100% tests passed, 0 tests failed out of 3; "
                             "left out: the label scripts (run in unit-release)")

    def test_product_build_makes_the_programs(self):
        """T-M7-124: the stage builds the daemon program and the CLI. The library ntfsmac_daemon leaves main.c out.
        A failure of its one test fails the stage (T-M7-118)."""
        log = os.path.join(self.d, "cmake.log")
        r = self.run_all(dict(HOST_STUBS, cmake='echo "$*" >>"%s"' % log), "--env", "host", "--quick",
                         "--out", os.path.join(self.d, "r.json"))
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        with open(log) as f:
            calls = f.read().splitlines()
        self.assertIn("--build --preset product --target ntfsmacd ntfsmac", calls)
        _doc, by = self.result()
        self.assertEqual(by["STAGE-HOST-PRODUCT-BUILD"]["status"], "pass")
        bad = 'case "$*" in *build/product*) exit 8 ;; esac; ' + HOST_STUBS["ctest"]
        self.run_all(dict(HOST_STUBS, ctest=bad), "--env", "host", "--quick", "--out", os.path.join(self.d, "bad.json"))
        _doc, by = self.result("bad.json")
        self.assertEqual(by["STAGE-HOST-PRODUCT-BUILD"]["status"], "fail")
        self.assertEqual(by["STAGE-HOST-UNIT-RELEASE"]["status"], "pass")

    def test_mode_record_full_quick_cases(self):
        """STAGE-HOST-MODE says which kind of run wrote the file (ci-local --verify-result accepts only full)."""
        for name, args, want in (("full.json", (), "full"), ("quick.json", ("--quick",), "quick"),
                                 ("cases.json", ("--cases", "X-*"), "cases=X-*")):
            out = os.path.join(self.d, name)
            self.run_all(HOST_STUBS, "--env", "host", "--out", out, *args)
            _doc, by = self.result(name)
            self.assertEqual(by["STAGE-HOST-MODE"]["status"], "pass", name)
            self.assertEqual(by["STAGE-HOST-MODE"]["note"], want, name)

    @unittest.skipUnless(subprocess.run(["git", "-C", REPO, "rev-parse", "--verify", "-q", "HEAD"],
                                        stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL).returncode == 0,
                         "no git checkout (the Linux container): the gate needs a commit; runs in the host ctest")
    def test_real_full_host_result_passes_the_gate_stage_and_mode_rules(self):
        """A real (stubbed-command) full host result, through ci-local --verify-result with the REAL plan: the
        by-design skips of the plan (harness, stress) and the mode record are accepted. It would have failed
        while the gate and test-all.sh disagreed about the note of the host harness skip."""
        out = os.path.join(self.d, "r.json")
        r = self.run_all(HOST_STUBS, "--env", "host", "--out", out)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        doc, by = self.result()
        self.assertEqual(by["STAGE-HOST-HARNESS"]["status"], "skip")
        self.assertEqual(by["STAGE-HOST-STRESS"]["status"], "skip")
        git_sha = subprocess.run(["git", "-C", REPO, "rev-parse", "HEAD"], stdout=subprocess.PIPE).stdout.decode().strip()
        doc["git_sha"], doc["dirty_tree"] = git_sha, False  # the tree under test is this checkout, maybe dirty
        res = os.path.join(self.d, "2026-11-20-%s-host.json" % git_sha[:7])
        with open(res, "w") as f:
            json.dump(doc, f)
        ci_doc = dict(doc, cases=[{"id": "STAGE-HOST-BOOTSTRAP", "status": "pass", "duration_s": 1, "evidence": [],
                                   "note": None},
                                  {"id": "STAGE-HOST-TSAN", "status": "pass", "duration_s": 1, "evidence": [], "note": None},
                                  {"id": "STAGE-HOST-STATIC-ANALYSIS", "status": "pass", "duration_s": 1, "evidence": [],
                                   "note": None}])
        ci_res = os.path.join(self.d, "2026-11-20-%s-host-ci.json" % git_sha[:7])
        with open(ci_res, "w") as f:
            json.dump(ci_doc, f)
        e = dict(os.environ, TMPDIR=os.path.join(self.d, "tmp"))
        e.pop("CI_LOCAL_TEST_ALL", None)
        cmd = ["sh", os.path.join(REPO, "scripts", "ci-local.sh"), "--verify-result", res, "--pre-commit",
               "--require-env", "host"]
        g = subprocess.run(cmd + ["--verify-result", ci_res], cwd=REPO, env=e, stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT)
        self.assertEqual(g.returncode, 0, g.stdout.decode())
        self.assertIn("verify-result: PASSED", g.stdout.decode())
        # the same result without the -ci file only lacks the own stages: no stage or mode complaint
        g = subprocess.run(cmd, cwd=REPO, env=e, stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
        txt = g.stdout.decode()
        self.assertEqual(g.returncode, 1, txt)
        self.assertIn("lacks the stage case(s): STAGE-HOST-BOOTSTRAP, STAGE-HOST-TSAN, STAGE-HOST-STATIC-ANALYSIS", txt)
        for bad in ("not passed", "not a full run", "run-mode"):
            self.assertNotIn(bad, txt)

    def test_dirty_result_exits_3_with_a_distinct_message(self):
        """M5-F12: every stage passed on a dirty tree: the result is marked dirty and the exit status is 3 (not 0)."""
        dirty_git = 'case "$*" in *rev-parse*) echo 1111111111111111111111111111111111111111 ;; *status*) echo " M src/x.c" ;; esac; exit 0'
        out = os.path.join(self.d, "r.json")
        r = self.run_all(dict(HOST_STUBS, git=dirty_git), "--env", "host", "--quick", "--out", out)
        self.assertEqual(r.returncode, 3, r.stderr.decode())
        self.assertIn("PASSED (dirty, not usable for a gate)", r.stderr.decode())
        doc, _by = self.result()
        self.assertTrue(doc["dirty_tree"])
        # a failure on a dirty tree stays a failure (1), and a clean pass stays 0
        r = self.run_all(dict(HOST_STUBS, git=dirty_git), "--env", "host", "--quick", "--out", out + "2",
                         STUB_CTEST_RC="1")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        r = self.run_all(HOST_STUBS, "--env", "host", "--quick", "--out", out + "3")
        self.assertEqual(r.returncode, 0, r.stderr.decode())

    def test_failure_does_not_stop_the_run(self):
        out = os.path.join(self.d, "r.json")
        stubs = dict(HOST_STUBS, ctest='case "$*" in "--preset release"*) STUB_CTEST_RC=1 ;; esac; ' + HOST_STUBS["ctest"])
        r = self.run_all(stubs, "--env", "host", "--quick", "--out", out)
        self.assertEqual(r.returncode, 1)
        _doc, by = self.result()
        self.assertEqual(by["STAGE-HOST-UNIT-RELEASE"]["status"], "fail")
        self.assertEqual(by["STAGE-HOST-PRODUCT-BUILD"]["status"], "pass")  # a later stage still ran

    def test_nothing_verified_is_not_success(self):
        out = os.path.join(self.d, "r.json")
        r = self.run_all(HOST_STUBS, "--env", "host", "--cases", "X", "--out", out)
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        self.assertIn("nothing verified", r.stderr.decode())

    def test_missing_stage_command_is_a_failure(self):
        out = os.path.join(self.d, "r.json")
        r = self.run_all({"cmake": "exit 3", "ctest": "exit 0"}, "--env", "host", "--quick", "--out", out)
        self.assertEqual(r.returncode, 1)
        _doc, by = self.result()
        self.assertEqual(by["STAGE-HOST-BUILD-RELEASE"]["status"], "fail")
        self.assertIn("exit 3", by["STAGE-HOST-BUILD-RELEASE"]["note"])

    def test_preflight_failure_skips_every_later_stage(self):
        out = os.path.join(self.d, "r.json")
        r = self.run_all({"docker": "exit 1"}, "--env", "A", "--out", out)
        self.assertEqual(r.returncode, 1)
        _doc, by = self.result()
        self.assertEqual(by["STAGE-A-PREFLIGHT"]["status"], "fail")
        for n in ("SELFTEST", "UNIT-PROBE", "UNIT-VOLMARK", "HARNESS", "STRESS-CRASHSWEEP"):
            c = by["STAGE-A-" + n]
            self.assertEqual(c["status"], "skip", n)
            self.assertEqual(c["note"], "preflight failed", n)

    def test_missing_image_is_reported_not_built(self):
        log = os.path.join(self.d, "docker.log")
        docker = 'echo "$@" >>"%s"; case "$1 $2" in "image inspect") exit 1;; esac; exit 0' % log
        out = os.path.join(self.d, "r.json")
        r = self.run_all({"docker": docker}, "--env", "A", "--out", out)
        self.assertEqual(r.returncode, 1)
        _doc, by = self.result()
        self.assertEqual(by["STAGE-A-PREFLIGHT"]["status"], "fail")
        with open(os.path.join(self.d, "r.json")) as f:
            self.assertIn("vm/linux/run.sh build", f.read())
        with open(log) as f:
            calls = f.read()
        self.assertNotIn("build", calls)
        self.assertNotIn("pull", calls)

    def test_a_list_of_vms_that_failed_is_not_a_missing_golden_vm(self):
        no_list = "cannot tell if the VM ntfsmac-golden exists: tart.sh: tart list failed: no answer"
        for n, (tart, want, other) in enumerate(((LIST_FAILS, no_list, "does not exist"),
                                                 ("exit 0", "the VM ntfsmac-golden does not exist", "cannot tell"))):
            with self.subTest(want=want):
                out = os.path.join(self.d, "r%d.json" % n)
                r = self.run_all({"tart": tart, "uname": UNAME_MAC, "docker": "exit 1",
                                  "sleep": '[ "$1" != 1 ] || exit 0\nexec /bin/sleep "$@"'},
                                 "--env", "B", "--slot-dir", os.path.join(self.d, "slots"), "--out", out, STUB_DIR=self.d)
                self.assertEqual(r.returncode, 1, r.stderr.decode())
                _doc, by = self.result("r%d.json" % n)
                self.assertEqual(by["STAGE-B-PREFLIGHT"]["status"], "fail")
                self.assertIn(want, by["STAGE-B-PREFLIGHT"]["note"])
                self.assertNotIn(other, by["STAGE-B-PREFLIGHT"]["note"])
                self.assertEqual({i: c["status"] for i, c in by.items() if c["status"] != "skip"},
                                 {"STAGE-B-PREFLIGHT": "fail", "STAGE-B-MODE": "pass"})  # (the mode of the run is no work)

    def test_existing_out_refused(self):
        out = os.path.join(self.d, "r.json")
        put(out, "{}")
        self.assertEqual(self.run_all(HOST_STUBS, "--env", "host", "--quick", "--out", out).returncode, 2)

    @unittest.skipIf(hasattr(os, "geteuid") and os.geteuid() == 0, "root ignores directory permissions")
    def test_write_failure_keeps_the_work_directory(self):
        ro = os.path.join(self.d, "ro")
        os.makedirs(ro)
        os.chmod(ro, 0o500)
        self.addCleanup(os.chmod, ro, 0o700)
        r = self.run_all(HOST_STUBS, "--env", "host", "--quick", "--out", os.path.join(ro, "r.json"))
        self.assertEqual(r.returncode, 2, r.stderr.decode())
        self.assertIn("work directory kept", r.stderr.decode())
        self.assertEqual(len(self.leftovers()), 1)


class RunSuiteTest(unittest.TestCase):
    """vm/macos/run-suite.sh in a fake tree with stub children: the stages.tsv and suite.rc hand-off."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.tmp.name
        self.fake = os.path.join(d, "repo")
        for rel in ("vm/macos/run-suite.sh", "vm/macos/tart.sh", "vm/macos/versions.env", "scripts/test-all.sh",
                    "scripts/lib/deps.sh", "scripts/lib/preflight.sh", "scripts/lib/proctree.sh", "scripts/lib/vm-slot.sh"):
            os.makedirs(os.path.dirname(os.path.join(self.fake, rel)), exist_ok=True)
            shutil.copy(os.path.join(REPO, rel), os.path.join(self.fake, rel))
        put(os.path.join(self.fake, "tests", "harness", "run-env-b.sh"),
            'echo "env-b $*"; exit ${STUB_ENVB_RC:-0}\n')
        put(os.path.join(self.fake, "vm", "macos", "guest-build.sh"), 'echo "guest-build $*"; exit ${STUB_GBUILD_RC:-0}\n')
        put(os.path.join(self.fake, "tests", "harness", "run.py"),
            "import os, sys\n"
            "if '--list' in sys.argv:\n"
            "    m = os.environ.get('STUB_LIST', 'ok')\n"
            "    if m == 'fail':\n"
            "        sys.stderr.write('run.py: no case matches boom\\n'); sys.exit(2)\n"
            "    if m == 'ok':\n"
            "        print('I-INT-01\\tB\\tt')\n"
            "sys.exit(0)\n")
        self.work = os.path.join(d, "work")
        self.slots = os.path.join(d, "slots")
        self.stubs = {"tart": 'echo ntfsmac-golden', "docker": "exit 0", "uname": UNAME_MAC}

    def run_suite(self, *args, slot_args=None, **env):
        bindir = make_stubs(self.tmp.name, self.stubs)
        e = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"])
        e.update(env)
        return subprocess.run(["sh", os.path.join(self.fake, "vm", "macos", "run-suite.sh"), "--work", self.work] +
                              (["--slot-dir", self.slots] if slot_args is None else slot_args) + list(args), env=e,
                              stdout=subprocess.PIPE, stderr=subprocess.PIPE)

    def stages(self):
        out = {}
        with open(os.path.join(self.work, "stages.tsv")) as f:
            for line in f:
                p = line.rstrip("\n").split("\t")
                out[p[0]] = (p[1], p[3])
        return out

    def suite_rc(self):
        with open(os.path.join(self.work, "suite.rc")) as f:
            return f.read().strip()

    def test_quick_pass_hand_off(self):
        r = self.run_suite("--quick")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.suite_rc(), "0")
        st = self.stages()
        self.assertEqual(st["integration"][0], "pass")
        self.assertEqual(st["compat"][0], "skip")
        self.assertEqual(st["daemon"][0], "skip")
        self.assertEqual(st["stress"], ("skip", "none registered"))
        self.assertEqual(os.listdir(self.slots), [])  # the slot lock is released

    def test_no_option_for_a_deps_tar(self):
        # nothing is saved or shared between the guests of a suite run (T-M7-129)
        r = self.run_suite("--deps-tar", "deps.tar", "--dry-run")
        self.assertEqual(r.returncode, 2)
        self.assertIn("unknown option: --deps-tar", r.stderr.decode())

    def test_guest_build_runs_first_in_a_full_run_and_a_failure_skips_the_rest(self):
        r = self.run_suite()
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.stages()["guest-build"][0], "pass")
        r = self.run_suite(STUB_GBUILD_RC="1")
        self.assertEqual(r.returncode, 1)
        st = self.stages()
        self.assertEqual(st["guest-build"][0], "fail")
        for n in ("integration", "compat", "daemon"):
            self.assertEqual(st[n], ("skip", "guest-build failed"), n)

    def test_guest_build_is_skipped_by_quick_and_by_its_option(self):
        self.run_suite("--quick")
        self.assertEqual(self.stages()["guest-build"], ("skip", "not run with --quick or --cases"))
        shutil.rmtree(self.work)
        self.run_suite("--no-guest-build")
        self.assertEqual(self.stages()["guest-build"], ("skip", "skipped by --no-guest-build"))

    def test_discovery_failure_is_a_failed_stage_not_a_skip(self):
        r = self.run_suite("--quick", STUB_LIST="fail")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(self.suite_rc(), "1")
        st = self.stages()
        self.assertEqual(st["integration"][0], "fail")
        self.assertIn("case discovery failed", st["integration"][1])
        self.assertIn("boom", st["integration"][1])

    def test_no_matching_case_is_a_skip_with_reason(self):
        r = self.run_suite("--quick", STUB_LIST="none")
        self.assertEqual(r.returncode, 0)
        self.assertEqual(self.stages()["integration"][0], "skip")
        self.assertIn("matches", self.stages()["integration"][1])

    def test_child_failure_fails_the_stage_and_suite(self):
        r = self.run_suite("--quick", STUB_ENVB_RC="1")
        self.assertEqual(r.returncode, 1)
        self.assertEqual(self.suite_rc(), "1")
        self.assertEqual(self.stages()["integration"][0], "fail")

    def test_preflight_failure_skips_the_rest_and_takes_no_slot(self):
        self.stubs["tart"] = "exit 0"  # no golden VM listed
        r = self.run_suite("--quick")
        self.assertEqual(r.returncode, 1)
        st = self.stages()
        self.assertEqual(st["vm-preflight"][0], "fail")
        self.assertNotIn("preflight", st)  # test-all.sh owns the name "preflight"
        for n in ("integration", "compat", "daemon", "stress"):
            self.assertEqual(st[n], ("skip", "vm-preflight failed"), n)
        self.assertEqual(st["vm-preflight"][1], "the VM ntfsmac-golden does not exist")
        self.assertFalse(os.path.exists(self.slots))

    def test_a_list_of_vms_that_failed_is_not_a_missing_golden_vm(self):
        self.stubs["sleep"] = '[ "$1" != 1 ] || exit 0\nexec /bin/sleep "$@"'
        self.stubs["tart"] = LIST_FAILS
        r = self.run_suite("--quick", STUB_DIR=self.tmp.name)
        self.assertEqual(r.returncode, 1)
        note = self.stages()["vm-preflight"][1]
        self.assertNotIn("does not exist", note)
        self.assertIn("cannot tell if the VM ntfsmac-golden exists", note)
        self.assertIn("tart list failed: no answer", note)
        self.assertEqual(self.stages()["integration"], ("skip", "vm-preflight failed"))
        self.assertFalse(os.path.exists(self.slots))
        shutil.rmtree(self.work)
        # one failed list does not end the run
        r = self.run_suite("--quick", STUB_DIR=self.tmp.name, STUB_LIST_FAILS="1")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.stages()["integration"][0], "pass")

    def test_slot_default_directory_is_used(self):
        state = os.path.join(self.tmp.name, "state")
        r = self.run_suite("--quick", slot_args=[], NTFSMAC_VM_SLOT_DIR="", NTFSMAC_STATE=state)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertIn("run-suite: holding slot-1 in %s/slots\n" % state, r.stderr.decode())
        self.assertEqual(os.listdir(os.path.join(state, "slots")), [])

    def test_a_signal_while_the_run_waits_for_its_first_slot(self):
        holder = subprocess.Popen(["sleep", "120"])
        self.addCleanup(holder.wait)
        self.addCleanup(holder.kill)
        for n in ("slot-1", "slot-2"):
            put(os.path.join(self.slots, n, "pid"), "%d\n" % holder.pid)
        env = dict(os.environ, PATH=make_stubs(self.tmp.name, self.stubs) + os.pathsep + os.environ["PATH"], NTFSMAC_SLOT_WAIT="0.2")
        for sig in (signal.SIGINT, signal.SIGTERM, signal.SIGHUP):
            with self.subTest(sig=sig):
                work = "%s.%d" % (self.work, sig)
                # a test that runs in the background can have INT ignored, and a shell cannot trap it then
                p = subprocess.Popen(["sh", os.path.join(self.fake, "vm", "macos", "run-suite.sh"), "--work", work, "--quick", "--slot-dir",
                                      self.slots], env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                                     preexec_fn=lambda: signal.signal(signal.SIGINT, signal.SIG_DFL))
                self.addCleanup(p.kill)
                deadline = time.time() + 30
                while time.time() < deadline and not os.path.exists(os.path.join(work, "suite.pid")):
                    time.sleep(0.02)
                time.sleep(0.5)
                self.assertIsNone(p.poll())
                p.send_signal(sig)
                _out, err = p.communicate(timeout=60)
                self.assertEqual(p.returncode, 130, err.decode())
                self.assertNotIn("holding slot", err.decode())
                self.assertEqual(os.path.getsize(os.path.join(work, "stages.tsv")), 0)  # no stage was run
                for n in ("slot-1", "slot-2"):
                    with open(os.path.join(self.slots, n, "pid")) as f:
                        self.assertEqual(int(f.read()), holder.pid)


STAGE_STUB = r'''# a fake stage: one "guest" (a directory) for its whole run, an event log with times, and the exit status and the
# duration the test asks for (STUB_SLEEP="name=seconds,..." and STUB_RC="name=status,..."). STUB_MODE="name=mode,...":
# stubborn: does not end on TERM, nor does its child (with STUB_SLOT_DIR it also holds slot-2, as dmn_all.sh can); slow:
# needs 2 s to delete its guest and counts the TERMs it gets; orphan: ends, but leaves a process behind that holds its output;
# leaves: ends well, but could not delete its guest (guest_delete only warns).
# The file termed appears when a stage gets TERM. STUB_SLOT_LOOK=DIR: the slots of DIR that are taken at the end of the stage
# go to the file held.
name=$1
case $name in # the kinds of guest that the real scripts make
guest-build) kind=gbuild ;;
integration | compat) kind=harness ;;
daemon) kind=dmn ;;
stress-disconnect) kind=disc ;;
stress-parallel) kind=par ;;
*) kind=${name#stress-} ;;
esac
val() { printf '%s\n' "$1" | tr ',' '\n' | sed -n "s/^$2=//p" | tail -n 1; }
g=$STUB_DIR/guests
mkdir -p "$g"
mkdir "$g/$kind-$$"
trap 'rmdir "$g/$kind-$$"' EXIT
trap ': >"$STUB_DIR/termed"; exit 143' TERM
mode=$(val "${STUB_MODE:-}" "$name")
case $mode in
slow) trap 'echo "$name" >>"$STUB_DIR/terms"; [ -z "${gone:-}" ] || exit 1; gone=1; sleep 1; sleep 1; exit 143' TERM ;;
stubborn)
	trap ': >"$STUB_DIR/termed"' TERM
	sh -c 'trap "" TERM; i=0; while [ $i -lt 300 ]; do sleep 0.2; i=$((i + 1)); done' &
	echo $! >"$STUB_DIR/kid"
	if [ -n "${STUB_SLOT_DIR:-}" ]; then mkdir "$STUB_SLOT_DIR/slot-2" && echo $$ >"$STUB_SLOT_DIR/slot-2/pid"; fi ;;
orphan) sh -c 'sleep 40 & echo $! >"$STUB_DIR/orphan"' ;;
leaves) trap - EXIT ;;
esac
ls "$g" | wc -l | tr -d ' ' >>"$STUB_DIR/counts"
now() { perl -MTime::HiRes=time -e 'printf "%.3f\n", time'; }
echo "$name start $(now)" >>"$STUB_DIR/events"
echo "$name $*" >>"$STUB_DIR/args"
s=$(val "${STUB_SLEEP:-}" "$name")
if [ "$mode" = stubborn ]; then
	i=0
	while [ $i -lt 300 ]; do sleep 0.2; i=$((i + 1)); done # a minute: it ends by itself when nothing kills it
elif [ -n "$s" ]; then
	sleep "$s" >/dev/null 2>&1 & wait $! # (it must not hold the log when only this script is stopped)
fi
[ -z "${STUB_SLOT_LOOK:-}" ] || echo "$name" $(ls "$STUB_SLOT_LOOK") >>"$STUB_DIR/held"
echo "$name end $(now)" >>"$STUB_DIR/events"
rc=$(val "${STUB_RC:-}" "$name")
exit "${rc:-0}"
'''

# a stage that writes through a filter, and does a second of clean-up when it is stopped; the main shell waits for the pipeline
FILTER_STAGE = r'''trap 'exit 143' TERM
{
	trap 'i=0; while [ $i -lt 20 ]; do echo "clean-up $i"; sleep 0.05; i=$((i + 1)); done; echo "clean-up done"; exit 143' TERM
	echo x >"$STUB_DIR/ready"
	i=0; while [ $i -lt 600 ]; do sleep 0.1; i=$((i + 1)); done
} 2>&1 | tee "$STUB_DIR/tee.txt"
'''

PLAN = ["guest-build", "integration", "compat", "daemon", "stress-disconnect", "stress-kill", "stress-leaks",
        "stress-parallel", "stress-soak"]


def alive(pid):
    try:
        os.kill(pid, 0)
    except OSError:
        return False
    return True


class RunSuiteLanesTest(unittest.TestCase):
    """vm/macos/run-suite.sh, a full run, with stub stages that sleep: the two lanes (CI speedup, phase 2).
    A "guest" is a directory a stub holds for its whole run, so the number of directories is the number of guests."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        d = self.tmp.name
        self.fake = os.path.join(d, "repo")
        self.sd = os.path.join(d, "stub")  # events, counts and the fake guests
        os.makedirs(self.sd)
        for rel in ("vm/macos/run-suite.sh", "scripts/test-all.sh", "scripts/lib/deps.sh", "scripts/lib/preflight.sh",
                    "scripts/lib/proctree.sh", "scripts/lib/vm-slot.sh"):
            os.makedirs(os.path.dirname(os.path.join(self.fake, rel)), exist_ok=True)
            shutil.copy(os.path.join(REPO, rel), os.path.join(self.fake, rel))
        put(os.path.join(self.fake, "vm", "macos", "stage.sh"), STAGE_STUB)
        for rel, name in (("vm/macos/guest-build.sh", "guest-build"), ("tests/integration/daemon/dmn_all.sh", "daemon")):
            put(os.path.join(self.fake, rel), 'exec sh "%s/vm/macos/stage.sh" %s "$@"\n' % (self.fake, name))
        put(os.path.join(self.fake, "tests", "harness", "run-env-b.sh"),
            'case " $* " in *" --orchestrate "*) n=compat ;; *) n=integration ;; esac\n'
            'exec sh "%s/vm/macos/stage.sh" $n "$@"\n' % self.fake)
        for e in ("disconnect", "kill", "leaks", "parallel", "soak"):
            put(os.path.join(self.fake, "tests", "stress", e, "ENVS"), "B\n")
            put(os.path.join(self.fake, "tests", "stress", e, "run.sh"),
                'exec sh "%s/vm/macos/stage.sh" stress-%s "$@"\n' % (self.fake, e))
        put(os.path.join(self.fake, "build", "release", "src", "daemon", "ntfsmacd"), "")
        put(os.path.join(self.fake, "tests", "harness", "run.py"),
            "import sys\nif '--list' in sys.argv:\n    print('I-INT-01\\tB\\tt')\nsys.exit(0)\n")
        self.fx = os.path.join(d, "fixtures")
        os.makedirs(self.fx)
        self.work = os.path.join(d, "work")
        self.slots = os.path.join(d, "slots")
        # `tart list` shows the golden VM, the guests of the stubs as ntfsmac-NAME-PID and the names in STUB_DIR/foreign (the
        # guests of somebody else); the stand-in of tart.sh only knows `delete`, and `exists` for the golden VM
        self.stubs = {"tart": 'echo ntfsmac-golden; ls "$STUB_DIR/guests" 2>/dev/null | sed "s/^/ntfsmac-/"; '
                              'cat "$STUB_DIR/foreign" 2>/dev/null; exit 0', "docker": "exit 0"}
        put(os.path.join(self.fake, "vm", "macos", "tart.sh"),
            '[ "$*" != "exists ntfsmac-golden" ] || exit 0\n[ "$1" = delete ] || exit 2\necho "$2" >>"$STUB_DIR/deleted"\nrmdir "$STUB_DIR/guests/${2#ntfsmac-}"\n')

    def env(self, **env):
        bindir = make_stubs(self.tmp.name, self.stubs)
        e = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"], STUB_DIR=self.sd)
        e.update(env)
        return e

    def argv(self, *args):
        return ["sh", os.path.join(self.fake, "vm", "macos", "run-suite.sh"), "--work", self.work, "--slot-dir",
                self.slots, "--fixtures", self.fx] + list(args)

    def run_suite(self, *args, **env):
        return subprocess.run(self.argv(*args), env=self.env(**env), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                              timeout=120)

    def stages(self):
        with open(os.path.join(self.work, "stages.tsv")) as f:
            return [line.rstrip("\n").split("\t") for line in f]

    def times(self):
        """{stage: (start, end)} from the events of the stubs"""
        out = {}
        with open(os.path.join(self.sd, "events")) as f:
            for line in f:
                n, what, t = line.split()
                s, e = out.get(n, (None, None))
                out[n] = (float(t), e) if what == "start" else (s, float(t))
        return out

    def overlap(self, a, b):
        t = self.times()
        return min(t[a][1], t[b][1]) - max(t[a][0], t[b][0]) > 0

    def max_guests(self):
        with open(os.path.join(self.sd, "counts")) as f:
            return max(int(x) for x in f.read().split())

    SLEEP = ("guest-build=0.2,integration=1.5,compat=1,daemon=2,stress-soak=2.5,stress-kill=1,stress-leaks=0.5,"
             "stress-parallel=1.5,stress-disconnect=1")

    def test_two_lanes_run_at_the_same_time_and_never_more_than_two_guests(self):
        r = self.run_suite(STUB_SLEEP=self.SLEEP)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.max_guests(), 2)  # two at once, never three
        # phase 2: integration then compat in lane 1, daemon in lane 2
        self.assertTrue(self.overlap("integration", "daemon"))
        self.assertTrue(self.overlap("compat", "daemon"))
        self.assertFalse(self.overlap("integration", "compat"))
        # the stress suites in pairs: the heavy ones are never together, nor are kill and disconnect
        self.assertTrue(self.overlap("stress-soak", "stress-kill"))
        self.assertTrue(self.overlap("stress-parallel", "stress-disconnect"))
        self.assertFalse(self.overlap("stress-soak", "stress-parallel"))
        self.assertFalse(self.overlap("stress-kill", "stress-disconnect"))
        self.assertFalse(self.overlap("guest-build", "integration"))  # guest-build runs alone
        self.assertEqual(os.listdir(self.slots), [])  # both slots released
        self.assertEqual(os.listdir(os.path.join(self.sd, "guests")), [])
        # wall time is below the sum of the stages (the whole point)
        t = self.times()
        total = sum(e - s for s, e in t.values())
        self.assertLess(max(e for _, e in t.values()) - min(s for s, _ in t.values()), total - 3)

    def test_records_are_in_plan_order_not_completion_order(self):
        r = self.run_suite(STUB_SLEEP=self.SLEEP)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        for p in self.stages():
            self.assertEqual(p[1], "pass")
            self.assertEqual(p[4], "logs/%s.log" % p[0])
        t = self.times()
        done = sorted(t, key=lambda n: t[n][1])
        self.assertNotEqual(done, PLAN)  # the stubs really finish in another order
        for n in PLAN:  # every stage its own log
            self.assertTrue(os.path.exists(os.path.join(self.work, "logs", n + ".log")))

    def test_lanes_one_is_the_old_sequential_order(self):
        r = self.run_suite("--lanes", "1", STUB_SLEEP=self.SLEEP)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.max_guests(), 1)
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        t = self.times()
        self.assertEqual(sorted(t, key=lambda n: t[n][0]), PLAN)  # started one after the other in plan order
        for a, b in zip(PLAN, PLAN[1:]):
            self.assertLessEqual(t[a][1], t[b][0])
        self.assertNotIn("(lane", r.stderr.decode())
        self.assertEqual(os.listdir(self.slots), [])

    def test_a_failing_stage_does_not_stop_the_other_lane(self):
        # daemon (lane 2) fails early; integration and compat (lane 1) go on and pass; a failing soak leaves its partner
        r = self.run_suite(STUB_SLEEP=self.SLEEP + ",daemon=0.3", STUB_RC="daemon=1,stress-soak=3")
        self.assertEqual(r.returncode, 1)
        st = {p[0]: p for p in self.stages()}
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        self.assertEqual(st["daemon"][1], "fail")
        self.assertIn("exit 1", st["daemon"][3])
        self.assertEqual(st["integration"][1], "pass")
        self.assertEqual(st["compat"][1], "pass")
        self.assertEqual(st["stress-soak"][1], "fail")
        self.assertEqual(st["stress-kill"][1], "pass")
        self.assertEqual(st["stress-leaks"][1], "pass")
        self.assertEqual(st["stress-parallel"][1], "pass")  # and the next phase still runs
        with open(os.path.join(self.work, "suite.rc")) as f:
            self.assertEqual(f.read().strip(), "1")
        self.assertGreater(self.times()["compat"][1], self.times()["daemon"][1])  # compat ended after the failure

    def test_a_guest_build_failure_blocks_both_lanes(self):
        r = self.run_suite(STUB_RC="guest-build=1")
        self.assertEqual(r.returncode, 1)
        st = {p[0]: p for p in self.stages()}
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        self.assertEqual(st["guest-build"][1], "fail")
        for n in PLAN[1:]:
            self.assertEqual((st[n][1], st[n][3]), ("skip", "guest-build failed"), n)
        self.assertNotIn("integration", self.times())  # nothing of the lanes started
        self.assertNotIn("daemon", self.times())

    def test_without_a_second_free_slot_the_lanes_run_one_after_the_other(self):
        os.makedirs(os.path.join(self.slots, "slot-2"))
        holder = subprocess.Popen(["sleep", "60"])
        self.addCleanup(holder.wait)
        self.addCleanup(holder.kill)
        with open(os.path.join(self.slots, "slot-2", "pid"), "w") as f:
            f.write("%d\n" % holder.pid)
        r = self.run_suite(STUB_SLEEP="integration=0.3,daemon=0.3,compat=0.3")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertIn("no second VM slot is free", r.stderr.decode())
        self.assertEqual(self.max_guests(), 1)
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        self.assertEqual(os.listdir(self.slots), ["slot-2"])  # the other holder's lock is untouched

    def stage_args(self, name):
        with open(os.path.join(self.sd, "args")) as f:
            return [ln.split()[1:] for ln in f if ln.split()[0] == name]

    def test_daemon_stage_gets_the_slot_dir_for_its_second_guest(self):
        # dmn_all.sh (CI speedup step 5): with two lanes it may take a free slot of this run's slot dir, never wait;
        # with --lanes 1 it is told to keep to one guest
        r = self.run_suite(STUB_SLEEP="integration=0.1")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        a = self.stage_args("daemon")[0]
        self.assertEqual(a[a.index("--lane-slot-dir") + 1], self.slots)
        self.assertNotIn("--lanes", a)
        os.remove(os.path.join(self.sd, "args"))
        r = self.run_suite("--lanes", "1", STUB_SLEEP="integration=0.1")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        a = self.stage_args("daemon")[0]
        self.assertEqual(a[a.index("--lanes") + 1], "1")
        self.assertNotIn("--lane-slot-dir", a)

    def held(self):
        """{stage: the slots that were taken when it ended}"""
        with open(os.path.join(self.sd, "held")) as f:
            return {ln.split()[0]: ln.split()[1:] for ln in f}

    BOTH = ["slot-1", "slot-2"]

    def test_the_second_slot_is_free_for_the_daemon_stage_once_lane_1_has_ended(self):
        # T-M7-126: dmn_all.sh can use it for a second guest; no stage of phases 3 and 4 can, and another run could take it
        put(os.path.join(self.sd, "foreign"), "ntfsmac-harness-77\n")  # it was there before the stages: not a guest of lane 1
        r = self.run_suite(STUB_SLOT_LOOK=self.slots, STUB_SLEEP="integration=0.3,compat=0.3,daemon=3,stress-soak=2,"
                                                                 "stress-kill=0.2,stress-parallel=0.2,stress-disconnect=2")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        t = self.times()
        self.assertLess(t["compat"][1], t["daemon"][1])  # lane 1 ended first
        self.assertLess(t["stress-parallel"][1], t["stress-disconnect"][1])
        held = self.held()
        self.assertEqual(held["integration"], self.BOTH)
        self.assertEqual(len(held["daemon"]), 1, held)
        for n in ("stress-soak", "stress-kill", "stress-parallel", "stress-disconnect"):
            self.assertEqual(held[n], self.BOTH, n)
        self.assertEqual(self.max_guests(), 2)
        self.assert_nothing_left()

    def test_the_second_slot_is_kept_when_lane_1_ended_with_an_error(self):
        self.stubs["date"] = self.DATE_STUB
        p = subprocess.Popen(self.argv(), env=self.env(STUB_SLEEP="guest-build=0.1,integration=2,daemon=8", STUB_SLOT_LOOK=self.slots),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        self.wait_guests(2)
        put(os.path.join(self.sd, "crash-date"), "")  # the `date +%s` after integration fails: lane 1 dies under set -e
        time.sleep(4)
        os.unlink(os.path.join(self.sd, "crash-date"))
        out, err = p.communicate(timeout=120)
        self.assertEqual(p.returncode, 1, err.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertEqual((st["lane-1"][1], st["daemon"][1]), ("fail", "pass"))
        self.assertEqual(self.held()["daemon"], self.BOTH)
        self.assert_nothing_left()

    def test_the_second_slot_is_kept_when_lane_1_may_have_left_a_guest(self):
        put(os.path.join(self.fake, "vm", "macos", "tart.sh"), '[ "$1" = exists ]\n')  # the guest cannot be deleted
        r = self.run_suite(STUB_MODE="compat=stubborn", STUB_SLEEP="daemon=12", STUB_SLOT_LOOK=self.slots,
                           NTFSMAC_STAGE_LIMITS="compat=1", NTFSMAC_TERM_WAIT="1")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertIn("could not be deleted", st["compat"][3])
        self.assertLess(self.times()["integration"][1], self.times()["daemon"][1])
        self.assertEqual(self.held()["daemon"], self.BOTH)

    def test_the_second_slot_is_kept_while_a_guest_of_lane_1_exists(self):
        # its script only warned that it could not delete the guest, and ended well
        for n in ("integration", "compat"):
            with self.subTest(n):
                r = self.run_suite(STUB_MODE=n + "=leaves", STUB_SLEEP="daemon=3", STUB_SLOT_LOOK=self.slots)
                self.assertEqual(r.returncode, 0, r.stderr.decode())
                self.assertLess(self.times()["compat"][1], self.times()["daemon"][1])
                self.assertEqual(self.held()["daemon"], self.BOTH)
                self.assertRegex(r.stderr.decode(), r"slot-2 is kept: the guest ntfsmac-harness-\d+ was not there before stage ")
                # T-M7-158: that guest counts in the later phases too: one lane, and nobody else can take the slot
                for a, b in (("stress-soak", "stress-kill"), ("stress-parallel", "stress-disconnect")):
                    self.assertFalse(self.overlap(a, b), r.stderr.decode())
                    self.assertEqual((self.held()[a], self.held()[b]), (self.BOTH, self.BOTH))
                if n == "compat":  # the last of its lane, so no stage of the lane ran next to its guest
                    self.assertEqual(self.max_guests(), 2)
                self.assertEqual(os.listdir(self.slots), [])
                for d in (self.sd, self.work):
                    shutil.rmtree(d)
                os.makedirs(self.sd)

    def test_no_stage_starts_while_two_guests_are_left(self):
        r = self.run_suite(STUB_MODE="compat=leaves,daemon=leaves", STUB_SLEEP="daemon=1")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertEqual(st["guests-left"][1], "fail")
        self.assertRegex(st["guests-left"][3], r"ntfsmac-dmn-\d+ ntfsmac-harness-\d+")
        self.assertEqual((st["daemon"][1], st["stress-soak"][1], st["stress-kill"][1]), ("pass", "skip", "skip"))
        self.assertEqual(self.max_guests(), 2)
        self.assertEqual(os.listdir(self.slots), [])

    def test_no_stage_starts_while_two_guests_are_left_one_by_a_stopped_stage(self):
        put(os.path.join(self.fake, "vm", "macos", "tart.sh"), '[ "$1" = exists ]\n')  # the guest cannot be deleted
        r = self.run_suite(STUB_MODE="daemon=stubborn,compat=leaves", NTFSMAC_STAGE_LIMITS="daemon=2", NTFSMAC_TERM_WAIT="1")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertIn("could not be deleted", st["daemon"][3])
        self.assertEqual(st["guests-left"][1], "fail")
        self.assertRegex(st["guests-left"][3], r"ntfsmac-dmn-\d+ ntfsmac-harness-\d+")
        self.assertEqual((st["stress-soak"][1], st["stress-kill"][1]), ("skip", "skip"))

    def test_the_second_slot_is_kept_when_the_guests_cannot_be_listed(self):
        self.stubs["tart"] = ('e=$STUB_DIR/events; if grep -q "compat end" "$e" 2>/dev/null && ! grep -q "daemon end" "$e"; then exit 1; fi\n'
                              + self.stubs["tart"])
        r = self.run_suite(STUB_SLEEP="daemon=9", STUB_SLOT_LOOK=self.slots)
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.held()["daemon"], self.BOTH)
        self.assertIn("slot-2 is kept: tart list failed", r.stderr.decode())

    def test_quick_uses_one_lane(self):
        r = self.run_suite("--quick", STUB_SLEEP="integration=0.3")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertEqual(self.max_guests(), 1)
        self.assertNotIn("== lanes:", r.stderr.decode())

    def test_lanes_option_is_validated(self):
        self.assertEqual(self.run_suite("--lanes", "3").returncode, 2)
        self.assertEqual(self.run_suite("--lanes", "x").returncode, 2)

    def test_dry_run_plan_is_the_same_for_one_and_two_lanes(self):
        a = subprocess.run(self.argv("--dry-run"), env=self.env(), stdout=subprocess.PIPE).stdout
        b = subprocess.run(self.argv("--dry-run", "--lanes", "1"), env=self.env(), stdout=subprocess.PIPE).stdout
        self.assertEqual(a, b)
        self.assertEqual([n for n, _ in plan_lines(a.decode())], PLAN)

    def test_a_signal_stops_both_lanes_and_deletes_every_guest(self):
        p = subprocess.Popen(self.argv(), env=self.env(STUB_SLEEP="guest-build=0.1,integration=60,daemon=60"),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(p.kill)
        guests = os.path.join(self.sd, "guests")
        deadline = time.time() + 30
        while time.time() < deadline:
            if os.path.isdir(guests) and len(os.listdir(guests)) == 2:
                break
            time.sleep(0.1)
        self.assertEqual(len(os.listdir(guests)), 2, "both lanes should hold a guest")
        p.send_signal(signal.SIGTERM)
        out, err = p.communicate(timeout=60)
        self.assertEqual(p.returncode, 130, err.decode())
        self.assertEqual(os.listdir(guests), [])  # the cleanup of both stages ran
        self.assertEqual(os.listdir(self.slots), [])
        st = {x[0]: x for x in self.stages()}
        self.assertEqual(st["integration"][1], "fail")
        self.assertEqual(st["daemon"][1], "fail")
        self.assertNotIn("compat", self.times())  # nothing started after the signal
        with open(os.path.join(self.work, "suite.rc")) as f:
            self.assertEqual(f.read().strip(), "130")
        self.assertEqual(os.listdir(os.path.join(self.work, "pid")), [])

    DATE_STUB = (
        'if [ "$1" = +%s ]; then\n'
        '  [ ! -e "$STUB_DIR/crash-date" ] || exit 1\n'
        '  if [ -e "$STUB_DIR/slow-date" ]; then\n'
        '    n=$(cat "$STUB_DIR/datecount" 2>/dev/null || echo 0); n=$((n + 1)); echo $n >"$STUB_DIR/datecount"\n'
        '    [ "$n" != "$(cat "$STUB_DIR/slow-date")" ] || sleep 3\n'
        '  fi\n'
        'fi\n'
        'exec /bin/date "$@"')

    def wait_guests(self, n):
        guests = os.path.join(self.sd, "guests")
        deadline = time.time() + 30
        while time.time() < deadline:
            if os.path.isdir(guests) and len(os.listdir(guests)) == n:
                return
            time.sleep(0.02)
        self.fail("%d guests did not appear" % n)

    def test_a_stage_that_is_being_prepared_when_the_signal_comes_is_failed_not_run(self):
        self.stubs["date"] = self.DATE_STUB
        p = subprocess.Popen(self.argv(), env=self.env(STUB_SLEEP="integration=1,daemon=60"),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        self.wait_guests(2)
        put(os.path.join(self.sd, "slow-date"), "2")  # the 2nd `date +%s` from now (compat's start) takes 3 s
        time.sleep(2.5)  # integration ended after 1 s, compat is in its slow date
        p.send_signal(signal.SIGTERM)
        out, err = p.communicate(timeout=60)
        self.assertEqual(p.returncode, 130, err.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertEqual(st["integration"][1], "pass")
        self.assertEqual(st["compat"][1], "fail")
        self.assertIn("before it started", st["compat"][3])
        self.assertNotIn("compat", self.times())  # it never ran
        self.assertEqual(os.listdir(os.path.join(self.sd, "guests")), [])

    def test_a_crashing_lane_is_a_failure_and_its_missing_stages_are_recorded(self):
        self.stubs["date"] = self.DATE_STUB
        p = subprocess.Popen(self.argv(), env=self.env(STUB_SLEEP="guest-build=0.1,integration=4,compat=0.3,daemon=1"),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        self.wait_guests(2)
        put(os.path.join(self.sd, "crash-date"), "")  # daemon's `date +%s` after its stage ends fails: lane 2 dies under set -e
        time.sleep(2.5)
        os.unlink(os.path.join(self.sd, "crash-date"))
        out, err = p.communicate(timeout=120)
        self.assertEqual(p.returncode, 1, err.decode())
        st = {x[0]: x for x in self.stages()}
        self.assertEqual(st["daemon"][1], "fail")
        self.assertIn("not run", st["daemon"][3])
        self.assertEqual(st["lane-2"][1], "fail")
        self.assertEqual(st["integration"][1], "pass")
        self.assertEqual(st["compat"][1], "pass")
        for n in PLAN[4:]:  # the later phases still ran
            self.assertEqual(st[n][1], "pass", n)
        with open(os.path.join(self.work, "suite.rc")) as f:
            self.assertEqual(f.read().strip(), "1")

    # ---- time limits (T-M7-83)

    def lines(self, name):
        try:
            with open(os.path.join(self.sd, name)) as f:
                return f.read().split()
        except FileNotFoundError:
            return []

    def wait_lines(self, name):
        # for a file of a process that the run does not wait for; the shell makes the file before the text is in it
        deadline = time.time() + 30
        while time.time() < deadline and not self.lines(name):
            time.sleep(0.05)
        self.assertTrue(self.lines(name), name + " was not written")
        return self.lines(name)

    def assert_nothing_left(self):
        self.assertEqual(os.listdir(os.path.join(self.sd, "guests")), [])
        self.assertEqual(os.listdir(self.slots), [])
        self.assertEqual(os.listdir(os.path.join(self.work, "pid")), [])

    def test_a_stage_that_does_not_end_is_stopped_and_the_other_lane_goes_on(self):
        t0 = time.time()
        r = self.run_suite(STUB_SLEEP=self.SLEEP + ",integration=100", NTFSMAC_STAGE_LIMITS="integration=2")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        self.assertLess(time.time() - t0, 60)
        self.assertEqual([p[0] for p in self.stages()], PLAN)  # recorded in plan order
        st = {p[0]: p for p in self.stages()}
        self.assertEqual(st["integration"][1], "fail")
        self.assertTrue(st["integration"][3].startswith("time limit of 2 s; exit 143"), st["integration"][3])
        for n in PLAN:
            if n != "integration":
                self.assertEqual(st[n][1], "pass", n)  # the other lane, the next stage of this lane and the later phases
        self.assertGreaterEqual(self.times()["compat"][0], self.times()["integration"][0] + 2)
        self.assertEqual(self.max_guests(), 2)
        self.assertEqual(self.lines("deleted"), [])  # the stage's own trap deleted its guest
        self.assertIn("stage integration did not end in its time limit of 2 s", r.stderr.decode())
        self.assert_nothing_left()

    def test_the_clean_up_of_a_stage_that_writes_through_a_filter_arrives_whole(self):
        # as dmn_vm.sh: the stage writes through `tee`. A TERM to the filter would end the clean-up with a SIGPIPE (T-M7-128)
        put(os.path.join(self.fake, "tests", "integration", "daemon", "dmn_all.sh"), FILTER_STAGE)
        want = ["clean-up %d" % i for i in range(20)] + ["clean-up done"]
        for how in ("limit", "signal"):
            with self.subTest(how=how):
                shutil.rmtree(self.work, ignore_errors=True)
                if os.path.exists(os.path.join(self.sd, "ready")):
                    os.remove(os.path.join(self.sd, "ready"))
                limit = "daemon=2" if how == "limit" else "daemon=100"
                p = subprocess.Popen(self.argv("--lanes", "1"), env=self.env(NTFSMAC_STAGE_LIMITS=limit, NTFSMAC_TERM_WAIT="30"),
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                self.addCleanup(p.wait)
                self.addCleanup(p.kill)
                if how == "signal":
                    self.assertEqual(self.wait_lines("ready"), ["x"])
                    p.send_signal(signal.SIGTERM)
                _out, err = p.communicate(timeout=90)
                self.assertEqual(p.returncode, 1 if how == "limit" else 130, err.decode())
                for path in (os.path.join(self.sd, "tee.txt"), os.path.join(self.work, "logs", "daemon.log")):
                    with open(path) as f:
                        self.assertEqual([x for x in f.read().splitlines() if x.startswith("clean-up")], want, path)
                self.assertNotIn("killing it", err.decode())  # the filter ended by itself, with the clean-up
                self.assertEqual({x[0]: x[1] for x in self.stages()}["daemon"], "fail")
                self.assert_nothing_left()

    def test_a_stage_that_ignores_term_is_killed_and_its_guest_and_slot_are_removed(self):
        # one lane: slot-2 is free, and the stage takes it, as dmn_all.sh does for its second guest
        with open(os.path.join(self.sd, "foreign"), "w") as f:
            f.write("ntfsmac-dmn-1\nntfsmac-golden-finder\n")
        r = self.run_suite("--lanes", "1", STUB_MODE="daemon=stubborn", STUB_SLOT_DIR=self.slots,
                           NTFSMAC_STAGE_LIMITS="daemon=2", NTFSMAC_TERM_WAIT="2")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {p[0]: p for p in self.stages()}
        self.assertEqual([p[0] for p in self.stages()], PLAN)
        self.assertEqual(st["daemon"][1], "fail")
        self.assertTrue(st["daemon"][3].startswith("time limit of 2 s; exit 137"), st["daemon"][3])
        for n in PLAN:
            if n != "daemon":
                self.assertEqual(st[n][1], "pass", n)
        self.assertEqual(len(self.lines("deleted")), 1, self.lines("deleted"))
        self.assertRegex(self.lines("deleted")[0], r"^ntfsmac-dmn-[0-9]+$")  # and none of the guests of others
        self.assertFalse(alive(int(self.lines("kid")[0])))  # the whole tree was killed
        self.assertEqual(self.max_guests(), 1)  # the guest was gone before the next stage made one
        self.assert_nothing_left()

    def stand_in(self, script, mode):
        """A process of somebody else whose PID was that of a process of the stage: `script` runs in it, its PID goes to
        STUB_DIR/foreign.pid. The stand-in of ps shows it as a child of the daemon stage (root.pid). mode own: always;
        reused: with another start time, and only until the stage gets TERM; hidden: the same, and then without a start time;
        unreadable: always, without a start time."""
        f = subprocess.Popen(["sh", "-c", script], env=dict(os.environ, STUB_DIR=self.sd), start_new_session=True)

        def stop():
            try:
                os.killpg(f.pid, signal.SIGKILL)
            except OSError:
                pass
            f.wait()

        self.addCleanup(stop)
        with open(os.path.join(self.sd, "foreign.pid"), "w") as fh:
            fh.write("%d\n" % f.pid)
        other = '$0 = f " " r " Thu Jan 1 00:00:00 2026"'
        parent = {"own": '$2 = r', "reused": other, "hidden": other, "unreadable": '$0 = f " " r " -"'}[mode]
        self.stubs["ps"] = ('case "$*" in *lstart*) ;; *) exec /bin/ps "$@" ;; esac\n'
                            'r=$(cat "$STUB_DIR/root.pid" 2>/dev/null)\n'
                            'if [ -z "$r" ]%s; then exec /bin/ps "$@"; fi\n'
                            '%s'
                            '/bin/ps "$@" | awk -v f=%d -v r="$r" \'$1 == f { %s } { print }\'\n'
                            % (' || [ -e "$STUB_DIR/termed" ]' if mode == "reused" else "",
                               ('if [ -e "$STUB_DIR/termed" ]; then /bin/ps "$@" | awk -v f=%d \'$1 == f { $0 = f " 1 -" } '
                                '{ print }\'; exit 0; fi\n' % f.pid) if mode == "hidden" else "", f.pid, parent))
        return f

    def daemon_stage(self, before):
        put(os.path.join(self.fake, "tests", "integration", "daemon", "dmn_all.sh"),
            'echo $$ >"$STUB_DIR/root.pid"\n%s\nexec sh "%s/vm/macos/stage.sh" daemon "$@"\n' % (before, self.fake))

    @unittest.skipUnless(os.path.exists("/bin/ps"), "needs ps")
    def test_the_limit_never_deletes_a_guest_that_was_there_before(self):
        # A PID is used again after a while: the guest that somebody keeps is named after PID N, and N is a process of the stage
        f = self.stand_in("exec sleep 100", "own")
        with open(os.path.join(self.sd, "foreign"), "w") as fh:
            fh.write("ntfsmac-dmn-%d\n" % f.pid)
        self.daemon_stage("")
        r = self.run_suite(STUB_MODE="daemon=stubborn", STUB_SLEEP="integration=9",
                           NTFSMAC_STAGE_LIMITS="daemon=2", NTFSMAC_TERM_WAIT="2")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        self.assertIsNotNone(f.poll())  # it was in the tree of the stage
        st = {p[0]: p for p in self.stages()}
        self.assertIn("time limit of 2 s", st["daemon"][3])
        self.assertEqual(st["integration"][1], "pass")  # the other lane keeps its guest
        self.assertEqual(self.lines("deleted"), ["ntfsmac-dmn-" + self.lines("root.pid")[0]])
        self.assertIn("ntfsmac-dmn-%d was there before this stage" % f.pid, r.stderr.decode())
        self.assert_nothing_left()

    @unittest.skipUnless(os.path.exists("/bin/ps"), "needs ps")
    def test_a_process_that_has_got_a_pid_of_the_stage_is_not_touched(self):
        # The stage gets TERM, and while it stops the PID of one of its processes goes to a script of somebody else, which
        # has a child and a guest. That guest was not there when the stage started.
        script = ('trap "" TERM\nwhile [ ! -e "$STUB_DIR/termed" ]; do sleep 0.1; done\n'
                  'sleep 100 &\necho $! >"$STUB_DIR/foreign.child"\nwait\n')
        for mode, stage in (("reused", "stubborn"), ("reused", "ends"), ("hidden", "stubborn"),
                            ("unreadable", "stubborn")):
            with self.subTest(mode=mode, stage=stage):
                for d in (self.work, self.sd):
                    shutil.rmtree(d, ignore_errors=True)
                os.makedirs(self.sd)
                f = self.stand_in(script, mode)
                # and one guest with the PID of the stage itself, of a kind that this stage does not make
                self.daemon_stage('echo "ntfsmac-dmn-%d" >>"$STUB_DIR/foreign"; echo "ntfsmac-pkg-$$" >>"$STUB_DIR/foreign"' % f.pid)
                r = self.run_suite("--lanes", "1", STUB_MODE="daemon=" + stage, STUB_SLEEP="daemon=100",
                                   NTFSMAC_STAGE_LIMITS="daemon=3", NTFSMAC_TERM_WAIT="4")
                self.assertEqual(r.returncode, 1, r.stderr.decode())
                self.assertIsNone(f.poll(), "the process of somebody else was killed")
                self.assertTrue(alive(int(self.wait_lines("foreign.child")[0])), "its child was killed")
                st = {p[0]: p for p in self.stages()}
                self.assertIn("time limit of 3 s", st["daemon"][3])
                own = ["ntfsmac-dmn-" + self.lines("root.pid")[0]]
                self.assertEqual(self.lines("deleted"), own if stage == "stubborn" else [])
                if stage == "stubborn":  # what is really left of the stage is killed
                    self.assertFalse(alive(int(self.lines("kid")[0])))
                if mode != "unreadable":  # it was never seen in the tree of the stage
                    self.assertIn("the guest ntfsmac-dmn-%d is left alone" % f.pid, st["daemon"][3])
                self.assertIn("the guest ntfsmac-pkg-%s is left alone: this stage makes no guest of that kind"
                              % self.lines("root.pid")[0], st["daemon"][3])
                self.assertEqual(st["stress-soak"][1], "pass")
                self.assert_nothing_left()

    def test_without_a_list_of_the_guests_before_the_stage_none_is_deleted(self):
        # tart does not answer when the stage starts: no guest can be told from ours, and the record says that one may be left
        self.stubs["tart"] = ('[ ! -e "$STUB_DIR/slow-list" ] || [ -d "$STUB_DIR/guests" ] || exit 1\n' + self.stubs["tart"])
        self.stubs["docker"] = ': >"$STUB_DIR/slow-list"'  # from the end of the preflight to the first guest
        self.stubs["sleep"] = '[ "$1" != 1 ] || exit 0\nexec /bin/sleep "$@"'
        r = self.run_suite("--lanes", "1", STUB_MODE="guest-build=stubborn", NTFSMAC_STAGE_LIMITS="guest-build=2",
                           NTFSMAC_TERM_WAIT="2")
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {p[0]: p for p in self.stages()}
        self.assertTrue(st["guest-build"][3].startswith("time limit of 2 s; exit 137; "), st["guest-build"][3])
        self.assertIn("a guest may be left: the guests at the start of the stage are not known", st["guest-build"][3])
        self.assertEqual(self.lines("deleted"), [])
        self.assertEqual(len(os.listdir(os.path.join(self.sd, "guests"))), 1)
        self.assertEqual(os.listdir(self.slots), [])

    def test_a_signal_during_the_clean_up_of_a_limit_does_not_break_it_off(self):
        for lanes in ("2", "1"):
            with self.subTest(lanes=lanes):
                p = subprocess.Popen(self.argv("--lanes", lanes),
                                     env=self.env(STUB_SLEEP="integration=100,daemon=100", STUB_MODE="integration=slow",
                                                  NTFSMAC_STAGE_LIMITS="integration=3"),
                                     stdout=subprocess.PIPE, stderr=subprocess.PIPE)
                self.addCleanup(p.wait)
                self.addCleanup(p.kill)
                deadline = time.time() + 30
                while time.time() < deadline and not self.lines("terms"):
                    time.sleep(0.05)
                self.assertEqual(self.lines("terms"), ["integration"])  # the limit's TERM; the stage deletes its guest
                p.send_signal(signal.SIGTERM)
                out, err = p.communicate(timeout=60)
                self.assertEqual(p.returncode, 130, err.decode())
                self.assertEqual(self.lines("terms"), ["integration"])  # no second TERM
                self.assertEqual(self.lines("deleted"), [])
                st = {x[0]: x for x in self.stages()}
                self.assertIn("time limit of 3 s", st["integration"][3])
                self.assert_nothing_left()
                shutil.rmtree(self.work)
                os.remove(os.path.join(self.sd, "terms"))

    @unittest.skipUnless(os.path.exists("/bin/ps"), "needs ps")
    def test_a_run_that_cannot_list_the_processes_ends_after_a_signal(self):
        # Neither the limit nor the signal can stop the stage; the run ends when the command of the stage does
        self.stubs["ps"] = 'case "$*" in *lstart*) exit 1 ;; esac\nexec /bin/ps "$@"\n'
        self.stubs["sleep"] = '[ "$1" != 1 ] || exit 0\nexec /bin/sleep "$@"\n'
        with tempfile.TemporaryFile() as err:
            p = subprocess.Popen(self.argv("--lanes", "1"), stdout=subprocess.DEVNULL, stderr=err, start_new_session=True,
                                 env=self.env(STUB_SLEEP="guest-build=8", NTFSMAC_STAGE_LIMITS="guest-build=1"))

            def stop():
                try:
                    os.killpg(p.pid, signal.SIGKILL)
                except OSError:
                    pass
                p.wait()

            self.addCleanup(stop)

            def said():
                err.seek(0)
                return err.read().decode()

            deadline = time.time() + 30
            while time.time() < deadline and "stage guest-build is not stopped" not in said():
                time.sleep(0.05)
            self.assertIn("stage guest-build is not stopped", said())  # by its limit
            p.send_signal(signal.SIGTERM)
            try:
                self.assertEqual(p.wait(timeout=45), 130, said())
            except subprocess.TimeoutExpired:
                self.fail("the run does not end:\n" + said())
        self.assertEqual(os.listdir(os.path.join(self.sd, "guests")), [])
        self.assertEqual(os.listdir(self.slots), [])

    @unittest.skipUnless(shutil.which("pgrep"), "needs pgrep to find the filter of the stage")
    def test_a_process_that_holds_the_output_of_a_stage_does_not_hold_the_run(self):
        # the command of the stage has ended, but the filter that writes its log waits for a process it left behind
        t0 = time.time()
        r = self.run_suite("--lanes", "1", STUB_MODE="compat=orphan", NTFSMAC_STAGE_LIMITS="compat=2")
        self.addCleanup(subprocess.run, ["kill"] + self.lines("orphan"), stderr=subprocess.DEVNULL)
        self.assertLess(time.time() - t0, 35)
        self.assertEqual(r.returncode, 1, r.stderr.decode())
        st = {p[0]: p for p in self.stages()}
        self.assertEqual(st["compat"][1], "fail")
        self.assertIn("time limit of 2 s", st["compat"][3])
        self.assertEqual(st["daemon"][1], "pass")
        self.assert_nothing_left()

    def test_a_stage_that_ends_in_its_limit_leaves_no_timer(self):
        r = self.run_suite(STUB_SLEEP="integration=0.3", NTFSMAC_STAGE_LIMITS="integration=3")
        self.assertEqual(r.returncode, 0, r.stderr.decode())
        self.assertNotIn("time limit", r.stderr.decode())
        self.assertNotIn("Terminated", r.stderr.decode())
        self.assertEqual({p[1] for p in self.stages()}, {"pass"})
        # the record says that the limit is not the usual one
        self.assertEqual({p[0]: p[3] for p in self.stages() if p[3]}, {"integration": "stage limit set to 3 s (default 5700 s)"})

    def test_wrong_limits_are_refused(self):
        for bad in ("nosuch=5", "daemon", "daemon=", "daemon=0", "daemon=1m", "integration=5,daemon=x",
                    "daemon=99999999999999999999", "daemon=12345678"):
            r = self.run_suite(NTFSMAC_STAGE_LIMITS=bad)
            self.assertEqual(r.returncode, 2, bad)
            self.assertIn("NTFSMAC_STAGE_LIMITS", r.stderr.decode())

    def test_a_signal_to_test_all_reaches_run_suite_and_the_guests_are_gone(self):
        """scripts/test-all.sh --env B (quick, in a fake tree): TERM stops the stage, deletes its guest, writes a result."""
        shutil.copytree(os.path.join(REPO, "tests", "harness"), os.path.join(self.fake, "tests", "harness"),
                        dirs_exist_ok=True, ignore=shutil.ignore_patterns("__pycache__"))
        put(os.path.join(self.fake, "tests", "harness", "run-env-b.sh"),
            'exec sh "%s/vm/macos/stage.sh" integration "$@"\n' % self.fake)
        put(os.path.join(self.fake, "tests", "harness", "run.py"),
            "import sys\nif '--list' in sys.argv:\n    print('I-INT-01\\tB\\tt')\nsys.exit(0)\n")
        put(os.path.join(self.fake, "third_party", "deps.lock"), "ntfs-3g 1 http://x/ntfs-3g.tar sum\n")
        put(os.path.join(self.fake, "third_party", "cache", "ntfs-3g.tar"), "")
        self.stubs.update({"cmake": "exit 0", "git": GIT_STUB})
        out = os.path.join(self.tmp.name, "res", "r.json")
        tmpdir = os.path.join(self.tmp.name, "tmp")
        os.makedirs(tmpdir)
        p = subprocess.Popen(["sh", os.path.join(self.fake, "scripts", "test-all.sh"), "--env", "B", "--quick", "--out",
                              out, "--slot-dir", self.slots], cwd=self.fake,
                             env=self.env(STUB_SLEEP="integration=60", TMPDIR=tmpdir),
                             stdout=subprocess.PIPE, stderr=subprocess.PIPE)
        self.addCleanup(p.wait)
        self.addCleanup(p.kill)
        guests = os.path.join(self.sd, "guests")
        deadline = time.time() + 30
        while time.time() < deadline and not (os.path.isdir(guests) and os.listdir(guests)):
            time.sleep(0.1)
        self.assertEqual(len(os.listdir(guests)), 1, "the stage should hold a guest")
        p.send_signal(signal.SIGTERM)
        so, err = p.communicate(timeout=90)
        self.assertEqual(p.returncode, 1, err.decode())
        self.assertEqual(os.listdir(guests), [])
        self.assertEqual(os.listdir(self.slots), [])
        with open(out) as f:
            by = {c["id"]: c for c in json.load(f)["cases"]}
        self.assertEqual(by["STAGE-B-INTERRUPTED"]["status"], "fail")
        self.assertEqual(by.get("STAGE-B-INTEGRATION", {}).get("status"), "fail", sorted(by))


if __name__ == "__main__":
    unittest.main()


class GitInfoEnvTest(unittest.TestCase):
    """git-info reads the tree, never the environment."""

    def test_exported_sha_and_dirty_have_no_effect(self):
        with tempfile.TemporaryDirectory() as d:
            bindir = make_stubs(d, {})
            e = dict(os.environ, PATH=bindir + os.pathsep + os.environ["PATH"],
                     NTFSMAC_GIT_SHA="2" * 40, NTFSMAC_GIT_DIRTY="false")
            r = subprocess.run([sys.executable, "-B", os.path.join(TESTS, "harness", "report.py"), "--repo", REPO,
                                "git-info"], env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.stdout.decode().split(), ["1" * 40, "false"], r.stderr.decode())
            e["PATH"] = bindir + os.pathsep + "/usr/bin:/bin"
            with open(os.path.join(bindir, "git"), "w") as f:
                f.write('#!/bin/sh\ncase "$*" in *rev-parse*) echo %s ;; *status*) echo " M x" ;; esac\n' % ("3" * 40))
            r = subprocess.run([sys.executable, "-B", os.path.join(TESTS, "harness", "report.py"), "--repo", REPO,
                                "git-info"], env=e, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
            self.assertEqual(r.stdout.decode().split(), ["3" * 40, "true"], r.stderr.decode())
