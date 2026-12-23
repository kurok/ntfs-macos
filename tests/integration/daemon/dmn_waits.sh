#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M7-82: what the VM suites ask the daemon and the system, and how they wait. Sourced by dmn_lib.sh, never run.
# It is a file of its own, without the "guest only" check of dmn_lib.sh, so that a host test can source it with
# stand-ins (tests/unit/ci/test_dmn_waits.py). It only defines functions; nothing here mounts or installs.
#
# The caller sets CLI (the command-line tool), INSTALL (the directory of the installed programs) and LABEL (the
# launchd job) before a function is called.
#
# The rule of this file: no answer is no state. When the daemon has crashed, `ntfsmac list` and `ntfsmac status`
# print no row and no state, exactly as for a volume that is gone; a wait for "gone" or "not Mounted" that looks at
# the text only is then true at once, and the crash counts as a pass. So gone() and left_mounted() need an answer,
# and a suite whose event must not stop the daemon compares its process id afterwards (same_daemon): launchd starts
# a crashed daemon again after some seconds, and the new one answers too.
#
# POSIX sh has no local variables: every variable here has a prefix of its own function, because the callers use
# short names (a wait_for on `i` and `t` once restarted the loops of its callers: 3,627 runs instead of 20).

# seconds for one question to the daemon, and for one attach
DMN_ASK_S=${DMN_ASK_S:-20}
DMN_ATTACH_S=${DMN_ATTACH_S:-120}

# tmo SECONDS CMD...: run with a time limit (a dead mount can block for good)
tmo() { perl -e 'alarm shift; exec @ARGV or exit 127' "$@"; }

# wait_for SECONDS CMD...: until CMD succeeds, for SECONDS on the wall clock. A count of rounds would make the wait
# longer than its number when CMD is slow (a question to a daemon that hangs takes DMN_ASK_S). CMD is always tried
# once more after the last sleep, and the wait is never shorter than SECONDS (`date` drops the fraction, hence -gt).
# CMD must not call wait_for.
wait_for() {
	_wf_end=$(($(date +%s) + $1))
	shift
	while :; do
		if "$@" >/dev/null 2>&1; then return 0; fi
		[ "$(date +%s)" -gt "$_wf_end" ] && return 1
		sleep 1
	done
}

# ---- what the daemon says ----
list() { tmo "$DMN_ASK_S" "$CLI" list 2>&1; }
# answers: the daemon answers the command-line tool
answers() { list >/dev/null 2>&1; }
# `ntfsmac status BSD`, asked again (up to 10 times, 1 s apart) while the daemon answers that the
# session journal is busy (reason journal_busy, T-M7-14: status waits at most 1 s for the journal).
# The exit status is the one of the last question: not 0 when there was no answer, or not a whole one.
status_of() {
	_so_n=0
	while :; do
		_so_rc=0
		_so=$(tmo "$DMN_ASK_S" "$CLI" status "$1" 2>&1) || _so_rc=$?
		case $_so in
		*"busy with the session journal"*) ;;
		*) printf '%s\n' "$_so"; return "$_so_rc" ;;
		esac
		_so_n=$((_so_n + 1))
		[ "$_so_n" -lt 10 ] || { printf '%s\n' "$_so"; return "$_so_rc"; }
		sleep 1
	done
}
_row_in() { awk -v b="$1" '$1 == b { print }'; }
row() { list | _row_in "$1"; } # BSD LABEL STATE MOUNT MOUNTPOINT REASON
# sget BSD state|mount|mountpoint|reason: a field of `ntfsmac status` (a label or a mount point with a space breaks the
# columns of list). Nothing when the question failed: a cut-off "  state: Mou" is not a state.
sget() {
	_sg=$(status_of "$1") || return 1
	printf '%s\n' "$_sg" | sed -n "s/^  $2: //p" | head -1
}
state_of() { sget "$1" state; }
mount_of() { sget "$1" mount; }
mpoint_of() { sget "$1" mountpoint; }
# the token alone: `status` can print "reason: <token>: <text>" (sget BSD reason has both)
reason_of() { sget "$1" reason | cut -d: -f1; }
has_state() { [ "$(state_of "$1")" = "$2" ]; }
mount_is_ro() { [ "$(mount_of "$1")" = ro ]; }
transient() { case $1 in Probing | Deciding | Mounting | Unmounting) return 0 ;; esac; return 1; }
# the volume reached an end state of the attach: Mounted, or Failed (refused or failed)
settled_row() { _sr=$(state_of "$1"); [ "$_sr" = Mounted ] || [ "$_sr" = Failed ]; }
settled_s() { settled_row "$1"; }
# steady_row BSD: the volume is in an end state of the attach, and 0.5 s later still in the same state, mode, mount point
# and with the same reason. This is in place of a plain sleep after the wait (T-M7-133).
_end_row() {
	_er=$(status_of "$1") || return 1
	printf '%s\n' "$_er" | grep -E '^  (state|mount|mountpoint|reason): '
}
steady_row() {
	_st1=$(_end_row "$1") || return 1
	case $_st1 in *"  state: Mounted"* | *"  state: Failed"*) ;; *) return 1 ;; esac
	sleep 0.5
	_st2=$(_end_row "$1") || return 1
	[ "$_st1" = "$_st2" ]
}
# wait_settled SECONDS BSD: until the volume is steady in an end state of the attach
wait_settled() { wait_for "$1" steady_row "$2"; }
# gone BSD: the daemon answered, and that same answer has no row for the volume (two questions would leave a gap
# in which the daemon can die)
gone() {
	_go=$(list) || return 1
	[ -z "$(printf '%s\n' "$_go" | _row_in "$1")" ]
}
# left_mounted BSD: the daemon knows the volume, in another state than Mounted (a volume that is gone has none: gone)
left_mounted() { _lm=$(state_of "$1"); [ -n "$_lm" ] && [ "$_lm" != Mounted ]; }
no_volmark() { ! ps -axo comm= | grep -q ntfsmac-volmark; }
# settled_after BSD: the session has ended for the daemon: no volmark runs, and the volume is gone or in a state that
# is not transient
settled_after() {
	no_volmark || return 1
	gone "$1" && return 0
	_sa=$(state_of "$1")
	[ -n "$_sa" ] && ! transient "$_sa"
}

# ---- the processes, the mounts ----
daemon_pid() { sudo -n launchctl print "system/$LABEL" 2>/dev/null | sed -n 's/^[[:space:]]*pid = //p'; }
# same_daemon PID: the daemon is still the process PID (read with daemon_pid before the event) and answers
same_daemon() { [ -n "$1" ] && [ "$(daemon_pid)" = "$1" ] && answers; }
# new_daemon PID: launchd runs another process than PID
new_daemon() { _nd=$(daemon_pid); [ -n "$_nd" ] && [ "$_nd" != "$1" ]; }
worker_pids() { ps -axo pid=,comm= | awk -v c="$INSTALL/ntfsmac-worker" '$2 == c { print $1 }'; }
workers() { worker_pids | wc -l | tr -d ' '; }
no_workers() { [ "$(workers)" = 0 ]; }
# none_alive "PID...": none of the processes runs
none_alive() { for _na in $1; do kill -0 "$_na" 2>/dev/null && return 1; done; return 0; }
no_fuse_mounts() { [ "$(mount | grep -cF macfuse)" = 0 ]; }
# path_gone PATH: nothing is there; an empty PATH (a mount point that was never known) is not "gone"
path_gone() { [ -n "$1" ] && tmo 10 test ! -e "$1"; }

# ---- who holds a device or a directory (lsof) ----
# "Nobody holds it" needs a list. The status of lsof does not say if there is one: it also ends with 1 when it found
# nothing for the process or the file that was asked for. A list always has lines (the head, the process), so an empty
# one is no look, and neither is one that the time limit cut off (T-M7-142).
# lsof_list SECONDS ARGS...: the list of `lsof -nP ARGS...` as root; status 1 and no text when there is no list
lsof_list() {
	_ll_s=$1
	shift
	_ll_rc=0
	_ll=$(tmo "$_ll_s" sudo -n lsof -nP "$@" 2>/dev/null) || _ll_rc=$?
	[ -n "$_ll" ] && [ "$_ll_rc" -lt 126 ] || return 1
	printf '%s\n' "$_ll"
}
# dev_holders BSD: the lsof lines of every process that holds /dev/BSD, /dev/rBSD or one of their slices; status 1: no look
dev_holders() {
	_dh=$(lsof_list 60) || return 1
	printf '%s\n' "$_dh" | grep -E "/dev/r?$1(s[0-9]+)?\$" || true
}
# no_device_holder BSD: a list from lsof has no holder. nh_look: no (there was no list) or yes; nh_list: the holders
no_device_holder() {
	nh_look=yes
	nh_list=$(dev_holders "$1") || { nh_look=no; return 1; }
	[ -z "$nh_list" ]
}

# ---- Finder ----
# apple_events [SECONDS]: this session may send Apple events to Finder; ae_rc and ae_out are the status and the text of
# osascript. Without the permission the system asks on the screen, nobody answers in an unattended guest, and osascript
# waits until its limit. So it is asked once for all suites of a guest, with a limit of 10 s, and the answer is kept in
# AE_FILE (T-M7-133). SECONDS: a person attends the run, or the permission must be there: that limit, and an answer "no"
# of an earlier suite does not count.
AE_FILE=${AE_FILE:-${HOME:-/tmp}/dmn-apple-events}
apple_events() {
	ae_rc=$(sed -n 1p "$AE_FILE" 2>/dev/null)
	ae_out=$(sed 1d "$AE_FILE" 2>/dev/null)
	if [ -z "$ae_rc" ] || { [ $# -gt 0 ] && [ "$ae_rc" != 0 ]; }; then
		ae_rc=0
		ae_out=$(tmo "${1:-10}" osascript -e 'tell application "Finder" to get name of startup disk' 2>&1) || ae_rc=$?
		printf '%s\n%s\n' "$ae_rc" "$ae_out" >"$AE_FILE"
	fi
	[ "$ae_rc" = 0 ]
}

# ---- images as virtual disks ----
_attach() { # _attach HDIUTIL-ARGS...: prints the BSD name (disk7)
	_at=$(tmo "$DMN_ATTACH_S" hdiutil attach "$@" 2>&1) || { echo "hdiutil: $_at" >&2; return 1; }
	printf '%s\n' "$_at" | awk '/^\/dev\/disk/ && !done { sub("^/dev/", "", $1); print $1; done = 1 }'
}
# attach_image FILE: attach without the system's mount (-nomount): the daemon sees the Disk
# Arbitration event and does the rest. Prints the BSD name (disk7).
attach_image() { _attach -nomount -imagekey diskimage-class=CRawDiskImage "$1"; }
# attach_image_auto FILE: attach with the system's automount allowed (the race with Apple's
# read-only driver that the dissenter of T-M4-02 closes). Prints the BSD name.
attach_image_auto() { _attach -imagekey diskimage-class=CRawDiskImage "$1"; }
