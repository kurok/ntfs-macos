# SPDX-License-Identifier: GPL-2.0-or-later
"""Tests of harness/crossenv.py (T-M7-135): the driver of the three-phase cases with transports that only record what they
are told, its phase programs, and that the three cases and the file hash have no second copy."""

import contextlib
import hashlib
import io
import json
import os
import re
import subprocess
import sys
import tarfile
import tempfile
import unittest
from unittest import mock

TESTS = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, TESTS)

from harness import core, crossenv, transport, volume  # noqa: E402
from harness.seeded import sha256_file  # noqa: E402

IMG_A, IMG_B = b"a" * 5000, b"b" * 5000


def sha(b):
    return hashlib.sha256(b).hexdigest()


def res(rc=0, out=b"", err=b""):
    return transport.Result(rc, out, err)


class Guest(object):
    """the guest: holds the image it was given and gives back IMG_B (or OUT)"""

    def __init__(self, log, out=IMG_B, rc=0, err=b"", doc=None):
        self.log, self.out, self.rc, self.err = log, out, rc, err
        self.doc = doc or {"image_sha256": sha(IMG_B), "os": "macOS", "macfuse_version": "5", "ntfs3g_version": "3", "final": {"b": 1, "a b": 2}}

    def run(self, cmd, timeout=None):
        self.log.append("guest: " + cmd)
        return res(out=b"/tmp/ntfsmac-t.xyz\n" if cmd.startswith("mktemp") else b"")

    def put_tree(self, root, names, dest):
        self.log.append("guest: tree %s -> %s" % (",".join(names), dest))

    def run_from_file(self, cmd, path, timeout=None):
        self.log.append("guest: " + cmd)
        with open(path, "rb") as f:
            assert f.read() == IMG_A
        return res(self.rc, json.dumps(self.doc).encode(), self.err)

    def run_to_file(self, cmd, path, timeout=None):
        with open(path, "wb") as f:
            f.write(self.out)
        return res()


class Linux(object):
    def __init__(self, log, img=IMG_A, rc1=0, rc2=0):
        self.log, self.img, self.rc1, self.rc2 = log, img, rc1, rc2

    def run_to_file(self, cmd, path, timeout=None):
        self.log.append("linux: " + cmd)
        with tarfile.open(path, "w") as t:
            for name, data in (("vol.img", self.img), ("a1.json", json.dumps(
                    {"image_sha256": sha(IMG_A), "os": "Linux", "ntfs3g_version": "3"}).encode())):
                i = tarfile.TarInfo(name)
                i.size = len(data)
                t.addfile(i, io.BytesIO(data))
        return res(self.rc1)

    def run_from_file(self, cmd, path, timeout=None):
        self.log.append("linux: " + cmd)
        with open(path, "rb") as f:
            assert f.read() == IMG_B
        return res(self.rc2, json.dumps({"n": 1, "treedump": "the dump\n"}).encode())


def three(**kw):
    a = dict(case_id="X-T-1", prog="integration/x/t.py", ship=("harness", "integration/x"), tag="t", phase_a1=lambda w: {"a1": w},
             phase_b=lambda w: {"b": w}, phase_a2=lambda w: {"a2": w}, judge=lambda a1, b, a2: ([], ["a fact"]),
             expected="the rule", passed="all well")
    a.update(kw)
    return crossenv.ThreePhases(**a)


class Host(unittest.TestCase):
    def setUp(self):
        t = tempfile.TemporaryDirectory()
        self.addCleanup(t.cleanup)
        self.tmp, self.log = t.name, []

    def run_case(self, case, guest=None, linux=None, vm="vm1"):
        """run CASE; its exception goes through. self.ev: the evidence, self.repo: the tree in which the driver works"""
        self.ev, self.repo = os.path.join(self.tmp, "ev"), os.path.join(self.tmp, "repo")
        os.makedirs(self.repo, exist_ok=True)
        ctx = core.Ctx(core.Case("X-T-1", ("host",), None, "", None), "host", os.path.join(self.tmp, "work"), self.ev,
                       transport.LocalTransport(), quiet=True)
        env = {k: v for k, v in os.environ.items() if k != "NTFSMAC_B_VM"}
        if vm:
            env["NTFSMAC_B_VM"] = vm
        with mock.patch.dict(os.environ, env, clear=True), mock.patch.object(crossenv, "REPO", self.repo), \
                mock.patch.object(transport, "VmTransport", lambda *a: guest or Guest(self.log)), \
                mock.patch.object(transport, "ContainerTransport", lambda *a: linux or Linux(self.log)):
            try:
                case.run(ctx)
            finally:
                ctx.close()
        return ctx

    def names(self):
        """the evidence files, without the case id in front"""
        return sorted(re.sub(r"^X-T-1[.-]", "", n) for n in os.listdir(self.ev))

    def assert_clean(self):
        """no image stays on the host, and the directory in the guest is removed"""
        self.assertEqual(os.listdir(os.path.join(self.repo, "build", "t")), [])
        self.assertEqual(self.log[-1], "guest: rm -rf /tmp/ntfsmac-t.xyz")

    def test_pass(self):
        ctx = self.run_case(three())
        self.assertEqual([x.split(" ")[0] for x in self.log], ["guest:", "guest:", "linux:", "guest:", "linux:", "guest:"])
        self.assertIn("tree harness,integration/x -> /tmp/ntfsmac-t.xyz", self.log[1])
        for i, phase in ((2, "phase-a1"), (3, "phase-b"), (4, "phase-a2")):
            self.assertIn("integration/x/t.py %s --dir " % phase, self.log[i])
        self.assertEqual(self.names(), ["log", "phase-a1.json", "phase-a2.json", "phase-b.json"])
        self.assertEqual((ctx.meta["guest_os"], ctx.meta["macfuse_version"], ctx.meta["ntfs3g_version"]), ("macOS", "5", "3"))
        self.assert_clean()

    def test_names_and_texts(self):
        self.run_case(three(names="final", texts={"treedump": "tree.txt"}))
        self.assertIn("""phase-a2 --dir /tmp/t --names '["a b", "b"]'""", self.log[4])
        self.assertIn("tree.txt", self.names())
        got = {}
        for n in os.listdir(self.ev):
            with open(os.path.join(self.ev, n), encoding="utf-8") as f:
                got[re.sub(r"^X-T-1[.-]", "", n)] = f.read()
        self.assertEqual((got["tree.txt"], json.loads(got["phase-a2.json"])), ("the dump\n", {"n": 1}))

    def test_a_problem_fails_and_keeps_the_evidence(self):
        with self.assertRaisesRegex(core.Fail, "2 observations differ from the rule, first: p1"):
            self.run_case(three(judge=lambda a1, b, a2: (["p1", "p2"], [])))
        self.assertEqual(self.names(), ["log", "phase-a1.json", "phase-a2.json", "phase-b.json"])
        self.assert_clean()

    def test_image_changed_on_the_way(self):
        with self.assertRaisesRegex(core.Fail, "container -> host"):
            self.run_case(three(), linux=Linux(self.log, img=IMG_B))
        self.assert_clean()
        with self.assertRaisesRegex(core.Fail, "guest -> host"):
            self.run_case(three(), guest=Guest(self.log, out=IMG_A))
        self.assert_clean()

    def test_a_phase_that_fails_is_an_error(self):
        for kw, text in (({"linux": Linux(self.log, rc1=1)}, "phase A1 failed"), ({"linux": Linux(self.log, rc2=3)}, "phase A2 failed"),
                         ({"guest": Guest(self.log, rc=1)}, "phase B failed in the guest")):
            with self.assertRaisesRegex(RuntimeError, text):
                self.run_case(three(), **kw)
            self.assert_clean()

    def test_skips_say_why(self):
        with self.assertRaisesRegex(core.Skip, "NTFSMAC_B_VM is not set.*--cases X-T-1"):
            self.run_case(three(), vm=None)
        self.assertEqual(self.log, [])
        with self.assertRaisesRegex(core.Skip, "phase B skipped in the guest: SKIP: no macFUSE"):
            self.run_case(three(), guest=Guest(self.log, rc=crossenv.EXIT_SKIP, err=b"x\nSKIP: no macFUSE\n"))
        self.assert_clean()


class Phases(unittest.TestCase):
    def main(self, case, *argv):
        out, err = io.StringIO(), io.StringIO()
        with tempfile.TemporaryDirectory() as d, contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
            rc = case.main([argv[0], "--dir", d] + list(argv[1:]))
            a1 = os.path.join(d, "a1.json")
            if os.path.exists(a1):
                with open(a1) as f:
                    out.write("a1.json " + f.read())
        return rc, out.getvalue(), err.getvalue()

    def test_documents(self):
        c = three(phase_a1=lambda w: {"p": 1}, phase_b=lambda w: {"p": 2}, phase_a2=lambda w: {"p": 3})
        self.assertEqual(self.main(c, "phase-a1"), (0, 'a1.json {"p": 1}', ""))  # stdout is the tar stream there
        self.assertEqual(self.main(c, "phase-b"), (0, '{"p": 2}', ""))
        self.assertEqual(self.main(c, "phase-a2"), (0, '{"p": 3}', ""))
        self.assertEqual(self.main(three(phase_a2=lambda w, n: n, names="final"), "phase-a2", "--names", '["x"]'), (0, '["x"]', ""))

    def test_a_guest_without_the_tools_is_a_skip(self):
        def phase_b(work):
            ctx = crossenv.phase_ctx("X-T-1", "B", work, "t")
            try:
                return crossenv.arrived_volume(ctx)
            finally:
                ctx.close()
        with mock.patch.object(volume, "detect_macfuse", lambda t: None), mock.patch.object(volume, "guest_tool", lambda n: None):
            rc, out, err = self.main(three(phase_b=phase_b), "phase-b")
        self.assertEqual((rc, out), (crossenv.EXIT_SKIP, ""))
        self.assertEqual(err, "SKIP: macFUSE None, missing tools ['ntfs-3g', 'mkntfs', 'ntfsfix']\n")

    def test_a_phase_error_is_no_skip(self):
        def phase_b(work):
            raise RuntimeError("no")
        with self.assertRaises(RuntimeError):
            self.main(three(phase_b=phase_b), "phase-b")

    def test_os_string(self):
        class T(object):
            def __init__(self, *r):
                self.r = list(r)

            def run(self, cmd):
                return self.r.pop(0)
        self.assertEqual(crossenv.os_string(T(res(0, b"macOS\n26.1\n25B78\narm64\n"))), "macOS 26.1 (25B78) arm64")
        self.assertEqual(crossenv.os_string(T(res(1), res(0, b"Debian 13 aarch64\n"))), "Debian 13 aarch64")
        self.assertEqual(crossenv.os_string(T(res(1), res(0, b"\n"))), "unknown")


class OneCopy(unittest.TestCase):
    CASES = ("integration/xattr/a_after_b.py", "integration/special/comp_a_after_b.py", "integration/functional/u22_names.py")

    def test_the_three_cases_use_the_driver_and_ship_it(self):
        for rel in self.CASES:
            with open(os.path.join(TESTS, rel), encoding="utf-8") as f:
                text = f.read()
            self.assertIn('CASE = crossenv.ThreePhases(CASE_ID, "%s", SHIP, ' % rel, text)
            self.assertRegex(text, r'(?m)^SHIP = \("harness", ', rel)
            self.assertNotIn("Transport(", text, rel)

    def test_no_second_copy(self):
        """tests/hardware/mktree.py is copied alone to other machines and keeps its hash"""
        for dp, dn, fns in os.walk(TESTS):
            dn[:] = [d for d in dn if os.path.relpath(os.path.join(dp, d), TESTS) not in ("harness", "unit", "results")]
            for fn in fns:
                rel = os.path.relpath(os.path.join(dp, fn), TESTS)
                if fn.endswith(".py") and rel != "hardware/mktree.py":
                    with open(os.path.join(dp, fn), encoding="utf-8") as f:
                        m = re.search(r"(?m)^def (_?os_string|_?phase_ctx|_?(sha|sha256)_(file|path)|_file_sha)\(", f.read())
                    self.assertIsNone(m, "%s: %s" % (rel, m and m.group(0)))

    def test_sha256_file(self):
        with tempfile.NamedTemporaryFile() as f:
            self.assertEqual(sha256_file(f.name), sha(b""))
            f.write(b"xyz" * (1 << 20))
            f.flush()
            self.assertEqual(sha256_file(f.name), sha(b"xyz" * (1 << 20)))

    def test_no_fixture_generator_loads_the_harness(self):
        """the fixtures key does not cover tests/harness: a change there would leave old fixtures valid. mirror_make.py
        imports crashsweep.py, whose sweep alone uses the hash"""
        gen = os.path.join(TESTS, "fixtures", "gen")
        code = ("import os, sys; sys.path.insert(0, sys.argv[1]); __import__(sys.argv[2])\n"
                "print([m for m in sorted(sys.modules) if os.sep + 'harness' + os.sep in str(getattr(sys.modules[m], '__file__', ''))])")
        env = dict(os.environ, CRASHSWEEP_DIR=os.path.join(TESTS, "stress", "crashsweep"))
        names = sorted(n[:-3] for n in os.listdir(gen) if n.endswith(".py"))
        self.assertIn("mirror_make", names)
        for name in names:
            r = subprocess.run([sys.executable, "-I", "-B", "-c", code, gen, name], env=env, stdout=subprocess.PIPE, check=True)
            self.assertEqual(r.stdout.decode().strip(), "[]", name)

    def test_the_crash_sweep_has_the_hash(self):
        code = ("import sys, types; sys.path.insert(0, sys.argv[1]); import crashsweep\n"
                "print(crashsweep.Sweep(types.SimpleNamespace(tmp='/nonexistent')).sha256_file(crashsweep.HERE))")
        d = os.path.join(TESTS, "stress", "crashsweep")
        r = subprocess.run([sys.executable, "-I", "-B", "-c", code, d], stdout=subprocess.PIPE, check=True)
        self.assertEqual(r.stdout.decode().strip(), sha256_file(os.path.join(d, "crashsweep.py")))

    def test_the_soak_suite_takes_the_harness_into_the_guest(self):
        """mixlib.py runs there and imports the hash"""
        with open(os.path.join(TESTS, "stress", "soak", "mix_host.sh"), encoding="utf-8") as f:
            self.assertRegex(f.read(), r"tar -cf - tests/stress/soak tests/harness\)")


if __name__ == "__main__":
    unittest.main()
