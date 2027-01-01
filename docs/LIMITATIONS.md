<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Limitations and known behaviour

What ntfs-macos does not do, or does differently from what you may expect on a Mac or on Windows.
Read it before you trust a volume with data you cannot lose. Installation is in
[INSTALL.md](INSTALL.md).

The product is verified in virtual machines on macOS 27 (Apple silicon) and on disk images. Only
one USB stick was tried by hand (mount, copy a file, eject). The hardware test, Windows `chkdsk` and
Time Machine have not been run yet (Environment C,
`docs/HARDWARE_TEST_PROTOCOL.md`, criterion 5.8 of `docs/IMPLEMENTATION_PLAN.md`). Statements about
a drive cache therefore rest on the macOS flush call being made, not on a measured drive.

## Limitations

The table below is copied word for word from `docs/ARCHITECTURE.md` section 9 (the rows N1 to N5
and N9 to N23; the rule that requires this is stated under the table there). The numbers are the
ones used in the rest of the project documents. Terms such as "worker", "patch 0007" and "session
channel" are explained in `docs/ARCHITECTURE.md`; the short version is: the worker is the NTFS-3G
process that serves one mounted volume, and the numbered patches are this project's changes to
NTFS-3G (`third_party/patches/ntfs-3g/`). A `W flush` record is a line in the session report that
the daemon keeps for each mounted volume.

| # | Not guaranteed | Reason |
|---|---|---|
| N1 | `fsync(fd)` returning 0 means that file's data is on stable storage. | `fsync` reaches the worker as `FUSE_FSYNC`, which `ntfs_fuse_fsync()` turns into a whole-device sync. Without patch 0007 that is a plain `fsync` of the buffered node and 0 means "handed to the driver" (T-M3-10). With it the worker also sends `DKIOCSYNCHRONIZE`, but a failed flush still returns 0 (only a `W flush` record shows it) and whether drives honour it is [U] until Environment C. A repeated `fsync` with no write in between does not touch the device (`device.c:173`). |
| N2 | `close(fd)` returning 0 means the data is on stable storage. | `close` gives `FUSE_RELEASE` only; there is no flush step and so no flush error. A write error is returned by `write()` itself; `fsync` and `close` do not report an earlier failed `write` (T-M2-06). |
| N3 | `write(2)` returning means the data is on the disk. | The worker has received and answered the write, but `libntfs-3g` writes into the device's page cache; only a sync point flushes it (T-M2-06). |
| N4 | Atomicity or rollback of a multi-step metadata update after power loss or disconnect. | NTFS-3G does not replay or write the NTFS journal. |
| N5 | `F_FULLFSYNC` semantics for applications (databases, Time Machine-style tools). | `F_FULLFSYNC` arrives as the same `FUSE_FSYNC` as `fsync` (T-M2-06), and the worker syncs the whole device. On a node upstream's own `F_FULLFSYNC` fails (`ENOTTY`, T-M3-10); the drive flush is patch 0007's `DKIOCSYNCHRONIZE`, which fails silently towards the application and is unverified on real drives. Documented as "not supported for workloads that need fsync durability". |
| N9 | That files without an execute bit cannot be run. | Executable files on the volume run whatever their mode: the backend does not check the execute bit (`I-PERM-05`: a 0644 script, a copy of `/usr/bin/true` and a compiled binary run, also on a read-only mount). `fmask=0133` and `chmod +x` have no effect on this; `chmod` returns success and changes nothing (`I-PERM-03`) [V: T-M3-20, `docs/spikes/M3-permissions.md`]. |
| N10 | File modes and ownership as access control. Modes are metadata on this backend, not permissions. | The mount is `noowners`: `ls -ln` shows the mounting user to that user and to root, and shows the caller's own ids to any other account. `chmod` and `chown` return success and change nothing (`I-PERM-03`, `-04`). A mode-000 file and a 0700 directory are readable and writable by another local account, also with `permissions` (`I-PERM-07`) [V: T-M3-20]. |
| N11 | Durability of synced data on a device that can tear a 4 KiB write. | A torn MFT record (1 KiB) or index block (4 KiB) fails its update-sequence check ("Incomplete multi-sector transfer"): that is NTFS's protection working, not a bug. Without a journal NTFS-3G cannot redo the record, so data that was already synced becomes unreadable until `chkdsk` (115 broken claim sets in the torn-write sweep `short:N:512`). Synced data survives an interruption only on devices whose 4 KiB writes are atomic; USB bridges and flash without power-loss protection give no such promise [V: T-M3-14 triage, section 5]. |
| N12 | That every interrupted session leaves a volume that mounts read-only. | An interruption between NTFS-3G's `$MFT` and `$MFTMirr` writes leaves a volume no NTFS-3G mount accepts; the product refuses it until `ntfsmac repair --sync-mirror` or Windows `chkdsk` (section 3.7, D3 exception). The window opens for every new MFT record (8.0 % of device writes in the `smallfiles` sweep workload). |
| N13 | Case-insensitive names as on APFS or Windows. The volume is case-sensitive: `Foo`, `foo` and `FOO` are three files, a lookup must match the case exactly, and a case-only rename works. | NTFS-3G's POSIX namespace; no `ignore_case` in `ntfs-3g` (ADR-012) [V: T-M3-05, `I-NAME-06`]. Mac tools that assume a case-insensitive volume may mishandle such pairs, and Windows lists both but opens only one. |
| N14 | Names longer than 255 UTF-8 bytes (possible with CJK or emoji: NTFS allows 255 UTF-16 units). | They can be created and opened by their exact name, but a listing returns them cut to 255 bytes (sometimes inside a character), the listed name does not open, several such names can list as one, and `rmdir` of a directory that holds only such names fails with `ENOTEMPTY` although it looks empty [V: T-M3-05, `I-NAME-03`]. |
| N15 | That a name keeps the Unicode form a program or another system gave it; access to files whose name on disk is not NFC. | Names created on the Mac are stored NFC whatever form was typed, and listed in NFD. A volume that holds a name in another form (written by Linux or Windows tools) is mounted read-only, because such a file is listed but cannot be opened and deleting its listed name can delete another file (ADR-023, section 3.1 check 5a); rename such files elsewhere. A name with a character newer than Unicode 17.0.0, or with one of the characters the macOS normaliser does not handle as Unicode 17.0.0 does (Todhri U+105C0-U+105FF, the Kirat Rai vowel signs U+16D68-U+16D6A), also makes the volume read-only, although the name may be valid NFC: the probe cannot tell how the Mac would convert it (fail closed, ADR-023 amendment of 2026-12-02) [V: T-M7-24, `I-NAME-09`, `U-PROBE-NAMES-04`]; such a volume becomes writable after the file is renamed elsewhere, or with a version whose tables know the character. A name holding a character outside the Basic Multilingual Plane followed by a combining mark (for example U+10044 U+0323, or U+20049 U+0301) is valid NFC and the volume stays writable: the worker converts names with such a character with the probe's own tables instead of `CFStringNormalize`, which turns them into another name (U+1E0C, U+00CD), so each such file is reached by its own name (patch 0017, ADR-023 amendment item 4(b)) [V: `probe.nfc_utf8`, `U-PROBE-NAMES-06`; `I-NAME-10` in Environment B to be run with the patch]. What remains: a file created on the Mac under such a name by a version without patch 0017 was stored under the composed name (U+1E0C for U+10044 U+0323); it is listed and opened by that name only, not by the name that was typed, until it is renamed. A name created by such a version that mixes a Tibetan sequence such as U+0F73 U+0323 with a character outside the Basic Multilingual Plane (for example U+0061 U+0F73 U+0323 U+1F600) may now be listed but not openable; the probe already calls such a name not NFC, so the volume is read-only either way. Within one session, a file opened by both its NFC and its NFD spelling can return stale data through the second spelling until remount [V: T-M3-05, `docs/spikes/M3-names.md`]. |
| N16 | Keeping files private from other accounts on the same Mac. | Every other local account can read, change and delete every file on a mounted NTFS volume, whatever the shown modes and owners, mode-000 files and 0700 directories included, also with `permissions` (`I-PERM-07`). Only a read-only mount limits that, to reading. User text: "Other accounts on this Mac have full access to a mounted NTFS volume." [V: T-M3-20] |
| N17 | Creation time and file flags as on APFS. | macOS shows no creation time (`st_birthtime` is 1970-01-01); the right value is stored on disk with patch 0008 (ADR-024) and before it every file made on the Mac got a 1601 creation time. `chflags uchg` and `chflags hidden` return success and are lost. The NTFS READONLY and HIDDEN attributes are not shown, and READONLY is not enforced (a file with it can be written, renamed and deleted) [V: T-M3-06, `I-META-04`, `-06`, `-07`]. |
| N18 | atime and other times exactly as set or as used. | A call that sets only atime (`touch -a`, mtime omitted) is dropped without an error; one that sets only mtime also sets atime to now. Reads that move atime on disk are not shown until a remount (`noatime` keeps it unchanged on disk). ctime cannot be set. A time before 1970 with a fraction of a second is stored exactly but shown rounded up to the next second. `$FILE_NAME` times are not updated by writes, so Windows tools that read them see the create time [V: T-M3-06, `I-META-02`, `-03`, `-05`]. |
| N19 | Hard links. | `link()` returns `EIO` but the second name is created on disk and appears after a remount; until then the views of the file and the directory are stale [V: T-M3-06, `I-META-05`; T-M3-08, `I-XATTR-07`]. |
| N20 | Extended attributes without limits. | Names at most 127 bytes; values at most 262143 bytes (Linux reads at most 64 KiB through `getxattr`). `com.apple.FinderInfo` must be exactly 32 bytes, and an all-zero FinderInfo reads as `ENOATTR` (macOS side of the backend). `cp -p` and Finder-style `copyfile(3)` from the volume to APFS fail with `EINVAL` on a file with a resource fork; use `ditto`. Until patch 0009, xattr names with `:` (Finder tags, comments) are refused (ADR-025) [V: T-M3-08, `docs/spikes/M3-xattr.md`]. |
| N21 | That data written through `mmap` is safe once `msync` returns 0. | Mapped writes stay in the kernel's page cache until a flush event or the syncer tick (about 30 s, N7). If the worker dies first, those writes are lost with no error: `msync(MS_SYNC)` and `munmap` return 0, pages in memory can still be read and written, and a file can be left half-updated (pages synced before the death new, later pages old). Other calls on the volume fail with `ENXIO`. User text: "Programs that write files through memory mapping can lose up to about 30 seconds of changes, without an error, if the NTFS process stops unexpectedly." [V: T-M3-11, `I-MMAP-07`] |
| N22 | Sparse and compressed files kept as compact as on Linux or Windows. | A write past EOF without a preceding `ftruncate` fills the gap with zeros on disk (Linux NTFS-3G makes a hole); `ftruncate` up makes a sparse file, allocated in units of 64 KiB. `SEEK_DATA` and `SEEK_HOLE` do not see holes (data at 0, hole at EOF), and `fcntl(F_PUNCHHOLE)` returns `ENOTTY`. An update to a compressed file stores each touched 64 KiB unit uncompressed (a 4 byte overwrite in a 64 KiB text file grew it from 8 KiB to 64 KiB allocated). Space only; no data is lost [V: T-M3-09, `I-BIG-SPARSE-01`, `I-BIG-COMP-01`, `docs/spikes/M3-readpath-big.md`]. |
| N23 | That every clean volume can be mounted read/write, whatever its size. | Before a read/write mount the probe walks every directory of the volume to check its names (section 3.1 check 5a); before the walk it reads the whole file table (`$MFT`) once, in order, to tell which entries are directories: every record, used or free, at the record size (1 KiB, or 4 KiB on a disk with 4096-byte sectors), so the read grows with the size of `$MFT`, not with the number of directories (T-M7-61). The `$MFT` pass and the walk must finish within the probe's 15 s, counted from the start of the probe; a pass that does not finish also gives `unknown`. A walk that runs out of time gives the verdict `unknown` (`NAMES_TIMED_OUT`), and the volume is mounted read-only on this and on every later attach; `ntfsmac status` says "The check of the file names did not finish in its time." (A walk that ends for another reason, such as a read error or a damaged directory, gives `CHECK_FAILED`: "A safety check could not finish.") So a volume with very many directories or a large `$MFT` (many files, used or deleted), above all on a slow spinning disk, can only be mounted read-only. The root is listed for check 5 (hibernation) before the `$MFT` pass, so that check has its answer also when the pass or the walk does not finish. A volume with a finding that both repairs refuse in any case (for example hibernated, or an unclean `$LogFile`) gets its verdict without the pass and the walk (section 3.1, T-M7-81); it stays read-only, or is refused, because of that finding. **What this means for the repairs** (owner decision of 2026-12-22, ADR-023, T-M7-81): `ntfsmac repair --clear-dirty` and `ntfsmac repair --sync-mirror` still work on such a volume when the time was the only reason that the walk ended and no check that was made failed, now or earlier since the disk was attached. Directories that were not listed yet were then checked in their record only; damage in the rest cannot be ruled out (ADR-023 lists what is not checked); the repair says so before it asks for the confirmation, and again after the write. Run Windows `chkdsk` on the volume. The repair does not make the walk faster: after it, the volume is mounted read-only as long as the walk does not finish. A damaged directory or a read error that this check or an earlier one since the disk was attached has met still stops both repairs; what a check found before the disk was unplugged is not remembered. How many directories that is on a real disk is not measured yet (case `H-PERF-02` of `docs/HARDWARE_TEST_PROTOCOL.md`, not run yet). In the Linux container, on a disk image, before the `$MFT` pass existed, the walk listed about 35,000 directories per second with a cold cache; with a simulated 10 ms seek for every read that is not sequential, about 40 directories per second, so a 15 s budget would end after a few hundred directories at that seek cost [V: T-M7-39, `U-PROBE-BIG-02`]. With the pass, in the same container: the whole probe took 0.6 s for 100,000 directories of 8 files and 0.4 s for 1,000,000 entries in 1,000 directories (the image just written, so in the cache), and with the 10 ms seek 41 directories per second (200 directories in 5.3 s; 2,000 directories still `unknown` after 15 s); the pass reads `$MFT` sequentially, so the simulated seek costs it about one delay [V: T-M7-61, stage `big` of `tests/unit/probe/inner.sh`, `U-PROBE-BIG-02`]. |
| N24 | That a USB disk is mounted without a permission that you give. | macOS lets only a program with Full Disk Access read an external disk, also when it runs as root. Without it the volume is `Failed` with the reason `disk_access`, and macOS can mount it itself, read-only. See [INSTALL.md](INSTALL.md), "First use", step 2. The permission does not survive an upgrade: the daemon has an ad hoc signature, so macOS ties the permission to one build. The entry still looks turned on and has to be removed and added again. Both seen with one USB stick on macOS 27.3.1. Not tested yet: if external disks that are not removable media (an SSD, a hard disk) need it too. The test VMs cannot show this: System Integrity Protection is off in them. |

## Further limitations found in milestone 5

These are recorded in the repository and are not part of the table above.

### Very large directories are slow with macFUSE 5.5.0 (the `dir100000` case)

- **Behaviour.** With macFUSE 5.5.0 the product slows down when a volume holds directories with tens
  of thousands of entries and other programs keep directories of the volume open. In the test
  environment that runs through the macFUSE module, creating 100,000 entries in one directory slows
  down until it stalls, deleting small files ran at about 150 files per second (the same bench on
  NTFS-3G in the Linux container environment, without the module: 8597 files per second), and in one run the remount after 20,000
  entries did not complete within 90 s. The performance case `dir100000`, with in-run creation, could
  not pass in that environment, and the first failing run stopped with `[Errno 2] No such file or directory`. A
  directory of 10,000 entries listed at about 1,900 entries per second.
- **Cause, as far as the evidence goes.** The macFUSE FSKit module (`io.macfuse.app.fsmodule.macfuse-local`),
  not this project's code: once other clients hold directory handles open, each request is followed
  by a volume-wide synchronize that sends one `FSYNCDIR` per held handle. The engine and the test
  passed with the same sizes without the module. One part is not excluded: libfuse answering
  `ENOENT` for a `FSYNC` of a removed node.
- **Status.** Decided by the owner on 2026-12-10. Creating 100,000 entries through macFUSE 5.5.0 is
  this known limitation; it is not measured. For criterion 5.6 the directories of the directory
  phases are made in the image by NTFS-3G in the Linux container environment before the image is
  shared, and both environments only list them. Listing and a stat of every entry of the
  100,000-entry directory are measured (about 2,950 entries per second for the stat in a smoke run).
  The product code is not changed for this. It is reported to macFUSE as macfuse/macfuse#1247
  (`docs/UPSTREAM_REPORTS.md`).
- **Source.** `docs/spikes/M5-perf.md`, sections "Criterion 5.6 at ac5cf2b" and "Pre-built
  directories in B (2026-12-10)", and
  `docs/UPSTREAM_REPORTS.md`. Measured only in virtual machines on disk images; a physical drive was
  not measured.

### After heavy writes the volume can stall for an hour or more with macFUSE 5.5.0

- **What you may see.** After a lot of writing (gigabytes, or thousands of files), the volume can
  become very slow for a long time, and an eject can take a long time or not finish. Wait for the
  eject to finish before you unplug the drive, even if it takes many minutes. While the eject
  still runs, `ntfsmac list` and `ntfsmac status` show the volume as `Unmounting` with the reason
  `unmount_running` and say not to unplug the drive, also when the volume is already gone from
  Finder and from `mount`. The end of `Unmounting` alone does not mean that the drive may be
  unplugged: the unmount can have failed, and another volume on the drive can still be mounted. If
  the drive is unplugged before the volume was closed cleanly, it may be dirty or have an unclean
  log; it is then mounted read-only until a Windows `chkdsk /f` and, after it, `ntfsmac
  journal-clear`, or `ntfsmac repair` where it applies (section "Other behaviour that follows from
  the design").
- **Behaviour.** In the test environment that runs through the macFUSE module, an unmount right
  after a write phase with an fsync at the end sometimes does not finish. The daemon's bounded
  unmount gives up after 7 s while the unmount call stays blocked in the kernel and the FSKit
  module spends minutes to hours of CPU, in its volume synchronize as earlier samples show. When
  the mount is still in the mount table at that point, the volume goes back to `Mounted`; when the
  kernel has already removed it (seen in the runs below), the volume stays `Unmounting` until the
  worker ends, a `mount` request is refused with `unmount_running` and a second `unmount` answers
  that the volume is already unmounting (T-M7-60; before that fix the volume went back to `Mounted`
  in that case too, which no longer matched the system). `ntfsmac unmount` itself then usually
  answers `started` (it waits only 4 s); `ntfsmac list` shows `Unmounting` from the start of the
  unmount. The same holds when the eject came from Finder or `umount`: within about 2 s after the
  mount has left the mount table, the volume is shown as `Unmounting` until the worker ends. A mount
  request in that time does not complete within 90 s. It is not only remounts: writing can slow
  down as well. Seen four times, on 2026-12-10 and 11:
  - a smoke run (after a 32 MiB sequential write): the unmount was still blocked 30 minutes later;
  - criterion run 1 (after 16,384 random 4 KiB writes over a 1 GiB file): the volume came back by
    itself after about 50 minutes; creating small files in that time ran at 19 files per second
    instead of 460;
  - criterion run 2, repetition 1 (after the small-file phases): the volume came back after 3152 s;
  - criterion run 2, repetition 2: writing a 1 GiB file took 2.8 hours at 0.1 MiB/s (155 MiB/s in
    repetition 1), with the FSKit module using about 9 hours of CPU in that time; then the remount
    failed and the volume did not come back within the hour the benchmark waits, so the run was
    aborted. During a stall other programs that touch the volume (`fseventsd`, `mds`, Finder) can
    be blocked too.
  How long a stall can last is not known. Other repetitions and a second smoke run had no stall. It
  does not depend on a stat of the 100,000-entry directory.
- **Cause, as far as the evidence goes.** The macFUSE FSKit module, as for the directory case above:
  its synchronize of the volume (as earlier samples show) runs long after many writes. Not reproduced on demand.
- **Status.** A known limitation of macFUSE 5.5.0; the product code is not changed for it. Because
  of it, criterion 5.6 (the performance report) is recorded as blocked on macFUSE 5.5.0
  (`docs/PERFORMANCE.md`). It is reported to macFUSE as macfuse/macfuse#1246 (`docs/UPSTREAM_REPORTS.md`).
  The performance benchmark waits for the volume to settle (up to 1 hour by default) and repeats
  the phase group of that repetition; a stall that outlasts the wait aborts the run. A stalled
  volume whose mount is still in the mount table can still be listed with state `Mounted`, so in
  this environment a "settled" volume does not mean the stall has cleared: the wait is a loop of a remount, a back-off of 1 to 5
  minutes and another settle, which sends a new unmount request to the stuck volume each round;
  every stall and its wait are recorded (`tests/perf/README.md`, section "Remount stalls in B").
- **A second volume.** While macOS is still busy with a forced unmount, the daemon cannot see which
  program has a device open: that question waits for the unmount when a program has a file of the
  volume open. The daemon waits at most 2 s for the answer and then takes the device as not proven free.
  So when another NTFS volume is ejected at that moment, its session is recorded as not clean although
  nothing was lost, and it is mounted read-only the next time (the log says "the device is not proven
  free (timeout)"). Eject the other volumes after the first one has left `Unmounting` and, when its
  worker had to be ended, about a minute later (T-M7-149; seen only with a worker process that had been paused).
  An unmount is not the only possible cause: a program that has a file open on a network share whose server
  does not answer can have the same effect, on every NTFS volume that is ejected while the server is away
  (from the code, not tested). When there is still no answer after about 2 minutes, the log has an error line
  ("no check of the device had a whole answer"), and the daemon keeps the disk until it is detached, a repair is
  asked for or a later session of it ends.
- **Source.** `docs/spikes/M5-perf.md`, sections "Pre-built directories in B (2026-12-10)",
  "Criterion run 1 (2026-12-10)" and "Criterion run 2 (2026-12-10, c4bc6d2)";
  `tests/results/evidence/perf-macfuse/2026-12-10-c4bc6d2/`. Measured only in virtual machines on
  disk images.

### `diskutil unmount` and Disk Utility's Unmount fail (R-37)

- **Behaviour.** With macFUSE 5.5.0 on macOS 27, `diskutil unmount` and the Unmount button of Disk Utility answer
  "failed to unmount" for a volume that this project mounted. Nothing is lost: the volume stays mounted and usable.
- **What to do.** Use `ntfsmac unmount`, `umount` or the eject in Finder; these work.
- **When it works one day.** The daemon cannot tell such an unmount from Finder's eject, so it will then eject the
  whole disk too. Accepted by the owner (2026-12-23, ADR-029). `I-DMN-11` fails on that day, to measure it again.
- **Cause, as far as the evidence goes.** The macFUSE FSKit module answers the access check with error 45. It is the
  same with and without this project's daemon.
- **Status.** Accepted as a known limitation when criterion 4.3 was amended (2026-11-19). To be tested again with each
  macFUSE release.
- **Source.** R-37 in `docs/RISK_REGISTER.md`, `docs/UPSTREAM_REPORTS.md`.

### Eject of the whole disk: what counts as an eject (ADR-029)

- **Behaviour.** Every unmount that a program asks through Disk Arbitration (Finder's eject) ejects the whole disk
  after a clean end. `ntfsmac unmount` and `umount` leave it attached. macOS does not tell the daemon when it refuses
  an eject because the volume is in use: a `umount` within 60 s after that, also one of a package upgrade or an
  uninstall, still counts as the eject.
- **Two volumes that end at once.** When two ejected volumes of one disk end within milliseconds, both can ask for the
  eject of the disk, and the notice of one can then say that the disk was not ejected although it was.
- **Not ejected.** A disk with another volume in use, and a disk that macOS does not call ejectable; the notice says why.
- **Measured on hardware.** One USB stick, by hand, on macOS 27.3.1 (2026-12-31 and 2027-01-01): ejected both times
  ([evidence](../tests/results/evidence/hardware-2026-12-31-usb-stick/README.md)).
- **Not measured.** An SSD or hard disk in a USB case, and what log out, restart and shut down ask. The daemon ejects nothing while it stops.

### `ntfsmac unmount` can wait for Spotlight and Quick Look (ADR-028, still proposed)

- **Behaviour.** After heavy writes, `mds`, `mdworker` or Quick Look can still hold files of the
  volume, and a plain unmount is then refused as busy. The proposed behaviour: when every holder is
  one of those programs, `ntfsmac unmount` asks again every 2 s for at most 60 s, so it can take up
  to about 72 s to settle instead of being refused. `--force` ends the wait and the forced unmount
  runs instead. A Finder eject and an unmount through Disk Arbitration do not wait: they are
  refused at once and name the holder when the system reports one. Any other holder is reported at
  once. If the daemon cannot look at one of the running programs, it does not wait either, because
  that program may hold the volume too. The answer then names the holder that is known, which can be
  Spotlight; only the daemon's log says that a look failed, so try again before you use `--force`.
  Rare cases are still missed, for example a program whose only hold is an open file that macOS does
  not let the daemon look at. Spotlight stays on and the product hides nothing. It writes nothing to the volume
  itself, but Spotlight may still write its own `.Spotlight-V100` index there (to be revisited if a
  desktop session shows it, risk R-26).
- **Status.** The wait of ADR-028 is Proposed (owner decision pending); the text above describes the
  design in the repository, which may change. The answer `busy` when the daemon cannot look at a
  program is accepted (owner decision of 2026-12-23).
- **Source.** `docs/TECHNICAL_DECISIONS.md` ADR-028. The hold was seen once in a 30 minute soak run;
  the wait is tested with stand-ins, not reproduced in a guest with a running indexer.

### Two disks with the same serial number: the clone is mounted read-only

- **Behaviour.** The journal of unsafe volumes is keyed by the NTFS volume serial number, which a
  clone or a copy of a disk image shares with the original. If the original has an open journal
  entry (it was not unmounted cleanly), a clone of it is also mounted read-only until the entry is
  cleared with `ntfsmac journal-clear` or `ntfsmac repair`. A clone cannot clear the entry of an
  original that is mounted read/write at that moment. The product errs towards read-only here and
  accepts it.
- **Two disks with the same serial attached at the same time** (a clone next to its original, or two
  copies of one image): the second one is mounted read-only with the reason `same_serial`, because a
  live session owns that serial. Remedy: detach one of the disks, or give one of them a new serial
  number on Windows. Source: `src/daemon/session.c` (`ntfsmac_session_serial_token`) and the reason
  text in `src/daemon/reason_text.c`.
- **Source.** `docs/ARCHITECTURE.md` section 3.5 (key collisions, `journal-clear` gate).

### A drive connected before login is attached at login (T-M7-23)

- **Behaviour.** The daemon starts before anyone logs in, and the program that serves a volume runs
  as the user at the console. A drive that is connected at startup or plugged in at the login window
  is therefore not mounted by ntfs-macos at once: `ntfsmac list` shows it `Failed` with the reason
  `no_console_user` (with a note under the table), and the disk is left to the system meanwhile.
  When a user logs in, the daemon attaches it as it would a newly connected drive (passive mode and
  the automount mode apply), with no `ntfsmac mount` needed. A `mount` request while nobody is
  logged in (an administrator over SSH, for example) also ends with this reason, and at login it is
  repeated as it was asked: `ntfsmac mount --ro` gives a read-only mount, not read/write. If another
  NTFS driver is installed by then (passive mode) and refuses that attach, the reason becomes
  `passive_mode` and nothing is attached. As at a new connection, the automatic attach needs to
  hold the drive off Apple's driver first; when it cannot, nothing is attached and the reason is
  `probe_failed` (`ntfsmac mount` still works). No other `Failed` reason is retried at login.
- **Seen in a VM (I-DMN-29, macOS 27, 2026-12-02).** While the drive waits, macOS mounts it with its
  own read-only NTFS driver (`ntfs, read-only, fskit`), so its files can be read before login. At
  login the attach removes that mount under the usual rules and mounts the volume with ntfs-macos.
  If a program is then using Apple's read-only mount, that removal can fail as busy; the volume
  then ends `Failed` and is not retried (`ntfsmac mount` after the program is closed).
- **Not yet known.** What happens to a mounted volume and its worker at logout and at fast user
  switching. This is to be examined in a virtual machine; until then, unmount NTFS volumes before
  you log out or switch user.
- **Source.** `src/daemon/consolewatch.c` (the console watch: a watch on `/dev/console`, with a poll every
  5 s while a volume waits), `docs/ARCHITECTURE.md` section 4.1, test `I-DMN-29`.

### The package is not signed (ADR-011)

- **Behaviour.** The release package is not signed with an Apple Developer ID and not notarized
  unless the release notes say otherwise. Gatekeeper blocks a double-click install of it. Install it
  with `sudo installer` from Terminal; see [INSTALL.md](INSTALL.md). The installed programs carry
  ad hoc signatures only. A signed release needs an Apple Developer Program membership and is
  scripted in `packaging/sign-and-notarize.sh`; it has not been run.
- **Source.** `docs/TECHNICAL_DECISIONS.md` ADR-011, `docs/IMPLEMENTATION_PLAN.md` criterion 6.4 and
  item H8.

### A mount point folder that is not empty stays in /Volumes (T-M7-32)

- **Behaviour.** When the volume is detached, the daemon removes the folder `/Volumes/<name>` that
  it made for the volume, but only when the folder is empty. A file that a program put into that
  folder itself (before the mount covered it, or after the unmount) is never deleted: the folder
  stays, and the daemon logs "the mount point directory was left". The next attach of a volume with
  the same name then uses `<name> 2`, `<name> 3` and so on, up to 99 names; when all 99 are taken,
  the attach ends `Failed` with the reason `mount_point`. An empty folder can stay too: when the
  daemon stops while macOS is still busy with an unmount, which was seen only with a worker process
  that had been paused (T-M7-138). No later start of the daemon removes it. macOS can also end that
  unmount without success. Then the mount is in the table again, but no program serves it, and every
  access to it fails. The next start of the daemon removes the mount of a read/write session, if it is
  back by then or within 90 s (T-M7-145). Any other stays until you unmount it or restart the Mac: the
  mount of a read-only session, and one that comes back later. The new daemon does not know such a mount.
  If it appears while another NTFS volume of the same user is mounted, the daemon takes it for a mount
  that a worker made and stops the worker of that volume. Data that this other volume has not written
  to its disk yet can then be lost, and the volume can be read-only the next time it is mounted.
- **What to do.** First look at the output of `mount`: when a line names the folder, a volume is
  mounted there, so do not delete anything in it. Restart the Mac to remove a mount that is left over.
  Without a restart, use `sudo umount -f "/Volumes/<name>"`, but only when all of this is true: the
  line says `(macfuse`, `ls "/Volumes/<name>"` answers "Device not configured", and `ntfsmac list`
  shows no volume that is mounted there. On any other volume a forced unmount can lose data. When no
  line names the folder, look into it, keep what you need, and remove it:
  `sudo rmdir "/Volumes/<name>"` when it is empty. The daemon holds no descriptor of the folder, so
  it needs no restart.
- **Source.** `src/daemon/mountpoint.c` (`ntfsmac_mountpoint_remove()`, `ntfsmac_mountpoint_release()`),
  `docs/ARCHITECTURE.md` section 4.5, tests `U-DMN-MP-09` and `I-DMN-33`.

### A dead mount can stay in a folder where another volume of yours is mounted (T-M7-145)

- **Behaviour.** When a worker process makes a mount that is not its volume, which no normal worker
  does, the daemon stops the worker and unmounts that mount. It does not do so when another mount is
  in the same folder, for example an sshfs volume or a disk image of yours. An unmount takes the
  upper one of the two, and the daemon cannot tell for certain which one that is, so it could take
  yours, and data could be lost. The mount of the worker then stays, and the daemon logs "a stray mount
  is left, because another mount is at its path too". No program serves it any more. When it is the
  upper one, every access to the folder fails, and your own volume cannot be reached there.
- **What to do.** Restart the Mac. Without a restart, look at the output of `mount`: it has two or more
  lines with the folder. Only when `ls` of the folder answers "Device not configured", and one of the
  lines says `(macfuse`, use `umount -f` with the folder, once, and look again. When `ls` shows files,
  the upper mount is alive: do not use `-f`; unmount that volume in the normal way first.
- **Source.** `src/daemon/mountwatch.c` (`ntfsmac_mw_stray_unmount_ok()`), `docs/ARCHITECTURE.md`
  section 6, test `U-DMN-MW-22`.

### After a crash of the daemon, a read/write volume is unmounted by force (T-M7-107)

- **Behaviour.** When the daemon `ntfsmacd` crashes, or is killed, the volumes stay mounted and usable at
  first. macOS starts the daemon again within seconds, and the new daemon unmounts by force the
  read/write volumes of the daemon before it, also when a program has a file open on one. That program
  gets errors for the file, and data that it has not written yet is lost. The new daemon then mounts
  the volume again, but read-only: the session did not end cleanly, and nothing can prove afterwards
  that all its data reached the disk. A volume that was mounted read-only is not unmounted by this.
  In rare cases a read/write volume stays mounted too, for example when the daemon crashed before it
  had recorded the mount; `ntfsmac doctor` and `ntfsmac status` then say so. A recorded volume also stays
  mounted when another mount, for example a disk image, is at the same path: a forced unmount could take
  the wrong one of the two. This is only in the log of the daemon ("a mount of the earlier daemon is left
  alone"); `ntfsmac doctor` and `ntfsmac status` do not report it.
- **What to do.** Close the programs that used the volume. For read/write again, follow "Back to read/write"
  in [REASONS.md](REASONS.md), as for any volume that this Mac left open.
- **Status.** Decided by the owner on 2026-12-23: the new daemon does not take such a volume over.
- **Source.** `docs/TECHNICAL_DECISIONS.md` ADR-018 (amendment), `docs/ARCHITECTURE.md` section 7,
  `src/daemon/reconcile.c`, test `I-DMN-15`.

### The reparse tag in a directory entry can stay old when the reparse data is long (T-M7-45)

- **Behaviour.** A symbolic link, junction or other reparse point whose reparse data is too long
  for its MFT record (for example a link target of about 150 characters or more) keeps, on a
  read/write mount, the reparse tag that its entry in the parent directory had before. NTFS-3G
  does not read the tag from such data when it updates the directory entry (patch 0013). So two
  cases leave an entry whose tag does not match the reparse data: reparse data that is too long
  from the start, set through the product on a file that had none (the entry keeps tag 0), and
  long reparse data with another tag that replaces short data (the entry keeps the earlier tag).
  A link made by Windows keeps its right tag. Removing the reparse data sets the tag to 0. The
  product itself does not read this field; Windows shows it in directory listings.
- **Source.** `third_party/patches/ntfs-3g/0013-inode-sync-reparse-tag-length.patch`,
  `docs/UPSTREAM_REPORTS.md` (F10: reading the tag of such data is left to NTFS-3G upstream), test
  `I-META-08`.

### macOS's file event log uses space on the volume (T-M7-03)

- **Behaviour.** macOS keeps a log of file events in the folder `.fseventsd` in the root of every
  volume it mounts read/write. The product does not write it. On a busy volume the log grows by
  about 1.2 KB per second (8 MB in 1 h 50 min of the soak workload, about 6 bytes per operation),
  and it did not shrink during the test runs. On a small volume this is noticeable:
  in a 6 h test on a 64 MiB volume a write failed with "No space left on device", most likely because
  the log had used up most of the free space (`docs/audits/M7.md` section 7). A run with the volume nearly
  full gave the same error while `statfs` still showed 6.4 MB free (probably because free space on
  a nearly full NTFS volume is fragmented; not measured); a 64 KiB write right after it succeeded,
  and the volume was consistent (`ntfsfix -n`) with every file intact after a remount.
- **What to do.** Nothing on volumes of normal size. On a small, nearly full volume, delete files.
  The folder `.fseventsd` can also be deleted on Windows or Linux: nothing there uses it. Whether a
  remount makes the log smaller was not tested. The stress suites use a 256 MiB volume for this reason.
- **Source.** `tests/stress/soak/README.md` ("Free space"), `RISK_REGISTER.md` R-26,
  `tests/compatibility/expected-differences.md` ED-01.

## Other behaviour that follows from the design

- macFUSE is not part of the package. You install it and approve its file system extension in
  System Settings yourself (`ntfsmac doctor` shows whether it is approved).
- Volumes that are dirty, hibernated (Windows Fast Startup), have an unclean log, or hold names in
  a form that cannot be handled are mounted read-only. `ntfsmac status <bsd>` shows the last check of a volume. A Windows `chkdsk /f`, or `ntfsmac repair` where it applies, is the way back to read/write; when this Mac left the volume open, `ntfsmac journal-clear` after the `chkdsk` too (all steps: section "Back to read/write" of [REASONS.md](REASONS.md)).
- `diskutil mount diskNsM` is not routed to this product; use `ntfsmac mount` (ARCHITECTURE.md
  section 8.3).
- Intel Macs and macOS before 27 are not supported.
