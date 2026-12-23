# SPDX-License-Identifier: GPL-2.0-or-later
"""Raw NTFS record helpers for the probe tests (stdlib only): multi sector protection of MFT
records, a few edits on image files, and the geometry of an image. Test code, no I/O beyond
the image files it is given."""
import struct

SECTOR = 512


def geometry(img):
    with open(img, "rb") as f:
        bs = f.read(512)
    bps, spc = struct.unpack_from("<HB", bs, 11)
    mft, mir = struct.unpack_from("<QQ", bs, 0x30)
    cpr = struct.unpack_from("<b", bs, 0x40)[0]
    cs = bps * (spc if spc <= 128 else 1 << (256 - spc))
    rs = (1 << -cpr) if cpr < 0 else cpr * cs
    return {"mft_off": mft * cs, "mir_off": mir * cs, "rs": rs, "cluster": cs, "mft_lcn": mft, "mir_lcn": mir,
            "sector": bps, "sectors": struct.unpack_from("<Q", bs, 0x28)[0]}


def unprotect(raw):
    """Raw record -> (record with the original sector tails put back, usn)."""
    usa_ofs, usa_count = struct.unpack_from("<HH", raw, 4)
    usn = struct.unpack_from("<H", raw, usa_ofs)[0]
    rec = bytearray(raw)
    for i in range(1, usa_count):
        assert struct.unpack_from("<H", raw, i * SECTOR - 2)[0] == usn, "torn record"
        rec[i * SECTOR - 2:i * SECTOR] = raw[usa_ofs + 2 * i:usa_ofs + 2 * i + 2]
    return rec, usn


def protect(rec, usn):
    """Record with original tails -> raw record that carries `usn`."""
    usa_ofs, usa_count = struct.unpack_from("<HH", rec, 4)
    out = bytearray(rec)
    struct.pack_into("<H", out, usa_ofs, usn)
    for i in range(1, usa_count):
        out[usa_ofs + 2 * i:usa_ofs + 2 * i + 2] = rec[i * SECTOR - 2:i * SECTOR]
        struct.pack_into("<H", out, i * SECTOR - 2, usn)
    return out


def attributes(rec):
    """[(offset, type, length, name_length)] of a record that has its original tails."""
    off = struct.unpack_from("<H", rec, 0x14)[0]
    out = []
    while struct.unpack_from("<I", rec, off)[0] != 0xFFFFFFFF:
        t, ln = struct.unpack_from("<II", rec, off)
        out.append((off, t, ln, rec[off + 9]))
        off += ln
    return out


def find_attr(rec, type_, unnamed=True):
    for off, t, ln, nl in attributes(rec):
        if t == type_ and (not unnamed or nl == 0):
            return off
    return None


def mutate_record(img, which, k, fn):
    """Apply fn(rec, usn) -> usn' to record k of the $MFT ("mft") or $MFTMirr ("mir") of an image
    file. fn works on the record with original tails and returns the USN to protect it with."""
    g = geometry(img)
    base = g["mft_off"] if which == "mft" else g["mir_off"]
    with open(img, "r+b") as f:
        f.seek(base + k * g["rs"])
        rec, usn = unprotect(f.read(g["rs"]))
        usn = fn(rec, usn)
        f.seek(base + k * g["rs"])
        f.write(protect(rec, usn))


def set_volume_flags(img, flags):
    """Set the flags word of $VOLUME_INFORMATION in record 3 of $MFT and $MFTMirr (both copies)."""
    def edit(rec, usn):
        off = find_attr(rec, 0x70)
        voff = off + struct.unpack_from("<H", rec, off + 0x14)[0]
        struct.pack_into("<H", rec, voff + 10, flags)  # reserved 8, major, minor, then the flags
        return usn

    for which in ("mft", "mir"):
        mutate_record(img, which, 3, edit)


def set_volume_version(img, major, minor):
    """Set the NTFS version in $VOLUME_INFORMATION of record 3, in both copies."""
    def edit(rec, usn):
        off = find_attr(rec, 0x70)
        voff = off + struct.unpack_from("<H", rec, off + 0x14)[0]
        rec[voff + 8] = major
        rec[voff + 9] = minor
        return usn

    for which in ("mft", "mir"):
        mutate_record(img, which, 3, edit)


def synth_split(img):
    """Put the image in the state of a cut between the two record-0 writes of one MFT growth step,
    as the sweep images show it: the $MFT copy of record 0 has USN + 1 and a $DATA data size and
    initialized size one record larger; the mirror copy is left as it is."""
    g = geometry(img)

    def edit(rec, usn):
        off = find_attr(rec, 0x80)
        alloc, size, init = struct.unpack_from("<QQQ", rec, off + 0x28)
        assert init + g["rs"] <= alloc, "no room for one more record"
        struct.pack_into("<QQ", rec, off + 0x30, size + g["rs"], init + g["rs"])
        return usn + 1

    mutate_record(img, "mft", 0, edit)


def damage_index_block(img, name):
    """Zero the 4096-byte index block (magic INDX) that holds `name` as a $FILE_NAME key; returns its
    offset or None."""
    needle = name.encode("utf-16-le")
    with open(img, "r+b") as f:
        data = f.read()
        pos = 0
        while True:
            i = data.find(needle, pos)
            if i < 0:
                return None
            start = i & ~0xFFF
            if data[start:start + 4] == b"INDX":
                f.seek(start)
                f.write(b"\x00" * 4096)
                return start
            pos = i + 1


def damage_directory_record(img, name):
    """Tear the MFT record of the directory called `name` (ASCII): the last two bytes of its second
    sector no longer carry the update sequence number, so the record cannot be read. True if found."""
    g = geometry(img)
    needle = name.encode("utf-16-le")
    with open(img, "r+b") as f:
        data = f.read()
        pos = 0
        while True:
            i = data.find(needle, pos)
            if i < 0:
                return False
            start = i - (i % g["rs"])
            if data[start:start + 4] == b"FILE" and struct.unpack_from("<H", data, start + 0x16)[0] & 2:
                # a $FILE_NAME of this very directory: its name is the last field of the attribute
                f.seek(start + 1022)
                f.write(b"\xde\xad")
                return True
            pos = i + 1


FILE_NAME_TYPES = {"posix": 0, "win32": 1, "dos": 2, "win32_and_dos": 3}


def set_name_type(img, name, type_name):
    """Give every $FILE_NAME that is exactly `name` (case as given) the namespace `type_name`
    ("posix", "win32", "dos" or "win32_and_dos"): the attribute in the file's MFT record and the
    key of its entry in the directory index (resident or in an INDX block). Both structures are
    edited with their multi sector protection undone and redone. Returns how many were changed."""
    g = geometry(img)
    want = FILE_NAME_TYPES[type_name]
    uname = name.encode("utf-16-le")
    changed = 0

    def edit(block):
        """FILE_NAME_ATTR: name length at 0x40, namespace at 0x41, the name at 0x42."""
        n = 0
        pos = 0
        while True:
            i = block.find(uname, pos)
            if i < 0:
                return n
            if i >= 2 and block[i - 2] == len(name) and block[i - 1] in FILE_NAME_TYPES.values():
                block[i - 1] = want
                n += 1
            pos = i + 1

    with open(img, "r+b") as f:
        data = f.read()
        for size, magic in ((g["rs"], b"FILE"), (4096, b"INDX")):
            for off in range(0, len(data) - size + 1, size):
                raw = data[off:off + size]
                if raw[:4] != magic or uname not in raw:
                    continue
                try:
                    rec, usn = unprotect(raw)
                except AssertionError:
                    continue
                k = edit(rec)
                if k:
                    f.seek(off)
                    f.write(protect(rec, usn))
                    changed += k
    return changed


FILE_ATTR_SYSTEM = 0x00000004
FILE_ATTR_I30_INDEX_PRESENT = 0x10000000


def _key_offsets(block, uname, nchars, lo=0, hi=None):
    """Offsets of the $FILE_NAME keys in block[lo:hi] whose name is exactly `uname` (UTF-16LE of
    nchars units): name length at 0x40, namespace at 0x41, the name at 0x42 of the key."""
    hi = len(block) if hi is None else hi
    out = []
    pos = lo
    while True:
        i = block.find(uname, pos, hi)
        if i < 0:
            return out
        if i >= lo + 0x42 and block[i - 2] == nchars and block[i - 1] in FILE_NAME_TYPES.values():
            out.append(i - 0x42)
        pos = i + 1


def set_key_attributes(img, name, set_bits=0, clear_bits=0, rename=None):
    """Change file_attributes (offset 0x38 of the $FILE_NAME key) of every directory index key whose
    name is exactly `name`: keys in INDX blocks and keys in an $INDEX_ROOT of a FILE record. The
    $FILE_NAME attribute in the file's own record is left as it is: only the parent's key changes.
    Both structures are edited with their multi sector protection undone and redone, so the fix-ups
    stay intact. `rename`: another name of the same length for the key (it is then out of order, which
    a listing does not mind). Returns [(old attributes, new attributes)] of the keys changed."""
    g = geometry(img)
    uname = name.encode("utf-16-le")
    changed = []

    def edit(block, keys):
        for k in keys:
            old = struct.unpack_from("<I", block, k + 0x38)[0]
            new = (old | set_bits) & ~clear_bits
            struct.pack_into("<I", block, k + 0x38, new)
            if rename is not None:
                assert len(rename) == len(name)
                block[k + 0x42:k + 0x42 + len(uname)] = rename.encode("utf-16-le")
            changed.append((old, new))
        return len(keys)

    with open(img, "r+b") as f:
        data = f.read()
        for size, magic in ((g["rs"], b"FILE"), (4096, b"INDX")):
            for off in range(0, len(data) - size + 1, size):
                raw = data[off:off + size]
                if raw[:4] != magic or uname not in raw:
                    continue
                try:
                    rec, usn = unprotect(raw)
                except AssertionError:
                    continue
                if magic == b"INDX":
                    keys = _key_offsets(rec, uname, len(name))
                else:  # only inside an $INDEX_ROOT, never the record's own $FILE_NAME
                    keys = []
                    for aoff, t, ln, _ in attributes(rec):
                        if t == 0x90:
                            keys += _key_offsets(rec, uname, len(name), aoff, aoff + ln)
                if keys and edit(rec, keys):
                    f.seek(off)
                    f.write(protect(rec, usn))
    return changed


def _directory_record(data, g, uname, nchars):
    """Offset of the FILE record of the directory whose own $FILE_NAME attribute is `uname`."""
    for off in range(0, len(data) - g["rs"] + 1, g["rs"]):
        raw = data[off:off + g["rs"]]
        if raw[:4] != b"FILE" or uname not in raw or not struct.unpack_from("<H", raw, 0x16)[0] & 2:
            continue
        try:
            rec, _ = unprotect(raw)
        except AssertionError:
            continue
        for aoff, t, ln, _ in attributes(rec):
            if t == 0x30 and rec[aoff + 8] == 0:  # resident $FILE_NAME
                v = aoff + struct.unpack_from("<H", rec, aoff + 0x14)[0]
                if rec[v + 0x40] == nchars and rec[v + 0x42:v + 0x42 + 2 * nchars] == uname:
                    return off
    return None


def directory_record_offset(img, name):
    """Image offset of the FILE record of the directory called `name`; None if there is none."""
    with open(img, "rb") as f:
        return _directory_record(f.read(), geometry(img), name.encode("utf-16-le"), len(name))


def directory_records(img, name):
    """Image offsets of the FILE records in use of the directory called `name`: its base record, then its
    extension records (their base reference is that record), in the order of the image. [] if none."""
    g = geometry(img)
    with open(img, "rb") as f:
        data = f.read()
    base = _directory_record(data, g, name.encode("utf-16-le"), len(name))
    if base is None:
        return []
    recno = struct.unpack_from("<I", data, base + 0x2C)[0]
    out = [base]
    for off in range(0, len(data) - g["rs"] + 1, g["rs"]):
        if data[off:off + 4] == b"FILE" and struct.unpack_from("<H", data, off + 0x16)[0] & 1 and \
                struct.unpack_from("<Q", data, off + 0x20)[0] & 0xFFFFFFFFFFFF == recno:
            out.append(off)
    return out


def index_root_entries(rec):
    """Offsets in the (unprotected) record of the entries with a name in its $I30 index root."""
    a = find_attr(rec, 0x90, unnamed=False)
    v = a + struct.unpack_from("<H", rec, a + 0x14)[0] + 0x10
    e = v + struct.unpack_from("<I", rec, v)[0]
    out = []
    while not rec[e + 12] & 2:
        out.append(e)
        e += struct.unpack_from("<H", rec, e + 8)[0]
    return out


def edit_protected(img, off, size, fn):
    """Apply fn(block) to the FILE record or INDX block of `size` bytes at image offset `off`, with its
    multi sector protection undone and redone: the damage is in the structure, not in the fix-ups."""
    with open(img, "r+b") as f:
        f.seek(off)
        block, usn = unprotect(f.read(size))
        fn(block)
        f.seek(off)
        f.write(protect(block, usn))


def index_blocks(img, name):
    """The INDX blocks (4096 bytes) of the directory called `name`, in the order in which ntfs_readdir()
    lists them (by VCN): [(image offset, [(offset of the entry in the block, namespace, name)])]."""
    recs = directory_records(img, name)
    with open(img, "rb") as f:
        data = f.read()
    recno = struct.unpack_from("<I", data, recs[0] + 0x2C)[0]
    out = []
    for off in range(0, len(data) - 4095, 4096):
        if data[off:off + 4] != b"INDX":
            continue
        blk, _ = unprotect(data[off:off + 4096])
        eoff, end = struct.unpack_from("<II", blk, 0x18)
        e, end, names = 0x18 + eoff, 0x18 + end, []
        while e < end and not struct.unpack_from("<H", blk, e + 12)[0] & 2:
            if struct.unpack_from("<I", blk, e + 16)[0] != recno:
                break
            n = blk[e + 16 + 0x40]
            names.append((e, blk[e + 16 + 0x41], bytes(blk[e + 16 + 0x42:e + 16 + 0x42 + 2 * n]).decode("utf-16-le")))
            e += struct.unpack_from("<H", blk, e + 8)[0]
        if names:
            out.append((struct.unpack_from("<Q", blk, 0x10)[0], off, names))
    return [(off, names) for _, off, names in sorted(out)]


def clear_record_flags(img, name, bits):
    """Clear `bits` (1 in use, 2 directory) in the flags of every FILE record in use that has a resident
    $FILE_NAME `name`. The key in the parent directory stays, so it now names a record that is not what
    the key says. Returns how many records were changed."""
    g = geometry(img)
    uname = name.encode("utf-16-le")
    n = 0
    with open(img, "r+b") as f:
        data = f.read()
        for off in range(0, len(data) - g["rs"] + 1, g["rs"]):
            raw = data[off:off + g["rs"]]
            if raw[:4] != b"FILE" or uname not in raw or not struct.unpack_from("<H", raw, 0x16)[0] & 1:
                continue
            try:
                rec, usn = unprotect(raw)
            except AssertionError:
                continue
            for aoff, t, ln, _ in attributes(rec):
                v = aoff + struct.unpack_from("<H", rec, aoff + 0x14)[0]
                if t == 0x30 and rec[v + 0x40] == len(name) and rec[v + 0x42:v + 0x42 + len(uname)] == uname:
                    struct.pack_into("<H", rec, 0x16, struct.unpack_from("<H", rec, 0x16)[0] & ~bits)
                    f.seek(off)
                    f.write(protect(rec, usn))
                    n += 1
                    break
    return n


def add_unnamed_data(img, name, value):
    """Give the directory called `name` (its own $FILE_NAME attribute) a resident unnamed $DATA
    attribute holding `value`, inserted before its $INDEX_ROOT (attributes are sorted by type).
    bytes_in_use and the next attribute instance are updated, the fix-ups redone. True if done."""
    g = geometry(img)
    uname = name.encode("utf-16-le")
    with open(img, "r+b") as f:
        data = f.read()
        off = _directory_record(data, g, uname, len(name))
        if off is None:
            return False
        rec, usn = unprotect(data[off:off + g["rs"]])
        attrs = attributes(rec)
        assert not any(t == 0x80 and nl == 0 for _, t, _, nl in attrs), "already has an unnamed $DATA"
        ins = next(a for a, t, _, _ in attrs if t > 0x80)
        alen = (0x18 + len(value) + 7) & ~7
        in_use, alloc = struct.unpack_from("<II", rec, 0x18)
        assert in_use + alen <= alloc, "no room in the record"
        inst = struct.unpack_from("<H", rec, 0x28)[0]
        attr = bytearray(alen)
        struct.pack_into("<IIBBHHHIHBB", attr, 0, 0x80, alen, 0, 0, 0x18, 0, inst, len(value), 0x18, 0, 0)
        attr[0x18:0x18 + len(value)] = value
        rec[ins + alen:in_use + alen] = rec[ins:in_use]
        rec[ins:ins + alen] = attr
        struct.pack_into("<I", rec, 0x18, in_use + alen)
        struct.pack_into("<H", rec, 0x28, inst + 1)
        f.seek(off)
        f.write(protect(rec, usn))
    return True


def mft_free_record_offset(img, first=24, file_name=None):
    """Image offset of a record of $MFT that is not in use, lies below the initialized size and in the
    first data run of $MFT (the last such record): one the walk never opens but the probe's
    sequential $MFT pass reads. Without one, and with `file_name`, the record of that regular file
    (the walk opens no regular file without the system or reparse attribute). None if neither."""
    g = geometry(img)
    rs = g["rs"]
    with open(img, "rb") as f:
        f.seek(g["mft_off"])
        rec, _ = unprotect(f.read(rs))
        off = find_attr(rec, 0x80)
        assert off is not None and rec[off + 8] == 1, "$MFT has no non-resident $DATA"
        init = struct.unpack_from("<Q", rec, off + 0x38)[0]
        mp = off + struct.unpack_from("<H", rec, off + 0x20)[0]
        h = rec[mp]
        nlen, nlcn = h & 0x0F, h >> 4
        run_clusters = int.from_bytes(rec[mp + 1:mp + 1 + nlen], "little")
        lcn = int.from_bytes(rec[mp + 1 + nlen:mp + 1 + nlen + nlcn], "little", signed=True)
        assert lcn * g["cluster"] == g["mft_off"], "first run of $MFT is not where the boot sector says"
        last = min(init, run_clusters * g["cluster"]) // rs - 1
        for k in range(last, first - 1, -1):
            f.seek(g["mft_off"] + k * rs)
            raw = f.read(rs)
            if not struct.unpack_from("<H", raw, 0x16)[0] & 1:
                return g["mft_off"] + k * rs
        if file_name is None:
            return None
        uname = file_name.encode("utf-16-le")
        for k in range(first, last + 1):
            f.seek(g["mft_off"] + k * rs)
            raw = f.read(rs)
            if raw[:4] == b"FILE" and struct.unpack_from("<H", raw, 0x16)[0] == 1 and uname in raw:
                return g["mft_off"] + k * rs
    return None


def _runlist(rec, mp, end):
    """Decode the mapping pairs at rec[mp:end]: [(vcn, lcn or None for a sparse run, clusters)]."""
    runs = []
    vcn = lcn = 0
    while mp < end and rec[mp]:
        h = rec[mp]
        nlen, nlcn = h & 0x0F, h >> 4
        n = int.from_bytes(rec[mp + 1:mp + 1 + nlen], "little")
        if nlcn:
            lcn += int.from_bytes(rec[mp + 1 + nlen:mp + 1 + nlen + nlcn], "little", signed=True)
            runs.append((vcn, lcn, n))
        else:
            runs.append((vcn, None, n))
        vcn += n
        mp += 1 + nlen + nlcn
    return runs


def hide_index_block(img, parent, child):
    """Clear, in the index $BITMAP of the directory `parent` (its own $FILE_NAME), the bit of the leaf
    INDX block that holds the live key of `child` (a key whose parent reference is that directory).
    ntfs_readdir() then skips the block, while ntfs_inode_lookup_by_name() still reaches it by the
    sub-node VCN. The $BITMAP (type 0xB0, named $I30) may be resident in the parent's record (the
    record is edited with its fix-ups redone) or non-resident (the byte is patched in its cluster,
    found through the runlist; non-resident data has no fix-ups). Returns the bit cleared, or None if
    the key is not in such a block."""
    g = geometry(img)
    rs = g["rs"]
    uparent, uchild = parent.encode("utf-16-le"), child.encode("utf-16-le")
    with open(img, "r+b") as f:
        data = f.read()
        poff = _directory_record(data, g, uparent, len(parent))
        if poff is None:
            return None
        rec, usn = unprotect(data[poff:poff + rs])
        recno = struct.unpack_from("<I", rec, 0x2C)[0]
        ibs = bmp = None
        i30 = "$I30".encode("utf-16-le")
        # The attributes may sit in the base record or, behind an $ATTRIBUTE_LIST, in extension
        # records whose base reference (0x20, low 48 bits) is this record. $INDEX_ROOT and a
        # resident $BITMAP are edited in place only when they are in the base record.
        recs = [(poff, rec, usn)]
        for off in range(0, len(data) - rs + 1, rs):
            raw = data[off:off + rs]
            if off == poff or raw[:4] != b"FILE" or not struct.unpack_from("<H", raw, 0x16)[0] & 1:
                continue
            if struct.unpack_from("<Q", raw, 0x20)[0] & 0xFFFFFFFFFFFF != recno:
                continue
            try:
                xrec, xusn = unprotect(raw)
            except AssertionError:
                continue
            recs.append((off, xrec, xusn))
        for roff, rec_, _ in recs:
            for aoff, t, ln, nl in attributes(rec_):
                noff = struct.unpack_from("<H", rec_, aoff + 0x0A)[0]
                if nl != 4 or rec_[aoff + noff:aoff + noff + 8] != i30:
                    continue
                if t == 0x90:  # $INDEX_ROOT is always resident: index_block_size at value + 8
                    v = aoff + struct.unpack_from("<H", rec_, aoff + 0x14)[0]
                    ibs = struct.unpack_from("<I", rec_, v + 8)[0]
                elif t == 0xB0 and rec_[aoff + 8] == 0:
                    assert roff == poff, "resident $BITMAP in an extension record: not handled"
                    v = aoff + struct.unpack_from("<H", rec_, aoff + 0x14)[0]
                    bmp = ("resident", v, struct.unpack_from("<I", rec_, aoff + 0x10)[0])
                elif t == 0xB0:
                    init = struct.unpack_from("<Q", rec_, aoff + 0x38)[0]
                    runs = _runlist(rec_, aoff + struct.unpack_from("<H", rec_, aoff + 0x20)[0], aoff + ln)
                    bmp = ("nonresident", runs, init)
        has_list = any(t == 0x20 for _, t, _, _ in attributes(rec))
        assert ibs and bmp, "no $INDEX_ROOT or $BITMAP named $I30 in the record of %r%s" % (
            parent, " (it has an attribute list)" if has_list else "")
        cl = g["cluster"]

        def bit_location(bit):
            """('rec', offset in rec) or ('disk', image offset) of the byte holding `bit`."""
            if bmp[0] == "resident":
                assert bit < bmp[2] * 8, "bit %d beyond the $BITMAP" % bit
                return "rec", bmp[1] + bit // 8
            byte = bit // 8
            assert byte < bmp[2], "bit %d beyond the initialized $BITMAP" % bit
            for vcn, lcn, n in bmp[1]:
                if vcn * cl <= byte < (vcn + n) * cl:
                    assert lcn is not None, "sparse $BITMAP"
                    return "disk", lcn * cl + byte - vcn * cl
            raise AssertionError("bit %d not mapped by the $BITMAP runlist" % bit)

        unit = g["cluster"] if ibs >= g["cluster"] else 512
        for off in range(0, len(data) - ibs + 1, ibs):
            raw = data[off:off + ibs]
            if raw[:4] != b"INDX" or uchild not in raw:
                continue
            try:
                blk, _ = unprotect(raw)
            except AssertionError:
                continue
            eoff, ilen = struct.unpack_from("<II", blk, 0x18)
            leaf = not blk[0x18 + 0x0C] & 1
            keys = [k for k in _key_offsets(blk, uchild, len(child), 0x18 + eoff, 0x18 + ilen)
                    if struct.unpack_from("<I", blk, k)[0] == recno and struct.unpack_from("<H", blk, k + 4)[0] == 0]
            if not keys or not leaf:
                continue
            bit = struct.unpack_from("<Q", blk, 0x10)[0] * unit // ibs
            where, pos = bit_location(bit)
            cur = rec[pos] if where == "rec" else data[pos]
            if not cur & (1 << (bit % 8)):
                continue  # a free block holding an old copy of the key
            new = cur & ~(1 << (bit % 8)) & 0xFF
            if where == "rec":
                rec[pos] = new
                f.seek(poff)
                f.write(protect(rec, usn))
            else:
                f.seek(pos)
                f.write(bytes([new]))
            return bit
    return None
