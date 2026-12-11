<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Upstream reports to NTFS-3G

Reports to NTFS-3G (https://github.com/tuxera/ntfs-3g) that come from this project's tests.
Criteria 3.9 and 3.11 of `IMPLEMENTATION_PLAN.md` are met when a report is drafted and listed
here; filing is an owner action (owner decision 2026-11-16, M3 audit F-03). Draft texts and
reproducer images are kept outside the repository until filed. Security findings are filed
privately (GitHub security advisories) and are not described further here before Tuxera
publishes them.

| Item | Source | Kind | Channel | Status | Local fix |
|---|---|---|---|---|---|
| F3 `ntfs_valid_descr()` header read before the length check | fuzzing, `tests/fuzz/TRIAGE.md` | security | private advisory | Filed 2026-11-16, GHSA-g3h3-7rhv-rrmq | patch 0010 (ADR-026) |
| F4 `ntfs_possible_symlink()` reparse tag read without a size check | fuzzing | security | private advisory | Filed 2026-11-16, GHSA-vp2x-xjmj-x4x2 | patch 0011 |
| F1 `retrievesecurityattr()` unchecked allocation size | fuzzing | security | private advisory | Filed 2026-11-16, GHSA-r4cv-86xq-37qj | patch 0012 |
| F6 `ntfs_inode_sync_file_name()` reparse tag read without a length check | review of 0011 | security | private advisory | Drafted 2026-11-16, not filed | patch 0013 |
| F2 `ntfs_mft_load()` leaks the run list on "not self-contained" | fuzzing | bug | public issue | Drafted 2026-11-16, not filed | none (4 KiB per failed mount) |
| F5 `ntfs_make_symlink()` leaks the attribute on invalid data | fuzzing | bug | public issue | Drafted 2026-11-16, not filed | none (56 bytes per access) |
| F7 `ntfs_device_mount()` leaks the `$AttrDef` inode when loading `$AttrDef` fails | fuzzing (re-run of 2026-11-16) | bug | public issue | Drafted 2026-11-16, not filed; reproduced with valgrind on stock 2026.9.28 | none (about 4 KiB per failed mount) |
| F8 `ntfs_boot_sector_parse()` accepts MFT and INDX record sizes up to 2 GiB (`ntfs_mft_load()` allocates 1 GiB on mount; `1 << 31` overflows `int`) | fuzzing (campaign of 2026-11-23, N-37cd62), `tests/fuzz/TRIAGE.md` | security (denial of service) | private advisory | Drafted 2026-11-23, not filed | patch 0015 |
| F9 `INDEX_ROOT.index_block_size` is read from disk and allocated without an upper bound (`ntfs_inode_lookup_by_name()` and `ntfs_readdir()` call `ntfs_malloc()` with it, up to 2 GiB per directory open; `ntfs_index_lookup()` and `ntfs_ir_to_ib()` size index blocks with it; the checks in `attrib.c` and `dir.c` only test for 512 or more and a power of two) | follow-up of F8 (listed there as not fixed by 0015), `tests/fuzz/TRIAGE.md` | security (denial of service) | private advisory | Drafted 2026-11-25, not filed | patch 0016 |
| F10 `ntfs_inode_sync_file_name()` stores 0xC0 (the attribute type) as the reparse tag of a file whose `$REPARSE_POINT` is non-resident: it reads 4 bytes at `value_offset`, which is 0 in a non-resident header, into the `$I30` index entries of the file's names (valid data: a long link or junction target does not fit in the MFT record) | T-M7-45 (issue #54), review of patch 0013 of 2026-12-01 | functional | public issue | Not filed (sending is a human decision) | patch 0013 keeps the earlier tag of the entry (residual in `docs/LIMITATIONS.md`); F6 stays the over-read |
| Read-only mount refuses a volume whose `$MFTMirr` is one write behind `$MFT` | crash sweep, `docs/spikes/M3-crashsweep-triage.md` | bug / enhancement | public issue | Drafted 2026-11-16, not filed; related upstream issue #209 | ADR-021 (`mirror_split`, repair) |
| `ntfs_fsync()` never flushes the drive cache of a block device on macOS | T-M3-10, patch 0007 | bug | public issue | Text in the 0007 header, not filed | patch 0007 (ADR-022) |
| Creation time stored as a raw `tv_sec` FILETIME on macOS | T-M3-06, patch 0008 | bug | public issue | Text in the 0008 header, not filed | patch 0008 (ADR-024) |
| `ntfs_readdir()` resumed inside the index allocation tests bit 0 of the bitmap byte instead of bit `bmp_pos & 7` (`libntfs-3g/dir.c`), for every block until the next 4 KiB chunk of the bitmap: it reads blocks that are not in use ("Failed to read index block", `EIO`) or skips blocks in use (lost entries). Latent: ntfs-3g and lowntfs-3g always start at position 0 | investigation of S-PAR-01 (2026-11-22); reproducer `resume.c` (stops `ntfs_readdir()` after K entries and resumes at the last position + 1), kept outside the repository | bug | public issue | Not drafted | none needed: patch 0014 reads from position 0 only |
| fuse-lite `readdir_fill` leaves a handle "filled" after an empty READDIR, so a later READDIR at a nonzero offset (seekdir after the end) gets 0 bytes without asking the file system (`libfuse-lite/fuse.c`; libfuse 2.9 has the same code) | patch 0014 review (2026-11-22): `seekdir` after the end lists nothing on Linux without the fix | bug | public issue | Not drafted | patch 0014 (fuse-lite hunk, Linux only) |
| `nfconv` on macOS: `ntfs_utf8_to_utf16()` converts names to NFC with `CFStringNormalize`, which composes a code point at or above U+10000 followed by a combining mark by its low 16 bits (U+10044 U+0323 becomes U+1E0C), so a lookup, unlink or rename of such a name reaches another file or none (`libntfs-3g/unistr.c`) | T-M7-58, issue #72, `I-NAME-10` | bug | public issue | Drafted 2026-12-02, not filed (text below) | patch 0017 (ADR-023 amendment item 4(b)) |

When a fixed NTFS-3G release is pinned, drop each carried fix it covers (ADR-026) and update
this table.

### Draft: nfconv reaches the wrong file for supplementary characters with combining marks (draft, not filed)

Not sent; sending is a human decision (owner).

Title: macOS nfconv: CFStringNormalize maps a supplementary character followed by a combining mark
to another name, so lookup and unlink reach the wrong file

NTFS-3G 2026.9.28, macOS 27.2 arm64, built with the default `nfconv` (ENABLE_NFCONV), macFUSE 5.5.0.
`ntfs_utf8_to_utf16()` (`libntfs-3g/unistr.c`) converts every name from the kernel to NFC with
`ntfs_macosx_normalize_utf8(..., 1)`, that is `CFStringNormalize(..., kCFStringNormalizationFormC)`.
On macOS 27 that function composes a code point at or above U+10000 followed by a combining mark as if
the code point were only its low 16 bits:

    NFC(U+10044 U+0323)        = U+1E0C          (Unicode: unchanged; 0x0044 is 'D')
    NFC(U+10041 U+0300)        = U+00C0          (Unicode: unchanged)
    NFC(U+20049 U+0301)        = U+00CD          (Unicode: unchanged)
    NFC(U+10044 U+0301 U+0323) = U+1E0C U+0301   (Unicode: U+10044 U+0323 U+0301)

Real compositions of supplementary characters (U+11131 U+11127 to U+1112E) and the NFD direction
are right. Effect, reproduced through a mount: a volume written on Windows or Linux holds
`/data/<U+10044 U+0323>.txt` and `/data/<U+1E0C>.txt`. Both are listed. Opening either listed name
opens the U+1E0C file; the first file cannot be reached; `unlink` of its listed name deletes the
U+1E0C file. By the same conversion, a file created on the Mac as U+10041 U+0300 is stored as
U+00C0 (expected from the measurement; not checked through a mount without the fix).

Suggested fix: do not use CFStringNormalize for NFC of names that hold a 4-byte UTF-8 sequence (for
example a small table-driven normaliser for those names, or ICU's `unorm2` where available). Our
local patch (ntfs-macos 0017) sends such names to a table-driven Unicode NFC and keeps
CFStringNormalize for all other names, so names stored by earlier versions keep their lookup. We can
send the patch if it helps, but it uses tables generated by our project, so upstream may prefer its
own approach.

## Reports to Apple

Filing is an owner action, as above (Feedback Assistant).

| Item | Source | Kind | Channel | Status | Local fix |
|---|---|---|---|---|---|
| `CFStringNormalize` (kCFStringNormalizationFormC) composes a supplementary character followed by a combining mark as if the character were its low 16 bits (U+10044 U+0323 gives U+1E0C, U+20049 U+0301 gives U+00CD); the NFD form and real supplementary compositions are right. Measured on macOS 27.2 (guest) and 27.2.1 (host) with `vm/macos/unicode-version.sh` and a direct call | T-M7-24 measurement, T-M7-58, issue #72 | bug | Feedback Assistant | Note only, not filed: the steps are the four NFC lines of the NTFS-3G draft above, called on a `CFMutableString` built from UTF-16 | patch 0017 avoids the call for such names |

## Reports to macFUSE

Filing is an owner action, as above.

| Item | Source | Kind | Channel | Status | Local fix |
|---|---|---|---|---|---|
| `diskutil unmount` of an FSKit-backend mount answers "failed to unmount" (FSKit access check error 45), macFUSE 5.5.0 on macOS 27.2 | T-M4-11, `tests/results/evidence/m4-11/diskutil_unmount-without-daemon.txt` | bug | public issue | Drafted 2026-11-19, not filed | none: `ntfsmac unmount`, `umount` and Finder eject work (R-37) |
| FSKit backend: readdir fails with `EINVAL` (and the module can crash) for a libfuse high-level file system whose readdir ignores the offset; enumerations of one directory share one handle position, so a reader that deletes while another process lists misses entries | S-PAR-01 `EINVAL` (2026-11-21), investigation 2026-11-22 | bug | public issue | Draft, not posted (text below) | patch 0014 (ADR-027); the shared position (item 4) has no local fix, known limit |
| FSKit backend: once other clients hold directory handles, every request is followed by a synchronize that sends one FSYNCDIR per held handle; after a mass delete the synchronize can fail with `ENOENT` about five times a second for minutes and the writer makes no progress | criterion 5.6 investigation, `docs/spikes/M5-perf.md`, `tests/results/evidence/perf-macfuse/2026-11-25-686bffe/` | performance bug | public issue | Posted 2026-12-11 as [macfuse/macfuse#1247](https://github.com/macfuse/macfuse/issues/1247) (text below) | none in NTFS-3G (an engine change was tried once and did not help); test diagnostics only |
| FSKit backend: after heavy writes the module stays busy for up to hours (samples of earlier stalls show `Volume.synchronize` and `Item.withLocks`), writes drop to about 0.1 MiB/s, and unmount blocks (the unmounting process stays in state `U`) | criterion 5.6 run 2, `docs/spikes/M5-perf.md`, `tests/results/evidence/perf-macfuse/2026-12-10-c4bc6d2/` | performance bug | public issue | Posted 2026-12-11 as [macfuse/macfuse#1246](https://github.com/macfuse/macfuse/issues/1246) (text below); may share a cause with macfuse/macfuse#1247 | none; criterion 5.6 recorded as blocked on macFUSE 5.5.0 |

### Draft: FSKit backend directory enumeration (draft, not posted)

Title: FSKit backend: directory enumeration fails with EINVAL, can crash the fsmodule, and mixes
concurrent enumerations of one directory

macFUSE 5.5.0, FSKit backend (`-o backend=fskit`), macOS 27.2 (26B123) arm64, libfuse2 high-level
API (FUSE_USE_VERSION 29). A file system whose readdir ignores the offset and fills every entry with
offset 0 (libfuse's filled-buffer mode, used for example by NTFS-3G) shows these failures:

1. Deterministic, no concurrency. On an unchanged directory whose listing is longer than 10240
   bytes, getdirentries64 with a buffer of 16 KiB or more, and so `ls` (`fts_read: Invalid
   argument`), fails with EINVAL whenever the module's 10240-byte FUSE_READDIR reply ends in a
   fuse_dirent cut after its 24-byte header: 116 files with 58-byte names fail and 115 pass; 142
   files with 41-byte names pass (the cut falls exactly after a header); 80 files with 104-byte
   names fail. libfuse's high-level `fuse_lib_readdir` answers with `contents + off` clipped only to
   the buffer length, so a cut trailing record is legitimate; the Linux kernel ignores it (`if
   (reclen > nbytes) break`). The module should ignore the cut tail and continue from the `off` of
   the last complete entry.
2. Concurrent. With two or more readers enumerating one directory while another process creates,
   renames or deletes entries in it, readers get intermittent EINVAL (sometimes EIO) on a later
   getdirentries call; one reader with the same writers never fails. The module appears to reuse one
   FUSE directory handle for several enumerations (in one trace 59 OPENDIRs served 305 fills, one
   handle was refilled from offset 0 21 times): an offset-0 READDIR from one reader makes libfuse
   refill the shared buffer, so another reader's cookie (a byte offset into the old buffer) points
   into a record.
3. Crash. Under (2) the module process crashed twice (EXC_BREAKPOINT, Swift assertion in
   `Request.BodySegment.managed(copy:)` called from
   `Volume.enumerateDirectory(_:startingAt:verifier:attributes:packer:resultHandler:)`), which
   unmounts the volume. Shortly before one crash the file system received a LOOKUP for a garbage
   name.

4. Enumerations share one position. With an offset-honouring readdir, a process that reads a
   directory and unlinks the entries it got (readdir; unlink; ...; rmdir) while another process lists
   the same directory in a loop (`ls -f`, or getattrlistbulk) misses entries in every run, and rmdir
   fails with ENOTEMPTY: 1000 files, 36 of 36 runs, 26 to 52 left; 10000 files, 17 of 17 runs, 112 to
   397 left. Some names reach it twice (its second unlink gets ENOENT). A FUSE trace shows one OPENDIR
   for the directory and READDIR offsets that continue the other process's listing: the first
   enumeration's cookies never reach the file system after the second starts, so a file system cannot
   keep per-enumeration state. Expected: each FSKit enumeration continues from its own cookie (pass it
   as the READDIR offset), or gets its own FUSE handle.

The same file system with an offset-honouring readdir (stable per-entry offsets passed to the
filler) shows none of 1 to 3. Reproducer: an in-memory libfuse2 file system of about 250 lines and a
getdirentries64 loop; available on request.

### FSKit backend: synchronize after every request, and failing with ENOENT (posted as macfuse/macfuse#1247)

Title: FSKit backend: synchronize sends FSYNCDIR for every held directory handle after every request, and can fail
with ENOENT for minutes after a mass delete

macFUSE 5.5.0, FSKit backend, macOS 27.2 arm64, libfuse2 high-level API (NTFS-3G). One directory, files made and
removed in it with `open(O_CREAT|O_EXCL)` and `unlink` from one process. Evidence:
`tests/results/evidence/perf-macfuse/2026-11-25-686bffe/summary.txt`.

1. Once other clients have opened directories of the volume (in our trace `/`, a subdirectory and the directory
   being filled, never released), the module keeps those FUSE directory handles and sends one FSYNCDIR per held
   handle after every request: 115,252 FSYNCDIR in one session of about 20,000 creates and 28,000 unlinks, none
   in the sessions where no handle was held. Samples of the busy module show `Volume.synchronize` and
   `Item.withLocks` at the top.
2. After 10,000 files of a directory were removed, `-[FSVolumeConnector synchronize:replyHandler:]` logged
   `error:2` 3696 times in 12 minutes (about five times a second) and the process creating files made no progress.
   Seen in 2 of 4 runs. In the traced runs the file system answered no FSYNC/FSYNCDIR with an error; the traced
   runs were the ones without the error storm, so the request behind the error is not known.
3. After tens of thousands of files, unmount did not complete within 90 s.

Expected: synchronize only for items with pending state, not after every request; one failing item should not fail
every later synchronize.

### FSKit backend: stall after heavy writes, unmount blocked (posted as macfuse/macfuse#1246)

Title: FSKit backend: after heavy writes the module stays busy for hours, writes drop to 0.1 MiB/s and unmount blocks

macFUSE 5.5.0, FSKit backend (`-o backend=fskit,local,norecover,noatime,windows_names,nocompression,no_detach,
streams_interface=openxattr,uid=...,gid=...,fmask=0133,dmask=0022`), macOS 27.2 (26B123) arm64 guest (Virtualization
framework, 4 CPUs, 8 GiB), libfuse2 high-level API (NTFS-3G 2026.9.28) on a 1472 MiB disk image attached with
`hdiutil`. Project: https://github.com/kurok/ntfs-macos. Possibly the same cause as the
synchronize report above (macfuse/macfuse#1247: one FSYNCDIR per held directory handle after every request). Evidence:
`tests/results/evidence/perf-macfuse/2026-12-10-c4bc6d2/` (`summary.txt`), `docs/spikes/M5-perf.md`, sections
"Pre-built directories in B (2026-12-10)", "Criterion run 1 (2026-12-10)" and "Criterion run 2 (2026-12-10, c4bc6d2)".

Steps: a benchmark that repeats, five times, on the mounted volume: a 1 GiB sequential write in 1 MiB blocks with an
fsync at the end; 16,384 random 4 KiB writes and reads in that file; create, stat, read and delete 10,000 files of
4 KiB in one directory; list and stat every entry of directories of 10,000 and 100,000 entries. The volume is unmounted
and mounted again before every read phase. Reproduction with the project's tools (`tests/perf/README.md`):
`sh tests/perf/run.sh --env A --out DIR --save-image IMG` (NTFS-3G on Linux, makes the image), then
`sh tests/perf/run.sh --env B --out DIR --image IMG` (the same image in a macOS guest through macFUSE).

Observed (four times within two days, not on demand):

1. The unmount after a write phase does not finish. The unmounting process stays in `unmount(2)` in state `U` (19 and
   30 minutes when looked at); `fseventsd`, `mds` and Finder are in state `U` too. The module process uses CPU all the
   time: about 70 CPU-minutes in 25 minutes in one case, 93 CPU-minutes in another. Samples of the module in earlier
   stalls show `Volume.synchronize` (check 1 of 2026-12-10) and `Item.withLocks` (2026-11-25); the saved sample of
   the latest run is cut short and does not reach those frames.
2. Sometimes it ends by itself (after about 50 minutes, and after 3152 s); once it did not end within an hour.
3. Writes slow down as well. In one repetition a 1 GiB sequential write took 10,110 s (0.1 MiB/s; 6.6 s in the
   repetition before), while the module used 32,711 CPU-seconds. Before that write, while the module used about
   3 CPUs, raw I/O without a file system ran at 42 to 54 % of its earlier rate in all four phases on the raw device
   node (`rdisk`), in the random read on the buffered node (`disk`) and in sequential I/O on a file of the host file
   system; the other phases on `disk` and on the file ran at their normal rate.
4. A new mount request in that time does not complete within 90 s.

Expected: an unmount finishes in seconds; a synchronize does not run for hours; write speed does not depend on how
much was written before.

NTFS-3G with the same image and the same benchmark on Linux finished all five repetitions in about two minutes.
