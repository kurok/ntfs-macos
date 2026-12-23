# SPDX-License-Identifier: GPL-2.0-or-later
"""I-NAME-U22 (T-M3-05, ARCHITECTURE.md U22, R-27): names that differ only in Unicode normalisation.

Host case driving both environments, like C-REF-01. The image makes three hops:

  phase A1 (Linux container, NTFS-3G there; `u22_names.py phase-a1`)
      mkntfs, write groups of names that are canonically equivalent but different byte strings
      (NFC/NFD of café, a three-way Angstrom group, Hangul, kana, combining marks in two orders,
      a directory pair, an NFD-only name), unmount, ntfsfix -n, SHA-256.
  host: image into the guest.
  phase B (macOS guest, `u22_names.py phase-b`)
      1. default mount (NTFS-3G's Darwin nfconv on): raw listing; lookup of every spelling of every group.
      2. mount with `nonfconv`: the same.
      3. default and nonfconv mounts with `debug`: the paths the worker receives for those lookups.
      4. read/write default mount: create names on the Mac in NFC and in NFD form (files and
         directories), then unlink the listed NFD name of the café pair (what does it delete?).
      unmount, SHA-256 of the image.
  host: image back into the container.
  phase A2 (Linux; `u22_names.py phase-a2`)
      read-only mount, raw bytes of every name on disk (and treedump), ntfsfix -n.
  host: judge. The recorded rule (U22) is that the converting layer is NTFS-3G (nfconv); each
      observation is compared with what that rule predicts, and any difference fails the case.

Run (clones the VM, builds NTFS-3G in it, always deletes the VM):
    tests/harness/run-env-b.sh --orchestrate --cases I-NAME-U22
Without NTFSMAC_B_VM the case skips with a note.
"""

import os
import shlex
import sys
import unicodedata

HERE = os.path.dirname(os.path.abspath(__file__))
TESTS = os.path.dirname(os.path.dirname(HERE))
for p in (TESTS, HERE):
    if p not in sys.path:
        sys.path.insert(0, p)

import fsops  # noqa: E402
from harness import case, crossenv, volume as hv  # noqa: E402
from harness.seeded import sha256_file  # noqa: E402

CASE_ID = "I-NAME-U22"
SHIP = ("harness", "integration/functional", "tools")
IMG_MIB = 64

NFC = lambda s: unicodedata.normalize("NFC", s)  # noqa: E731
NFD = lambda s: unicodedata.normalize("NFD", s)  # noqa: E731

# (group id, kind f|d, [variant spellings]); each variant is written as its own entry.
GROUPS = [
    ("g1", "f", ["g1-café", "g1-café"]),
    ("g2", "f", ["g2-Å", "g2-Å", "g2-Å"]),
    ("g3", "f", ["g3-한", "g3-한"]),
    ("g4", "f", ["g4-が", "g4-が"]),
    ("g5", "f", ["g5-q̣̇", "g5-q̣̇"]),
    ("g6", "d", ["g6-é", "g6-é"]),
    ("g7", "f", ["g7-plain.txt"]),
    ("g8", "f", ["g8-ü-nfc-only"]),
    ("g9", "f", [NFD("g9-ü-nfd-only")]),
]
MAC_STRINGS = ["café", "Å", "한", "が", "q̣̇"]


def payload(spelling):
    return ("content:" + spelling.encode("utf-8").hex()).encode()


def _seen(root, spelling, kind):
    """Lookup spelling (str) below root (bytes path): content or 'ERRNO n'."""
    p = os.path.join(root, spelling.encode("utf-8"))
    if kind == "d":
        p = os.path.join(p, b"inner.txt")
    try:
        with open(p, "rb") as f:
            return f.read().decode("latin-1")
    except OSError as e:
        return "ERRNO%d" % e.errno


def _root_listing(root):
    return sorted(n.hex() for n in os.listdir(root) if n != b".fseventsd")


def _lookup_all(root):
    out = {}
    for gid, kind, variants in GROUPS:
        spellings = []
        for v in variants:
            for s in (v, NFC(v), NFD(v)):
                if s not in spellings:
                    spellings.append(s)
        out[gid] = dict((s.encode("utf-8").hex(), _seen(root, s, kind)) for s in spellings)
    return out


# ---------------------------------------------------------------- phases

def phase_a1(work):
    ctx = crossenv.phase_ctx(CASE_ID, "A", work, "u22 phase")
    try:
        vol = ctx.volume(IMG_MIB * 1024 * 1024)
        fsops.mount(ctx, vol)
        root = os.fsencode(vol.mnt)
        for gid, kind, variants in GROUPS:
            for v in variants:
                p = os.path.join(root, v.encode("utf-8"))
                if kind == "d":
                    os.mkdir(p)
                    p = os.path.join(p, b"inner.txt")
                fd = os.open(p, os.O_WRONLY | os.O_CREAT | os.O_EXCL, 0o644)
                os.write(fd, payload(v))
                os.close(fd)
        listing = _root_listing(root)
        fsops.unmount(ctx, vol)
        fsops.fsck(ctx, vol)
        return {"image_sha256": sha256_file(vol.img), "listing_on_linux": listing,
                "ntfs3g_version": hv.detect_ntfs3g(ctx.transport), "os": crossenv.os_string(ctx.transport)}
    finally:
        ctx.close()


def _debug_names(raw_log):
    with open(raw_log, "rb") as f:
        data = f.read()
    out = []
    for line in data.split(b"\n"):
        if line.startswith(b"LOOKUP /") and not line.startswith(b"LOOKUP /._"):
            name = line[len(b"LOOKUP /"):].split(b"/")[0]  # libfuse logs the whole path; first component
            if any(b > 127 for b in name):
                out.append(name.hex())
    return out


def phase_b(work):
    ctx = crossenv.phase_ctx(CASE_ID, "B", work, "u22 phase")
    try:
        vol = crossenv.arrived_volume(ctx)
        doc = {"sha_in": sha256_file(vol.img)}
        # 1 and 2: listing and lookups, default and nonfconv.
        for label, extra in (("default", ""), ("nonfconv", "nonfconv")):
            fsops.mount(ctx, vol, rw=False, extra=extra)
            try:
                root = os.fsencode(vol.mnt)
                doc[label] = {"listing": _root_listing(root), "lookups": _lookup_all(root)}
            finally:
                fsops.unmount(ctx, vol)
        # 3: the worker's debug log, names it was asked to look up.
        for label, extra in (("default", ""), ("nonfconv", "nonfconv")):
            raw = os.path.join(work, "worker-%s.raw" % label)
            fsops.mount_debug(ctx, vol, raw, rw=False, extra=extra)
            try:
                _lookup_all(os.fsencode(vol.mnt))
            finally:
                fsops.unmount(ctx, vol)
            doc[label]["worker_lookups"] = sorted(set(_debug_names(raw)))
        # 4: names created on the Mac, then the hazard probe.
        fsops.mount(ctx, vol)
        try:
            root = os.fsencode(vol.mnt)
            for s in MAC_STRINGS:
                for tag, form in (("nfc", NFC(s)), ("nfd", NFD(s))):
                    name = "mac-%s-%s" % (tag, form)
                    with open(os.path.join(root, name.encode()), "wb") as f:
                        f.write(payload(name))
                    d = "macdir-%s-%s" % (tag, form)
                    os.mkdir(os.path.join(root, d.encode()))
                    with open(os.path.join(root, d.encode(), b"inner.txt"), "wb") as f:
                        f.write(payload(d))
            doc["mac_listing"] = _root_listing(root)
            # Hazard: unlink the name the listing shows for the café pair (NFD bytes).
            shown = [n for n in os.listdir(root) if n.startswith(b"g1-caf")]
            doc["g1_listed"] = [n.hex() for n in sorted(shown)]
            r = {}
            try:
                os.unlink(os.path.join(root, shown[0]))
                r["unlink_listed_name"] = "ok"
            except OSError as e:
                r["unlink_listed_name"] = "ERRNO%d" % e.errno
            r["g1_after_unlink"] = [n.hex() for n in sorted(x for x in os.listdir(root) if x.startswith(b"g1-caf"))]
            r["g1_lookups_after"] = dict(
                (s.encode().hex(), _seen(root, s, "f")) for s in ("g1-café", "g1-café"))
            doc["hazard"] = r
        finally:
            fsops.unmount(ctx, vol)
        fsops.fsck(ctx, vol)
        doc["image_sha256"] = sha256_file(vol.img)
        doc["os"] = crossenv.os_string(ctx.transport)
        doc["macfuse_version"] = hv.detect_macfuse(ctx.transport)
        doc["ntfs3g_version"] = hv.detect_ntfs3g(ctx.transport)
        return doc
    finally:
        ctx.close()


def phase_a2(work):
    ctx = crossenv.phase_ctx(CASE_ID, "A", work, "u22 phase")
    try:
        vol = hv.LinuxNtfs3g(ctx, 0)
        os.makedirs(vol.mnt, exist_ok=True)
        ctx.add_cleanup(vol.cleanup)
        image_sha = sha256_file(vol.img)
        fix = ctx.sh("ntfsfix -n %s" % shlex.quote(vol.img), check=False)
        src = os.path.join(TESTS, "tools", "treedump.c")
        exe = os.path.join(work, "treedump")
        ctx.sh("cc -std=c17 -O2 -o %s %s" % (shlex.quote(exe), shlex.quote(src)))
        fsops.mount(ctx, vol, rw=False)
        try:
            root = os.fsencode(vol.mnt)
            names = []
            for dp, dn, fns in os.walk(root):
                for n in sorted(dn + fns):
                    full = os.path.join(dp, n)
                    rel = os.path.relpath(full, root)
                    names.append({"path_hex": rel.hex(), "dir": os.path.isdir(full)})
            contents = {}
            for dp, dn, fns in os.walk(root):
                for n in fns:
                    with open(os.path.join(dp, n), "rb") as f:
                        contents[os.path.relpath(os.path.join(dp, n), root).hex()] = f.read().decode("latin-1")
            treedump = ctx.sh("%s %s" % (shlex.quote(exe), shlex.quote(vol.mnt))).out.decode("utf-8", "surrogateescape")
        finally:
            fsops.unmount(ctx, vol)
        return {"image_sha256": image_sha, "names": names, "contents": contents, "treedump": treedump,
                "ntfsfix_rc": fix.rc, "ntfs3g_version": hv.detect_ntfs3g(ctx.transport), "os": crossenv.os_string(ctx.transport)}
    finally:
        ctx.close()


# ---------------------------------------------------------------- judge (pure)

def _disk_variants():
    """[(gid, kind, spelling)] for the variants Environment A wrote."""
    return [(gid, kind, v) for gid, kind, variants in GROUPS for v in variants]


def predict_lookup(mode, spelling, gid, kind):
    """Content (str) or 'ENOENT' the recorded rule predicts for a lookup of `spelling`.
    default (nfconv): the name is converted to NFC before it meets the disk; nonfconv: exact bytes."""
    key = NFC(spelling) if mode == "default" else spelling
    for g, k, v in _disk_variants():
        if g == gid and v == key:
            return payload(v).decode("latin-1")
    return "ENOENT"


def judge(a1, b, a2):
    """Return (problems, findings): findings are plain facts for the log, problems are deviations."""
    bad, facts = [], []
    if b["sha_in"] != a1["image_sha256"]:
        bad.append("image changed on the way to the guest")
    if b["image_sha256"] != a2["image_sha256"]:
        bad.append("image changed on the way back to Linux")
    if a2["ntfsfix_rc"] != 0:
        bad.append("ntfsfix -n on the final image exited %d" % a2["ntfsfix_rc"])
    on_disk = [v for _g, _k, v in _disk_variants()]
    # Listings.
    want_default = sorted(NFD(v).encode().hex() for v in on_disk)
    want_raw = sorted(v.encode().hex() for v in on_disk)
    if sorted(a1["listing_on_linux"]) != want_raw:
        bad.append("Linux does not list the names as written")
    if sorted(b["default"]["listing"]) != want_default:
        bad.append("default mount listing is not the NFD form of the names on disk")
    if sorted(b["nonfconv"]["listing"]) != want_raw:
        bad.append("nonfconv listing is not the bytes on disk")
    # Lookups.
    for mode in ("default", "nonfconv"):
        for gid, kind, variants in GROUPS:
            for hx, seen in b[mode]["lookups"][gid].items():
                s = bytes.fromhex(hx).decode("utf-8")
                got = "ENOENT" if seen == "ERRNO2" else seen
                want = predict_lookup(mode, s, gid, kind)
                if got != want:
                    bad.append("%s mount, group %s, lookup %r: got %s, rule predicts %s" % (mode, gid, s, seen, want))
    # Which pairs are unreachable under the default mount (facts for the note).
    for gid, kind, variants in GROUPS:
        for v in variants:
            if NFC(v) != v:
                facts.append("%s: %r is not NFC, listed but unreachable by name under the default mount" % (gid, v))
    # Worker log: the worker receives the spellings the program used, in both modes.
    spellings = set(hx for g in GROUPS for hx in b["default"]["lookups"][g[0]]
                    if any(c > 127 for c in bytes.fromhex(hx)))  # the worker log is filtered to non-ASCII names
    for mode in ("default", "nonfconv"):
        got = set(b[mode]["worker_lookups"])
        if got != spellings:
            bad.append("%s worker received other names than the program used: missing %s, extra %s" % (
                mode, sorted(spellings - got)[:3], sorted(got - spellings)[:3]))
    # Names made on the Mac: NFC on disk, whatever form was typed; content intact.
    disk = dict((bytes.fromhex(n["path_hex"]), n["dir"]) for n in a2["names"])
    nfc_count = 0
    for s in MAC_STRINGS:
        for prefix in ("mac-", "macdir-"):
            for tag, form in (("nfc", NFC(s)), ("nfd", NFD(s))):
                typed = "%s%s-%s" % (prefix, tag, form)
                if NFC(typed).encode() not in disk:
                    bad.append("Mac-created %r (typed in %s form) is not on disk as NFC" % (typed, tag.upper()))
                else:
                    nfc_count += 1
                if typed != NFC(typed) and typed.encode() in disk:
                    bad.append("Mac-created %r (typed in NFD form) is on disk in NFD" % typed)
                key = NFC(typed).encode() + (b"/inner.txt" if prefix == "macdir-" else b"")
                if a2["contents"].get(key.hex()) != payload(typed).decode("latin-1"):
                    bad.append("Mac-created %r: content differs on Linux" % typed)
    facts.append("%d of %d Mac-created names are NFC on disk" % (nfc_count, len(MAC_STRINGS) * 4))
    # Hazard probe: unlink of the listed (NFD) name of the café pair.
    h = b["hazard"]
    nfc_hex = "g1-café".encode().hex()
    nfd_hex = "g1-café".encode().hex()
    facts.append("unlink of the listed g1 name: %s; g1 entries on Linux afterwards: %s" % (
        h["unlink_listed_name"], sorted(bytes.fromhex(n["path_hex"]).decode() for n in a2["names"]
                                        if bytes.fromhex(n["path_hex"]).startswith(b"g1-caf"))))
    g1_disk = [bytes.fromhex(n["path_hex"]) for n in a2["names"] if bytes.fromhex(n["path_hex"]).startswith(b"g1-caf")]
    if h["unlink_listed_name"] != "ok" or g1_disk != [bytes.fromhex(nfd_hex)]:
        bad.append("unlink of the listed name did not remove the NFC-named file and keep the NFD-named one: %s, disk %s" % (
            h["unlink_listed_name"], [g.hex() for g in g1_disk]))
    if nfc_hex in [g.hex() for g in g1_disk]:
        bad.append("NFC-named g1 file still on disk")
    return bad, facts


# ---------------------------------------------------------------- the case

CASE = crossenv.ThreePhases(CASE_ID, "integration/functional/u22_names.py", SHIP, "u22", phase_a1, phase_b, phase_a2, judge,
                            "the rule 'NTFS-3G nfconv converts'",
                            "every observation matches the rule (default mount: lookups are converted to NFC, listings to NFD; "
                            "nonfconv: exact bytes; the worker receives the program's spelling in both)",
                            texts={"treedump": "treedump-linux-final.txt"})


@case(CASE_ID, envs=("host",), title="U22: names that differ only in normalisation, written on Linux, read on macOS by both forms")
def i_name_u22(ctx):
    CASE.run(ctx)


if __name__ == "__main__":
    sys.exit(CASE.main(sys.argv[1:]))
