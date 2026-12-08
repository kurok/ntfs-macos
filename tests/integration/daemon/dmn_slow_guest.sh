#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11, the mount_timeout regression: with a probe that answers 12 s late (a loaded host), the
# daemon must still mount a clean volume. Before the fix the daemon took macFUSE's own 8 MiB
# backing disk (it appears while the volume is Mounting, with no content yet) for a raw NTFS disk
# and gave a mount-approval dissent for it, so macFUSE's mount failed ("Failed to activate
# virtual device"). Usage: dmn_slow_guest.sh DIR.
#
# I-DMN-31 (T-M7-28): `launchctl bootout` while the slow probe sleeps. The daemon must stop in the
# order of stop_order.h (Disk Arbitration only after the volumes are settled): the job ends with
# status 0 (no crash report, no signal in the launchd log, the daemon's last line `ntfsmacd:
# stopped`), and no worker, no macFUSE mount, no mount point directory and no journal entry are
# left. Run it once with the release daemon and once with an AddressSanitizer build of the daemon
# (dmn_vm.sh --daemon-from build/asan); the ASan run catches a use of the freed Disk Arbitration
# object. DMN_ONLY="I-DMN-31" runs this case alone.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
. "$d/tests/integration/daemon/dmn_lib.sh"
# DMN_ONLY names the cases to run; the only named case here is I-DMN-31 (the slow-probe mounts run
# only without DMN_ONLY). dmn_vm.sh gives its one --only list to every suite (DMN_SUITES names
# them): a list for other suites (fixture names of classes or labels) runs nothing here and
# passes, as labels does with a list for classes; a list given for this suite alone that names
# nothing of it would run nothing and pass, so it fails.
if [ -n "${DMN_ONLY:-}" ] && ! contains " $DMN_ONLY " " I-DMN-31 "; then
	if [ "$(echo ${DMN_SUITES:-})" = slow ]; then
		echo "FAIL: DMN_ONLY='$DMN_ONLY' selects no case of this suite (its case: I-DMN-31)"
		echo "result: 1 check(s) failed"
		exit 1
	fi
	echo "NOTE: DMN_ONLY='$DMN_ONLY' names no case of this suite: nothing run"
	echo "result: 0 check(s) failed"
	exit 0
fi
prepare
use_probe slow
if [ -z "${DMN_ONLY:-}" ]; then
start_daemon
for n in 1 2 3; do
	img=$(fresh_image clean-64m-4k)
	t0=$(date +%s)
	bsd=$(attach_image "$img")
	wait_for 150 settled_row "$bsd" || true
	dt=$(( $(date +%s) - t0 ))
	mount_diag "$bsd"
	eq "slow probe, run $n: the volume mounts rw ($dt s)" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 has_state "$bsd" Appeared || true
	detach_image "$bsd"
	rm -f "$img"
	reset_journal
done
check "no 'did not mount' in the daemon log" sh -c "! sudo -n grep -q 'did not mount' $LOG"
check "macFUSE's own 8 MiB disks were never taken for NTFS disks (no 'appeared (8388608' line)" sh -c "! sudo -n grep -q 'appeared (8388608' $LOG"
logcat | tail -15
fi

# the probe stand-in runs (under sandbox-exec, which execs it)
probe_running() { ps -axo comm= | grep -qxF "$INSTALL/ntfsmac-probe"; }
no_fuse_mount() { ! mount | grep -q macfuse; }

if [ -z "${DMN_ONLY:-}" ] || contains " $DMN_ONLY " " I-DMN-31 "; then
	echo "== I-DMN-31 (T-M7-28): launchctl bootout while the slow probe sleeps"
	[ -z "$ASAN_DAEMON" ] || note "I-DMN-31: the daemon is an AddressSanitizer build"
	start_daemon
	reset_journal
	vol0=$(ls -A /Volumes)
	mark31=$work/i31.mark
	: >"$mark31"
	img=$(fresh_image clean-64m-4k)
	bsd=$(attach_image "$img")
	pid=$(daemon_pid)
	t31=$(date '+%Y-%m-%d %H:%M:%S')
	if [ -z "$bsd" ] || [ -z "$pid" ]; then
		failf "I-DMN-31: no disk ('$bsd') or no daemon pid ('$pid')"
	elif ! wait_for 40 probe_running; then
		mount_diag "$bsd"
		failf "I-DMN-31: the slow probe did not start within 40 s"
	else
		sleep 3 # inside the stand-in's 12 s
		eq "I-DMN-31: the volume is in the probe when the job is stopped" "$(state_of "$bsd")" Probing
		b0=$(date +%s)
		brc=0
		tmo 90 sudo -n launchctl bootout system/$LABEL || brc=$?
		bdt=$(($(date +%s) - b0))
		eq "I-DMN-31: launchctl bootout returned ($bdt s)" "$brc" 0
		wait_for 70 sh -c "! ps -p $pid >/dev/null 2>&1" || true
		check "I-DMN-31: the daemon (pid $pid) has ended" sh -c "! ps -p $pid >/dev/null 2>&1"
		sleep 2
		# the job's end as launchd saw it: no signal, no abnormal exit
		ll=$(sudo -n log show --start "$t31" --style compact \
			--predicate 'process == "launchd" AND eventMessage CONTAINS "org.ntfs-macos.ntfsmacd"' 2>/dev/null |
			grep -iE 'exited|abnormal|SIG[A-Z]+' || true)
		el=$(printf '%s\n' "$ll" | grep -i 'exited' | tail -1)
		if [ -n "$el" ]; then note "I-DMN-31: launchd: $el"; else note "I-DMN-31: no exit line of the job in the launchd log"; fi
		check "I-DMN-31: no 'exited due to SIGSEGV', SIGABRT, SIGBUS, SIGILL or abnormal exit in the launchd log" \
			sh -c "! printf '%s\n' \"\$1\" | grep -qE 'SIGSEGV|SIGABRT|SIGBUS|SIGILL|SIGTRAP|abnormal'" sh "$ll"
		cr=$(sudo -n find /Library/Logs/DiagnosticReports "$HOME/Library/Logs/DiagnosticReports" -name 'ntfsmacd*' \
			-newer "$mark31" 2>/dev/null || true)
		eq "I-DMN-31: no crash report of ntfsmacd" "$cr" ""
		dl=$(logcat)
		check "I-DMN-31: the daemon log has 'ntfsmacd: stopping'" contains "$dl" "ntfsmacd: stopping"
		check "I-DMN-31: the daemon log has 'ntfsmacd: stopped' (every stop step ran, then exit 0)" contains "$dl" "ntfsmacd: stopped"
		check "I-DMN-31: the attach in the probe ended without a session ('$bsd: the daemon is stopping: no session')" \
			contains "$dl" "$bsd: the daemon is stopping: no session"
		check "I-DMN-31: no AddressSanitizer report in the daemon log" lacks "$dl" "AddressSanitizer"
		eq "I-DMN-31: no worker afterwards" "$(workers)" 0
		check "I-DMN-31: no macFUSE mount afterwards" no_fuse_mount
		eq "I-DMN-31: no journal entry afterwards" "$(journal_count)" 0
		# With the daemon gone nothing dissents, so the system's own read-only driver may mount the
		# still-attached image: that is the hand-back, not a leftover of the daemon.
		am=$(mount | grep "^/dev/$bsd" || true)
		[ -z "$am" ] || note "I-DMN-31: after the stop the system mounted the disk: $am"
		printf '%s\n' "$dl" | tail -15
	fi
	[ -z "$bsd" ] || _detach_raw "$bsd" || true
	if [ -n "$bsd" ] && [ -n "$pid" ]; then
		# compared once the image is detached: no mount point directory of the daemon may be left
		n=0
		while [ "$(ls -A /Volumes)" != "$vol0" ] && [ $n -lt 10 ]; do sleep 1; n=$((n + 1)); done
		eq "I-DMN-31: /Volumes is as before once the image is detached (no mount point directory left)" \
			"$(ls -A /Volumes)" "$vol0"
	fi
	rm -f "$img"
	reset_journal
fi
finish
