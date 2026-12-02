# SPDX-License-Identifier: GPL-2.0-or-later
"""I-NAME-01..06 and I-NAME-08..10: file names on an NTFS volume (T-M3-05, IMPLEMENTATION_PLAN 3.4, U22, R-27).

I-NAME-01  NFC and NFD forms of one name on the same volume (B: one file; A: two files)
I-NAME-02  emoji, CJK, RTL, Cyrillic, Greek, combining marks, odd punctuation, in files and directories
I-NAME-03  255 UTF-16 units: ASCII and multi-byte, creation, listing, lookup, rename, 256 refused
I-NAME-04  windows_names: Windows-invalid names refused with EINVAL, valid look-alikes accepted
I-NAME-05  control for 04: without windows_names the same names are created and survive a remount
I-NAME-06  case-only pairs: distinct files, exact lookup, case-only rename
I-NAME-08  which layer converts: default mount against a `nonfconv` worker, and the worker's debug log
I-NAME-09  a name with a code point newer than the probe's tables (U+1FAE9, Unicode 16.0): stored, and the
           probe's verdict on the image (T-M7-24, issue #33)
I-NAME-10  a supplementary code point followed by a combining mark (U+10044 U+0323), which
           CFStringNormalize would compose into U+1E0C, beside a file named U+1E0C: each name reaches its own
           file, unlink removes the right one, the probe calls the volume clean, and a name created as
           U+10041 U+0300 is stored as given (T-M7-58, issue #72, patch 0017)

Environment B lists non-ASCII names in NFD while the bytes on disk are NFC (C-REF-01); name sets
are therefore compared in NFC (fsops.remount_check nfc=True) and the cases that are about the form
look at the raw bytes. The A-written pair case is I-NAME-U22 (u22_names.py).
"""

import errno
import hashlib
import json
import os
import subprocess
import sys
import unicodedata

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import fsops  # noqa: E402
from fsops import blob, expect_errno, model_files, put, remount_check, slurp  # noqa: E402
from harness import Fail, case  # noqa: E402

NFC = "café"
NFD = unicodedata.normalize("NFD", NFC)


def _start(ctx, mib=128, extra=""):
    vol = fsops.open_volume(ctx, mib)
    fsops.mount(ctx, vol, extra=extra)
    return vol, vol.mnt


def _bytes_list(path):
    return sorted(n for n in os.listdir(os.fsencode(path)) if n != b".fseventsd")


def _form(raw):
    """'NFC', 'NFD' or 'both' (no change by either) for a listed name (bytes)."""
    s = raw.decode("utf-8", "surrogateescape")
    c, d = unicodedata.normalize("NFC", s), unicodedata.normalize("NFD", s)
    if c == d:
        return "same"
    return "NFC" if s == c else "NFD" if s == d else "mixed"


# ---------------------------------------------------------------- I-NAME-01

def _observe(ctx, label, fn, *args):
    """Log what fn(*args) returns or raises; never fails. For behaviour that is recorded, not required."""
    try:
        r = fn(*args)
        ctx.log("observed: %s -> %r" % (label, r))
        return r
    except OSError as e:
        ctx.log("observed: %s -> errno %d" % (label, e.errno))
        return e.errno


@case("I-NAME-01", envs=("A", "B"), title="NFC and NFD form of one name: B has one file, A two (reference)")
def i_name_01(ctx):
    vol, m = _start(ctx)
    j = lambda n: os.path.join(m, n)  # noqa: E731
    put(j(NFC), b"written as NFC")
    listed = _bytes_list(m)
    ctx.log("after creating the NFC name, the listing holds %s" % [(n.hex(), _form(n)) for n in listed])
    if ctx.env == "B":
        if len(listed) != 1 or unicodedata.normalize("NFC", listed[0].decode()) != NFC:
            raise Fail("expected one entry for the NFC name, got %r" % (listed,))
        # First lookup by the other form finds the same file (stat, read, exclusive create).
        if slurp(j(NFD)) != b"written as NFC" or os.stat(j(NFD)).st_ino != os.stat(j(NFC)).st_ino:
            raise Fail("lookup by the NFD form does not reach the file created with the NFC form")
        expect_errno(ctx, ("EEXIST",), open, j(NFD), "xb", desc="O_EXCL create by the NFD form")
        # Write by the other form; the NFD path sees it at once. What the NFC path shows is recorded:
        # macOS keeps one vnode per spelling, so it may serve stale data until the next mount (U22).
        put(j(NFD), b"rewritten via NFD")
        if slurp(j(NFD)) != b"rewritten via NFD":
            raise Fail("a write by the NFD form is not read back by the NFD form")
        stale = _observe(ctx, "read by NFC after a write by NFD (stale if it is the old text)", slurp, j(NFC))
        _observe(ctx, "stat size by NFC / by NFD", lambda: (os.stat(j(NFC)).st_size, os.stat(j(NFD)).st_size))
        if len(_bytes_list(m)) != 1:
            raise Fail("a write by the NFD form created a second entry: %r" % (_bytes_list(m),))
        # Directory: the second mkdir fails; a file made below the NFD path is on disk below the one directory.
        os.mkdir(j("d-" + NFC))
        expect_errno(ctx, ("EEXIST",), os.mkdir, j("d-" + NFD), desc="mkdir by the other form")
        put(j("d-" + NFD + "/inside"), b"in")
        _observe(ctx, "read d-NFC/inside after creating it below d-NFD", slurp, j("d-" + NFC + "/inside"))
        # Rename by one form; the old name by the other form is recorded too.
        os.rename(j(NFD), j("renamed-" + NFD))
        if slurp(j("renamed-" + NFC)) != b"rewritten via NFD":
            raise Fail("rename to an NFD name is not found by its NFC form")
        _observe(ctx, "stat of the old NFC name after a rename of the NFD name", os.stat, j(NFC))
        model = {"renamed-" + NFC: b"rewritten via NFD", "d-" + NFC + "/inside": b"in"}
        remount_check(ctx, vol, model_files(model), ["d-" + NFC], "I-NAME-01", nfc=True)
        # After the remount both forms reach the file, with the last data written.
        fsops.mount(ctx, vol, rw=False)
        try:
            for form in (NFC, NFD):
                if slurp(j("renamed-" + form)) != b"rewritten via NFD" or slurp(j("d-" + form + "/inside")) != b"in":
                    raise Fail("lookup by the %s form after the remount failed" % ("NFC" if form == NFC else "NFD"))
            expect_errno(ctx, ("ENOENT",), os.stat, j(NFC), desc="old name after the remount")
        finally:
            fsops.unmount(ctx, vol)
        ctx.log("stale read by NFC in the same session: %s" % (stale == b"written as NFC"))
    else:
        # Reference: Linux NTFS-3G stores the bytes it is given, the two forms are two names.
        put(j(NFD), b"written as NFD")
        listed = _bytes_list(m)
        if len(listed) != 2 or slurp(j(NFC)) != b"written as NFC" or slurp(j(NFD)) != b"written as NFD":
            raise Fail("on Linux the two forms must be two files, got %r" % (listed,))
        remount_check(ctx, vol, model_files({NFC: b"written as NFC", NFD: b"written as NFD"}), [], "I-NAME-01 (A)")


# ---------------------------------------------------------------- I-NAME-02

UNICODE_NAMES = [
    # emoji: single, ZWJ sequence, skin tone, flag, variation selector, keycap
    "\U0001F642.txt", "\U0001F468‍\U0001F469‍\U0001F467‍\U0001F466", "\U0001F44D\U0001F3FD",
    "\U0001F1FA\U0001F1E6", "heart-♥️", "1️⃣",
    # CJK and Hangul (Hangul composes: NFC syllables, NFD jamo)
    "日本語.txt", "中文测试", "한국어.txt",
    "ひらがな", "がぎぐ",
    # RTL: Hebrew, Arabic, mixed direction, with a right-to-left mark
    "שלום.txt", "مرحبا.txt", "report-שלום-2026.txt",
    "abc‏אבג", "السلام عليكم",
    # other scripts and accents
    "Привіт.txt", "αβγδ", "Ångström.txt", "naïve café",
    "äöüß", "Łódź", "أ",
    # combining marks in canonical order, and out of order (NFC reorders them)
    "q̣̇", "ạ̈", "ố",
    # spaces and punctuation that are legal everywhere
    " leading-space", "inner  double  space", ".hidden", "..two", "a b", "a　b", "it's", "#%&{}$!@=+,;()[]~^`.dat",
    "quote'and`tick",
]


@case("I-NAME-02", envs=("A", "B"), title="emoji, CJK, RTL and accented names as files and directories survive a remount")
def i_name_02(ctx):
    vol, m = _start(ctx)
    model, dirs = {}, set()
    nfc = lambda s: unicodedata.normalize("NFC", s)  # noqa: E731
    seen = set()
    for i, name in enumerate(UNICODE_NAMES):
        if nfc(name) in seen:
            raise Fail("test list holds two names with the same NFC form: %r" % name)
        seen.add(nfc(name))
        data = blob("name02:%d" % i, 100 + i * 37)
        put(os.path.join(m, name), data)
        if slurp(os.path.join(m, name)) != data:
            raise Fail("name %r (U+%s...) reads back other data" % (name, "%04X" % ord(name[0])))
        model[name] = data
        d = "dir-" + name
        os.mkdir(os.path.join(m, d))
        put(os.path.join(m, d, "child-" + name), data[:50])
        dirs.add(d)
        model[d + "/child-" + name] = data[:50]
    ctx.log("created %d names as files and as directories" % len(UNICODE_NAMES))
    listed = set(nfc(n.decode("utf-8", "surrogateescape")) for n in _bytes_list(m))
    missing = sorted(nfc(n) for n in model if "/" not in n and nfc(n) not in listed)
    if missing:
        raise Fail("%d names are not in the listing, first: %r" % (len(missing), missing[0]))
    forms = {}
    for n in _bytes_list(m):
        forms[_form(n)] = forms.get(_form(n), 0) + 1
    ctx.log("forms in the live listing: %s" % forms)
    remount_check(ctx, vol, model_files(model), dirs, "I-NAME-02", nfc=True)
    # Every name still opens by the form it was created with.
    fsops.mount(ctx, vol, rw=False)
    try:
        for name, data in model.items():
            if slurp(os.path.join(m, name)) != data:
                raise Fail("name %r does not open after the remount" % name)
    finally:
        fsops.unmount(ctx, vol)


# ---------------------------------------------------------------- I-NAME-03

@case("I-NAME-03", envs=("B",), title="255 UTF-16 units; 256 refused; names over 255 UTF-8 bytes are listed truncated and cannot be opened by that name")
def i_name_03(ctx):
    vol, m = _start(ctx)
    j = lambda n: os.path.join(m, n)  # noqa: E731
    emoji = "\U0001F642"
    cjk = "\u65E5"
    model, dirs = {}, set()
    # Phase 1: names of at most 255 UTF-8 bytes (and 255 UTF-16 units) behave like any other name.
    for label, name in (("ascii-255", "a" * 255), ("cjk-85 (255 bytes)", cjk * 85), ("emoji-63 (252 bytes)", emoji * 63)):
        data = blob("name03:" + label, 5000)
        put(j(name), data)
        if slurp(j(name)) != data:
            raise Fail("%s: created but not readable" % label)
        model[name] = data
    d = "d" * 255
    os.mkdir(j(d))
    dirs.add(d)
    put(j(d + "/" + "f" * 255), b"deep")
    model[d + "/" + "f" * 255] = b"deep"
    expect_errno(ctx, ("ENAMETOOLONG",), open, j("a" * 256), "xb", desc="256 ASCII units")
    expect_errno(ctx, ("ENAMETOOLONG",), open, j(emoji * 128), "xb", desc="128 emoji (256 units)")
    expect_errno(ctx, ("ENAMETOOLONG",), os.mkdir, j("d" * 256), desc="mkdir 256 units")
    expect_errno(ctx, ("ENAMETOOLONG",), os.rename, j("a" * 255), j("r" * 256), desc="rename to 256 units")
    os.rename(j("a" * 255), j("r" * 255))
    model["r" * 255] = model.pop("a" * 255)
    remount_check(ctx, vol, model_files(model), dirs, "I-NAME-03 (names up to 255 bytes)", nfc=True)

    # Phase 2: 255 UTF-16 units but more than 255 UTF-8 bytes. NTFS-3G stores them (the limit is in
    # units) and opens them by exact name, but its directory listing cuts the name to 255 bytes on Darwin
    # (src/ntfs-3g.c, "Returning file names larger than MAXNAMLEN"). Nothing listed can be opened.
    long_names = {
        "cjk-86 (258 B)": cjk * 86, "cjk-255 (765 B)": cjk * 255,
        "emoji-127 (508 B)": emoji * 127, "emoji-127+b (509 B)": emoji * 127 + "b",
    }
    fsops.mount(ctx, vol)
    os.mkdir(j("long"))
    data = {}
    for label, name in long_names.items():
        data[name] = blob("name03:" + label, 3000)
        put(j("long/" + name), data[name])
        if slurp(j("long/" + name)) != data[name]:
            raise Fail("%s: created but not readable by its name" % label)
    want = sorted(n.encode()[:255] for n in long_names.values())

    def check_listing(when):
        got = _bytes_list(j("long"))
        ctx.log("%s: listing of the directory holds %d entries, lengths %s; expected the names cut to 255 bytes" % (
            when, len(got), sorted(len(g) for g in got)))
        if got != want:
            raise Fail("%s: listing differs from the names cut to 255 bytes: %s" % (when, [g.hex()[:24] for g in got]))
        for g in got:
            try:
                os.stat(os.path.join(os.fsencode(j("long")), g))
            except OSError as e:
                # ENOENT for a cut name that is valid UTF-8, EILSEQ where the cut falls inside a character.
                if e.errno not in (errno.ENOENT, errno.EILSEQ):
                    raise Fail("%s: stat of a listed name: errno %d" % (when, e.errno))
            else:
                raise Fail("%s: a listed (cut) name can be opened; the behaviour changed, update R-27" % when)
        for name, content in data.items():
            if slurp(j("long/" + name)) != content:
                raise Fail("%s: a long name does not open by its exact name" % when)

    check_listing("live")
    fsops.unmount(ctx, vol)
    fsops.mount(ctx, vol, rw=False)
    try:
        check_listing("after remount")
    finally:
        fsops.unmount(ctx, vol)
    fsops.mount(ctx, vol)
    listed = [os.path.join(os.fsencode(j("long")), g) for g in _bytes_list(j("long"))]
    expect_errno(ctx, ("ENOENT", "EILSEQ"), os.unlink, listed[0], desc="unlink of a listed (cut) name")
    expect_errno(ctx, ("ENOTEMPTY", "EEXIST"), os.rmdir, j("long"), desc="rmdir of a directory whose listed names cannot be removed")
    for name in data:
        os.unlink(j("long/" + name))
    os.rmdir(j("long"))
    ctx.log("deleted the long names by exact name, then the directory")
    remount_check(ctx, vol, model_files(model), dirs, "I-NAME-03 (after the long names)", nfc=True)


# ---------------------------------------------------------------- I-NAME-04 / 05

WIN_BAD_FILES = [
    "a:b", "CON", "aux.txt", "trail.", "sp ", 'a"b', "lt<x", "gt>x", "a*b", "pipe|x", "q?x", "back\\slash",
    "NUL", "com1", "LPT9.txt", "con.txt", "Prn", "nul.tar.gz", "ctl\x01x", "two..", "x. ",
]
WIN_BAD_DIRS = ["dir.", "dir ", "d:ir", "AUX", "com5"]
WIN_OK_FILES = [" lead", "ok.txt", "console", "com10", "CON1", "nul_", "a.b", "..x", "lpt", "x.y.z", "dot.in.middle"]


@case("I-NAME-04", envs=("A", "B"), title="windows_names: ten-plus Windows-invalid names refused with EINVAL, valid ones kept")
def i_name_04(ctx):
    vol, m = _start(ctx, extra="windows_names")
    j = lambda n: os.path.join(m, n)  # noqa: E731
    for n in WIN_BAD_FILES:
        expect_errno(ctx, ("EINVAL",), open, j(n), "xb", desc="create %r" % n)
    for n in WIN_BAD_DIRS:
        expect_errno(ctx, ("EINVAL",), os.mkdir, j(n), desc="mkdir %r" % n)
    model = {}
    for n in WIN_OK_FILES:
        model[n] = blob("name04:" + n, 321)
        put(j(n), model[n])
    # Rename onto a forbidden name is refused too, and the source stays.
    for n in ("x:y", "CON", "end."):
        expect_errno(ctx, ("EINVAL",), os.rename, j("ok.txt"), j(n), desc="rename to %r" % n)
    left = set(os.fsdecode(n) for n in _bytes_list(m))
    if left != set(model):
        raise Fail("names on the volume differ from the accepted ones: extra %s, missing %s" % (
            sorted(left - set(model)), sorted(set(model) - left)))
    remount_check(ctx, vol, model_files(model), [], "I-NAME-04", extra="windows_names")


@case("I-NAME-05", envs=("A", "B"), title="control: without windows_names the same names are created and survive a remount")
def i_name_05(ctx):
    vol, m = _start(ctx)
    j = lambda n: os.path.join(m, n)  # noqa: E731
    model, dirs = {}, set()
    for n in WIN_BAD_FILES:
        if "\x01" in n:
            continue  # control characters are a different question (Linux and macOS both accept them; Finder shows them oddly)
        model[n] = blob("name05:" + n, 200)
        put(j(n), model[n])
    for n in WIN_BAD_DIRS:
        os.mkdir(j(n))
        dirs.add(n)
    remount_check(ctx, vol, model_files(model), dirs, "I-NAME-05")


# ---------------------------------------------------------------- I-NAME-06

@case("I-NAME-06", envs=("A", "B"), title="case-only pairs are distinct files and directories; case-only rename works")
def i_name_06(ctx):
    vol, m = _start(ctx)
    j = lambda n: os.path.join(m, n)  # noqa: E731
    model, dirs = {}, set()
    for n in ("Foo.txt", "foo.txt", "FOO.TXT"):
        model[n] = blob("name06:" + n, 1000 + len(n))
        put(j(n), model[n])
    for n in ("Foo.txt", "foo.txt", "FOO.TXT"):
        if slurp(j(n)) != model[n]:
            raise Fail("%s reads back the content of another case variant" % n)
    expect_errno(ctx, ("ENOENT",), os.stat, j("fOo.txt"), desc="a fourth case variant")
    expect_errno(ctx, ("EEXIST",), open, j("foo.txt"), "xb", desc="O_EXCL on the exact name")
    # A directory pair, with files inside that must not mix.
    for n in ("Dir", "dir"):
        os.mkdir(j(n))
        dirs.add(n)
        model[n + "/inner"] = blob("name06:inner:" + n, 77)
        put(j(n + "/inner"), model[n + "/inner"])
    # Case-only rename: the old spelling is gone, the new one is there.
    put(j("Case.txt"), b"case")
    os.rename(j("Case.txt"), j("case.txt"))
    expect_errno(ctx, ("ENOENT",), os.stat, j("Case.txt"), desc="old spelling after case-only rename")
    model["case.txt"] = b"case"
    listed = set(os.fsdecode(n) for n in _bytes_list(m))
    if "case.txt" not in listed or "Case.txt" in listed:
        raise Fail("listing after a case-only rename: %s" % sorted(listed))
    # Renaming one variant onto a different variant replaces only that one.
    put(j("Mix.txt"), b"mix-upper")
    put(j("mix.txt"), b"mix-lower")
    os.rename(j("Mix.txt"), j("mix.txt"))
    model["mix.txt"] = b"mix-upper"
    remount_check(ctx, vol, model_files(model), dirs, "I-NAME-06")


# ---------------------------------------------------------------- I-NAME-08

def _fresh(ctx, vol):
    vol.create()


def _read_or_errno(path):
    try:
        return slurp(path).decode("latin-1")
    except OSError as e:
        return "ERRNO%d" % e.errno


def _names_in(label, raws):
    return [{"NFC": "NFC", "NFD": "NFD"}.get(_form(r), _form(r)) for r in raws]


def _worker_names(log_bytes):
    """Paths the worker was asked about: bytes after 'LOOKUP /' and 'getattr /' lines that start with caf."""
    out = []
    for line in log_bytes.split(b"\n"):
        for tag in (b"LOOKUP /", b"getattr /"):
            if line.startswith(tag) and line[len(tag):].startswith(b"caf"):
                out.append((tag.decode().strip(), line[len(tag):]))
    return out


@case("I-NAME-08", envs=("B",), title="U22: default mount against a nonfconv worker, and the worker's debug log")
def i_name_08(ctx):
    vol = fsops.open_volume(ctx, 64)
    nfc_hex, nfd_hex = NFC.encode().hex(), NFD.encode().hex()
    table = []

    def disk_names():
        fsops.mount(ctx, vol, rw=False, extra="nonfconv")
        try:
            return _bytes_list(vol.mnt)
        finally:
            fsops.unmount(ctx, vol)

    def look(label, extra):
        fsops.mount(ctx, vol, rw=False, extra=extra)
        try:
            listed = _bytes_list(vol.mnt)
            r = {"listing": _names_in(label, listed),
                 "read_nfc": _read_or_errno(os.path.join(vol.mnt, NFC)),
                 "read_nfd": _read_or_errno(os.path.join(vol.mnt, NFD))}
        finally:
            fsops.unmount(ctx, vol)
        ctx.log("%s: %s" % (label, r))
        return r

    rows = {}
    for create_extra in ("", "nonfconv"):
        for forms in (("nfc",), ("nfd",), ("nfc", "nfd")):
            key = "%s|%s" % (create_extra or "default", "+".join(forms))
            _fresh(ctx, vol)
            fsops.mount(ctx, vol, extra=create_extra)
            for f in forms:
                put(os.path.join(vol.mnt, NFC if f == "nfc" else NFD), f.encode())
            fsops.unmount(ctx, vol)
            on_disk = [{nfc_hex: "NFC", nfd_hex: "NFD"}.get(n.hex(), n.hex()) for n in disk_names()]
            rows[key] = {"on_disk": on_disk, "default": look(key + " read by default mount", ""),
                         "nonfconv": look(key + " read by nonfconv mount", "nonfconv")}
            ctx.log("%s: on disk %s" % (key, on_disk))
    with open(ctx.evidence_file("matrix.txt"), "w", encoding="utf-8") as f:
        for k in sorted(rows):
            f.write("%s\n  on disk (bytes seen by nonfconv): %s\n  default mount: %s\n  nonfconv mount: %s\n" % (
                k, rows[k]["on_disk"], rows[k]["default"], rows[k]["nonfconv"]))

    bad = []

    def want(cond, msg):
        if not cond:
            bad.append(msg)

    # Names written through the default mount reach the disk as NFC, whichever form the program used.
    for key in ("default|nfc", "default|nfd", "default|nfc+nfd"):
        want(rows[key]["on_disk"] == ["NFC"], "%s: on disk %s, expected one NFC name" % (key, rows[key]["on_disk"]))
        want(rows[key]["default"]["listing"] == ["NFD"], "%s: default listing %s, expected NFD" % (key, rows[key]["default"]["listing"]))
        want(rows[key]["default"]["read_nfc"] == rows[key]["default"]["read_nfd"] and not rows[key]["default"]["read_nfc"].startswith("ERRNO"),
             "%s: the two forms do not reach the same file" % key)
        want(rows[key]["nonfconv"]["listing"] == ["NFC"], "%s: nonfconv listing %s" % (key, rows[key]["nonfconv"]["listing"]))
        want(rows[key]["nonfconv"]["read_nfc"] == rows[key]["default"]["read_nfc"] and rows[key]["nonfconv"]["read_nfd"].startswith("ERRNO"),
             "%s: nonfconv lookups: %s" % (key, rows[key]["nonfconv"]))
    # With nonfconv the bytes are stored as given and looked up exactly.
    want(rows["nonfconv|nfc"]["on_disk"] == ["NFC"], "nonfconv|nfc on disk %s" % rows["nonfconv|nfc"]["on_disk"])
    want(rows["nonfconv|nfd"]["on_disk"] == ["NFD"], "nonfconv|nfd on disk %s" % rows["nonfconv|nfd"]["on_disk"])
    want(sorted(rows["nonfconv|nfc+nfd"]["on_disk"]) == ["NFC", "NFD"], "nonfconv|nfc+nfd on disk %s" % rows["nonfconv|nfc+nfd"]["on_disk"])
    pair = rows["nonfconv|nfc+nfd"]["nonfconv"]
    want((pair["read_nfc"], pair["read_nfd"]) == ("nfc", "nfd"), "nonfconv pair lookups: %s" % pair)
    # The same NFD-on-disk name under the default mount: listed, but not reachable by either form.
    for key in ("nonfconv|nfd",):
        d = rows[key]["default"]
        want(d["listing"] == ["NFD"] and d["read_nfc"].startswith("ERRNO") and d["read_nfd"].startswith("ERRNO"),
             "%s under the default mount: %s" % (key, d))
    # The pair under the default mount: two identical-looking entries, both forms reach the NFC file only.
    d = rows["nonfconv|nfc+nfd"]["default"]
    want(d["listing"] == ["NFD", "NFD"] and d["read_nfc"] == "nfc" and d["read_nfd"] == "nfc",
         "pair under the default mount: %s" % d)

    # Worker debug log: the names it receives, with the default and with the nonfconv worker.
    _fresh(ctx, vol)
    fsops.mount(ctx, vol, extra="nonfconv")
    put(os.path.join(vol.mnt, NFC), b"nfc")
    put(os.path.join(vol.mnt, NFD), b"nfd")
    fsops.unmount(ctx, vol)
    received = {}
    for label, extra in (("default", ""), ("nonfconv", "nonfconv")):
        logp = ctx.evidence_file("worker-%s.log" % label)
        raw_log = ctx.work + "/worker-%s.raw" % label
        fsops.mount_debug(ctx, vol, raw_log, rw=False, extra=extra)
        try:
            for form, name in (("NFC", NFC), ("NFD", NFD)):
                _read_or_errno(os.path.join(vol.mnt, name))
                _bytes_list(vol.mnt)
        finally:
            fsops.unmount(ctx, vol)
        with open(raw_log, "rb") as f:
            data = f.read()
        names = _worker_names(data)
        received[label] = [(t, n.hex()) for t, n in names]
        with open(logp, "w", encoding="utf-8") as f:
            f.write("# worker debug log lines about names starting with 'caf' (bytes shown as hex; "
                    "NFC=%s, NFD=%s)\n" % (nfc_hex, nfd_hex))
            for t, n in names:
                f.write("%s /%s\n" % (t, n.hex()))
    ctx.log("worker received: %s" % received)
    for label in ("default", "nonfconv"):
        seq = [n for t, n in received[label] if t.startswith("LOOKUP")]
        want(nfc_hex in seq, "%s worker never saw the NFC bytes in a LOOKUP: %s" % (label, seq))
        want(nfd_hex in seq, "%s worker never saw the NFD bytes in a LOOKUP: %s" % (label, seq))
    if bad:
        for b in bad:
            ctx.log("UNEXPECTED " + b)
        raise Fail("%d observations differ from the recorded behaviour, first: %s" % (len(bad), bad[0]))


# ---------------------------------------------------------------- I-NAME-09

NEW_CP = "\U0001FAE9"  # FACE WITH BAGS UNDER EYES, Unicode 16.0; no decomposition, combining class 0
I09_FILE = "notes " + NEW_CP + ".txt"
I09_DIR = "dir " + NEW_CP
I09_CHILD = I09_DIR + "/inside.txt"
INSTALLED_PROBE = "/usr/local/libexec/ntfs-macos/ntfsmac-probe"


def _probe_tool():
    """$NTFSMAC_PROBE, else the guest build of run-env-b.sh (~/ntfsmac/deps/bin) or PATH, else the installed probe."""
    p = os.environ.get("NTFSMAC_PROBE")
    if p:
        return p
    p = fsops.hv.guest_tool("ntfsmac-probe")
    if p:
        return p
    return INSTALLED_PROBE if os.access(INSTALLED_PROBE, os.X_OK) else None


def _file_sha(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1 << 20), b""):
            h.update(chunk)
    return h.hexdigest()


def _hex_names(raws):
    return ["%s (%r)" % (r.hex(), r.decode("utf-8", "surrogateescape")) for r in raws]


@case("I-NAME-09", envs=("B",), title="a name with U+1FAE9 (Unicode 16.0) is stored by the product mount and the probe calls the volume clean")
def i_name_09(ctx):
    tool = _probe_tool()
    if not tool:
        raise Fail("no ntfsmac-probe: set NTFSMAC_PROBE, or run through tests/harness/run-env-b.sh (it builds the probe "
                   "into ~/ntfsmac/deps/bin), or install the product (%s)" % INSTALLED_PROBE)
    ver = subprocess.run([tool, "--version"], stdout=subprocess.PIPE, stderr=subprocess.STDOUT)
    ctx.log("probe %s --version: %s" % (tool, ver.stdout.decode("utf-8", "replace").strip()))
    vol = fsops.open_volume(ctx, 64)
    m = vol.mnt
    data = blob("name09:file", 4321)
    child = blob("name09:child", 777)
    # A read/write product mount (norecover and the other options of fsops.mount in Environment B).
    fsops.mount(ctx, vol)
    put(os.path.join(m, I09_FILE), data)
    os.mkdir(os.path.join(m, I09_DIR))
    put(os.path.join(m, I09_CHILD), child)
    live = _bytes_list(m)
    ctx.log("listing through the product mount: %s" % _hex_names(live))
    fsops.unmount(ctx, vol)

    # The probe on the unmounted image, as the daemon runs it at the next attach (a read-only descriptor).
    before = _file_sha(vol.img)
    fd = os.open(vol.img, os.O_RDONLY)
    try:
        r = subprocess.run([tool, "--fd", str(fd)], pass_fds=(fd,), stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           timeout=60)
    finally:
        os.close(fd)
    after = _file_sha(vol.img)
    with open(ctx.evidence_file("probe-verdict.json"), "wb") as f:
        f.write(r.stdout)
    ctx.log("probe exit %d, stderr %r" % (r.returncode, r.stderr.decode("utf-8", "replace")[-500:]))
    ctx.log("probe verdict: %s" % r.stdout.decode("utf-8", "replace").strip())
    try:
        v = json.loads(r.stdout.decode("utf-8"))
    except ValueError as e:
        raise Fail("probe exit %d, no JSON verdict (%s): %r" % (r.returncode, e, r.stdout[:300]))
    paths = v.get("nonnfc_paths", [])
    ctx.log("probe nonnfc_paths: %s" % ["%s (%r)" % (p.encode("utf-8", "surrogatepass").hex(), p) for p in paths])

    # The bytes on disk: a read-only nonfconv mount lists them unconverted (I-NAME-08).
    fsops.mount(ctx, vol, rw=False, extra="nonfconv")
    try:
        on_disk = _bytes_list(vol.mnt)
        on_disk_dir = sorted(os.listdir(os.fsencode(os.path.join(vol.mnt, I09_DIR))))
    finally:
        fsops.unmount(ctx, vol)
    ctx.log("bytes on disk (nonfconv listing): %s; in the directory: %s" % (_hex_names(on_disk), _hex_names(on_disk_dir)))
    with open(ctx.evidence_file("names.txt"), "w", encoding="utf-8") as f:
        f.write("# I-NAME-09: names with U+1FAE9 as created, as stored, and as the probe found them (UTF-8 hex)\n")
        f.write("created:          %s, %s\n" % (I09_FILE.encode().hex(), I09_DIR.encode().hex()))
        f.write("product listing:  %s\n" % ", ".join(n.hex() for n in live))
        f.write("on disk:          %s\n" % ", ".join(n.hex() for n in on_disk))
        f.write("probe version:    %s\n" % ver.stdout.decode("utf-8", "replace").strip())
        f.write("probe state:      %s, reason_codes %s, nonnfc_count %s\n" % (
            v.get("state"), v.get("reason_codes"), v.get("nonnfc_count")))
        f.write("probe paths:      %s\n" % ", ".join(p.encode("utf-8", "surrogatepass").hex() for p in paths))
    stored = I09_FILE.encode() in on_disk and I09_DIR.encode() in on_disk
    ctx.add_result_note("stored name %s: %s" % ("unchanged" if stored else "CHANGED",
                                                ", ".join(n.hex() for n in on_disk)))
    ctx.add_result_note("probe: state %s, reason_codes %s, nonnfc_count %s" % (
        v.get("state"), ",".join(v.get("reason_codes", [])) or "none", v.get("nonnfc_count")))

    bad = []
    if not stored:
        bad.append("the product mount did not store the names unchanged: on disk %s" % _hex_names(on_disk))
    if r.returncode != 0:
        bad.append("probe exit %d" % r.returncode)
    if before != after:
        bad.append("the probe changed the image")
    if "NAMES_NOT_NFC" in v.get("reason_codes", []):
        bad.append("probe reports NAMES_NOT_NFC (nonnfc_count %s, paths %r)" % (v.get("nonnfc_count"), paths))
    if v.get("state") != "clean":
        bad.append("probe state %r, expected clean" % v.get("state"))

    # Remount: ntfsfix -n, read-only tree compare, then a read/write mount reads both back by name.
    model = {I09_FILE: data, I09_CHILD: child}
    remount_check(ctx, vol, model_files(model), [I09_DIR], "I-NAME-09", nfc=True)
    fsops.mount(ctx, vol)
    try:
        if slurp(os.path.join(m, I09_FILE)) != data or slurp(os.path.join(m, I09_CHILD)) != child:
            bad.append("a read/write remount does not read the file or the directory's child back by name")
    finally:
        fsops.unmount(ctx, vol)
    if bad:
        for b in bad:
            ctx.log("UNEXPECTED " + b)
        raise Fail("; ".join(bad))


# ---------------------------------------------------------------- I-NAME-10

I10_DIR = "data"
I10_SUPP = "\U00010044\u0323.txt"   # NFC by Unicode; CFStringNormalize gives U+1E0C (low 16 bits 0x0044 'D')
I10_COMPOSED = "\u1e0c.txt"          # LATIN CAPITAL LETTER D WITH DOT BELOW
I10_CONTENT = {I10_SUPP.encode(): b"supplementary", I10_COMPOSED.encode(): b"composed"}
I10_NEW = "\U00010041\u0300.txt"    # created through the product mount; CFStringNormalize would store U+00C0


def _i10_seed(ctx, vol):
    """A fresh volume with /data holding both names as exact bytes: written through a nonfconv mount,
    which stores names as given (I-NAME-08), then checked through a read-only nonfconv listing."""
    vol.create()
    fsops.mount(ctx, vol, extra="nonfconv")
    try:
        os.mkdir(os.path.join(vol.mnt, I10_DIR))
        for raw, content in I10_CONTENT.items():
            put(os.path.join(os.fsencode(vol.mnt), I10_DIR.encode(), raw), content)
    finally:
        fsops.unmount(ctx, vol)
    on_disk = _i10_on_disk(ctx, vol)
    if sorted(on_disk) != sorted(I10_CONTENT.items()):
        raise Fail("harness: the nonfconv mount did not store the two names as given: on disk %s"
                   % [(n.hex(), c) for n, c in on_disk])
    return on_disk


def _i10_on_disk(ctx, vol):
    """[(name bytes, content or errno string)] of /data, through a read-only nonfconv mount."""
    fsops.mount(ctx, vol, rw=False, extra="nonfconv")
    try:
        d = os.path.join(os.fsencode(vol.mnt), I10_DIR.encode())
        out = []
        for n in sorted(os.listdir(d)):
            try:
                out.append((n, slurp(os.path.join(d, n))))
            except OSError as e:
                out.append((n, "ERRNO%d" % e.errno))
        return out
    finally:
        fsops.unmount(ctx, vol)


def _i10_open(path):
    """What opening path returns: 'supplementary', 'composed', 'other:<hex>' or 'ERRNO<n> (<name>)'."""
    try:
        data = slurp(path)
    except OSError as e:
        return "ERRNO%d (%s)" % (e.errno, errno.errorcode.get(e.errno, "?"))
    for content in I10_CONTENT.values():
        if data == content:
            return content.decode()
    return "other:" + data[:32].hex()


def _i10_supplementary(raw):
    return any(ord(c) >= 0x10000 for c in raw.decode("utf-8", "surrogateescape"))


def _i10_show(entries):
    return ", ".join("%s=%s" % (n.hex(), c.decode() if isinstance(c, bytes) else c) for n, c in entries) or "none"


@case("I-NAME-10", envs=("B",), title="U+10044 U+0323 beside U+1E0C: each name reaches its own file, the probe says clean (issue #72)")
def i_name_10(ctx):
    tool = _probe_tool()
    if not tool:
        raise Fail("no ntfsmac-probe: set NTFSMAC_PROBE, or run through tests/harness/run-env-b.sh (it builds the probe "
                   "into ~/ntfsmac/deps/bin), or install the product (%s)" % INSTALLED_PROBE)
    vol = fsops.open_volume(ctx, 64)
    supp, comp, new = I10_SUPP.encode(), I10_COMPOSED.encode(), I10_NEW.encode()
    bad = []
    lines = ["# I-NAME-10 (T-M7-58, issue #72, patch 0017): a supplementary code point followed by a combining mark",
             "# /data/<U+10044 U+0323>.txt holds 'supplementary', /data/<U+1E0C>.txt holds 'composed'; both",
             "# written as exact bytes through a nonfconv mount. Names are UTF-8 hex. Every mount has norecover",
             "# (fsops.mount).",
             "created supplementary: %s" % supp.hex(),
             "created composed:      %s" % comp.hex()]

    # ---- pass 1: read-only product mount (default name conversion)
    seeded = _i10_seed(ctx, vol)
    lines.append("pass 1 on disk (nonfconv): %s" % _i10_show(seeded))
    fsops.mount(ctx, vol, rw=False)
    try:
        d = os.path.join(os.fsencode(vol.mnt), I10_DIR.encode())
        listed = sorted(os.listdir(d))
        opened = [(n, _i10_open(os.path.join(d, n))) for n in listed]
        by_created = [(label, raw, _i10_open(os.path.join(d, raw))) for label, raw in
                      (("supplementary", supp), ("composed", comp))]
    finally:
        fsops.unmount(ctx, vol)
    reachable = any(r == "supplementary" for _, r in opened) or any(r == "supplementary" for _, _, r in by_created)
    lines.append("pass 1 product listing (ro): %d entries" % len(listed))
    for n, r in opened:
        lines.append("  listed %s -> open: %s" % (n.hex(), r))
    for label, raw, r in by_created:
        lines.append("  created %s name %s -> open: %s" % (label, raw.hex(), r))
    lines.append("pass 1 supplementary file reachable through the product mount: %s" % ("yes" if reachable else "NO"))
    ctx.log("I-NAME-10 pass 1: listed %s; opened %s; by created name %s" % (
        _hex_names(listed), [(n.hex(), r) for n, r in opened], [(lb, r) for lb, _, r in by_created]))
    listed_supp = [r for n, r in opened if _i10_supplementary(n)]
    listed_other = [r for n, r in opened if not _i10_supplementary(n)]
    if len(listed) != 2 or listed_supp != ["supplementary"] or listed_other != ["composed"]:
        bad.append("pass 1: the listed names open %s, expected the supplementary name to open 'supplementary' and "
                   "the other 'composed'" % [(n.hex(), r) for n, r in opened])
    for label, raw, r in by_created:
        if r != label:
            bad.append("pass 1: the created %s name %s opens %s" % (label, raw.hex(), r))
    if not reachable:
        bad.append("pass 1: the supplementary file cannot be reached")

    # The probe on the pass-1 image (unmounted), as the daemon runs it at the next attach.
    before = _file_sha(vol.img)
    fd = os.open(vol.img, os.O_RDONLY)
    try:
        r = subprocess.run([tool, "--fd", str(fd)], pass_fds=(fd,), stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE, timeout=60)
    finally:
        os.close(fd)
    if _file_sha(vol.img) != before:
        bad.append("the probe changed the image")
    with open(ctx.evidence_file("probe-verdict.json"), "wb") as f:
        f.write(r.stdout)
    try:
        v = json.loads(r.stdout.decode("utf-8"))
    except ValueError as e:
        raise Fail("probe exit %d, no JSON verdict (%s): %r" % (r.returncode, e, r.stdout[:300]))
    lines.append("probe %s: exit %d, state %s, reason_codes %s, nonnfc_count %s, paths %s" % (
        tool, r.returncode, v.get("state"), v.get("reason_codes"), v.get("nonnfc_count"),
        [p.encode("utf-8", "surrogatepass").hex() for p in v.get("nonnfc_paths", [])]))
    if r.returncode != 0 or v.get("state") != "clean" or v.get("reason_codes") or v.get("nonnfc_count") != 0:
        bad.append("probe on the volume: exit %d, state %s, reason_codes %s, nonnfc_count %s; expected clean, none, 0"
                   % (r.returncode, v.get("state"), v.get("reason_codes"), v.get("nonnfc_count")))

    # ---- pass 2: read/write product mount on a fresh volume with the same two files
    _i10_seed(ctx, vol)
    fsops.mount(ctx, vol)
    try:
        d = os.path.join(os.fsencode(vol.mnt), I10_DIR.encode())
        listed2 = sorted(os.listdir(d))
        cands = [n for n in listed2 if _i10_supplementary(n)]
        target, how = (cands[0], "the listed name with a supplementary code point") if cands else \
            (supp, "the created bytes (no listed name holds a supplementary code point)")
        try:
            os.unlink(os.path.join(d, target))
            unlinked = "ok"
        except OSError as e:
            unlinked = "ERRNO%d (%s)" % (e.errno, errno.errorcode.get(e.errno, "?"))
    finally:
        fsops.unmount(ctx, vol)
    remaining = _i10_on_disk(ctx, vol)
    lines.append("pass 2 product listing (rw): %s" % ", ".join(n.hex() for n in listed2))
    lines.append("pass 2 unlink %s (%s) -> %s" % (target.hex(), how, unlinked))
    lines.append("pass 2 remaining on disk (nonfconv): %s" % _i10_show(remaining))
    if unlinked != "ok" or not cands or remaining != [(comp, b"composed")]:
        bad.append("pass 2: unlink of %s (%s) -> %s; on disk %s; expected only %s=composed"
                   % (target.hex(), how, unlinked, _i10_show(remaining), comp.hex()))

    # ---- pass 3: a name created through the read/write product mount is stored as given
    fsops.mount(ctx, vol)
    try:
        put(os.path.join(os.fsencode(vol.mnt), I10_DIR.encode(), new), b"created")
        back = _i10_open(os.path.join(os.fsencode(vol.mnt), I10_DIR.encode(), new))
    finally:
        fsops.unmount(ctx, vol)
    stored = _i10_on_disk(ctx, vol)
    lines.append("pass 3 created %s through the product mount (open after create: %s); on disk (nonfconv): %s"
                 % (new.hex(), back, _i10_show(stored)))
    if sorted(stored) != sorted([(comp, b"composed"), (new, b"created")]):
        bad.append("pass 3: %s created through the product mount; on disk %s; expected it stored with exactly "
                   "those bytes (not U+00C0 %s)" % (new.hex(), _i10_show(stored), "\u00c0.txt".encode().hex()))

    with open(ctx.evidence_file("names.txt"), "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")
    for ln in lines[4:]:
        ctx.log(ln)
    ctx.add_result_note("pass 1: listed %s; supplementary reachable: %s" % (
        "; ".join("%s->%s" % (n.hex(), r) for n, r in opened), "yes" if reachable else "no"))
    ctx.add_result_note("pass 2: unlink %s -> %s; left %s" % (target.hex(), unlinked, _i10_show(remaining)))
    ctx.add_result_note("pass 3: stored %s" % ", ".join(n.hex() for n, _ in stored))
    ctx.add_result_note("probe: state %s, reason_codes %s, nonnfc_count %s" % (
        v.get("state"), ",".join(v.get("reason_codes", [])) or "none", v.get("nonnfc_count")))
    if bad:
        for b in bad:
            ctx.log("UNEXPECTED " + b)
        raise Fail("; ".join(bad))
