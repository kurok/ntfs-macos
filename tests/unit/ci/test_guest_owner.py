#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
#
"""A script deletes only the guest that its own run made (T-M7-137), with a stub `tart` binary: no VM.

vm/macos/tart.sh `clone` writes down which run makes the guest ($NTFSMAC_GUEST_RUN, set by scripts/lib/guest.sh), and the
clean-up of a script uses `tart.sh delete --own`, which leaves a guest of another run alone. Checked: tart.sh itself; the
real scripts when their guest exists already; a guest whose clone was interrupted is still deleted; and that every script
that makes a guest uses scripts/lib/guest.sh.
"""
import os
import platform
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
TART_SH = os.path.join(REPO, "vm", "macos", "tart.sh")
ON_MAC = platform.system() == "Darwin" and platform.machine() == "arm64"

# a guest is a directory of $STUB_DIR/guests; every call but `list` is recorded
TART_STUB = r'''#!/bin/sh
g=$STUB_DIR/guests
[ "$1" = list ] || echo "$*" >>"$STUB_DIR/calls"
case $1 in
list)
	n=$(($(cat "$STUB_DIR/lists" 2>/dev/null || echo 0) + 1)); echo "$n" >"$STUB_DIR/lists"
	if [ "${STUB_LIST_FAILS:-0}" = all ] || [ "$n" -le "${STUB_LIST_FAILS:-0}" ]; then echo "no answer" >&2; exit 1; fi
	ls "$g" ;;
clone)
	mkdir "$g/$3" || exit 1
	[ -z "${STUB_CLONE_HANGS:-}" ] || exec sleep 60 ;;
delete) rm -rf "${g:?}/$2" ;;
exec) exit 1 ;;
esac
exit 0
'''


def put(path, text):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "w") as f:
        f.write(text)
    os.chmod(path, 0o755)


def read(rel):
    with open(os.path.join(REPO, *rel.split("/")), encoding="utf-8") as f:
        return f.read()


class Stub(object):
    """A directory with the stub `tart` first on PATH, and the guests that exist."""

    def __init__(self, test, *guests):
        self.tmp = tempfile.TemporaryDirectory()
        test.addCleanup(self.tmp.cleanup)
        self.d = self.tmp.name
        put(os.path.join(self.d, "bin", "tart"), TART_STUB)
        for g in ("ntfsmac-golden",) + guests:
            os.makedirs(os.path.join(self.d, "guests", g))
        self.env = {k: v for k, v in os.environ.items() if not k.startswith("NTFSMAC_")}
        self.env.update(STUB_DIR=self.d, NTFSMAC_STATE=os.path.join(self.d, "state"), TMPDIR=self.d,
                        PATH=os.path.join(self.d, "bin") + os.pathsep + os.environ["PATH"])

    def guests(self):
        return sorted(set(os.listdir(os.path.join(self.d, "guests"))) - {"ntfsmac-golden"})

    def calls(self):
        try:
            with open(os.path.join(self.d, "calls")) as f:
                return f.read().splitlines()
        except FileNotFoundError:
            return []

    def tart_sh(self, *args, **env):
        r = subprocess.run(["bash", TART_SH] + list(args), env=dict(self.env, **env), stdout=subprocess.PIPE,
                           stderr=subprocess.STDOUT, timeout=60)
        return r.returncode, r.stdout.decode()


@unittest.skipUnless(ON_MAC, "vm/macos/tart.sh needs macOS arm64")
class TartShTest(unittest.TestCase):
    def test_delete_own_deletes_only_a_guest_of_this_run(self):
        s = Stub(self)
        self.assertEqual(s.tart_sh("clone", "a", "--from", "golden", NTFSMAC_GUEST_RUN="run-1")[0], 0)
        rc, out = s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-2")
        self.assertEqual((rc, s.guests()), (3, ["ntfsmac-a"]), out)
        self.assertIn("ntfsmac-a was not made by this run: it is left alone", out)
        self.assertFalse([c for c in s.calls() if not c.startswith("clone")], s.calls())  # no stop and no shutdown either
        rc, out = s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-1")
        self.assertEqual((rc, s.guests()), (0, []), out)

    def test_delete_own_leaves_a_guest_that_nobody_wrote_down(self):
        s = Stub(self, "ntfsmac-a")
        self.assertEqual(s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-1")[0], 3)
        self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_guest_delete_says_that_a_guest_is_left(self):
        # also when the output of tart.sh is thrown away; and it never fails, because it is for a clean-up
        for log in ([], ["/dev/null"]):
            s = Stub(self, "ntfsmac-a")
            r = subprocess.run(["sh", "-euc", '. "$1/scripts/lib/guest.sh"; tart_sh=$1/vm/macos/tart.sh; shift; guest_delete me "$@"',
                                "sh", REPO, "ntfsmac-a"] + log, env=s.env, stdout=subprocess.PIPE, stderr=subprocess.PIPE, timeout=60)
            err = r.stderr.decode()
            self.assertEqual((r.returncode, r.stdout), (0, b""), err)
            self.assertEqual(err.count("ntfsmac-a was not made by this run: it is left alone"), 1, err)
            self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_delete_own_needs_a_run(self):
        s = Stub(self, "ntfsmac-a")
        rc, out = s.tart_sh("delete", "--own", "a")
        self.assertNotEqual(rc, 0)
        self.assertIn("NTFSMAC_GUEST_RUN", out)
        self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_plain_delete_deletes_every_guest(self):
        s = Stub(self, "ntfsmac-b")
        self.assertEqual(s.tart_sh("clone", "a", "--from", "golden", NTFSMAC_GUEST_RUN="run-1")[0], 0)
        self.assertEqual(s.tart_sh("delete", "a")[0], 0)
        self.assertEqual(s.tart_sh("delete", "b")[0], 0)
        self.assertEqual(s.guests(), [])

    def test_a_refused_clone_does_not_take_over_the_guest(self):
        s = Stub(self)
        self.assertEqual(s.tart_sh("clone", "a", "--from", "golden", NTFSMAC_GUEST_RUN="run-1")[0], 0)
        rc, out = s.tart_sh("clone", "a", "--from", "golden", NTFSMAC_GUEST_RUN="run-2")
        self.assertEqual(rc, 2, out)
        self.assertIn("ntfsmac-a already exists", out)
        self.assertIn("tart.sh delete ntfsmac-a", out)  # how to get rid of it
        s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-2")
        self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_a_new_guest_does_not_inherit_the_run_of_an_old_one(self):
        # the old guest was deleted without tart.sh, so its record stayed; the new one was made by hand
        s = Stub(self)
        self.assertEqual(s.tart_sh("clone", "a", "--from", "golden", NTFSMAC_GUEST_RUN="run-1")[0], 0)
        shutil.rmtree(os.path.join(s.d, "guests", "ntfsmac-a"))
        self.assertEqual(s.tart_sh("clone", "a", "--from", "golden")[0], 0)
        s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-1")
        self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_no_clone_when_the_list_of_guests_gives_no_answer(self):
        # an unknown list is not "the name is free"; without --from there is no earlier question that would fail
        s = Stub(self, "ntfsmac-a")
        rc, out = s.tart_sh("clone", "a", STUB_LIST_FAILS="all", NTFSMAC_GUEST_RUN="run-1")
        self.assertEqual(rc, 2, out)
        self.assertIn("cannot tell if ntfsmac-a exists", out)
        self.assertEqual(s.calls(), [])
        s.tart_sh("delete", "--own", "a", NTFSMAC_GUEST_RUN="run-1")
        self.assertEqual(s.guests(), ["ntfsmac-a"])

    def test_a_list_that_fails_once_is_asked_again(self):
        s = Stub(self)
        rc, out = s.tart_sh("clone", "a", STUB_LIST_FAILS="1", NTFSMAC_GUEST_RUN="run-1")
        self.assertEqual((rc, s.guests()), (0, ["ntfsmac-a"]), out)


@unittest.skipUnless(ON_MAC, "vm/macos/tart.sh needs macOS arm64")
class RealScriptsTest(unittest.TestCase):
    """The real scripts, as far as they start without a build and without images."""

    BY_PID = {  # script: (the start of its guest's name, arguments)
        "tests/integration/daemon/errwatch_vm.sh": ("ntfsmac-errwatch-", ["--out", "OUT"]),
        "tests/integration/daemon/journal_vm.sh": ("ntfsmac-journal-", ["--out", "OUT"]),
        "tests/integration/daemon/sandbox_vm.sh": ("ntfsmac-sandbox-", ["--out", "OUT"]),
        "tests/integration/daemon/spawn_vm.sh": ("ntfsmac-spawn-", ["--out", "OUT"]),
        "tests/integration/daemon/xpc_vm.sh": ("ntfsmac-xpc-", ["--out", "OUT"]),
        "tests/integration/packaging/release_guest_login_vm.sh": ("ntfsmac-rellogin-", []),
        "tests/integration/readdir/readdir_vm.sh": ("ntfsmac-rdir-", ["--out", "OUT"]),
        "tests/integration/smoke/sync_trace.sh": ("ntfsmac-m206-", ["--out", "OUT"]),
        "vm/macos/guest-build.sh": ("ntfsmac-gbuild-", ["--out-dir", "OUT"]),
    }

    def setUp(self):
        for ln in read("third_party/deps.lock").splitlines():
            if ln.split()[:1] == ["ntfs-3g"]:
                tb = ln.split()[2].rsplit("/", 1)[1]
        if not os.path.exists(os.path.join(REPO, "third_party", "cache", tb)):
            self.skipTest("third_party/cache/%s is missing (the scripts refuse to start without it)" % tb)

    def end(self, p):
        self.addCleanup(p.kill)
        return p.communicate(timeout=60)[0].decode()

    def popen(self, s, argv, **env):
        return subprocess.Popen(argv, env=dict(s.env, **env), stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                                stderr=subprocess.STDOUT, start_new_session=True, cwd=s.d)

    def left_alone(self, s, guest, p, out, what):
        self.assertEqual(p.returncode, 2, "%s: not a setup error\n%s" % (what, out))
        self.assertIn("%s already exists" % guest, out, what)
        self.assertEqual(s.guests(), [guest], "%s deleted a guest that it did not make\n%s" % (what, out))
        self.assertFalse([c for c in s.calls() if c.split()[0] in ("stop", "delete", "exec")], "%s: %s" % (what, s.calls()))

    def test_a_guest_with_the_process_number_of_the_script(self):
        runs = []
        for script, (start, args) in self.BY_PID.items():
            self.assertRegex(read(script), r"(?m)^\s*(name=%s|vm=%s)\$\$" % (start, start[len("ntfsmac-"):]), script)
            s = Stub(self)
            # exec keeps the process number, which is a part of the guest's name
            argv = ["sh", "-c", 'mkdir "$STUB_DIR/guests/$1$$"; shift; exec sh "$@"', "sh", start,
                    os.path.join(REPO, *script.split("/"))] + [os.path.join(s.d, "out") if a == "OUT" else a for a in args]
            runs.append((script, start, s, self.popen(s, argv)))
        for script, start, s, p in runs:
            out = self.end(p)
            self.left_alone(s, "%s%d" % (start, p.pid), p, out, script)

    def dmn_vm(self, s, *args, **env):
        for f in ("src/daemon/ntfsmacd", "src/cli/ntfsmac"):
            put(os.path.join(s.d, "build", *f.split("/")), "")
        put(os.path.join(s.d, "fx", "perf-ntfs.img"), "")
        return self.popen(s, ["sh", os.path.join(REPO, "tests", "integration", "daemon", "dmn_vm.sh"), "--build-dir",
                              os.path.join(s.d, "build"), "--fixtures", os.path.join(s.d, "fx"), "--fixtures-unkeyed"] +
                          list(args) + ["perf"], **env)

    def test_a_guest_that_was_kept_with_name(self):
        s = Stub(self, "ntfsmac-kept")
        p = self.dmn_vm(s, "--name", "ntfsmac-kept")
        self.left_alone(s, "ntfsmac-kept", p, self.end(p), "dmn_vm.sh")

    def test_an_interrupted_clone_is_deleted(self):
        s = Stub(self)
        p = self.dmn_vm(s, "--name", "ntfsmac-new", STUB_CLONE_HANGS="1")
        deadline = time.time() + 30
        while time.time() < deadline and p.poll() is None and not s.guests():
            time.sleep(0.02)
        self.assertEqual(s.guests(), ["ntfsmac-new"])
        os.killpg(p.pid, signal.SIGTERM)
        out = self.end(p)
        self.assertNotEqual(p.returncode, 0)
        self.assertEqual(s.guests(), [], out)

    # a script that starts dmn_vm.sh chooses the name, and deletes the guest itself if dmn_vm.sh could not
    OUTER = '. "$1/scripts/lib/guest.sh"; tart_sh=$1/vm/macos/tart.sh; shift; "$@"; echo "inner $?"; guest_delete outer "$NAME"'

    def outer(self, s, *args):
        inner = ["sh", os.path.join(REPO, "tests", "integration", "daemon", "dmn_vm.sh"), "--build-dir", os.path.join(s.d, "build"),
                 "--fixtures", os.path.join(s.d, "fx"), "--fixtures-unkeyed", "--name", "ntfsmac-inner"] + list(args) + ["perf"]
        self.dmn_vm_files(s)
        p = self.popen(s, ["sh", "-c", self.OUTER, "sh", REPO] + inner, NAME="ntfsmac-inner")
        return self.end(p)

    def dmn_vm_files(self, s):
        for f in ("build/src/daemon/ntfsmacd", "build/src/cli/ntfsmac", "fx/perf-ntfs.img"):
            put(os.path.join(s.d, *f.split("/")), "")

    def test_the_script_around_dmn_vm_leaves_it_alone_too(self):
        s = Stub(self, "ntfsmac-inner")
        out = self.outer(s)
        self.assertIn("ntfsmac-inner already exists", out)
        self.assertEqual(s.guests(), ["ntfsmac-inner"], out)

    def test_the_script_around_dmn_vm_deletes_what_it_left(self):
        # --keep: dmn_vm.sh does not delete its guest (tests/stress/disconnect, tests/stress/soak)
        s = Stub(self)
        out = self.outer(s, "--keep")
        self.assertIn("clone ntfsmac-golden ntfsmac-inner", s.calls(), out)
        self.assertIn("kept", out)
        self.assertEqual(s.guests(), [], out)


class EveryScriptTest(unittest.TestCase):
    """A new script cannot miss the rule."""

    # deletes the guest before it makes a new one on purpose (--force), and sets its trap after the clone
    EXCEPT = {"vm/macos/provision-finder-base.sh"}

    def scripts(self):
        for top in ("scripts", "tests", "vm", "packaging"):
            for d, _dirs, files in os.walk(os.path.join(REPO, top)):
                for f in files:
                    rel = os.path.relpath(os.path.join(d, f), REPO)
                    if f.endswith(".sh") and not rel.startswith(os.path.join("tests", "unit")) and "results" not in rel.split(os.sep):
                        yield rel.replace(os.sep, "/")

    def test_a_script_that_deletes_a_guest_deletes_only_its_own(self):
        n = 0
        for rel in self.scripts():
            if rel in self.EXCEPT or rel in ("vm/macos/tart.sh", "scripts/lib/guest.sh"):
                continue
            text = read(rel)
            self.assertNotRegex(text, r'"\$tart_sh" delete', rel)
            if "guest_delete " not in text:
                continue
            n += 1
            m = re.search(r'^\. "\$(root|here)/(scripts/)?lib/guest\.sh"$', text, re.M)
            self.assertIsNotNone(m, "%s does not read scripts/lib/guest.sh" % rel)
            first = re.search(r'^[^#\n]*("\$tart_sh" clone|dmn_vm\.sh")', text, re.M)
            if first:
                self.assertLess(m.start(), first.start(), rel)
        self.assertGreaterEqual(n, 24)

    def test_a_script_that_makes_a_guest_has_a_clean_up(self):
        for rel in self.scripts():
            text = read(rel)
            if re.search(r'^[^#\n]*"\$tart_sh" clone', text, re.M) and rel not in self.EXCEPT | {"vm/macos/provision-golden.sh"}:
                self.assertIn("guest_delete ", text, rel)


if __name__ == "__main__":
    unittest.main(verbosity=2, argv=[sys.argv[0]] + sys.argv[1:])
