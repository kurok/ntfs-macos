# Next actions

State on 2026-12-17: M5 gate passed except criterion 5.6. The results are at fd6a0de
(full local CI run at ac5cf2b, host, A and B, plus the criterion runs S-SOAK-01, S-PAR-01, S-LEAK-01,
S-KILL-01..05, S-DISC-01..05 with `--full`, and the fuzz campaign F-CAMPAIGN-01, 8.00 CPU-hours, all signatures
known). Criterion 5.6 (the performance report) is recorded as blocked on macFUSE 5.5.0 (owner decision 2026-12-11):
two criterion runs could not finish in B because the FSKit module stalls after heavy writes; `docs/PERFORMANCE.md`
holds the status, the A numbers and B's one finished repetition.
Milestone 6 passed its gate on 2026-11-27 at 811c186 (`docs/audits/M6.md` section 11).
Milestone 7 (release readiness) started on 2026-12-13: the release audit T-M7-01 at f60507a (`docs/audits/M7.md`) found
11 findings. M7-F01, the one "data corruption" finding (the probe's name walk could skip a directory), is fixed in
PR #108 and re-verified, so criterion 7.2 is met. M7-F02 to M7-F11 are fixed too (PRs #109 to
#113), and so are the three findings of the delta audit of 2026-12-15 (M7-D01 to M7-D03, section 6a). T-M7-03 is done:
the release check passed on the release commit `fc2d047` on 2026-12-17 (section 7 of the audit), so criteria 7.1 to 7.4
are met. The label stays "VM-verified only, not production-ready" (`docs/RELEASE_READINESS.md`).

## Human actions needed (details: docs/IMPLEMENTATION_PLAN.md section 5)

H1, H2 and H3 are done (tools installed, Docker running, tart installed, macFUSE approved in the
current golden VM `ntfsmac-golden`; a rebuilt golden image needs H3 again, `vm/macos/provision-golden.sh` waits for it).

- **H8 (Apple Developer account):** needed only for a signed and notarized release (criterion 6.4, T-M6-02).
  Without it the release is the unsigned package of ADR-011 ("complete, unsigned"). Nothing else in M6 waits for it.
- H5 to H7 (disposable USB media, a Windows machine, how to test with Paragon on the host) are needed for
  criterion 5.8 and T-M5-10 (`docs/HARDWARE_TEST_PROTOCOL.md`); the release stays labelled "VM-verified only"
  until 5.8 passes (brief section 9).

## Blocked on the owner

Decisions that are open. None of them stops the M7 work in the list below.

1. **ADR-028 (Spotlight and Quick Look wait at unmount): Proposed.** Code is on main (647c18f); the owner has not
   accepted it as a product choice. `docs/LIMITATIONS.md` describes it as proposed. Its amendment of 2026-12-22 (how
   the holders are found) is open too; its amendment of 2026-12-23 (`busy` at once when a look at a process fails) is
   accepted.
2. **ADR-002 and ADR-026 amendment for patch 0016 (F9, `INDEX_ROOT.index_block_size`): Proposed.** The patch is on
   main (14241bd) and edits index code, which the scope sentence of ADR-002 excludes unless amended.
3. **Release key fingerprint:** where to publish it at a place that the GitHub account does not control
   (`packaging/README.md`, "Release signing key").
4. **Upstream report drafts are not posted, by owner decision:** NTFS-3G F2, F5, F6, F7, F8, F9, the stale
   `$MFTMirr` report, and the reports for patches 0007 and 0008 (`docs/UPSTREAM_REPORTS.md`). Sending is a human
   act. Two macFUSE reports were posted on 2026-12-11: the stall after heavy writes as macfuse/macfuse#1246, and
   synchronize after every request with directory handles held as macfuse/macfuse#1247.

## Agent tasks ready now

1. Milestone 7 (`docs/AGENT_TASKS.md` section M7, criteria 7.1 to 7.4 in `docs/IMPLEMENTATION_PLAN.md`):
   - **T-M7-02:** done (2026-12-15): M7-F01 to M7-F11 fixed in PRs #108 to #113, M7-F01 re-verified by role E.
   - **T-M7-03:** done (2026-12-17): `docs/RELEASE_READINESS.md` and the release check at `fc2d047`
     (`docs/audits/M7.md` section 7). No agent task of M7 was open then; what remained is listed under "Blocked on
     the owner". Newer work is in item 4.
2. M5 follow-up, blocked: criterion 5.6 is recorded as blocked on macFUSE 5.5.0 (owner decision 2026-12-11). Criterion
   run 1 on 58f6687 lost a repetition to a stall of about 52 minutes; criterion run 2 on c4bc6d2 stalled for 3152 s in
   repetition 1, then in repetition 2 a 1 GiB write ran at 0.1 MiB/s for 2.8 hours and the next remount did not recover
   within an hour, so the run was aborted (`docs/spikes/M5-perf.md`, section "Criterion run 2 (2026-12-10, c4bc6d2)";
   evidence in `tests/results/evidence/perf-macfuse/2026-12-10-c4bc6d2/`). A passed both times. Unblocked by a macFUSE
   release that fixes the FSKit stall: then run A and B again with `tests/perf/run.sh` and generate
   `docs/PERFORMANCE.md` with `tests/perf/report.py` (`tests/perf/README.md`). The pre-built directories (owner
   decision 2026-12-10, `docs/LIMITATIONS.md`) stay. No product code changes.
3. Run `scripts/ci-local.sh --quick` before every push (ADR-015). Packages are built locally and published, if
   at all, only by the owner as a GitHub pre-release.
4. ADR-030, the contract of the control protocol (T-M7-169): accepted on 2027-01-01 with the points a to f. Still to do:
   - **a:** a fixed name for each cause of a `doctor` finding. Before the contract covers `value`.
   - **f:** a member with the facts of the last session, for "may I unplug the disk?". Needs a design first; can
     come later.

   Done: **b**, fixed words in `status` of a failed reply (T-M7-171), and **e**, the full list of the reply members in
   `docs/ARCHITECTURE.md` section 3.4 (T-M7-173), with recorded replies in `tests/replies` (T-M7-172). The first release
   whose daemon answers `version` does not wait for a or f.
