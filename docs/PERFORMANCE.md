# Performance (T-M5-07, criterion 5.6)

<!-- written by hand: criterion 5.6 is blocked on macFUSE 5.5.0. Once unblocked, regenerate with `python3 tests/perf/report.py --a <A result.json> --b <B result.json> --out docs/PERFORMANCE.md`; that replaces everything above "## Explanations" and keeps the entries under it -->

> **Criterion 5.6 is BLOCKED on macFUSE 5.5.0 (owner decision 2026-12-11). It is not met.** Environment B (this product) could not finish a criterion run: after heavy writes the macFUSE 5.5.0 FSKit module stalls for up to hours, and in the last run a stall did not end within the hour the bench waits. So there is no valid comparison of B with A, and no slowdown is stated here.

**VM numbers are not hardware numbers.** Both environments are virtual machines on one physical host; read the ratios, not the absolute values.

## Status

- Criterion run 2, both environments at `c4bc6d2` (clean tree), criterion parameters: 5 repetitions, 1 GiB sequential in 1 MiB blocks, 16,384 random 4 KiB operations, 10,000 small files, pre-built directories of 10,000 and 100,000 entries, the same image in A and B.
- A (NTFS-3G on Linux in Docker): every case passed over 5 repetitions. `P-RAW-LOOP` is a skip by design (the container may not make a loop device).
- B (this product in a macOS 27.2 guest, macFUSE 5.5.0): repetition 1 finished after a stall of 3152 s. Repetition 2 stalled and did not recover; the run was aborted. Every timed B case failed for lack of repetitions, `P-RUN-01` and `P-STALL-01` failed. `report.py` called the comparison invalid (exit 1).
- Criterion run 1 at `58f6687` (2026-12-10) also stalled, for about 52 minutes in repetition 2, and was invalid too (`docs/spikes/M5-perf.md`, section "Criterion run 1 (2026-12-10)").
- What unblocks it: a macFUSE release that fixes the FSKit stall. Then run both environments again with `tests/perf/run.sh` and generate this file with `tests/perf/report.py` (commands in `tests/perf/README.md`).
- Evidence: `tests/results/evidence/perf-macfuse/2026-12-10-c4bc6d2/` (both result files, the bench files, the generated report, the guest state and a sample of the FSKit module during the first stall). Details: `docs/spikes/M5-perf.md`, section "Criterion run 2 (2026-12-10, c4bc6d2)"; the user-facing effect: `docs/LIMITATIONS.md`.

## Stalls in B

| Run | Repetition | Where | What happened | Duration | Recovered |
|---|---|---|---|---|---|
| 1 (`58f6687`) | 2 | remount after `rnd_write` | the remount failed; later phases ran on the stuck volume (small files at 19 files/s instead of 460) | about 52 min (the repetition) | yes, by itself |
| 2 (`c4bc6d2`) | 1 | remount before `dir_10000_list` | "not Appeared after 90 s (state Mounted)"; 4 settle rounds and 3 more failed remounts, then the volume appeared and the group ran again | 3152 s | yes |
| 2 (`c4bc6d2`) | 2 | `seq_write`, then the remount before `seq_read` | the 1 GiB write took 10,109.8 s at 0.101 MiB/s (repetition 1: 6.6 s at 155 MiB/s) with 32,711 s of FSKit module CPU; then the remount failed and the volume did not settle (state Mounted) | 10,110 s of slow writing, then 3599 s of waiting | no: the run was aborted |

During the first stall of run 2 the FSKit module had used about 70 CPU-minutes in 25 minutes, the daemon's unmount child was in state `U` for about 19 minutes, and `fseventsd`, `mds` and Finder were in state `U` too.

## Environment A, all 5 repetitions (`c4bc6d2`)

Median (min..max) over 5 repetitions; CPU is the median per phase. A: NTFS-3G 2026.9.28, Linux 7.0.14-linuxkit, 16 CPUs, 97105 MiB.

| Case | Phase | Unit | Median (min..max) | s per run | Worker CPU s | System CPU s |
|---|---|---|---|---|---|---|
| P-SEQ-01 | Sequential write | MiB/s | 176.0 (163.8..184.7) | 5.819 | 2.58 | 3.84 |
| P-SEQ-02 | Sequential read (cold) | MiB/s | 2963 (2577..3158) | 0.346 | 0.11 | 0.45 |
| P-RND-01 | Random 4 KiB write | ops/s | 23303 (21822..23659) | 0.703 | 0.21 | 0.36 |
| P-RND-02 | Random 4 KiB read (cold) | ops/s | 40826 (39699..42714) | 0.401 | 0.12 | 0.27 |
| P-SMALL-01 | Small files: create + write | files/s | 6040 (5449..6320) | 1.656 | 0.67 | 1.27 |
| P-SMALL-02 | Small files: stat | files/s | 12125 (11148..13241) | 0.825 | 0.27 | 0.48 |
| P-SMALL-03 | Small files: read (cold) | files/s | 4723 (3989..4801) | 2.117 | 0.68 | 1.48 |
| P-SMALL-04 | Small files: delete | files/s | 8999 (7872..9196) | 1.111 | 0.42 | 0.91 |
| P-DIR-01 | Directory of 10000 entries: readdir (cold) | entries/s | 5854513 (4549073..6174905) | 0.002 | 0.00 | 0.00 |
| P-DIR-02 | Directory of 10000 entries: readdir + stat (cold) | entries/s | 11653 (10140..12150) | 0.858 | 0.27 | 0.51 |
| P-DIR-03 | Directory of 100000 entries: readdir (cold) | entries/s | 6109249 (4504335..6240964) | 0.016 | 0.00 | 0.02 |
| P-DIR-04 | Directory of 100000 entries: readdir + stat (cold) | entries/s | 11853 (10153..12034) | 8.436 | 2.80 | 5.19 |
| P-RAW-01 | Baseline file: sequential write | MiB/s | 2803 (2610..4954) | 0.365 | | |
| P-RAW-02 | Baseline file: sequential read | MiB/s | 4242 (3704..4580) | 0.241 | | |
| P-RAW-03 | Baseline file: random 4 KiB write | ops/s | 37334 (32403..38296) | 0.439 | | |
| P-RAW-04 | Baseline file: random 4 KiB read | ops/s | 46362 (34627..46612) | 0.353 | | |

## Environment B, repetition 1 only (`c4bc6d2`)

**One repetition, not a result and not a valid comparison with A.** The criterion needs 5 repetitions; these are the samples of repetition 1 of the aborted run. The four directory phases ran right after the stall of 3152 s, on a volume that had just recovered. B: NTFS-3G 2026.9.28, macOS 27.2 arm64, macFUSE 5.5.0, 4 CPUs, 8192 MiB. `Module` is the CPU of the macFUSE FSKit module processes.

| Case | Phase | Unit | Rate | s | Final fsync s | Worker CPU s | Module CPU s | System CPU s |
|---|---|---|---|---|---|---|---|---|
| P-SEQ-01 | Sequential write | MiB/s | 155.3 | 6.592 | 0.012 | 0.99 | 0.70 | 5.31 |
| P-SEQ-02 | Sequential read (cold) | MiB/s | 100.5 | 10.189 | | 1.36 | 0.30 | 5.60 |
| P-RND-01 | Random 4 KiB write | ops/s | 255.2 | 64.205 | 0.151 | 3.11 | 6.89 | 18.19 |
| P-RND-02 | Random 4 KiB read (cold) | ops/s | 1722 | 9.515 | | 1.73 | 3.49 | 7.88 |
| P-SMALL-01 | Small files: create + write | files/s | 373.0 | 26.810 | 0.012 | 5.26 | 19.18 | 46.16 |
| P-SMALL-02 | Small files: stat | files/s | 11118 | 0.899 | | 0.00 | 0.33 | 1.68 |
| P-SMALL-03 | Small files: read (cold) | files/s | 718.5 | 13.918 | | 2.55 | 8.90 | 25.88 |
| P-SMALL-04 | Small files: delete | files/s | 95.6 | 104.565 | 0.001 | 4.96 | 188.15 | 287.32 |
| P-DIR-01 | Directory of 10000 entries: readdir (cold) | entries/s | 408831 | 0.024 | | 0.01 | 0.02 | 0.05 |
| P-DIR-02 | Directory of 10000 entries: readdir + stat (cold) | entries/s | 2851 | 3.507 | | 0.70 | 2.44 | 4.37 |
| P-DIR-03 | Directory of 100000 entries: readdir (cold) | entries/s | 504675 | 0.198 | | 0.05 | 0.17 | 0.28 |
| P-DIR-04 | Directory of 100000 entries: readdir + stat (cold) | entries/s | 1401 | 71.384 | | 7.34 | 136.70 | 157.44 |

Raw-storage baseline in B, repetition 1 (no file system; the buffered device node `disk` is the primary target):

| Target | seq write MiB/s | seq read MiB/s | rnd 4K write ops/s | rnd 4K read ops/s |
|---|---|---|---|---|
| disk (primary) | 196.4 | 115.4 | 266.9 | 7055 |
| rdisk | 3449 | 1976 | 4841 | 7088 |
| file | 7441 | 11021 | 24606 | 615916 |

## Explanations

Each entry is keyed to the run it was written for: `- **phase** (case) [run KEY]: text`. KEY is the run key that `tests/perf/report.py` prints for a pair of results (the first 7 characters of the `git_sha` of A and of B and 8 hex characters of the SHA-256 of the canonical JSON of both result files, `abc1234/abc1234/9f8e7d6c`, so two runs of one commit have two keys). When the report is generated, an entry whose key is not the current run key is printed as "(from run KEY, not re-confirmed)" and does not count as an explanation; `report.py` exits 1 while a phase above 2x has a placeholder or such an entry. To confirm an entry for a run, re-read it against that run's numbers, change the key in its brackets to the printed run key, and generate the report again; that edit goes into a commit that a reviewer sees, and `report.py` also exits 1 for smoke parameters. The four entries below were written about the smoke run (32 MiB, 2 repetitions; `docs/spikes/M5-perf.md`), which has no result file and no commit, so their key is `unkeyed`: they are not confirmed for any criterion run. Criterion run 2 (`c4bc6d2/c4bc6d2/bd8bcd29`) has no entries: its comparison is invalid, and its stalls are described under "Stalls in B" above.

- **seq_write** (P-SEQ-01) [run unkeyed]: Until 2026-11-20 the daemon's tier-0 disk I/O throttled `diskimages-helper` under the image node; fixed with passive disk I/O (docs/spikes/M5-perf.md). Smoke, not criterion: 1.81 MiB/s before, 89 MiB/s after (1.8x below the node). The rest is the FUSE round trip through macFUSE's FSKit module.
- **seq_read** (P-SEQ-02) [run unkeyed]: Same cause and fix (docs/spikes/M5-perf.md). Smoke, not criterion: 2.18 MiB/s before, 56.9 MiB/s after (1.8x below the node, which itself reads far slower than A's image file).
- **rnd_write** (P-RND-01) [run unkeyed]: Same cause and fix (docs/spikes/M5-perf.md). Smoke, not criterion: 95.7 ops/s before, 2009 ops/s after (1.3x below the node); the final `fsync` 4.5 s before, 0.07 s after.
- **rnd_read** (P-RND-02) [run unkeyed]: Same cause and fix (docs/spikes/M5-perf.md). Smoke, not criterion: 62.6 ops/s before, 1834 ops/s after (2.7x below the node); the rest is about 0.5 ms per request through macFUSE FSKit and the worker.
