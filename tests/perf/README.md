# Performance benchmarks (T-M5-07, criterion 5.6, `P-*`)

One tool, `bench.py` (Python 3.6+, standard library only), used identically in Environment A (NTFS-3G on Linux, the
reference) and Environment B (this product in a clone of `ntfsmac-golden`). Entry point (not a stress entry, no `ENVS`
file, so `scripts/test-all.sh` does not run it):

```
sh tests/perf/run.sh --env A --out DIR --save-image IMG        # first call: makes the image, keeps it
sh tests/perf/run.sh --env B --out DIR --image IMG [--deps-tar FILE]   # same image bytes, needs a VM slot
python3 tests/perf/report.py --a A-DIR/result.json --b B-DIR/result.json --out docs/PERFORMANCE.md
```

`run.sh` records the commit and the state of the tree in `DIR/provenance.txt` before it makes or copies anything, and the
result names that commit. When HEAD moved or the tree changed during the run, or the record is missing, the result is
dirty and the note of its first case says why; `report.py` then calls the comparison invalid.

`--smoke` selects reduced parameters (32 MiB, 1,000 random ops, 200 small files, 1,000 entries, 2 repetitions). The
defaults are the criterion run: 5 repetitions, 1 GiB sequential in 1 MiB blocks (fsync at the end), 16,384 random 4 KiB
reads and writes over a 1 GiB file, 10,000 small files of 4 KiB, directories of 10,000 and 100,000 entries.

## Pre-built directories (owner decision 2026-12-10)

The directories of the directory phases are part of the image. When `run.sh` makes the image (no `--image`), it runs
`env_a.sh make-image` in the container: `mkntfs`, a mount through the same NTFS-3G hook as the benchmark, then
`bench.py make-dirs`, which writes `perfdirs/dirN` at the root of the volume with N empty files for every size in
`--dir-entries` (smoke: 1,000; criterion: 10,000 and 100,000; the names `e0000000`, `e0000001`, ... of `dir_names()`), and
an unmount that waits for `ntfs-3g` to exit. Only then is the image copied out (`--save-image`), hashed and given to
A; B gets the saved file. So the image SHA-256 is the same for A and B, and both list the same on-disk directories.
Measured once, `env_a.sh make-image 1536 10000,100000` took about 19 s in the container; its messages are in `image.log` of the result directory.

The phases `dir_N_list` and `dir_N_stat` only read these directories: no create, no unlink, no rmdir, so every
repetition and both environments see the same content. The listing check still compares every name. A missing
directory (an image made before this change, or another `--dir-entries`) fails the phase with a message that says so;
the directory is never made in the run. The result records the mode (`dirs_mode` in the parameters: `prebuilt`), and
`report.py` calls the comparison invalid when A and B differ in it. The criterion needs `prebuilt`.

`--dirs-in-run` (of `run.sh` and `bench.py`) is the old way, for diagnosis and for a volume made elsewhere (the
hardware protocol, H-PERF-01, runs on a volume formatted on Windows); it is not the criterion run: the files are made in `perfbench/dirN`
before the timed phases and removed after them, untimed (`dirN setup`, `dirN teardown` on stderr). With macFUSE 5.5.0
making 100,000 entries this way stalls in B (`docs/LIMITATIONS.md`); that is recorded as a known limitation, not measured.

## Remount stalls in B (owner decision 2026-12-10)

On macFUSE 5.5.0 a remount in B can stall after a heavy write phase: the unmount does not finish and the hook fails with
"not Appeared after 90 s (state Mounted)". It was seen twice before criterion run 2. In the first smoke check on 2026-12-10 (after
`seq_write`) the unmount was still blocked 30 minutes later; no recovery was recorded. In criterion run 1 on 58f6687
(after `rnd_write` of repetition 2) the volume came back by itself: that repetition took about 52 minutes (wall 405 s to
3498 s), the other four about 26 minutes together (`docs/spikes/M5-perf.md`, section "Criterion run 1 (2026-12-10)";
`docs/LIMITATIONS.md`). Criterion run 2 on c4bc6d2 stalled twice more: in repetition 1 the volume came back after
3152 s; in repetition 2 it did not settle within 3599 s and the run was aborted (`docs/spikes/M5-perf.md`, section
"Criterion run 2 (2026-12-10, c4bc6d2)"). Criterion 5.6 is therefore recorded as blocked on macFUSE 5.5.0 (`docs/PERFORMANCE.md`).
It does not depend on `dir_100000_stat`. The bench waits it out and repeats the work:

- A phase group is one call of `seq`, `rnd`, `small`, `dirN` or one baseline target, for one repetition.
- A stall: the mount hook fails in a group (mount, remount, unmount or pids fails or does not return within 1800 s,
  prints no mount point, or the volume is not mounted when a phase starts or when a group's untimed setup is about to
  write: `rnd` before it opens `seq.bin`, `small` and `--dirs-in-run` before their `mkdir`). `bench.py` records it,
  saves the result file, calls the hook's `settle` and then remounts.
- **In B, "settled" does not mean that the stall has cleared.** In criterion run 1 the stalled volume stayed in the mount
  table with state `Mounted`, which `settle` accepts, so it returns after its 10 checks. The wait is in fact a loop:
  remount; when that remount fails again (a hook error, or an `OSError` when the bench directory is made), the stall
  goes on, so the bench backs off (`--stall-backoff FIRST,MAX`, default 60 s after the first failure and 300 s after
  each later one; when a full back-off would not leave the 12 s a settle needs, the wait ends at once), settles and remounts
  again. Each round sends one more unmount request to the stuck volume. This does not count as a retry. All of it is
  bounded by `--stall-wait` (default 3600 s, at least 12 s: a settle needs 10 checks) for the stall and by the wall
  limit (`--max-wall`, set by `run.sh` from the deadline); less than 12 s left counts as no time left (the message
  names the limit that binds). Each remount in this loop may take max(time left, 120 s), at most 1800 s, before it is
  killed. The `makedirs` of the bench directory after a remount
  that answered has no bound: on a stalled FUSE volume it can block. The report shows the rounds (`Settle rounds`).
- When the volume is back, the whole group of that repetition runs again, at most `--stall-retries` times (default 2).
  The wall limit only bounds the start of a retry (and the wait); a retry that has started runs to its end. Before a
  retry, untimed and after the remount, the group's starting state is put back: no `seq.bin` for `seq`, no
  `perfbench/small` for `small`, no `perfbench/dirN` with `--dirs-in-run`. `rnd` keeps `seq.bin`: the failed attempt
  wrote the same blocks at the same offsets as the retry will, and removing the file would leave a sparse one. The rnd
  retry fails as a data error (the attempt is kept, not retried again) when `seq.bin` is gone or shorter than
  `--seq-mib`, so a loss of written data is not hidden; otherwise it reads `seq.bin` once, untimed, after the remount.
  A normal `rnd_write` follows `seq_read` without a remount, so it starts with the file in the caches; the read puts the
  retry in that warm state too (not cold). The pre-built directories are never touched.
- The samples and errors of the failed attempt are discarded from the results and kept in the stall record (`bench.json`,
  `stalls`). The samples of a retried group therefore come from a later time than the rest of that repetition, on a
  volume that has just recovered, after a long idle time and with a warm host cache of the image file.
- An attempt that also has an error that is not the hook's (wrong data, a failed step) is never discarded or retried: its
  errors stay, and the stall is recorded with "a data error in the same attempt". The bench still waits for the volume
  (settle and remount as above) and then goes on with the next group, without aborting; only when the volume does not
  come back does it abort. A phase that fails for another reason without a stall is never retried either.
- A stall whose volume does not come back within the wait aborts the run. A stall whose retries are used up aborts it
  at once, without settling. After an abort the remaining groups and repetitions are recorded as skipped errors, the
  final unmount and the clean-up of the baseline still run, and the result is written; the reason is in `aborted`, in
  `P-RUN-01` and on its own line in the report. The first mount and the final unmount of the run are not retried (a
  failure there is an error, the first one aborts the run). No bench file or directory is created below a mount point
  that is gone: the bench directory of a repetition is only made on the mounted volume (otherwise the run is aborted),
  and the untimed setups (`rnd`, `small`, the directory groups) check the mount first (a gone volume is a stall). Steps
  that only delete bench files run without that check: the unlink of `seq.bin` after `rnd`, the `rmdir` of
  `perfbench/small` at the end of `small`, the teardown of a directory made with `--dirs-in-run`, and the removal of a
  failed attempt's files before a retry (that one runs after a successful remount).
- SIGINT (Ctrl-C) and SIGTERM: the hook call in progress is killed (its process group), the run is aborted ("interrupted
  by a signal"; every stall record still open gets that as `no_retry`), the final unmount and the clean-up of the
  baseline run, the result is written, and `bench.py` exits 130. A first signal during one of those clean-up steps or
  the result write ends that step and the next one runs (the result is written again). The first signal restores the
  original handlers: a second SIGTERM ends `bench.py` at once, and a hook call running then (for example the final
  unmount) is left running in its own process group; the wrappers unmount again afterwards (`perf_guest.sh` and
  `env_a.sh` call the hook's `unmount` after `bench.py`). SIGKILL (the `timeout -s KILL` of Environment A's deadline)
  also ends it at once and leaves only the result as last written.
- Every stall is in the result (`stalls`: rep, group, phase whose hook step failed, error, `hook_s` (how long that hook
  step took), `wait_s`, settled, `settle_rounds`, `remount_failures`, attempt, retry, discarded phases, recovered,
  `no_retry`) and on stderr (`perf: rep N GROUP: STALL in PHASE ...`, `perf: rep N GROUP: retry K after S s`); the
  result file is rewritten whenever a stall record is added or changes, so a run killed while it waits keeps it.
  `--stall-wait`, `--stall-retries` and `--stall-backoff` are in the parameters of the result (not part of the A/B
  parameter comparison).
- Case `P-STALL-01`: pass with "no stall", or with the list ("1 stall(s), all recovered: rep 2 rnd waited 312 s") when
  every stall recovered (its retry finished with no error); fail when one did not. `P-RUN-01` passes when every group
  finished with verified data, also after a retry; an attempt with a data error keeps its error, so the case of that
  phase and `P-RUN-01` fail. `report.py` lists the stalls in a section "Remount stalls" (environment, repetition, group,
  phase, hook step time, wait) and treats the stalls of an environment as one flagged item, keyed `stalls_A` or
  `stalls_B` (case `P-STALL-01`), which needs an explanation keyed to the run like a phase above 2x. A recovered stall
  does not make the comparison invalid; one that did not recover fails `P-STALL-01`, which does, and so does a result
  without `P-STALL-01` (made by an older `bench.py`: the report then says there is no stall record).

The hook verb `settle SECONDS` (both hooks): wait until the volume is in a stable state for 10 checks in a row, 1 s
apart, at most SECONDS; print `settled N` (the seconds waited) and exit 0, or exit 1. B: the daemon's state is `Appeared`
(unmounted), or `Mounted` with its mount point in the mount table (after a stalled unmount the daemon can say `Mounted`
while the mount is gone). A: not mounted and no `ntfs-3g` left, or mounted with its `ntfs-3g` running. `bench.py` gives
the call SECONDS + 60 s and counts a call that takes longer as not settled.

The criterion B command (every phase runs, `dir_100000_stat` included):

```
sh tests/perf/run.sh --env B --out B-DIR --image IMG [--deps-tar FILE]
```

Other stall settings go through `--bench-args`, for example `--bench-args "--stall-wait 1800 --stall-retries 1"`.

## Phases that cannot run (`--not-runnable`)

`--not-runnable PHASE` (repeatable, directory phases only: `dir_N_list` or `dir_N_stat` of a size in `--dir-entries`)
with `--not-runnable-reason TEXT` (one text for all of them): the phase is never run, in no repetition, and neither is the
remount before it. The result records it (`not_runnable` in the parameters and in the phase), its P-DIR case is a skip
with the reason, and P-RUN-01 does not fail because of it. `run.sh` accepts it with `--env B` only (A, the reference, runs
every phase), only exactly `dir_N_list` or `dir_N_stat` for a size N of
`--dir-entries` and a reason that is not empty, and stops with exit 2 before any work otherwise; `--check-args` checks the
options and exits (no image, container or guest; the `perf.result` self-test uses it). It passes the reason to
`bench.py` as hex of its UTF-8 bytes (`--not-runnable-reason-hex`), so spaces and quotes survive. `report.py` shows a phase that B did not run and A did
as "not runnable in B" with the reason and no ratio, and treats it like a phase above 2x: it needs an explanation keyed to
the run (a placeholder until one is written, exit 1 until it is confirmed). It does not make the comparison invalid and
is not part of the parameter comparison; a phase not runnable in A (a `bench.py` run not made by `run.sh`) does make it
invalid. No phase is declared not runnable by default, and the criterion run declares none. The mechanism was used for
`dir_100000_stat` in B after the first smoke check on 2026-12-10 had stalled after it; the criterion run showed that the
stall does not depend on that phase (section above), so it runs again.

| File | Role |
|---|---|
| `bench.py` | the workload: phases, verification of every read, sampling of worker CPU and peak RSS (worker, and in the guest the FSKit module processes), JSON out. `--dir DIR` runs on a plain directory (self-test only); `make-dirs ROOT N,N` writes the pre-built directories |
| `env_a.sh` | runs in the container: unpacks the image, mount hook with `settle` (`ntfs-3g -o rw,norecover,...`, the product's option list), runs `bench.py`; `make-image` makes the image with the pre-built directories |
| `perf_guest.sh` | runs in the guest (suite `perf` of `tests/integration/daemon/dmn_vm.sh`): daemon, image attached as a virtual disk, mount hook through `ntfsmac mount` / `unmount`, `settle` on the daemon's state |
| `result.py` | `bench.json` to a harness result (`ntfsmac-test-result/1`): cases `P-RUN-01`, `P-STALL-01`, `P-SEQ-01..02`, `P-RND-01..02`, `P-SMALL-01..04`, `P-DIR-01..`, `P-RES-01`; the numbers are in the note after `data=`. `result.py selftest` shows that a corrupted read, a short read, a missing directory entry and a missing pre-built directory make the matching case FAIL, that the directory phases leave the pre-built directories unchanged, and, with a fake hook, the stall recovery (a stall recovered in the seq, rnd, small and directory groups, also with `--dirs-in-run`; a remount that fails again after the settle; the wall limit cutting the wait or leaving none; a volume that does not settle or does not come back; retries used up; a data error in the stalled attempt; a volume that goes away between groups, with and without coming back; seq.bin lost before an rnd retry; wrong data not retried); it also expands the guest hook, checks both hooks with `sh -n` and runs a dry `settle` against a stub CLI |
| `report.py` | `docs/PERFORMANCE.md` from the two results, with the slowdown and a flag above 2x, and the check of the explanations (below); `report.py selftest` (also: a directory mode mismatch is invalid, exit 1; remount stalls in A and in B are listed and need a keyed entry, one that did not recover is invalid, a result without a stall record is invalid) |
| `run.sh` | the entry point above; the guest is named `ntfsmac-perf-PID` and deleted on every exit path |

The baseline (`P-RAW-*`): the same block sizes on what the file system sits on, on scratch images (never the image of
the file system). A: a file in the container (and a loop device with direct I/O when the container may make one; it
usually may not, the case is then a skip with the reason). B: the buffered node `/dev/diskN` and the raw node
`/dev/rdiskN` of an attached scratch image, and a plain image file. The report gives each sequential and random phase also
as a ratio against its own environment's baseline. Per phase the result also holds the time of the final `fsync`,
CPU of the worker, of the FSKit module and `diskimages-helper` (B) and whole-system CPU. The JSON is rewritten after every
repetition and printed as `PERF-JSON` lines, so a run killed at its deadline leaves a partial result, which fails
`P-RUN-01`; `--max-wall` (set by `run.sh` from the deadline) stops after a repetition when the next would not fit.

Cold cache means: unmount and mount before every read phase (the file system caches and the worker's are empty); the
cache of the image file one level down is not dropped in either environment. The cases pass when the phase finished in
every repetition with verified data; they set no speed threshold, the 2x rule is applied by the report and explained
by a person. `P-RES-01` is recorded in A as well (the report compares worker CPU and memory with the reference);
TEST_STRATEGY.md lists it for B only.

## Explanations are keyed to the run (M5-F06)

`report.py` prints a run key for the pair of results: the first 7 characters of the `git_sha` of A, of B and 8 hex characters
of the SHA-256 of the canonical JSON (sorted keys, compact) of both result files (`abc1234/abc1234/9f8e7d6c`; two runs of one commit
have two keys, a re-serialised copy keeps its key).
Each entry under "Explanations" in `docs/PERFORMANCE.md` carries the key of the run it was written for:
`- **seq_write** (P-SEQ-01) [run abc1234/abc1234/9f8e7d6c]: text`. When the report is generated again (`--out
docs/PERFORMANCE.md` reads the entries already in the file):

- an entry whose key is the current run key counts as explained;
- an entry with another key, or with none (`[run unkeyed]`, the entries written about the smoke run), is printed as
  "(from run KEY, not re-confirmed)" and does not count;
- a flagged phase (above 2x, not runnable in B) or the remount stalls of an environment (`stalls_A`, `stalls_B`) with no
  entry get `PLACEHOLDER: explanation needed` and do not count.

The report is written in every case, so that it can be edited. It exits 1 while a flagged phase has a placeholder or an
unconfirmed entry, while the results use smoke parameters, and when the comparison is invalid: A and B differ in `git_sha`,
parameters, directory mode or image, a tree was dirty or a case failed (the open items are listed on stderr). A result file that cannot be read
or is not a valid result also exits 1, with a message. To confirm an entry for the current run, re-read it against the new
numbers, change the key in its brackets to the printed run key, and run `report.py` again. Nothing else confirms an entry. The
edit is a change in a commit that a reviewer sees: it is the review that makes the confirmation count, the tool cannot tell
a re-read from a changed key. With criterion parameters, no flagged phase and a valid comparison it exits 0.

## Pre-built inputs (M5-F07)

`--deps-tar FILE` (B) is checked with `scripts/run-inputs.sh deps-check` before the guest is cloned: the tar must hold
`deps/.ntfsmac-deps-key`, written when `dmn_vm.sh` saved it, with the key that `scripts/build-ntfs3g.sh --print-key` gives for
this checkout (pinned tarball digest, patch series, configure flags; for unset CFLAGS and LDFLAGS, as the guest build runs)
and the layout `dmn`; every member must be under `deps/`. A tar with another key, no key, no readable key or a stray member is
refused and the run stops (exit 2); delete it or point `--deps-tar` at a new file to build and save a current one. The golden
image (SDK, macFUSE headers, clang) is not part of the key. The fixture directory of this entry is the one image the run made
or was given (`--image`), which is no generator output: `dmn_vm.sh` gets `--fixtures-unkeyed`, a flag that only the suite
`perf` may use (it is refused with any other suite); the image sha256 is in the run metadata and the report requires A and B
to use the same one. The result directory gets `inputs.txt` (deps tar sha256 and key, `deps_tar=none`, or `n/a` in A, which has
no guest), and the same sentence is in the note of every case that has one.
