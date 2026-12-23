#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Which lines, branches and functions of src/ and include/ the unit tests run (T-M7-120).
#
# Usage: scripts/coverage.sh [--linux | --all] [--out DIR]
#   --out DIR  where the results go (default build/coverage/report): coverage.txt (a row for each file, the totals, and
#              the files that this build does not compile), never-run.txt (the functions that no test ran), coverage.lcov
#   --linux    the same for the files that need the NTFS library (src/probe, src/volmark) and src/common/mftmirr.c, with
#              the tests probe.* and volmark.* in Environment A (needs Docker; tests/unit/probe/run.sh --coverage, with
#              gcc and gcov). Default DIR: build/coverage-linux, with the logs; the three files are in DIR/coverage. A
#              process that ends by _exit() or a signal is not counted there.
#   --all      both, one after the other (about four minutes, needs Docker), and one table of the two: each file from the
#              side that has its tests, a total for each side and for both, and the source files that neither side
#              compiles. Default DIR: build/coverage-all; the three files are in DIR, the results of the two sides in
#              DIR/host and DIR/linux. When a side fails, the last line says which one. Two results of
#              the same commit that are there already, HOST/coverage.lcov and LINUX/coverage/coverage.lcov, are joined with
#              python3 scripts/lib/coverage.py --root . --join HOST LINUX/coverage --out DIR
#
# Builds the preset `coverage` in build/coverage and runs its tests, without those that only run scripts (label
# scripts). scripts/lib/coverage.py reads the counters; its first comment names the three mistakes of a simple
# measurement. This is a measurement: no number is too low. It takes about two minutes. The stage `coverage` of
# scripts/ci-local.sh runs it with --all.
#
# Not measured without --linux or --all: the files that need the NTFS library (coverage.txt lists them), and most tests of
# src/common/mftmirr.c. Never measured: what runs only in a VM.
#
# Exit: 0 measured, 1 a build, a test or a tool failed, 2 usage error.
set -eu
here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(dirname "$here")
out=
side=host
while [ $# -gt 0 ]; do
	case $1 in
	--out) [ $# -ge 2 ] || { echo "coverage.sh: --out needs a value" >&2; exit 2; }; out=$2; shift 2 ;;
	--linux | --all)
		[ "$side" = host ] || { echo "coverage.sh: --linux and --all are given once, and not together" >&2; exit 2; }
		side=${1#--}; shift ;;
	-h | --help) awk 'NR < 4 { next } /^#/ { print; next } { exit }' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) echo "coverage.sh: unknown option: $1" >&2; exit 2 ;;
	esac
done
forget() { # DIR: what an earlier run wrote there must not look like the result of this one
	rm -f "$1/coverage.txt" "$1/never-run.txt" "$1/coverage.lcov"
}
if [ "$side" = all ]; then
	out=${out:-$root/build/coverage-all}
	forget "$out"
	rc=0
	bad=
	sh "$here/coverage.sh" --out "$out/host" || bad=host
	sh "$here/coverage.sh" --linux --out "$out/linux" || bad="${bad:+$bad and }Environment A"
	echo "== host and Environment A"
	python3 -B "$here/lib/coverage.py" --root "$root" --join "$out/host" "$out/linux/coverage" --out "$out" || rc=1
	if [ -n "$bad" ]; then
		echo "coverage.sh: a build, a test or a tool failed: $bad. The numbers from there may be too low."
		rc=1
	fi
	exit "$rc"
fi
if [ "$side" = linux ]; then
	out=${out:-$root/build/coverage-linux}
	forget "$out/coverage"
	rc=0
	sh "$root/tests/unit/probe/run.sh" --coverage --out "$out" || rc=1
	if [ -f "$out/coverage/coverage.txt" ]; then cat "$out/coverage/coverage.txt"; else rc=1; fi
	exit "$rc"
fi
out=${out:-$root/build/coverage/report}
forget "$out"
[ "$(uname -s)" = Darwin ] || { echo "coverage.sh: needs macOS (the tools of Xcode)" >&2; exit 2; }
case $out in /*) ;; *) out=$(pwd)/$out ;; esac
# shellcheck source=lib/jobs.sh
jobs=$(. "$here/lib/jobs.sh" && ntfsmac_ctest_jobs)
cd "$root"
cmake --preset coverage >/dev/null || exit 1
ninja -C build/coverage -t cleandead || exit 1 # a program that is no longer built would count the lines of an old source
cmake --build --preset coverage || exit 1
python3 -B "$here/lib/coverage.py" --root "$root" --build "$root/build/coverage" --out "$out" -- \
	ctest --test-dir "$root/build/coverage" -LE scripts --output-on-failure -j "$jobs" || exit 1
