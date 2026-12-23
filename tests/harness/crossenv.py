# SPDX-License-Identifier: GPL-2.0-or-later
"""Host cases that drive both environments, and their phase programs. Python 3.9, standard library only: the module goes
into the macOS guest and into the Linux container with the rest of tests/harness.

phase_ctx() and os_string() serve every such case. ThreePhases is the case whose image makes three hops:

  phase A1 (Linux container)  the module's phase_a1(work) makes work/vol.img and returns a document
  host: image into the guest
  phase B (macOS guest)       phase_b(work) works on that image (arrived_volume()) and returns a document
  host: image back into a container
  phase A2 (Linux container)  phase_a2(work) reads the image and returns a document
  host: judge(a1, b, a2) returns (problems, facts); a problem fails the case

Each document has `image_sha256`, `os` and `ntfs3g_version`, that of phase B also `macfuse_version`. The image is compared
with its hash after each hop. Evidence: phase-a1.json, phase-b.json, phase-a2.json."""

import argparse
import json
import os
import shlex
import shutil
import sys
import tempfile

from . import core, transport, volume
from .seeded import sha256_file

TESTS = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
REPO = os.path.dirname(TESTS)
GUEST_PATH = 'PATH="$HOME/ntfsmac/deps/bin:$HOME/ntfsmac/deps/sbin:$PATH"'
GUEST_PYTHON = "$(if [ -x /usr/bin/python3 ]; then echo /usr/bin/python3; else echo python3; fi)"
EXIT_SKIP = 3  # of a phase program in the guest


def phase_ctx(case_id, env, work, title):
    """The context of a phase program: it runs inside environment ENV, in the directory WORK."""
    return core.Ctx(core.Case(case_id, (env,), None, title, None), env, work, os.path.join(work, "evidence"),
                    transport.LocalTransport(), quiet=False)


def os_string(t):
    """Name, version, build and architecture of the system behind transport T, or "unknown"."""
    r = t.run("sw_vers -productName && sw_vers -productVersion && sw_vers -buildVersion && uname -m")
    if r.rc == 0:
        n, v, b, a = r.out.decode().split()[:4]
        return "%s %s (%s) %s" % (n, v, b, a)
    r = t.run(". /etc/os-release 2>/dev/null && echo \"$PRETTY_NAME $(uname -m)\"")
    return r.out.decode().strip() if r.rc == 0 and r.out.strip() else "unknown"


def arrived_volume(ctx):
    """Phase B: the volume of the image that came from phase A1. Skip when the guest has no macFUSE or no NTFS-3G."""
    ver = volume.detect_macfuse(ctx.transport)
    missing = [x for x in ("ntfs-3g", "mkntfs", "ntfsfix") if volume.guest_tool(x) is None]
    if ver is None or missing:
        ctx.skip("macFUSE %s, missing tools %s" % (ver, missing))
    vol = volume.MacosNtfs3g(ctx, 0)
    os.makedirs(vol.mnt, exist_ok=True)
    ctx.add_cleanup(vol.cleanup)
    if not os.path.exists(vol.img) or os.path.getsize(vol.img) < 1024 * 1024:
        raise RuntimeError("the image from Environment A is missing in the guest")
    return vol


def _dump_json(path, obj):
    with open(path, "w", encoding="utf-8") as f:
        json.dump(obj, f, indent=1, sort_keys=True)


class ThreePhases(object):
    """PROG: the module, relative to tests/; it calls main() when it runs as a program. SHIP: what of tests/ goes into the
    guest. TAG: the name of the work directories. EXPECTED and PASSED: the words of the failure and of the last log line.
    NAMES: phase A2 gets the sorted keys of b[NAMES] as a second argument. TEXTS: {key: file}: the entry KEY of the phase A2
    document goes into the evidence file FILE, not into phase-a2.json."""

    def __init__(self, case_id, prog, ship, tag, phase_a1, phase_b, phase_a2, judge, expected, passed, names=None, texts=None):
        self.case_id, self.prog, self.ship, self.tag = case_id, prog, ship, tag
        self.phase_a1, self.phase_b, self.phase_a2, self.judge = phase_a1, phase_b, phase_a2, judge
        self.expected, self.passed, self.names, self.texts = expected, passed, names, texts or {}

    # ---- the phase programs

    def main(self, argv):
        p = argparse.ArgumentParser(prog=os.path.basename(self.prog), description="%s phase programs (internal)" % self.case_id)
        sub = p.add_subparsers(dest="phase", required=True)
        for name in ("phase-a1", "phase-b", "phase-a2"):
            s = sub.add_parser(name)
            s.add_argument("--dir", required=True)
            if name == "phase-a2" and self.names:
                s.add_argument("--names", required=True)
        args = p.parse_args(argv)
        work = os.path.abspath(args.dir)
        os.makedirs(work, exist_ok=True)
        if args.phase == "phase-a1":
            doc = self.phase_a1(work)
            with open(os.path.join(work, "a1.json"), "w", encoding="utf-8") as f:
                json.dump(doc, f)
            return 0
        if args.phase == "phase-a2":
            doc = self.phase_a2(work, json.loads(args.names)) if self.names else self.phase_a2(work)
        else:
            try:
                doc = self.phase_b(work)
            except core.Skip as e:
                sys.stderr.write("SKIP: %s\n" % e)
                return EXIT_SKIP
        sys.stdout.write(json.dumps(doc))
        return 0

    # ---- the case (host side)

    def run(self, ctx):
        vm_name = os.environ.get("NTFSMAC_B_VM")
        if not vm_name:
            ctx.skip("NTFSMAC_B_VM is not set: this case drives a running Environment B guest with NTFS-3G built "
                     "in it; run tests/harness/run-env-b.sh --orchestrate --cases %s" % self.case_id)
        vm = transport.VmTransport(vm_name, os.path.join(REPO, "vm", "macos", "tart.sh"))
        linux = transport.ContainerTransport(os.path.join(REPO, "vm", "linux", "run.sh"))
        d = vm.run("mktemp -d /tmp/ntfsmac-%s.XXXXXX" % self.tag)
        if d.rc != 0:
            raise RuntimeError("cannot reach the guest: %s" % d.err.decode("utf-8", "replace"))
        gdir = d.out.decode().strip()
        ctx.add_cleanup(lambda: vm.run("rm -rf %s" % shlex.quote(gdir)))
        vm.put_tree(TESTS, self.ship, gdir)
        build_root = os.path.join(REPO, "build", self.tag)
        os.makedirs(build_root, exist_ok=True)
        hdir = tempfile.mkdtemp(prefix="run-", dir=build_root)
        ctx.add_cleanup(lambda: shutil.rmtree(hdir, ignore_errors=True))
        img1, img2 = os.path.join(hdir, "a.img"), os.path.join(hdir, "b.img")

        a1 = self._a1(ctx, linux, hdir, img1)
        b = self._b(ctx, vm, gdir, img1, img2)
        a2 = self._a2(ctx, linux, b, img2)
        for p in (img1, img2):  # no image survives the run
            os.remove(p)

        _dump_json(ctx.evidence_file("phase-a1.json"), a1)
        _dump_json(ctx.evidence_file("phase-b.json"), b)
        _dump_json(ctx.evidence_file("phase-a2.json"), dict((k, v) for k, v in a2.items() if k not in self.texts))
        for key, name in self.texts.items():
            with open(ctx.evidence_file(name), "w", encoding="utf-8", errors="surrogateescape") as f:
                f.write(a2[key])
        bad, facts = self.judge(a1, b, a2)
        for x in facts:
            ctx.log("fact: " + x)
        ctx.log("Linux: NTFS-3G %s on %s; macOS: %s, macFUSE %s, NTFS-3G %s" % (
            a1["ntfs3g_version"], a1["os"], b["os"], b["macfuse_version"], b["ntfs3g_version"]))
        if bad:
            for x in bad[:40]:
                ctx.log("MISMATCH " + x)
            raise core.Fail("%d observations differ from %s, first: %s" % (len(bad), self.expected, bad[0]))
        ctx.log("PASS: " + self.passed)

    def _in_container(self, phase, before="", after=""):
        w = "/tmp/" + self.tag
        return ("rm -rf %s && mkdir -p %s && %sPYTHONDONTWRITEBYTECODE=1 python3 /work/tests/%s %s --dir %s%s"
                % (w, w, before, self.prog, phase, w, after))

    def _done(self, ctx, phase, r, where="", tail=3000):
        ctx.log("phase %s -> rc=%d\n%s" % (phase, r.rc, r.err.decode("utf-8", "replace")[-tail:]))
        if r.rc == EXIT_SKIP and where:
            ctx.skip("phase %s skipped%s: %s" % (phase, where, r.err.decode("utf-8", "replace").strip().splitlines()[-1]))
        if r.rc != 0:
            raise RuntimeError("phase %s failed%s (rc=%d)" % (phase, where, r.rc))

    def _a1(self, ctx, linux, hdir, img):
        # a container lives for one call, so the image and the document leave it in one tar stream
        tar_path = os.path.join(hdir, "a1.tar")
        r = linux.run_to_file(self._in_container("phase-a1", after=" 1>&2 && tar -cf - -C /tmp/%s vol.img a1.json" % self.tag),
                              tar_path, timeout=900)
        self._done(ctx, "A1", r)
        with open(tar_path, "rb") as f:
            transport.extract_tar(f.read(), os.path.join(hdir, "a1"))
        os.remove(tar_path)
        shutil.move(os.path.join(hdir, "a1", "vol.img"), img)
        with open(os.path.join(hdir, "a1", "a1.json"), "r", encoding="utf-8") as f:
            a1 = json.load(f)
        if sha256_file(img) != a1["image_sha256"]:
            raise core.Fail("image changed in transit container -> host")
        return a1

    def _b(self, ctx, vm, gdir, img_in, img_out):
        r = vm.run_from_file("cat > %s/vol.img && PYTHONDONTWRITEBYTECODE=1 %s %s %s/%s phase-b --dir %s" % (
            gdir, GUEST_PATH, GUEST_PYTHON, gdir, self.prog, gdir), img_in, timeout=1800)
        self._done(ctx, "B", r, " in the guest", 6000)
        b = json.loads(r.out.decode("utf-8"))
        ctx.meta.update({"guest_os": b["os"], "macfuse_version": b["macfuse_version"], "ntfs3g_version": b["ntfs3g_version"]})
        r = vm.run_to_file("cat %s/vol.img" % gdir, img_out, timeout=900)
        if r.rc != 0:
            raise RuntimeError("copying the image out of the guest failed")
        if sha256_file(img_out) != b["image_sha256"]:
            raise core.Fail("image changed in transit guest -> host")
        return b

    def _a2(self, ctx, linux, b, img):
        after = " --names %s" % shlex.quote(json.dumps(sorted(b[self.names]))) if self.names else ""
        r = linux.run_from_file(self._in_container("phase-a2", "cat > /tmp/%s/vol.img && " % self.tag, after), img, timeout=900)
        self._done(ctx, "A2", r)
        return json.loads(r.out.decode("utf-8"))
