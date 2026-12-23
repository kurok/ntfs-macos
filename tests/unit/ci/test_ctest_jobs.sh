#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Test of the parallel ctest runs (T-M7-84): the number of jobs (scripts/lib/jobs.sh), and that each ctest call of
# the runners gets it. The quick mode of ci-local.sh and test-all.sh have their own checks (test_ci_local.sh,
# tests/unit/harness/test_aggregate.py). Here: the stages tsan and linux-build-test of ci-local.sh, cut out of the
# script and run with stubs, and the probe tests of Environment A with a fake docker. No build, no container.
# The stub of the container runs the command line of the stage on this machine, with fake cmake and ctest.
# Registered with CTest as ci.ctest_jobs (tests/unit/ci/CMakeLists.txt).
# Usage: tests/unit/ci/test_ctest_jobs.sh   (exit 0 = all pass, 77 = skipped with the reason printed)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
command -v bash >/dev/null 2>&1 || { echo "SKIP: bash is not installed (the container stage uses it)"; exit 77; }
work=$(mktemp -d "${TMPDIR:-/tmp}/ctest-jobs-test.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
unset NTFS_LINUX_CPUS FAKE_NPROC
fails=0
check() { if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }

mkdir -p "$work/bin"
stub() { printf '#!/bin/sh\n%s\n' "$2" >"$1"; chmod +x "$1"; }
stub "$work/bin/nproc" 'echo "${FAKE_NPROC:-5}"'
stub "$work/bin/cmake" 'exit 0'
stub "$work/bin/ctest" 'echo "ctest $*" >>"$CALLS"; echo "SKIP: a stub"; exit ${FAKE_CTEST_RC:-0}'
CALLS=$work/calls
export CALLS

# ---- the number ----------------------------------------------------------------------------------
jobs() { # NPROC [CAP]
	_np=$1; shift
	PATH="$work/bin:$PATH" FAKE_NPROC=$_np sh -c '. "$1"; shift; ntfsmac_ctest_jobs "$@"' sh "$repo/scripts/lib/jobs.sh" "$@" 2>&1 || true
}
is() { # DESCRIPTION WANT NPROC [CAP]
	_d=$1; _w=$2; shift 2
	_g=$(jobs "$@")
	if [ "$_g" = "$_w" ]; then check "$_d" 0; else echo "    got '$_g', expected '$_w'"; check "$_d" 1; fi
}
is "one job for each processor" 5 5
is "at most 12 jobs" 12 64
is "the CPU cap of the container goes before nproc" 4 16 4
is "a cap above 12 gives 12 jobs" 12 16 14
is "an empty cap is no cap" 7 7 ""
is "a cap that is a fraction is rounded down" 2 16 2.5
is "a cap below one processor gives one job" 1 16 0.5
is "a cap that is not a number gives one job" 1 16 x

# ---- ci-local.sh: the stages tsan and linux-build-test --------------------------------------------
cut_fn() { # NAME: the function, from its first to its last line
	awk -v n="$1" '$0 == "\t" n "() {" {on=1} on {print} on && /^\t\}$/ {exit}' "$repo/scripts/ci-local.sh"
}
{ cut_fn tsan_stage; cut_fn linux_build_test; } >"$work/fn.sh"
if [ "$(grep -c '^	}$' "$work/fn.sh")" -ne 2 ]; then echo "FAIL  tsan_stage or linux_build_test not found in ci-local.sh"; exit 1; fi

root=$work/root
mkdir -p "$root/scripts" "$root/vm/linux" "$work/A"
cp -R "$repo/scripts/lib" "$root/scripts/lib"
# run.sh run -- bash -c COMMAND: the command as it is, with /work as this checkout
cat >"$root/vm/linux/run.sh" <<'STUB'
#!/bin/sh
[ "$1 $2 $3 $4" = "run -- bash -c" ] || { echo "stub run.sh: unexpected call: $*"; exit 2; }
exec bash -c "$(printf '%s' "$5" | sed "s#/work#$STUB_REPO#g")"
STUB
own() { # FUNCTION
	rc=0
	: >"$CALLS"
	(cd "$root" && PATH="$work/bin:$PATH" STUB_REPO=$repo sh -c \
		'set -eu; . "$1"; root=$2; here=$2/scripts; work=$3; container_ready() { :; }; "$4"' sh "$work/fn.sh" "$root" "$work" "$1") \
		>"$work/out" 2>&1 || rc=$?
}
calls_are() { # DESCRIPTION LINE...
	_d=$1; shift
	if [ "$rc" -eq 0 ] && [ "$(cat "$CALLS")" = "$(printf '%s\n' "$@")" ]; then check "$_d" 0; else sed 's/^/    | /' "$CALLS" "$work/out"; check "$_d" 1; fi
}
own tsan_stage
calls_are "tsan: ctest gets -j with the number of processors" 'ctest --preset tsan -R ^tsan\. -j 5'
own linux_build_test
calls_are "linux-build-test without a cap: -j with the processors of the container" \
	"ctest --test-dir /tmp/b-linux --output-on-failure -V -j 5" "ctest --test-dir /tmp/b-asan --output-on-failure -V -LE scripts -j 5"
if grep -q 'preset linux: 1 SKIP line(s); preset asan: 1 SKIP line(s)); ctest -j 5;' "$work/out"; then r=0; else r=1; fi
# not the marker itself in this text: linux-build-test would count it as one more skip
check "linux-build-test still counts the lines of skipped branches, and its note names the jobs" "$r"
if grep '^NOTE: skipped tests' "$work/out" | grep -q 'preset asan without the label scripts'; then r=0; else r=1; fi
check "linux-build-test: the note says that the asan half leaves the tests of scripts out" "$r"
NTFS_LINUX_CPUS=4
FAKE_NPROC=16
export NTFS_LINUX_CPUS FAKE_NPROC
own linux_build_test
calls_are "linux-build-test with NTFS_LINUX_CPUS=4: -j 4, although nproc says 16" \
	"ctest --test-dir /tmp/b-linux --output-on-failure -V -j 4" "ctest --test-dir /tmp/b-asan --output-on-failure -V -LE scripts -j 4"
FAKE_CTEST_RC=8
export FAKE_CTEST_RC
own linux_build_test
if [ "$rc" -eq 1 ] && grep -q 'linux build or test FAILED with preset asan' "$work/out"; then r=0; else r=1; sed 's/^/    | /' "$work/out"; fi
check "linux-build-test: a failing ctest still fails the stage" "$r"
unset FAKE_CTEST_RC FAKE_NPROC

# ---- the probe tests of Environment A ---------------------------------------------------------------
# run.sh gives the cap to inner.sh as an option. It must not be in the environment of the container: the tests of
# ci-local.sh run there too, and they read NTFS_LINUX_CPUS.
stub "$work/bin/docker" 'printf "%s\n" "$*" >>"$CALLS"'
probe_run() {
	: >"$CALLS"
	rc=0
	PATH="$work/bin:$PATH" sh "$repo/tests/unit/probe/run.sh" --out "$work/probe-out" >"$work/out" 2>&1 || rc=$?
}
probe_run
if [ "$rc" -eq 0 ] && grep -q ' --cpus 4 .*inner\.sh --tar --cpus=4$' "$CALLS" && ! grep -q 'NTFS_LINUX_CPUS' "$CALLS"; then r=0; else r=1; cat "$CALLS" "$work/out"; fi
check "probe/run.sh gives NTFS_LINUX_CPUS to inner.sh as an option, not in the environment" "$r"
unset NTFS_LINUX_CPUS
probe_run
if [ "$rc" -eq 0 ] && grep -q 'inner\.sh --tar$' "$CALLS" && ! grep -q -e '--cpus' "$CALLS"; then r=0; else r=1; cat "$CALLS" "$work/out"; fi
check "probe/run.sh without a cap gives none" "$r"
# inner.sh writes to fixed paths of the container, so it is read here and not run
n=$(grep -cE 'ctest --test-dir .* -j "\$ctest_jobs"( |$)' "$repo/tests/unit/probe/inner.sh" || true)
m=$(grep -c 'ctest --test-dir ' "$repo/tests/unit/probe/inner.sh" || true)
if [ "$n" -eq 3 ] && [ "$m" -eq 3 ] && grep -q 'ctest_jobs=\$(ntfsmac_ctest_jobs "\$cpus")' "$repo/tests/unit/probe/inner.sh"; then r=0; else r=1; echo "    $n of $m ctest calls"; fi
check "probe/inner.sh: the three ctest calls have the number of jobs" "$r"
n=$(grep -c 'ctest --test-dir .* -LE scripts ' "$repo/tests/unit/probe/inner.sh" || true)
if [ "$n" -eq 3 ] && grep -q 'probe tests: PASSED (left out: the label scripts' "$repo/tests/unit/probe/inner.sh"; then r=0; else r=1; echo "    $n ctest calls"; fi
check "probe/inner.sh: the three ctest calls leave the tests of scripts out, and the last line says so" "$r"

if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
echo "ALL PASSED"
