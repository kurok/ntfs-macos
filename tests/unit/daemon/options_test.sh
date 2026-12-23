#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-DMN-OPT-01, -02 (T-M7-118): the command line of the real ntfsmacd: its options, the usage line, the exit codes and
# the refusal to run without root. No test links main.c, so this starts the program.
#
# main() reads its arguments and then asks for root, and opens nothing before that. Each start is made as a normal
# user, so it ends there: with 2 and the usage line, or with 1 and "must run as root". As root the daemon would really
# start, so the test does not run as root. `--exec-as` as the first argument is not tested here: with it main() starts
# a worker and does not read the options.
#
# Usage: options_test.sh [--product] NTFSMACD
#   --product  NTFSMACD is a build without the test seams (preset `product`): each test option must be refused
# Exit:  0 all pass, 1 a case failed, 2 usage error, 77 skipped (root).
set -u

product=0
if [ "${1:-}" = --product ]; then product=1; shift; fi
daemon=${1:-}
if [ $# -ne 1 ] || [ ! -x "$daemon" ]; then echo "usage: options_test.sh [--product] NTFSMACD" >&2; exit 2; fi
case $daemon in /*) ;; *) daemon=$(pwd)/$daemon ;; esac
[ "$(id -u)" -ne 0 ] || { echo "SKIP: running as root: the daemon would start"; exit 77; }

work=$(mktemp -d "${TMPDIR:-/tmp}/ntfsmacd-options.XXXXXX") || exit 1
trap 'rm -rf "$work"' EXIT
trap 'exit 1' INT TERM
mkdir "$work/cwd" || exit 1
limit=20     # seconds for one start; it ends at once
delay_max=60 # NTFSMAC_TEST_WORKER_DELAY_MAX of spawn_config.h
fails=0
cases=0

# The test options of options.c: CALL OPTION NAME-OF-THE-VALUE GOOD-VALUE, in the order of the usage line. An option that is
# in the usage line and not here fails the test, so a new one is also tried on the product build.
each_test_option() {
	"$1" --socket PATH "$work/cwd/socket"
	"$1" --journal-dir DIR "$work/cwd/journal"
	"$1" --child-log FILE "$work/cwd/child.log"
	"$1" --no-marker "" ""
	"$1" --console-uid UID 501
	"$1" --console-uid-file PATH "$work/cwd/uid"
	"$1" --fail-forced-unmount-file PATH "$work/cwd/fail-forced"
	"$1" --worker-mount-delay SECONDS "$delay_max"
	"$1" --stall-plain-unmount-file PATH "$work/cwd/stall-plain"
	"$1" --prespawn-delay SECONDS "$delay_max"
	"$1" --fail-mount-look-file PATH "$work/cwd/fail-look"
	"$1" --decided-delay SECONDS "$delay_max"
}

usage="usage: ntfsmacd [--automount-mode=ro|auto]"
add_to_usage() { usage="$usage [$1${2:+ $2}]"; }
[ "$product" -eq 1 ] || each_test_option add_to_usage

# expect RC TEXT ARG...: start the daemon with ARG... The exit code is RC, and TEXT is all that it prints, on stderr. The
# alarm ends a daemon that does not end by itself (exit code 142): no signal is sent from here.
expect() {
	_rc=$1; _text=$2; shift 2
	cases=$((cases + 1))
	_got=0
	(cd "$work/cwd" && exec perl -e 'alarm shift; exec { $ARGV[0] } @ARGV or exit 127' "$limit" "$daemon" "$@") \
		</dev/null >"$work/out" 2>"$work/err" || _got=$?
	if [ "$_got" -ne "$_rc" ] || [ "$(cat "$work/err")" != "$_text" ] || [ -s "$work/out" ]; then
		echo "FAIL  ntfsmacd $*: exit code $_got, expected $_rc; it printed:"
		sed 's/^/    | /' "$work/err" "$work/out"
		echo "  expected:"
		echo "    | $_text"
		fails=$((fails + 1))
	fi
}
refused() { expect 2 "$usage" "$@"; }
accepted() { expect 1 "ntfsmacd: must run as root" "$@"; }

accepted
accepted --automount-mode=ro
accepted --automount-mode=auto
accepted --automount-mode=auto --automount-mode=ro
refused --bogus
refused ""
refused ro
refused --automount-mode
refused --automount-mode=
refused --automount-mode=rw
refused --automount-mode=r0
refused --automount-mode=RO
refused --automount-mode ro
# a wrong option after a right one, and before it
refused --automount-mode=ro --bogus
refused --bogus --automount-mode=ro

product_option() { if [ -n "$2" ]; then refused "$1" "$3"; else refused "$1"; fi; }
test_option() {
	if [ -z "$2" ]; then accepted "$1"; return; fi
	accepted "$1" "$3"
	refused "$1"
	refused --automount-mode=ro "$1"
	[ "$2" = SECONDS ] || return 0
	accepted "$1" 1
	for _v in 0 x 1x "" -1 $((delay_max + 1)); do refused "$1" "$_v"; done
}
if [ "$product" -eq 1 ]; then each_test_option product_option; else each_test_option test_option; fi

if [ -n "$(ls -A "$work/cwd")" ]; then
	echo "FAIL  the daemon made a file:"; ls -lA "$work/cwd"; fails=$((fails + 1))
fi
if [ "$fails" -ne 0 ]; then echo "options_test: $fails of $cases cases FAILED"; exit 1; fi
echo "options_test: $cases cases passed$([ "$product" -eq 0 ] || echo " (product build)")"
