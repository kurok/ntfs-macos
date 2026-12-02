#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""ci.ntfs3g_inputs: the project files that scripts/build-ntfs3g.sh compiles into NTFS-3G (patch 0017).

Patch 0017 (issue #72) makes libntfs-3g/unistr.c include the probe's NFC normaliser, which
build-ntfs3g.sh copies from src/probe into the unpacked tree (its variable ntfsmac_files). Checks:
  (a) every file of ntfsmac_files exists;
  (b) every script that sends build-ntfs3g.sh to a guest in a `tar -cf - scripts/build-ntfs3g.sh ...`
      list sends these files too (a listed path or a listed directory above it), and the patch series;
  (c) --print-key, which shares the series hash with the build stamp, changes when one of these files
      changes, and --no-patches neither needs nor hashes them (a copy of the inputs in a temp dir);
  (d) with the pinned tarball in third_party/cache: the whole series applies to it with patch -p1 after
      the copy, and unistr.c then includes the copied files (skipped, with a note, without the tarball).
The compile of the patched unistr.c needs a configured macOS tree with CoreFoundation; that is the job of
build-ntfs3g.sh itself (host, release and VM builds), not of this check.
Usage: check_ntfs3g_inputs.py REPO   (exit 0 = pass, 1 = fail)
"""
import hashlib
import os
import re
import shutil
import subprocess
import sys
import tarfile
import tempfile

FAIL = []


def fail(msg):
    FAIL.append(msg)
    print("FAIL  " + msg)


def ok(msg):
    print("PASS  " + msg)


def ntfsmac_files(repo):
    text = open(os.path.join(repo, "scripts", "build-ntfs3g.sh"), encoding="utf-8").read()
    m = re.search(r'^ntfsmac_files="([^"]*)"$', text, re.M)
    if not m:
        fail("scripts/build-ntfs3g.sh has no ntfsmac_files=\"...\" line")
        return []
    return m.group(1).split()


def tar_lists(path):
    """The word lists of every `tar -cf - scripts/build-ntfs3g.sh ...` command, continuation lines joined."""
    lines = open(path, encoding="utf-8").read().split("\n")
    out = []
    i = 0
    while i < len(lines):
        if "tar -cf - scripts/build-ntfs3g.sh" in lines[i]:
            cmd = lines[i]
            while cmd.endswith("\\") and i + 1 < len(lines):
                i += 1
                cmd = cmd[:-1] + " " + lines[i]
            words = cmd.split("tar -cf -", 1)[1]
            words = re.split(r"[|>)]", words, maxsplit=1)[0]
            out.append([w.strip('"') for w in words.split()])
        i += 1
    return out


def covered(path, listed):
    return any(path == w or path.startswith(w.rstrip("/") + "/") for w in listed)


def print_key(root, *extra):
    r = subprocess.run(["sh", os.path.join(root, "scripts", "build-ntfs3g.sh"), "--print-key", "--fuse", "external"]
                       + list(extra), capture_output=True, text=True)
    return r.returncode, r.stdout.strip(), r.stderr.strip()


def main():
    if len(sys.argv) != 2:
        print(__doc__)
        return 2
    repo = os.path.abspath(sys.argv[1])
    files = ntfsmac_files(repo)

    # (a)
    missing = [f for f in files if not os.path.isfile(os.path.join(repo, f))]
    if files and not missing:
        ok("(a) the %d files of ntfsmac_files exist" % len(files))
    elif missing:
        fail("(a) missing: %s" % missing)

    # (b)
    r = subprocess.run(["git", "-C", repo, "ls-files", "*.sh"], capture_output=True, text=True)
    scripts = [s for s in r.stdout.split() if not s.startswith(("docs/", "tests/results/"))] if r.returncode == 0 else []
    if not scripts:
        for top, dirs, names in os.walk(repo):
            dirs[:] = [d for d in dirs if d not in (".git", "build", "results", "docs")]
            scripts += [os.path.relpath(os.path.join(top, n), repo) for n in names if n.endswith(".sh")]
    n = 0
    for s in sorted(scripts):
        for words in tar_lists(os.path.join(repo, s)):
            n += 1
            need = files + ["third_party/patches/ntfs-3g/README.md"]
            gaps = [f for f in need if not covered(f, words)]
            if gaps:
                fail("(b) %s: the tar of the NTFS-3G build inputs lacks %s" % (s, gaps))
    if n == 0:
        fail("(b) no script sends scripts/build-ntfs3g.sh in a tar list (the pattern changed?)")
    elif not any(m.startswith("(b)") for m in FAIL):
        ok("(b) %d tar lists of the NTFS-3G build inputs send the copied files and the series" % n)

    # (c)
    with tempfile.TemporaryDirectory() as tmp:
        for rel in ["scripts/build-ntfs3g.sh", "third_party/deps.lock"] + files:
            os.makedirs(os.path.dirname(os.path.join(tmp, rel)), exist_ok=True)
            shutil.copy(os.path.join(repo, rel), os.path.join(tmp, rel))
        shutil.copytree(os.path.join(repo, "third_party", "patches", "ntfs-3g"),
                        os.path.join(tmp, "third_party", "patches", "ntfs-3g"))
        rc0, k0, e0 = print_key(repo)
        rc1, k1, e1 = print_key(tmp)
        np0 = print_key(tmp, "--no-patches")
        with open(os.path.join(tmp, "src", "probe", "nfc_data.h"), "a", encoding="utf-8") as f:
            f.write("/* changed */\n")
        rc2, k2, e2 = print_key(tmp)
        shutil.rmtree(os.path.join(tmp, "src"))
        np1 = print_key(tmp, "--no-patches")
        rc3, _, e3 = print_key(tmp)
        if rc0 or rc1 or rc2 or k0 != k1:
            fail("(c) --print-key of a copy of the inputs differs from the checkout's or failed: %s %s %s" % (e0, e1, e2))
        elif k2 == k1:
            fail("(c) --print-key did not change when src/probe/nfc_data.h changed")
        else:
            ok("(c) --print-key (the series hash of the stamp) changes with src/probe/nfc_data.h")
        if np0[0] or np1[0] or np0[1] != np1[1]:
            fail("(c) --no-patches needs or hashes the copied files: %s %s" % (np0, np1))
        else:
            ok("(c) --no-patches neither needs nor hashes the copied files")
        if rc3 == 0 or "missing src/probe/" not in e3:
            fail("(c) without src/probe the patched build did not stop with a message: rc %d %s" % (rc3, e3))
        else:
            ok("(c) without src/probe the patched build stops: %s" % e3.splitlines()[-1])

    # (d)
    lock = open(os.path.join(repo, "third_party", "deps.lock"), encoding="utf-8").read().split("\n")
    entry = [ln.split() for ln in lock if ln.split()[:1] == ["ntfs-3g"]]
    tarball = os.path.join(os.environ.get("DEPS_CACHE_DIR", os.path.join(repo, "third_party", "cache")),
                           entry[0][2].rsplit("/", 1)[-1]) if entry else ""
    if not tarball or not os.path.isfile(tarball):
        print("NOTE  (d) skipped: pinned tarball not in the cache (%s)" % (tarball or "no deps.lock entry"))
    elif hashlib.sha256(open(tarball, "rb").read()).hexdigest() != entry[0][3]:
        fail("(d) %s does not match deps.lock" % tarball)
    else:
        with tempfile.TemporaryDirectory() as tmp:
            with tarfile.open(tarball) as t:
                t.extractall(tmp, filter="data")
            src = os.path.join(tmp, os.listdir(tmp)[0])
            os.makedirs(os.path.join(src, "libntfs-3g", "ntfsmac"))
            for f in files:
                shutil.copy(os.path.join(repo, f), os.path.join(src, "libntfs-3g", "ntfsmac"))
            pdir = os.path.join(repo, "third_party", "patches", "ntfs-3g")
            series = sorted(p for p in os.listdir(pdir) if re.match(r"^\d{4}-.*\.patch$", p))
            bad = []
            for p in series:
                with open(os.path.join(pdir, p), "rb") as fh:
                    r = subprocess.run(["patch", "-p1", "--batch", "--forward"], cwd=src, stdin=fh,
                                       capture_output=True)
                if r.returncode:
                    bad.append(p)
            unistr = open(os.path.join(src, "libntfs-3g", "unistr.c"), encoding="utf-8", errors="replace").read()
            incs = re.findall(r'^#include "(ntfsmac/[^"]+)"$', unistr, re.M)
            absent = [i for i in incs if not os.path.isfile(os.path.join(src, "libntfs-3g", i))]
            if bad:
                fail("(d) patches that do not apply to %s: %s" % (os.path.basename(tarball), bad))
            elif not any(p.startswith("0017-") for p in series) or len(incs) < 2 or absent:
                fail("(d) after the series unistr.c includes %s (absent: %s)" % (incs, absent))
            else:
                ok("(d) the %d patches apply to %s; unistr.c includes %s" % (len(series), os.path.basename(tarball),
                                                                              ", ".join(incs)))
    print("%d failure(s)" % len(FAIL))
    return 1 if FAIL else 0


if __name__ == "__main__":
    sys.exit(main())
