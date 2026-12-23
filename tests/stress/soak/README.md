# Soak (S-SOAK-01, T-M5-02, criterion 5.2)

Environment B. `sh tests/stress/soak/run.sh --out DIR [--full | --smoke | --duration S] [--baseline S]
[--verify-every S] [--rss-every S] [--controls LIST] [--fixtures DIR] [--deps-tar FILE]`; registered through
`ENVS` as the stage `stress-soak`. The parallel suite (`tests/stress/parallel`) shares every file here.

Criterion 5.2: 6 hours of mixed workload in the VM, zero hash mismatches, worker RSS growth below 10 percent
after the first hour. The registered default is 10 minutes (baseline at a sixth of the run), so a full B run stays
short. **The criterion run needs `run.sh --out DIR --full`** (6 h, baseline at 1 h, verification every 10 min, RSS
every 30 s; the host deadline is the run plus about 40 min of setup and mount cycles). `--smoke` is 3 minutes;
`--baseline S` moves the baseline point (the smoke run in the task used 60 s).

| File | Purpose |
|---|---|
| `run.sh` | entry point (kind `soak`) |
| `mix_host.sh` | host: guest from `dmn_vm.sh --keep`, copy in, deadline, fetch, `mix_result.py`, delete the guest (shared with parallel) |
| `mix_guest.sh` | guest: daemon-mounted rw volume, driver run, clean unmount, `ntfsfix -n`, remount, tree verification, controls |
| `mixlib.py` | guest: the workload with a model, the verification, the hang watchdog, `rss_growth`, the manifest walk, `selftest` |
| `mix_result.py` | host: `runs.tsv` + summaries + `plan.txt` to `result.json`; judges everything again, `selftest` |

Workload (one worker process, private tree `soak/w00`, model = every file's bytes and every directory): create small
files (0 to 8 KiB around block and sector sizes), sequential appends, random `pwrite` (also past the end: a hole
reads as zeros), truncate (shrink and extend), rename (also over an existing file), mmap read and write with
`msync`, mkdir, rmdir (and the ENOTEMPTY error path), directory rename, delete, readdir and read-back with `stat`.
Working set at most 16 MiB of the 256 MiB volume (`clean-256m-4k`; see "Free space" below). A mismatch or unexpected error stops the worker and fails the run.

RSS rule (`mixlib.rss_growth`): samples of `ps -o rss=` of the worker that holds the device, taken every
`--rss-every` s from the start. Baseline = the first sample at or after the baseline point (rejected when later than
60 s after it), growth = (peak of every sample after the baseline - baseline) / baseline, FAIL at 10 percent or
more (exactly 10 fails), `error` (also a FAIL) when the rule cannot be applied (no baseline sample, fewer than 3
samples after it). The guest computes it; the host computes it again from `rss.tsv`.

Free space: macOS (`fseventsd`) logs the file events of every volume in `.fseventsd` in its root, and the log grows with
the number of operations. `space.tsv` holds, every `--rss-every` s, the free bytes of the volume, the free bytes of the
guest's own disk and the size of that log (`volume_free_min` and `events_log_bytes` in the summary). After an operation
fails, the error record adds these values, the size of the model and, for ENOSPC, whether a 64 KiB write to a new file
works at once or after 1, 5 and 20 s. The manifest is written after an error too: its `U` lines name the paths of the
failed operation, which the remount verification leaves out; every other file and directory must still match. A failed
real run also keeps `system-log.txt` (the last 5 minutes), `df.txt` and `volume.img.gz` (the volume after the unmount,
before `ntfsfix -n`). None of this turns a failure into a pass.

Cases: `S-SOAK-01` passes only when the driver exited 0, ran the planned duration, made at least duration/verify
full verifications, had zero mismatches/errors, no operation or gap of 60 s or more, unmounted cleanly,
`ntfsfix -n` exit 0 before and after, the remount came up `Mounted rw` and the walk of the tree matched the
manifests, and the RSS rule passed. `S-SOAK-01-CONTROL` (default control `corrupt`): a byte flipped on the volume behind
the model's back must give driver exit 1 with mismatch as the only failure kind and a failing remount verification,
and the RSS rule on synthetic samples must give pass/pass/fail/fail/error. `--fault corrupt` injects the flip into
the real run (the suite must then FAIL). `S-SOAK-RUN` fails on an abnormal guest exit or a failed setup step.

Outside the hang rule and the controls (read this before relying on a pass):
- The 60 s rule covers every timed operation of the workers (also each file read of a verification) and the gaps
  between them. It does not cover `sync`, the daemon unmount, the remount and the tree walk of `mixlib.py verify`;
  those run under deadlines only (`tmo` 180 s for the unmount, 120 s for the volume to leave Mounted, 900 s for the
  verification) and the host deadline of the whole run. A hang there fails the run by deadline, not by the 60 s rule.
- The RSS rule needs the baseline point inside the run with at least 3 samples after it; a run shorter than the
  criterion says "shortened run, not criterion 5.2" in the case note and is not evidence for it.
- The controls show that the model comparison, the remount walk, the hang watchdog (parallel) and the RSS arithmetic
  can fail. They do not show that a real RSS growth of the live worker is seen (the rule runs on synthetic samples
  there), that a hang inside the kernel or the filesystem (an operation that really blocks) is caught (the stall
  is a sleep inside the timed window), or that a corrupted file the model never touches again is found by anything
  but the periodic and final verification.
- Slots in shared memory carry one aligned 8-byte store per field; the watchdog reads the `last progress` field and
  needs two consecutive polls (0.5 s apart) to agree on a stale value, so a torn read cannot make a false hang.
- The shared directories of the parallel suite hold at most 40 files per writer (a create at the limit becomes a
  delete) and their bytes count in the writer's working-set cap, so the files of the suite cannot fill the volume.
- A driver that is killed (deadline, TERM) kills its process group; workers also exit when their parent is gone.

## Criterion run and its result (M5-F04, M5-F05)

The criterion run is `sh tests/stress/soak/run.sh --out DIR --full` (6 h). Case ids: the plain ids (`S-SOAK-01`, `S-SOAK-01-CONTROL`) are written only by a run at the criterion parameters (duration at least 6 h, baseline 1 h, hang limit at most 60 s, the control `corrupt` on, no `--fault`; `--controls ""` or `--fault` make it a `-SHORT` run).
Every other run, among them the registered default of `test-all.sh --env B`, writes the same ids with the suffix
`-SHORT` and the parameters in the case note, and cannot satisfy the milestone list (`tests/gate/M5.cases`).
To put the criterion run into the record (clean tree; replace DIR):

```sh
sh tests/stress/soak/run.sh --out DIR --full
python3 tests/harness/report.py adopt --env B --dir DIR    # writes tests/results/<date>-<sha7>-B-soak.json + evidence/
# commit tests/results/ (the file and its evidence directory), then the gate:
sh scripts/ci-local.sh --verify-result tests/results/<file>.json ... --require-env host,A,B --milestone M5
```

`adopt` refuses a dirty, sha-less, invalid, failed or `-SHORT` result, and evidence that is a symlink or lies outside DIR. `run.sh` records the commit and tree state at the START in `provenance.txt`; a commit made during the run, or a tree dirty at the start or the end, marks the result dirty. One result per commit, day and suite can be adopted: a second one is refused. Unit test of the id rule: `python3 -B tests/stress/soak/mix_result.py selftest`;
of `adopt`: `python3 -B tests/unit/harness/test_adopt.py`.

## Pre-built inputs (M5-F07)

`--deps-tar FILE` is checked before anything starts (`scripts/run-inputs.sh deps-check`): the tar must hold
`deps/.ntfsmac-deps-key`, written when `dmn_vm.sh` saved it, with the `scripts/build-ntfs3g.sh --print-key` value of the
checkout (pinned tarball digest, patch series, configure flags; computed for unset CFLAGS and LDFLAGS, which the guest
builds run without; the install prefix is not part of it, so the seal also names the layout, `dmn`) and every member must
be under `deps/`. A tar with another key or layout, no key, an unreadable one or a stray member is refused (exit 2), with
no fallback to building; delete it, or name a new file, to build and save a current one. NOT covered: the golden image
(macOS SDK, macFUSE headers, clang): a tar made on another golden image still passes. `--fixtures DIR`: each image the
suite uses must be listed in `DIR/.fixtures-key` (one line per image: name, sha256, key, written by
`tests/fixtures/gen/*.sh --export` for the images it extracted) with the fixtures key of this checkout and with the sha256
of the file as it is now. The fixtures key is the git tree hash of HEAD for the paths the generators read or run (`tests/fixtures`, `tests/tools`, `tests/unit/probe/ntfsrec.py`, `tests/stress/crashsweep`, `src`, `include`, `third_party/patches`, `third_party/deps.lock`, `vm/linux`, `scripts/build-ntfs3g.sh`, `CMakeLists.txt`, `cmake`; full list in `scripts/run-inputs.sh`). On an unclean tree it is a hash of the contents of those files (`git ls-files -c -o --exclude-standard`) and `fixtures_dirty=1` is recorded; the run goes on and its result is marked dirty by the provenance of the suite, which the gate rejects. A dirty key never equals a clean one. It is unavailable outside a git checkout. The keys are read once at the start of the run and appended to the start record `provenance.txt`. The run writes `inputs.txt` into `--out` (deps tar sha256 and
key or `deps_tar=none`, fixtures key, a manifest of the image used), copies those lines into `meta.txt` and adds a sentence to every case note.
