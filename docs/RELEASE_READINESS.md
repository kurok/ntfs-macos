<!-- SPDX-License-Identifier: GPL-2.0-or-later -->
# Release readiness (T-M7-03, criterion 7.3)

This page gives the status and the evidence of every item in the Definition of Done
([PROJECT_BRIEF.md](PROJECT_BRIEF.md) section 9). It is part of the release commit and is written before that commit's
final test run. It therefore says where the result of the run is recorded, not what the result is.

**ntfs-macos is not production-ready.** It has been tested only in virtual machines on disk images, never on a real
drive.

## 1. How to read this page

- **Release commit:** the commit named in [audits/M7.md](audits/M7.md) section 7, "Release check".
- **Release check:** the full-suite result files that cover that commit, listed in the same section 7. A result covers
  a commit by the rule "Result for the exact commit" in [TEST_STRATEGY.md](TEST_STRATEGY.md) section 10.
- **Rule:** an item marked "Depends on the release check" is not met while section 7 is missing, does not record the
  evidence that the item names, or lists a failure for it.
- **VM** means a macOS 27.2 guest with macFUSE 5.5.0 on Apple silicon, with disk images.

What kind of release is possible now:

| Point | State |
|---|---|
| Label | "VM-verified only, not production-ready", until hardware criterion 5.8 passes (exit gate M5 in [IMPLEMENTATION_PLAN.md](IMPLEMENTATION_PLAN.md)) |
| Form | A pre-release that the owner publishes by hand (ADR-015 in [TECHNICAL_DECISIONS.md](TECHNICAL_DECISIONS.md)) |
| Package | Unsigned and not notarized (ADR-011). `SHA256SUMS` is signed with the project's release key |
| Performance | No valid report: criterion 5.6 is blocked on macFUSE 5.5.0 ([PERFORMANCE.md](PERFORMANCE.md)) |

### Evidence that exists, and its age

| Evidence | Commit | Date | Age |
|---|---|---|---|
| Full local CI: [host](../tests/results/2026-11-24-ac5cf2b-host.json), [A (Linux)](../tests/results/2026-11-24-ac5cf2b-A.json), [B (macOS VM)](../tests/results/2026-11-24-ac5cf2b-B.json), and the own stages [host](../tests/results/2026-11-24-ac5cf2b-host-ci.json), [A](../tests/results/2026-11-24-ac5cf2b-A-ci.json), [B](../tests/results/2026-11-24-ac5cf2b-B-ci.json) | `ac5cf2b` | 2026-11-24 | Before the M7 fixes. Replaced by the release check |
| Long criterion runs: [soak, 6 h](../tests/results/2026-11-25-ac5cf2b-B-soak.json), [parallel](../tests/results/2026-11-25-ac5cf2b-B-parallel.json), [leaks](../tests/results/2026-11-25-ac5cf2b-B-leaks.json), [kill](../tests/results/2026-11-25-ac5cf2b-B-kill.json), [disconnect](../tests/results/2026-11-25-ac5cf2b-B-disconnect.json), [fuzz, 8 CPU-hours](../tests/results/2026-11-25-ac5cf2b-A-fuzz.json) | `ac5cf2b` | 2026-11-25 | Before the M7 fixes, see below |
| Package: [I-PKG-01 to -07 logs, checksums](../tests/results/evidence/pkg-release/2026-11-27-811c186/) | `811c186` | 2026-11-27 | Before later changes to the packaging scripts |
| Finder: [I-FND log and screenshots](../tests/results/evidence/m4-gate/finder/2026-11-20/) | M4 gate | 2026-11-20 | The scripted Finder cases do not run in the unattended full suite, see below |
| Audits: [M1](audits/M1.md), [M2](audits/M2.md), [M3](audits/M3.md), [M4](audits/M4.md), [M5](audits/M5.md), [M6](audits/M6.md), [M7](audits/M7.md) | M7: `f60507a` | 2026-12-13 | The M7-F01 fix was re-verified by the auditor role. The later fixes were audited together on 2026-12-15 (M7 section 6a), and what that audit found is fixed |

**The long criterion runs predate the M7 fixes and the NTFS-3G patches 0016 and 0017.** They are planned to be repeated
on the release commit. A repeat counts only if section 7 of the M7 audit records it. Without that record, the newest
long runs are the ones at `ac5cf2b`. The full suite itself runs only short forms of these suites (case ids ending in
`-SHORT`), which do not replace them.

**A pass of the `daemon` stage does not cover Finder.** The unattended suite starts the Finder cases, but the guest has
no permission to control Finder, so `I-FND-01` to `-04` are logged as "NOT RUNNABLE" and the stage still passes
([log at `ac5cf2b`](../tests/results/evidence/2026-11-24-ac5cf2b-B/daemon/dmn.log)). `I-DMN-13` cannot eject through
Finder there either; it then ejects with the `NSWorkspace` call and does run. To cover the Finder cases, run
`dmn_vm.sh --finder-base finder` on the release commit and record it in section 7
([runbook](runbooks/finder-4.7.md)).

## 2. Definition of Done

| # | Item | Status | Evidence | What is missing |
|---|---|---|---|---|
| 1 | It builds successfully for the supported macOS targets. | Depends on the release check | Host, guest and package builds of the release check. Earlier: full CI at `ac5cf2b`; package build at `811c186` ([audits/M6.md](audits/M6.md) section 11). The only target is macOS 27 or newer on arm64 (ADR-009) | The record for the release commit |
| 2 | Read/write mounting works on macOS 27 or newer. | Depends on the release check; then met in VM only | Stages `integration` and `daemon` of Environment B. Earlier: [B at `ac5cf2b`](../tests/results/2026-11-24-ac5cf2b-B.json), macOS 27.2 | A real drive (5.8). No macOS version other than 27.2 has a recorded result in the newest runs |
| 3 | NTFS operations work through standard macOS applications and APIs. | Partly | File API suites in B, repeated by the release check. Finder copy of 1,000 files in and out with equal hashes ([log](../tests/results/evidence/m4-gate/finder/2026-11-20/run.txt)) | `diskutil unmount` fails (R-37). Hard links, file flags, creation time and `fsync` durability are limited (N1 to N5, N17 to N21 in [LIMITATIONS.md](LIMITATIONS.md)). Time Machine was not tried. The Finder run is from 2026-11-20 and the full suite does not repeat it |
| 4 | Automated tests pass. | Depends on the release check | The full-suite result files that cover the release commit. Earlier: no stage failed at `ac5cf2b` ([audits/M5.md](audits/M5.md), gate re-check; two host stages are skips by design) | The record for the release commit. The performance cases (5.6) are outside this suite and have no valid result |
| 5 | Cross-platform data integrity is verified. | Partly | macOS against Linux: `I-INT-*`, `C-REF-*`, hashes equal, in [B at `ac5cf2b`](../tests/results/2026-11-24-ac5cf2b-B.json), repeated by the release check | Windows: no file exchange and no `chkdsk` has been run (`H-USB-01`, `H-USB-02`, `H-NAME-01` in [HARDWARE_TEST_PROTOCOL.md](HARDWARE_TEST_PROTOCOL.md)) |
| 6 | Unsafe filesystem states are handled conservatively. | Depends on the release check; then met in VM only | Probe and volmark suites (A), daemon suite (B), kill and disconnect runs at `ac5cf2b`. M7-F01 (an unsafe volume could probe `clean`) and M7-D03 (a repair could clear the mark of a starting session) are fixed and re-verified ([audits/M7.md](audits/M7.md) sections 0 and 6a) | Volumes really hibernated by Windows (`H-USB-05`), real unplugs (`H-USB-03`, `-04`), a volume Windows has used (`H-NAME-02`) |
| 7 | Installation and removal procedures work. | Depends on the release check; then met in VM only | I-PKG-01 to -06 at `811c186`: 0 failures ([logs](../tests/results/evidence/pkg-release/2026-11-27-811c186/)). Procedure: [INSTALL.md](INSTALL.md) | The packaging scripts changed after `811c186`. The I-PKG cases are not in the full suite: they must be run on the release package and recorded in section 7. I-PKG-08 to -10 have no committed log |
| 8 | No release-blocking corruption or security findings remain. | Depends on the release check | Criterion 7.2 is met: no open finding of class "data corruption" or "privilege escalation" ([audits/M7.md](audits/M7.md) sections 0, 4 and 6a). Fuzz findings: [SECURITY_FINDINGS.md](SECURITY_FINDINGS.md) | A run on the release commit without a hash mismatch. Accepted residual risks are in section 5 |
| 9 | Dependencies, licensing, and limitations are documented. | Met | [deps.lock](../third_party/deps.lock), [LICENSES/README.md](../LICENSES/README.md), [COPYING](../COPYING), [LIMITATIONS.md](LIMITATIONS.md), [INSTALL.md](INSTALL.md), [UPSTREAM_REPORTS.md](UPSTREAM_REPORTS.md); source archive, criterion 6.5 ([audits/M6.md](audits/M6.md) section 11) | Nothing for the documents. Each published package needs its own source archive next to it (R-15 in [RISK_REGISTER.md](RISK_REGISTER.md)) |
| 10 | A reproducible release artifact exists. | Depends on the release check | At `811c186`: two builds, every payload file identical, 3 differences, all with an allowed cause ([i-pkg-07.txt](../tests/results/evidence/pkg-release/2026-11-27-811c186/i-pkg-07.txt)) | `scripts/release-local.sh` and `scripts/repro-check.sh` on the release commit, recorded in section 7. `repro-check.sh` is not in the full suite |

The brief closes with two rules:

| Rule | Status | Where |
|---|---|---|
| Distinguish fully verified functionality from untested or partially implemented features. | Met | Section 3 and the status table in [README.md](../README.md) |
| Do not label the project production-ready solely because it compiles or passes Linux tests. | Met | This page, README.md and LIMITATIONS.md say that it is verified in VMs only |

## 3. Verified, partly verified, untested

"Verified" here means in the VM. Nothing is verified on hardware; one USB stick was tried by hand. The first table follows the README status
table at the time of writing (full suite at `ac5cf2b`). The README table is generated from the newest results, so it
can show a later commit.

| Verified (VM) | Cases | Known limits |
|---|---|---|
| Create, read, overwrite, append, truncate, rename, move, delete | `I-FUNC-*`, `I-READ-*` | |
| Large and sparse files | `I-BIG-*` | N22 |
| Data intact after remount; same on-disk result as NTFS-3G on Linux | `I-INT-*`, `C-REF-*` | |
| Timestamps, attributes | `I-META-*` | N17, N18 |
| Unicode, case-only and Windows-invalid names | `I-NAME-*` | N13 to N15 |
| Ownership and permissions | `I-PERM-*` | N9, N10, N16: not access control |
| Extended attributes, memory mapping, flush and sync | `I-XATTR-*`, `I-MMAP-*`, `I-SYNC-*` | N1 to N3, N5, N20, N21 |
| Daemon: automount, read-only fallback, unmount, crash recovery | `STAGE-B-DAEMON` | |
| Soak, parallel writers, leaks, full volume, kill, disconnect | `S-*` | Long runs predate the M7 fixes (section 1) |

| Partly verified | What is verified | What is not |
|---|---|---|
| Finder | Volume visible, copy in and out, in the VM on 2026-11-20 | Real drives (`H-FND-01`); the scripted cases do not run in the unattended full suite |
| Unmount | `ntfsmac unmount` and `umount` in the full suite; Finder eject on 2026-11-20 (`I-FND-04`) | `diskutil unmount` fails with macFUSE 5.5.0 (R-37) |
| Spotlight and Quick Look wait at unmount (ADR-028) | Unit tests with stand-ins | Not reproduced with a running indexer |
| Package | I-PKG-01 to -07 at `811c186` | The scripts as changed since; a signed and notarized package |
| Very large directories | Listing a prepared directory of 100,000 entries (one finished repetition of the performance run) | Creating 100,000 entries through macFUSE stalls |
| Performance | Linux reference: 5 repetitions; macOS VM: 1 of 5 | Criterion 5.6; no comparison is valid |
| Fuzzing | Probe, read-only mount and walk, sanitisers, control parser | NTFS-3G write paths: no such target exists ([SECURITY_FINDINGS.md](SECURITY_FINDINGS.md) section 1) |

| Untested | Case or source |
|---|---|
| Any physical drive (only mount and Finder eject were tried, with one USB stick, by hand): insert, eject, unplug, sleep and wake | `H-USB-01` to `H-USB-04`, `H-USB-06` |
| Windows: `chkdsk`, files exchanged with Windows, real hibernation and Fast Startup, BitLocker disks | `H-USB-01`, `-02`, `-05`, `-07` to `-11`, `H-NAME-01`, `-02` |
| Whether a flush reaches the medium of a real drive | `H-SYNC-01`, R-30 |
| Probe time on a real spinning disk or SSD | `H-PERF-02`, N23 |
| Logout and fast user switching with a mounted volume | [LIMITATIONS.md](LIMITATIONS.md), "A drive connected before login" |
| Time Machine | [LIMITATIONS.md](LIMITATIONS.md), introduction |

Not supported by design: Intel Macs (ADR-009) and macOS before 27.

## 4. Milestone criteria not met, deferred or amended

| Criterion | Status | Reason and decision |
|---|---|---|
| 5.6 Performance report | **Not met, blocked** | The macFUSE 5.5.0 FSKit module stalls after heavy writes, so no VM run could finish. Owner decision 2026-12-11 ([PERFORMANCE.md](PERFORMANCE.md)). Unblocked by a macFUSE release that fixes the stall |
| 5.8 Hardware protocol | **Not done** | Needs disposable drives, a Windows machine and a Mac without another NTFS driver (H5 to H7 in [NEXT_ACTIONS.md](../NEXT_ACTIONS.md)). Exit gate M5 allows this only with the label of section 1 |
| 6.4 Signed and notarized package | **Complete, unsigned** | No Developer ID credentials. Owner decision 2026-11-27 ([audits/M6.md](audits/M6.md) section 11, ADR-011) |
| 3.9, 3.11 Upstream reports of M3 | **Met as amended** | Filing the NTFS-3G reports is an owner action, owner decision 2026-11-16 ([audits/M3.md](audits/M3.md) F-03); the drafts are in [UPSTREAM_REPORTS.md](UPSTREAM_REPORTS.md) |
| 4.3 Unmount paths | **Met as amended** | `diskutil unmount` is an accepted known limitation, amended 2026-11-19 (R-37) |
| 7.4 Full suite on the release commit | **Depends on the release check** | [audits/M7.md](audits/M7.md) section 7 |

The other criteria of M1 to M6 are recorded as met in the gate audits, and 7.1 and 7.2 in the M7 audit.

## 5. Before a public release, and known limits

### Owner actions

| Action | Needed for | Source |
|---|---|---|
| Run and sign the hardware protocol (5.8), with `H-NAME-02`: a volume that Windows has used must still mount read/write | Removing the "VM-verified only" label. A pre-release can go out without it, with the label | [HARDWARE_TEST_PROTOCOL.md](HARDWARE_TEST_PROTOCOL.md) sections 9 and 12 |
| Publish the fingerprint of the release key at a place the GitHub account does not control | A first-time user cannot verify the key until then | [packaging/README.md](../packaging/README.md) "Release signing key", [INSTALL.md](INSTALL.md) |
| Accept or reject ADR-028 (wait for Spotlight and Quick Look at unmount) | The code is in the product, the decision is still Proposed | [TECHNICAL_DECISIONS.md](TECHNICAL_DECISIONS.md) ADR-028 |
| Accept or reject the ADR-002 and ADR-026 amendment (patch 0016) | The same | [NEXT_ACTIONS.md](../NEXT_ACTIONS.md) |
| Optional: Apple Developer account (H8) | A signed and notarized package | ADR-011 |

The release check, the I-PKG cases and the reproducibility check on the release commit must also be recorded first
(section 2, items 1, 2, 4, 6, 7, 8 and 10). The first release from a commit that has the `version` request (T-M7-167)
is the first one under the contract of ADR-030, so it also needed the points b and e of that ADR (T-M7-169). Both are done
(T-M7-171, T-M7-173), and so is point a (T-M7-178); point f stays open and does not hold up a release. Passing 5.8 alone does not make the
product production-ready: 5.6 and the limits below stay open.

### Top known limits

| Limit | Effect | Source |
|---|---|---|
| macFUSE 5.5.0 stalls after heavy writes | The volume can be very slow for an hour or more and an eject may not finish. Do not unplug while it runs. Reported as macfuse/macfuse#1246 | [LIMITATIONS.md](LIMITATIONS.md), [UPSTREAM_REPORTS.md](UPSTREAM_REPORTS.md) |
| Very large directories are slow | Creating tens of thousands of entries can stall. Reported as macfuse/macfuse#1247 | the same |
| No journal replay; limited durability | Power loss or an unplug can lose or damage recent changes, and on some devices synced data too. The next mount is read-only, or refused until a repair | N1 to N5, N11, N12, R-04, R-33 |
| Memory-mapped writes | Up to about 30 s of changes can be lost without an error if the NTFS process stops | N21 |
| Names not in NFC form (ADR-023) | The whole volume is mounted read-only until the files are renamed elsewhere | N15 |
| Modes are not access control | Every local account can read and change every file on a mounted volume | N10, N16 |
| Spotlight or Quick Look holds files | A Finder eject is refused as busy; `ntfsmac unmount` waits up to about 72 s | LIMITATIONS.md, ADR-028 |
| `diskutil unmount` and Disk Utility's Unmount fail | Nothing is lost. Use `ntfsmac unmount`, `umount` or Finder | R-37 |
| Very many files or directories | The safety check can run out of time; the volume is then read-only | N23 |
| A compromised NTFS process | It is sandboxed, but can still ask macFUSE for a second mount as the user | [RISK_REGISTER.md](RISK_REGISTER.md) "R-07 notes" |
