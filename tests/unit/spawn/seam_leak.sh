#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-SBX-12: the test seams in the headers of the daemon exist only with NTFSMAC_TEST_SEAMS (T-M4-06, audit L5).
# seam_leak.c is compiled for each seam alone, so one seam that leaks into the build without the definition is
# enough to fail (T-M7-119). Without it the compiler must refuse the seam; with it the compiler must accept it,
# or the name below is wrong. A new seam in a header needs its name here.
#
# Usage: seam_leak.sh CC DIR   (CC is the C compiler, DIR the root of the project)
# Exit:  0 no seam leaks, 1 one does or a name is wrong, 2 usage error.
set -u

cc=${1:-}
dir=${2:-}
[ -n "$cc" ] && [ -f "$dir/tests/unit/spawn/seam_leak.c" ] || { echo "usage: seam_leak.sh CC DIR" >&2; exit 2; }
fails=0
n=0

# compiles EXPR [OPTION]: does the compiler accept EXPR in seam_leak.c?
compiles() {
	"$cc" -fsyntax-only -I"$dir/include" -I"$dir/src/daemon" "-DSEAM=$1" ${2:+"$2"} \
		"$dir/tests/unit/spawn/seam_leak.c"
}

# seam EXPR: a function or macro, or a field of a struct
seam() {
	n=$((n + 1))
	if compiles "$1" 2>/dev/null; then
		echo "FAIL: without NTFSMAC_TEST_SEAMS there still is: $1"
		fails=$((fails + 1))
	fi
	if ! compiles "$1" -DNTFSMAC_TEST_SEAMS; then
		echo "FAIL: with NTFSMAC_TEST_SEAMS there is no: $1"
		fails=$((fails + 1))
	fi
}

for f in sandbox_dir sandbox_exec_path sandbox_owner usermapping_path usermapping_owner after_check_hook reap_trace \
	worker_delay_s exec_wait_ms exec_hold_ms volmark_read_hold_ms look_ms; do
	seam "((ntfsmac_spawn_config *)0)->$f"
done
seam "((ntfsmac_session_config *)0)->marker_disabled"
for f in socket_path journal_dir child_log marker_disabled has_console_uid console_uid console_uid_file fail_fu_file \
	worker_delay_s stall_pu_file prespawn_delay_s decided_delay_s fail_ml_file; do
	seam "((ntfsmac_options *)0)->$f"
done
for f in NTFSMAC_TEST_WORKER_DELAY_ENV NTFSMAC_TEST_WORKER_DELAY_MAX ntfsmac_session_test_set_marker \
	ntfsmac_preflight_ext_forget ntfsmac_notify_set_sink ntfsmac_test_reap_set ntfsmac_mounts_set_getfsstat \
	ntfsmac_mw_set_unmount_hooks; do
	seam "$f"
done
[ "$(uname -s)" != Darwin ] || seam ntfsmac_unmount_set_pidinfo # macOS only

echo "$n seams, $fails failure(s)"
[ "$fails" -eq 0 ]
