# Implementation plan

Milestones M1 to M7 follow section 8 of [PROJECT_BRIEF.md](PROJECT_BRIEF.md). Tasks are in [AGENT_TASKS.md](AGENT_TASKS.md); tests in [TEST_STRATEGY.md](TEST_STRATEGY.md).
Source tags `[V:Sn]`, `[A]`, `[U]` are defined in [ARCHITECTURE.md](ARCHITECTURE.md).

## 1. Rules that apply to every milestone

| Rule | Detail |
|---|---|
| Exit gate | A milestone is closed only when every acceptance criterion has a recorded result file under `tests/results/` (TEST_STRATEGY.md section 10) and Agent E has signed the audit note `docs/audits/Mn.md`. |
| Where mounts happen | Only inside the macOS VM (Environment B) or, from M5, on approved hardware (Environment C). Never on the developer host: it has Paragon NTFS installed and claims every NTFS volume first (ARCHITECTURE.md section 8.1). |
| Stop conditions | A reproducible data mismatch in any integrity test stops feature work until root cause is found. Three failed attempts on one task escalate once to the senior reviewer; a failed senior attempt stops the task and writes `CHECKPOINT.md`. |
| Claims | README status table uses four words only: `Verified (VM)`, `Verified (hardware)`, `Linux only`, `Untested`. |
| Checkpoint | After each milestone: update `CHECKPOINT.md`, `NEXT_ACTIONS.md`, tag `mN-done`. |

## 2. Milestones

### M1 Architecture and groundwork

| # | Acceptance criterion | Measured by |
|---|---|---|
| 1.1 | Six architecture documents exist and are internally consistent (task ids, ADR numbers, test ids resolve). | T-M1-06 audit note lists zero dangling references. |
| 1.2 | Licence files and SPDX headers policy in place (ADR-010). | `LICENSES/` contains GPL-2.0, LGPL-2.1, macFUSE notice; README states GPL-2.0-or-later. |
| 1.3 | `third_party/deps.lock` pins every dependency; `scripts/fetch-deps.sh` refuses a checksum mismatch. | Unit test with a corrupted file fails closed. |
| 1.4 | CMake skeleton configures and builds an empty target on macOS (CLT) and Linux. | `cmake --preset release && cmake --build` exit 0 on both. |
| 1.5 | Environment A image builds NTFS-3G 2026.9.28 and `mkntfs` runs on a plain file. | `vm/linux/run.sh selftest` exit 0. |
| 1.6 | VM tool chosen and a macOS 27 guest boots headless with SSH. | `vm/macos/tart.sh selftest` prints guest `sw_vers` 27.x. |
| 1.7 | Minimal `scripts/ci-local.sh --quick` exists (bootstrap check, configure, build, `ctest`) and exits non-zero on any failure, so the "before every push" rule of ADR-015 is real from M1. | `tests/unit/ci/*`: a deliberately broken build makes it exit 1. |

**Exit gate M1:** 1.1 to 1.7 pass. Human actions H1 and H2 done.

### M2 Working prototype

| # | Acceptance criterion | Measured by |
|---|---|---|
| 2.1 | NTFS-3G 2026.9.28 builds on macOS 27 arm64 against macFUSE 5.5.0 `libfuse`, zero errors; warnings listed. | Build log in `tests/results/`. Met per T-M2-03: 0 errors, 17 upstream warnings listed in `docs/spikes/M2-backend.md`, log `tests/results/evidence/m203/build-ntfs3g.log`; also with patch 0003 (`m205/build-patched-rev.log`). |
| 2.2 | In the VM, a 256 MiB image made by `mkntfs` on Linux mounts read/write through `-o backend=fskit` as a non-root user. | `mount` output shows the volume; test `I-SMOKE-01`. Met per T-M2-03: `I-SMOKE-01` 3 of 3 on `clean-256m-4k` from Environment A (`m203/smoke-run{1,2,3}.log`). |
| 2.3 | Write 100 files (1 KiB to 64 MiB, random data), unmount, remount, SHA-256 of every file equal. Then the same image is read on Linux with NTFS-3G and hashes are equal. | `I-INT-01`, `C-REF-01`. Met per T-M2-03 and T-M2-09: `I-INT-01` pass in B (`tests/results/2026-11-14-2ee449b-B.json`); `C-REF-01` 106 of 106 files equal in 3 of 3 runs (`tests/results/2026-11-14-9b799cb-host.json`, `evidence/m209/`). Both result files are from dirty trees (`dirty_tree: true`), which cannot satisfy the gate (TEST_STRATEGY.md section 10). |
| 2.4 | Accepted and rejected mount options recorded. | `docs/spikes/M2-options.md`; ARCHITECTURE.md section 3.3 corrected. Met per T-M2-04: 79 mount cases classified, allow-list in `integration/mount-options.json`; section 3.3 corrected from it. |
| 2.5 | FUSE opcodes observed for `write`, `close`, `fsync`, `F_FULLFSYNC`, `sync`, unmount recorded. | `docs/spikes/M2-sync.md`; ARCHITECTURE.md sections 4.4 and 9 corrected. Met per T-M2-06 (raw logs `tests/results/evidence/m206/`); sections 4.3, 4.4, 4.5 and 9 corrected with the spike's wording. |
| 2.6 | Device fd passing works, or patch 0003 exists and works. | `I-SMOKE-02`. Met per T-M2-05 with patch 0003: block device 3 runs of 16/16, image file 1 run of 15/15, after the review changes (`m205/patched-*-rev.log`); unpatched fails. |

**Exit gate M2 (backend gate, ADR-001):** 2.2 and 2.3 pass on three consecutive runs. The "met" notes above are the task results; the gate itself is decided by the M2 audit (T-M2-10), which reproduces 2.2 and 2.3 from a fresh clone. If they cannot pass, follow the ADR-001 fallback order and stop for a human decision before any native FSKit work.

### M3 File system correctness

| # | Acceptance criterion | Measured by |
|---|---|---|
| 3.1 | `ntfsmac-probe` classifies all fixture classes correctly: clean, dirty flag, unclean log, version-2 log, hibernated (`hibr`, `HIBR`, `wake`, short file), BitLocker signature, non-NTFS, truncated image (`truncated` and `truncated-60`), stale mirror (`mirror-split` is `mirror_split`; `mirror-newer`, `mirror-torn`, `mirror-extra` are `corrupt`; ADR-021), names that are not NFC (`names-nfd` is `names_not_nfc` with a bounded path list, `names-nfc` is `clean`; ADR-023). Zero device writes (image hash unchanged). | Unit tests `U-PROBE-*`, `U-PROBE-MIRROR-*`, `U-PROBE-NAMES-*`, 100 percent pass; hash check in each. Met per T-M3-02 (65c54cc): `U-PROBE-*`, `U-PROBE-MIRROR-*` and `U-PROBE-NAMES-*` pass in A, release and ASan+UBSan, for every class of the row with the image hash unchanged (`tests/results/2026-11-16-85b2799-A-unit.json`, `U-PROBE-ALL`; host ctest in `tests/results/2026-11-16-85b2799-host-unit.json`). Not run on macOS. A `hiberfil.sys` header that is neither zeros nor a listed signature is also `hibernated` (fixture `hiber-unknown`, M3 audit F-05; passes in the clean-tree run cited by the commit that adds it). |
| 3.2 | Policy unit tests cover every row of the table in ARCHITECTURE.md section 3.2, and a test proves the option builder cannot emit `recover` or `remove_hiberfile`. | `U-POL-*`. Met per T-M3-03 (9ec3d84): `U-POL-TABLE`, `-PROP`, `-NOBAN`, `-EVIDENCE`, `-FAILCLOSED`, `-FLAGS`, `-GATE-JC`, `-GATE-REPAIR`, `-WARN` pass in `ctest` (H, A); the `mirror_split` row (refuse) was added with ADR-021 and passes. The `repair --sync-mirror` gate (`U-POL-SYNCMIRROR`) belongs to T-M4-16 and criterion 4.9. No result file under `tests/results/` yet. |
| 3.3 | Functional suite passes in the VM: create, read, write, append, truncate (shrink, extend), rename (same dir, cross dir, overwrite), delete, mkdir/rmdir, nested depth 32, 10,000 files in one directory. | `I-FUNC-*`, 100 percent pass. Met per T-M3-05 (90b8172, results f8a57c3), repeated with the current engine: `I-FUNC-01..08`, `I-FUNC-DIR-01..03` and `I-INT-*` pass in B and A (`tests/results/2026-11-16-85b2799-B.json`, `tests/results/2026-11-16-85b2799-A.json`). |
| 3.4 | Names: Unicode (NFC, NFD, emoji, CJK, RTL), 255-unit names, case-only differences, Windows-forbidden names refused with a defined errno; normalisation-only pairs written on Linux (U22). Observed limits recorded as N13 to N15 (ADR-023). | `I-NAME-01..06`, `I-NAME-08`, `I-NAME-U22`. Met per T-M3-05 (90b8172; `docs/spikes/M3-names.md`): `I-NAME-01..06` and `-08` pass in B and `I-NAME-01`, `-02`, `-04..-06` in A (`tests/results/2026-11-16-85b2799-B.json`, `tests/results/2026-11-16-85b2799-A.json`); `I-NAME-U22` is in `tests/results/2026-11-14-90b8172-host.json`. |
| 3.5 | Large file > 4 GiB and sparse file round-trip with equal hashes; allocated size of the sparse file reported. | `I-BIG-*`. Met per T-M3-09 (bced1be; `docs/spikes/M3-readpath-big.md`): 4 GiB + 1 and 5 GiB files write, update, truncate and hash equal after remount (`I-BIG-02`, `-03`, B, `tests/results/2026-11-15-bced1be-B.json`); sparse files made by `ftruncate` keep their holes (`I-BIG-SPARSE-01..02`, B and A). The allocated size reported is `st_blocks` (64 KiB units), equal to the on-disk compressed size from `ntfsinfo -F`. Limits recorded as N22 (a write past EOF without `ftruncate` is dense). Compressed files made on Linux read back equal and accept updates (`I-BIG-COMP-01`). |
| 3.6 | Timestamps. (a) mtime, ctime and atime preserved across remount within NTFS resolution (100 ns), equal to the on-disk values. (b) Creation time stored correctly on disk after patch 0008 (ADR-024); not shown to macOS (`st_birthtime` 1970-01-01, limitation N17, R-09). Other limits recorded as N17 to N19. | `I-META-01..07`. (a) met per T-M3-06 (6d22009; `I-META-01`, `-02`, `-03` in B and A, `docs/spikes/M3-metadata.md`); the disk is read by decoding the MFT, not by a Linux mount of the same image. (b) met per T-M3-22 (patch 0008): the creation time is stored correctly on disk; `I-META-01..07` pass in B and A (`tests/results/2026-11-15-de07a8a-A.json`, `tests/results/2026-11-15-de07a8a-B.json`; again in `tests/results/2026-11-16-85b2799-A.json` and `tests/results/2026-11-16-85b2799-B.json`). Before the patch every create stored the raw seconds (1601). |
| 3.7 | xattr set/get/list/remove and Finder-style copy (`cp -c`, `cp -p`, `ditto`, `copyfile(3)`) pass with `streams_interface=openxattr` (ADR-012); xattr names with `:` (Finder tags, comments) are stored after patch 0009 (ADR-025); limits recorded as N20 (an all-zero FinderInfo reads as `ENOATTR`; a resource fork stops `cp -p` off the volume). | `I-XATTR-01..09`, `I-XATTR-A1`. Met per T-M3-08 (6e6a8ec, results b799d65); the `:` names are met per T-M3-23 (patch 0009): `I-XATTR-05`, `-06` in `tests/results/2026-11-15-6e2b176-B.json` and `I-XATTR-09` in `tests/results/2026-11-15-b290d5c-host.json`. |
| 3.8 | Reads at EOF, across EOF and of a file truncated to zero never return `EIO`. | `I-READ-*`. Met per T-M3-07 (bced1be; `docs/spikes/M3-readpath-big.md`): `I-READ-01..07` pass in B (`tests/results/2026-11-15-bced1be-B.json`) and the Linux reference in A; reads at and past EOF never reach the worker (ARCHITECTURE.md section 4.2). |
| 3.9 | Crash-consistency sweep on Linux: for at least 500 cut points over 5 workloads, every cut point either passes (the image mounts read-only afterwards, `ntfsfix -n` exits 0, and every file that was synced before the cut has the right hash) or is a classified `mirror_split` (the three-part rule of TEST_STRATEGY.md section 6). Gate: controls 10 of 10, zero unclassified failures, zero broken claims, zero workload hangs; `mirror_split` and `walk_dirty` counts reported, not pinned. | `S-CRASH-*` (`tests/stress/crashsweep/run.sh --mode full`). Any failure is triaged by the senior reviewer and an upstream report is drafted and listed in `docs/UPSTREAM_REPORTS.md`; filing it is an owner action (amended 2026-11-16, owner decision, M3 audit F-03). Met per T-M3-14 (7174b4b): 550 points, 532 pass, 18 `mirror_split`, 0 unclassified, 0 of 15,626 claims broken, 0 hangs, controls 10 of 10 (`tests/results/evidence/m314/full/summary.json`); triage `docs/spikes/M3-crashsweep-triage.md`. The owner's decision on the classified window is ADR-021 (option C, 2026-11-14). Upstream report drafted 2026-11-16 (with a 64 MiB image that reproduces the refusal on the unmodified release) and listed in `docs/UPSTREAM_REPORTS.md`; filing is an owner action. No result file under `tests/results/` yet. |
| 3.10 | Reference comparison: the same 12 operation scripts run through NTFS-3G on Linux and through this product on macOS give identical tree dumps (paths, sizes, hashes, stream names), except the listed expected differences. | `C-REF-*`. Met (T-M3-15, 9cf6921): `C-REF-*` pass with expected differences ED-01, ED-02, ED-04..ED-09 (`tests/compatibility/expected-differences.md`). |
| 3.11 | Fuzz harness runs 1 CPU-hour on the probe and 1 CPU-hour on mount-and-walk with ASan and UBSan; no crash in project code; engine findings listed, with security findings reported to upstream and, where they reach the product, fixed in the patch series until upstream does (ADR-026); other reports drafted and listed in `docs/UPSTREAM_REPORTS.md`, filing them is an owner action (amended 2026-11-16, owner decision, M3 audit F-03). | `F-*` logs. Met for project code (T-M3-16, e82732b): F-PROBE 3601 s and F-MOUNT-WALK 3603 s, no crash in project code. Engine findings F1-F5 listed (F6 and F7 added later, see below) in `tests/fuzz/TRIAGE.md`. Filed 2026-11-16 as private GitHub security advisories: F3 GHSA-g3h3-7rhv-rrmq, F4 GHSA-vp2x-xjmj-x4x2, F1 GHSA-r4cv-86xq-37qj. Carried fixes 0010 to 0013 (ADR-026, T-M3-25; 0013 fixes F6, found in review), regression ctests `fuzz.findings.F1`, `F3`, `F4`. F2 and F5 (leaks) drafted as public issues and listed in `docs/UPSTREAM_REPORTS.md`. Re-run 2026-11-16 on the engine with 0010 to 0013 (M3 audit F-10; evidence `tests/results/evidence/m316/`): F-PROBE 3601 s, 3,722,680 executions, and F-MOUNT-WALK 3601 s without `--skip-security`, 2,014,880 executions in one process, no restart; no crash, oracle failure or timeout in project code or the engine. The leak replay found one new engine leak (F7, `$AttrDef` inode in `ntfs_device_mount()`), recorded in `tests/fuzz/TRIAGE.md`. |
| 3.12 | Session journal unit tests pass, including crash between steps (simulated by killing the process at each step). | `U-JRN-*`. Met per T-M3-13 (9ec3d84): `U-JRN-*` and `U-JRN-NAME-01` pass in `ctest`; 42 `SIGKILL` points each leave the old or the new state. No result file under `tests/results/` yet. |
| 3.13 | `ntfsmac-volmark` sets and clears only `VOLUME_IS_DIRTY`, writes nothing but the two copies of the `$Volume` record (no `$TXF_DATA` fix-up), refuses every unsafe fixture and a wrong expected serial or size without writing, and a cut at every write gives exactly the outcome stated in the crash table of ARCHITECTURE.md section 3.6 (ADR-006, ADR-020). | `U-VMK-01..10`. Met (T-M3-12, 6df48d8): `U-VMK-01..10` pass; evidence `tests/results/evidence/m312/final/`. |
| 3.14 | Disk-derived strings: label sanitiser, argv validator and probe-verdict parser (with the per-field grammar and reason codes) pass their unit tests and 1 CPU-hour of fuzzing each with no finding; journal file names come only from the parsed serial (ADR-016). | `U-LABEL-*`, `U-ARGV-*`, `U-VERDICT-01..05`, `F-SANITIZE-*`, `U-JRN-NAME-01`. Met (T-M3-19, 85d6bc2): unit tests pass; `F-SANITIZE-01..03` ran 3600 s each in Environment A (libFuzzer, ASan+UBSan) with no finding. Re-run 2026-11-16 (M3 audit F-10; evidence `tests/results/evidence/m319/`): `F-SANITIZE-01..03` 3601 s each, 286,328,494 (verdict), 38,189,056 (label) and 18,696,629 (display) executions, no finding. `U-VERDICT-04` round-trips the probe's own writer; running every fixture's real probe output through the parser is a follow-up. |
| 3.15 | Patch 0006 writes `S` at mount, every injected device write, sync, close and unmount error exactly once as `E`, a failed drive flush as `W flush` (ADR-014, ADR-022), and `U 0` only after a successful `ntfs_umount`; the channel descriptor is `FD_CLOEXEC`; nothing changes without `NTFSMAC_ERRFD` (ADR-018). | `I-ERR-01..07`. Met per T-M3-18 (b290d5c, results 21922b9), repeated with the current engine: `I-ERR-01..05` and `-07` pass in A, `I-ERR-03`, `-05`, `-06` and `-07` in B (`tests/results/2026-11-16-85b2799-A.json`, `tests/results/2026-11-16-85b2799-B.json`). The worker always runs in the foreground (`no_detach`, M3 audit F-01). |
| 3.16 | Ownership and permissions: every file and directory reports the console uid and gid and modes 0644 and 0755 (`fmask=0133`, `dmask=0022`); `chmod` and `chown` outcomes are recorded, consistent, and change no NTFS ACL or attribute; the execute-bit limitation (N9) is demonstrated or corrected; the access of another local account is recorded (N10, N16); the opt-in `permissions`/`usermapping` path passes a smoke test (ADR-012). | `I-PERM-01..07`. Met per T-M3-20 (528da34, results ff7c35b): `chmod`/`chown` succeed with no effect; N9 refuted and corrected (a 0644 binary runs in B; `EACCES` in A); another account has full access, also with `permissions`; smoke passes in A and B. |
| 3.17 | Sync path: on a buffered device node every worker sync point that reaches a dirty device, and the unmount, issues `fsync` then `DKIOCSYNCHRONIZE` (patch 0007, ADR-022); the image file keeps upstream's `F_FULLFSYNC`; raw against buffered node and the `sync` option cost are recorded (ADR-014). | `I-SYNC-01..02`: unpatched path traced by T-M3-10 (`F_FULLFSYNC` fails with `ENOTTY` on every node, raw node does not mount, `sync` costs 88 to 94 percent; `docs/spikes/M3-sync.md`); patched path by T-M3-21. Met per T-M3-21 (e4b883d, results 4d96395): `I-SYNC-01..02` pass in B (`tests/results/2026-11-15-e4b883d-B.json`, again in `tests/results/2026-11-16-85b2799-B.json`); the raw node and the `sync` cost are recorded by T-M3-10. Real drives: R-30, Environment C. |

**Exit gate M3** (passed 2026-11-16, `docs/audits/M3.md` section 0): 3.1 to 3.17 pass; independent audit (T-M3-17) of probe, policy, sanitiser, patches 0004/0006/0007/0008/0009 and the dirty-marker ordering finds no open data-loss issue. When 3.13 passes, the coordinator enables the marker step and updates D3 in ARCHITECTURE.md section 9.

### M4 macOS integration

| # | Acceptance criterion | Measured by |
|---|---|---|
| 4.1 | Attaching an NTFS disk image in the VM results in an automatic mount within 10 s, in the mode the policy table requires, for each fixture class. | `I-DMN-01..08`. |
| 4.2 | The worker runs as the console user, not root; the probe as `nobody`; verified with `ps`. | `I-DMN-09`. |
| 4.3 | Unmount through `ntfsmac unmount`, `umount`, `diskutil unmount` and Finder eject (AppleScript) each end with: the positive clean-session proof (`S rw`, `U 0`, no `E`, worker exit 0), journal entry gone, mount point removed, hashes intact on remount. Amended 2026-11-19 when the M4 gate was closed: `diskutil unmount` is a known limitation of the macFUSE 5.5.0 FSKit mount on macOS 27 (it answers "failed to unmount" with no change to the session, also on a plain NTFS-3G mount without the daemon; evidence `tests/results/evidence/m4-11/diskutil_unmount-without-daemon.txt`), recorded as R-37 and reported upstream as a draft; the other three paths are required. | `I-DMN-10..13` (I-DMN-11 is a KNOWN-FAIL that must match exactly rc 1 and "failed to unmount"). |
| 4.4 | Killing the worker, killing the daemon, and force-detaching the image each leave the journal entry in place, and the next attach mounts read-only with the documented reason. | `I-DMN-14..16`. |
| 4.5 | Passive mode: with a dummy third-party NTFS bundle present, no dissent is issued and no automount happens. | `I-DMN-17`. |
| 4.6 | Developer installer installs, `ntfsmac doctor` is green, uninstaller removes every installed path (list compared to a manifest). | `I-PKG-01..02`. |
| 4.7 | Finder: volume visible on the desktop and sidebar, copy of a 1,000-file tree in and out with equal hashes. | `I-FND-01..02` (scripted with `osascript`; screenshots stored). Met 2026-11-20: `dmn_vm.sh --finder-base finder` in a clone of `ntfsmac-golden-finder` (`vm/macos/provision-finder-base.sh`; the Automation and screen-capture approvals are given once there, because the click was lost in attended suite runs, `docs/runbooks/finder-4.7.md`), 21 checks pass, `I-FND-01..04`; the screenshots show the volume on the desktop and in the sidebar under the system name `macFUSE Volume` (U14); every SHA-256 of the 1,000 files equal in and out. Evidence `tests/results/evidence/m4-gate/finder/2026-11-20/`. |
| 4.8 | Hostile labels never change the worker options or the mount path. | `I-DMN-18`. |
| 4.9 | Journal clearing and repair follow ADR-017, ADR-019 and ADR-021: `journal-clear`, evidence rule (both settings), `repair --clear-dirty`, `repair --sync-mirror`, each refused without the peer checks and the administrator prompt; the dirty marker is set during `rw` sessions and cleared only after a clean one; a failing volmark gives `ro`; `repair --sync-mirror` writes only the differing `$MFTMirr` records. | `I-DMN-19..22`, `I-DMN-27`. |
| 4.10 | A probe stub that reports `clean` for unsafe fixtures causes no write; a device write error, a missing `S` or `U` record, a broken or overflowing channel, or a daemon that died during the session each mark the session unclean and suppress the clean-unmount report; a device swapped between probe and mount, or mounted by another driver, never gets an `O_RDWR` descriptor (ADR-020); a worker that hangs during the mount cannot stall the daemon (section 4.1 step 8). | `I-DMN-23`, `I-DMN-24`, `I-DMN-25`, `I-DMN-26`. |
| 4.11 | Race detection: the daemon's logic modules (state machine, control-protocol handler, journal, session) run under ThreadSanitizer with concurrent drivers and report no race. Kernel, FSKit and Disk Arbitration races are out of scope for this check and are covered by the stress suites. | `U-TSAN-01..02`. |

**Exit gate M4** (passed 2026-11-20, `docs/audits/M4.md` section 0): 4.1 to 4.11 pass in the VM; audit T-M4-12 signed. Items that the VM cannot show (real USB insertion) are listed for M5 hardware validation.

### M5 Automated validation

| # | Acceptance criterion | Measured by |
|---|---|---|
| 5.1 | Whole suite (unit, integration, compatibility, stress) runs from one command per environment and writes one result file. | `scripts/test-all.sh --env A|B`. |
| 5.2 | Soak: 6 hours of mixed workload in the VM, zero hash mismatches, worker RSS growth below 10 percent after the first hour. | `S-SOAK-01`. |
| 5.3 | Parallel: 16 writer processes for 30 minutes, zero mismatches, no hang longer than 60 s. | `S-PAR-01`. |
| 5.4 | `leaks` on the worker after the functional suite reports zero leaks from project patches; engine leaks listed. | `S-LEAK-01`. |
| 5.5 | Low space: filling the volume gives `ENOSPC`, no mismatch in pre-existing files, volume clean after unmount. | `S-NOSPC-01`. |
| 5.6 | Performance report with sequential, random, small-file, directory-listing numbers for this product (VM), NTFS-3G on Linux (same image, same VM host), and CPU and memory use. Regressions above 2x against the Linux reference are explained. | `P-*`, `docs/PERFORMANCE.md`. |
| 5.7 | Full local CI run (`scripts/ci-local.sh`, TEST_STRATEGY.md section 9) green for Environments A and B and the host build. | Result file under `tests/results/` that covers the gate commit by the rule "result for the exact commit" in TEST_STRATEGY.md section 10. |
| 5.8 | Environment C protocol executed on disposable media: USB insert, read/write, eject, unplug during write, Windows `chkdsk` after each scenario. | `docs/HARDWARE_TEST_PROTOCOL.md` results, signed by the human. |

**Exit gate M5:** 5.1 to 5.7 pass. 5.8 passes, or is recorded as "not done" and the release is labelled "VM-verified only, not production-ready" (brief section 9).

### M6 Packaging

| # | Acceptance criterion | Measured by |
|---|---|---|
| 6.1 | `packaging/build-pkg.sh` produces `ntfs-macos-<version>.pkg` from a clean checkout with pinned dependencies. | Script exit 0 in a fresh VM clone. |
| 6.2 | Two builds from the same commit give byte-identical binaries, or the differences are listed and explained. | `scripts/repro-check.sh`. |
| 6.3 | Install and uninstall tested on a fresh VM clone; `pkgutil --files` matches the manifest. | `I-PKG-03..04`. |
| 6.4 | Signed and notarized package passes `spctl -a -t install` (only if credentials exist; otherwise recorded as unsigned per ADR-011). | Command output. |
| 6.5 | Source release archive contains this repository, the NTFS-3G tarball and the patch series (GPL obligation; required before any binary is distributed, ADR-015). | `scripts/make-source-release.sh` + checksum file. |
| 6.6 | `docs/INSTALL.md` and `docs/LIMITATIONS.md` exist; limitations include N1 to N5 and N9 to N23 from ARCHITECTURE.md section 9 (the verbatim rule there). | Audit check. |
| 6.7 | Independent audit of the installer scripts that run as root, the package contents and the uninstall manifest. | `docs/audits/M6.md` (T-M6-06). |

**Criterion 6.4, owner decision 2026-11-27:** recorded as "complete, unsigned" (ADR-011). No Developer ID credentials exist, so the package is unsigned and not notarized (the installed programs carry ad hoc signatures only); `packaging/sign-and-notarize.sh` stays unrun until H8 is done. The M6 gate passed at `811c186` on that basis (`docs/audits/M6.md` section 11).

### M7 Release readiness

| # | Acceptance criterion | Measured by |
|---|---|---|
| 7.1 | Independent review of every change to the data path, probe, policy and daemon privilege code since M3. | `docs/audits/M7.md`. |
| 7.2 | Zero open findings with severity "data corruption" or "privilege escalation". | Risk register and issue list. |
| 7.3 | `docs/RELEASE_READINESS.md` has a row for every Definition-of-Done item with status and evidence link. | Document. |
| 7.4 | Full suite re-run on the release commit. | Result file that covers the release commit by the same rule (TEST_STRATEGY.md section 10). |

## 3. Pinned dependencies

`third_party/deps.lock` is the single source of truth. Format: one line per artifact, `name version url sha256`.

| Dependency | Version | Source | Integrity |
|---|---|---|---|
| NTFS-3G + ntfsprogs | 2026.9.28 | Tarball `ntfs-3g_ntfsprogs-2026.9.28.tgz` linked from https://github.com/tuxera/ntfs-3g/releases/tag/2026.9.28 (hosted on tuxera.com) | SHA-256 published on the release page: `350d9415c59f7c3fa74e23985ad2d56423c6a168337368f672e2e362d8f295c8` [V:S10]. T-M1-02 re-reads the page and confirms the digest before pinning. |
| macFUSE | 5.5.0 (minimum and tested version) | https://github.com/macfuse/macfuse/releases/tag/macfuse-5.5.0 | Not bundled. For the VM: download once, record the SHA-256 in `deps.lock` (trust on first use), and require `pkgutil --check-signature` to show a valid Developer ID Installer signature and notarization before install. The expected signer identity is recorded in `deps.lock` at first verification: `Developer ID Installer: Benjamin Fleischer (3T5GSNBU6W)`, pinned in T-M2-02. |
| libfuse (v2) / libfuse3 3.18.3 | as shipped inside macFUSE 5.5.0 [V:S1] | macFUSE package | Covered by the macFUSE check. |
| CMake | >= 3.28 | Homebrew | Version check in `scripts/bootstrap.sh`. |
| Ninja, pkgconf | any current | Homebrew | Version recorded in build log. |
| tart | version chosen in T-M1-04 | Decided in T-M1-04 (the Homebrew tap name is [U11]) | Version pinned in `vm/macos/versions.env`. |
| macOS guest image | macOS 27.x, exact tag and digest chosen in T-M1-04 | OCI image | Digest pinned in `vm/macos/versions.env`. |
| Linux base image | `debian:13-slim` by digest | Docker Hub | Digest pinned in `vm/linux/Dockerfile`. |
| Fuzzing | clang libFuzzer (in the Linux image) | distribution package | Version in image. |

Rules: no dependency is fetched at build time without a checksum; updating a pin is its own commit with a full Environment A run; a NTFS-3G security release triggers a pin update task within one working session.

## 4. Sequencing

```
M1 groundwork ──> M2 prototype (backend gate) ──> M3 correctness ──┬─> M5 validation ──> M6 packaging ──> M7
                                                  └─> M4 integration ┘
```

M3 and M4 run in parallel after the M2 gate: M3 work is in `src/probe`, `src/policy`, `src/journal`, `tests/`, `third_party/patches`; M4 work is in `src/daemon`, `src/cli`, `integration/`, `packaging/`. The shared contract is `include/ntfsmac/*.h`, frozen by task T-M3-00 before either starts.

## 5. Human actions

| ID | Action | Needed for | Why an agent cannot do it |
|---|---|---|---|
| H1 | Approve installing on the host: `cmake`, `ninja`, `pkgconf` (Homebrew), and the VM tool chosen in T-M1-04. | M1 | Host change; brief requires permission. |
| H2 | Start a container runtime (Docker Desktop daemon) or approve installing Podman/colima. | M1 (Environment A) | Host change. |
| H3 | In the golden macOS VM: enter the admin password for the macFUSE installer and enable the macFUSE file system extension in System Settings (General > Login Items & Extensions [V: T-M2-02]). Done for `ntfsmac-golden`; the approval survives reboot and `tart clone`. | M2 | GUI consent; `pluginkit -e use` is not enough (U3, T-M2-02). One time per golden image. |
| H4 | Withdrawn 2026-11-13: the repository is public and the owner decided on no GitHub-hosted CI and no published binaries for now (ADR-015). Revisit only on the owner's request. | n/a | Owner decision. |
| H5 | Provide disposable NTFS media (one USB flash drive, one USB HDD or SSD) and approve writes to them by serial number. | M5 (Environment C) | Brief: never write to physical media without approval. |
| H6 | Provide a Windows 10/11 machine or VM to run `chkdsk` and to create real hibernated and Fast Startup volumes. | M5 | Licensing and hardware. |
| H7 | Decide how to run hardware tests given Paragon NTFS on the host: a second Mac, an external macOS 27 boot volume, or disabling Paragon in its own settings for the test window. Agents will not disable it. | M5 | Third-party software on the user's machine. |
| H8 | Install full Xcode; join the Apple Developer Program; create Developer ID Application and Installer certificates; store a `notarytool` keychain profile. | M6 (signed release only) | Paid membership and personal credentials. |
| H9 | If the M2 gate fails: choose between the native FSKit port (needs H8 immediately) and the kernel backend as an opt-in mode. | Conditional | Changes project scope and cost. |

## 6. Review plan

| Work | Who |
|---|---|
| All tasks by default | Implementer |
| Reviews marked `I+R` in AGENT_TASKS.md (probe checks, patches 0003/0004/0005/0006/0007/0008/0009 (0001 is build-only; 0002 withdrawn), label sanitiser, verdict grammar and argv validator, control-socket peer checks, daemon session ordering and device binding, stale-mirror repair writer and gate (T-M4-16), sandbox profile, crash-sweep findings, M3/M5/M7 audits) | Independent reviewer, one bounded review each, input limited to the diff and the named design section |
| `ntfsmac-volmark` (T-M3-12) | Done by the senior reviewer |

Expected independent reviews for the whole project: 16 to 20 (20 counted in the AGENT_TASKS.md review summary, including the conditional reviews of T-M2-03b, not needed, and T-M2-05, done). Each is listed in AGENT_TASKS.md so the coordinator can budget them.
