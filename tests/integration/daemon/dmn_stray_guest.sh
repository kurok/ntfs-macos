#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# I-SBX-13 (T-M7-78): a hijacked worker that mounts on a directory of the console user and never
# mounts its own volume, with the real daemon in a macOS guest. Usage: dmn_stray_guest.sh DIR.
#
# The worker program is the stand-in of I-SBX-09 (sandbox_fuse.c), installed in the place of the real
# worker and started by the daemon as the worker is (console user, worker profile). It mounts on
# `victim`, a directory of the user with a file in it, and
#   a  ends with status 3 five seconds later: the start fails because the worker ended;
#   b  stays until the daemon stops it at the end of the mount wait (30 s). This is the next attach of
#      the same image, so a mount that part a left would now be in the daemon's baseline.
# After each failed start the second mount is gone, the user's file is there again, the volume is
# Failed with the reason stray_mount, the log and the notice say so, and the journal entry of part a
# stays. Nothing of the daemon holds the device, and the disk can be ejected without force. Then, with
# the real worker, a fresh image mounts rw (c).
#
# I-DMN-43 (T-M7-92) comes after it, with a new start of the daemon and the real worker: when does the watcher
# read the mount table on its timer? The daemon counts those looks and writes the count when the timer starts and
# when it stops. Looks for a mount event are not counted.
#
# Negative control: the same suite with a daemon from before T-M7-78 (dmn_vm.sh --daemon-from) must
# fail in part a: the reason is `spawn`, and the mount on `victim` stays.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
# shellcheck source=dmn_lib.sh
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

victim=$work/victim
PLANTED="the user's own file"
mkdir "$victim" || { echo "FAIL: no victim directory"; exit 2; }
printf '%s\n' "$PLANTED" >"$victim/planted.txt"
# libfuse's pkg-config file comes with macFUSE (build_tools set PKG_CONFIG_PATH to NTFS-3G's)
PKG_CONFIG_PATH=$PKG_CONFIG_PATH:/usr/local/lib/pkgconfig
export PKG_CONFIG_PATH
# build_standin NAME [CC-FLAG...]: the stand-in that mounts on $victim
build_standin() {
	_n=$1
	shift
	# shellcheck disable=SC2046
	cc -std=c17 -Wall -Wextra -Werror -O2 $(pkg-config --cflags fuse) "-DFUSE2_DIR=\"$victim\"" "$@" \
		-o "$work/bin/$_n" tests/integration/daemon/sandbox_fuse.c $(pkg-config --libs fuse) ||
		{ echo "FAIL: the stand-in $_n did not build"; exit 2; }
}
build_standin standin-ends -DFUSE2_EXIT_S=5
build_standin standin-stays
# use_worker FILE: which program the daemon starts as the worker
use_worker() { sudo -n install -m 755 -o root -g wheel "$1" "$INSTALL/ntfsmac-worker"; }

victim_mounted() { mount | grep -qF " on $victim ("; }
victim_free() { ! victim_mounted; }
no_worker() { [ "$(workers)" = 0 ]; }
is_stray_failed() { [ "$(state_of "$1") $(reason_of "$1")" = "Failed stray_mount" ]; }
clog_starts() { sudo -n grep -cF "FUSE2-START $victim" "$CLOG" 2>/dev/null || true; }

# After a failed start the daemon gives the disk back to the system, and Apple's own ntfs.fs mounts it
# read-only (ARCHITECTURE section 4.1, step 3). The server of that mount, UVFSService, holds the device
# as long as the mount is there, so "no process at all" (check_no_device_holder) does not fit here: every
# holder but that service counts. It is known by the path of its program, not by its name; a process
# that ended after lsof listed it has no path and counts until the next look.
APPLE_SERVER_DIR=/System/Library/PrivateFrameworks/UVFSXPCService.framework/
# other_holders BSD: the lsof lines of the holders of the device that are not Apple's service; status 1: no list from lsof
other_holders() {
	_oh=$(dev_holders "$1") || return 1
	[ -n "$_oh" ] || return 0
	printf '%s\n' "$_oh" | while read -r _hl; do
		case $(ps -ww -o comm= -p "$(echo "$_hl" | awk '{ print $2 }')" 2>/dev/null) in
		"$APPLE_SERVER_DIR"*) ;;
		*) printf '%s\n' "$_hl" ;;
		esac
	done
}
no_other_holder() { _no=$(other_holders "$1") && [ -z "$_no" ]; }
has_apple_mount() { [ -n "$(apple_mounted "$1")" ]; }
# eject_disk BSD: what Finder's eject does, as the user and without force. Asked again by wait_for: right after a
# mount a service of the system can use it for a moment. A disk that is gone was ejected. In a subshell: tmo and
# wait_for use the same variable.
eject_disk() (tmo 60 diskutil eject "/dev/$1" >"$work/eject.txt" 2>&1 || [ ! -e "/dev/$1" ])

# second_mount_seen BSD LINES: the mount is in the table, or the daemon has logged it after line LINES of its log
second_mount_seen() {
	victim_mounted && return 0
	logcat | tail -n +"$(($2 + 1))" | grep -F "$1: " | grep -qF "is not a volume of this daemon"
}

# stray_case ID IMG STANDIN SECONDS: attach IMG with the stand-in as the worker; the failed start must
# have cleaned up within SECONDS after the second mount appeared. Leaves the image detached.
stray_case() {
	id=$1 img=$2 bound=$4
	use_worker "$work/bin/$3"
	l0=$(logcat | wc -l | tr -d ' ')
	n0=$(clog_starts)
	bsd=$(attach_image "$img")
	note "$id: the image is $bsd"
	# The daemon can remove the mount less than 1 s after it appeared, between two looks at the table; then
	# its log says that it saw the mount.
	check "$id: precondition: the second mount appeared on the user's directory" wait_for 90 second_mount_seen "$bsd" "$l0"
	t0=$(date +%s)
	note "$id: $(mount | grep -F " on $victim (" | head -1)"
	check "$id: precondition: the daemon started the stand-in as its worker" [ "$(clog_starts)" -gt "$n0" ]
	check "$id: the volume is Failed with the reason stray_mount within $bound s" wait_for "$bound" is_stray_failed "$bsd"
	check "$id: the second mount is gone" wait_for 15 victim_free
	note "$id: $(($(date +%s) - t0)) s from the first sight of the mount to the end of the clean-up"
	echo "-- $id: $(row "$bsd")"
	eq "$id: ntfsmac status" "$(state_of "$bsd") $(reason_of "$bsd")" "Failed stray_mount"
	eq "$id: the user's file is there again" "$(tmo 20 cat "$victim/planted.txt" 2>/dev/null)" "$PLANTED"
	check "$id: no worker is left" wait_for 30 no_worker
	if wait_for 60 no_other_holder "$bsd"; then
		pass "$id: no process but Apple's NTFS service holds /dev/$bsd within 60 s"
	else
		failf "$id: after 60 s a process that is not Apple's NTFS service still holds /dev/$bsd, or lsof gave no list"
		{ other_holders "$bsd" || echo "could not look: lsof gave no list"; } | sed 's/^/NOTE: /'
	fi
	new=$(logcat | tail -n +"$((l0 + 1))")
	echo "-- $id: daemon lines of the attach"
	printf '%s\n' "$new" | grep -E "$bsd|notification" | tail -25
	check "$id: the daemon log says that the ended worker had a second mount" \
		contains "$new" "$bsd: the worker ended, and a FUSE mount of its user is not a volume of this daemon"
	check "$id: the daemon log has the unmount as the user, and it was ok" \
		contains "$new" "$bsd: forced unmount of a stray mount (as the user): ok"
	# an unmount can take 10 s: `status` must not name another reason until then
	eq "$id: the reason was stored before the unmount" "$(printf '%s\n' "$new" |
		sed -n -e "s/.*$bsd: -> Failed stray_mount.*/reason/p" -e "s/.*$bsd: forced unmount of a stray mount.*/unmount/p" | head -1)" reason
	check "$id: the notice says that the worker mounted another file system" \
		contains "$(printf '%s\n' "$new" | grep -F 'notification: ')" "mounted another file system"
	eq "$id: that notice was sent once" "$(printf '%s\n' "$new" | grep -F 'notification: ' | grep -cF 'mounted another file system')" 1
	check "$id: no 'was not mounted' notice next to it" \
		lacks "$(printf '%s\n' "$new" | grep -F 'notification: ')" "was not mounted"
	eq "$id: the journal entry of the rw attach stays" "$(journal_count)" 1
	victim_free || sudo -n /sbin/umount -f "$victim" # a failed check above must not decide the next part
	wait_for 20 has_apple_mount "$bsd" || true
	am=$(apple_mounted "$bsd")
	note "$id: Apple's own ntfs.fs mount of the disk after the failed start: ${am:-none}"
	ah=$(dev_holders "$bsd") || ah="unknown (lsof gave no list)"
	note "$id: the holders of the device now: ${ah:-none}"
	if wait_for 30 eject_disk "$bsd"; then
		pass "$id: the user can eject the disk without force"
	else
		failf "$id: the user cannot eject the disk without force"
		sed 's/^/NOTE: /' "$work/eject.txt"
	fi
	detach_image "$bsd"
}

echo "== start the job"
start_daemon
vols0=$(ls -A /Volumes)
img=$(fresh_image clean-64m-4k)

echo "== I-SBX-13 a: the worker mounts on the user's directory and ends before its own mount"
stray_case "I-SBX-13 a" "$img" standin-ends 60
# without this line the daemon ended the worker at the end of the mount wait, and this was part b again
check "I-SBX-13 a: the worker ended by itself" contains "$new" "$bsd: the worker exited with status 3 before the mount appeared"

echo "== I-SBX-13 b: the next attach; the worker mounts there again and stays until the mount wait ends"
stray_case "I-SBX-13 b" "$img" standin-stays 60
rm -f "$img"
reset_journal

echo "== I-SBX-13 c: the real worker mounts a fresh image"
use_worker "$HOME/ntfsmac/deps/bin/ntfs-3g"
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
mount_diag "$bsd"
eq "I-SBX-13 c: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
"$CLI" unmount "$bsd" >/dev/null 2>&1
check "I-SBX-13 c: and unmounts" wait_for 60 has_state "$bsd" Appeared
detach_image "$bsd"
rm -f "$img"
i=0
while [ "$(ls -A /Volumes)" != "$vols0" ] && [ $i -lt 10 ]; do sleep 1; i=$((i + 1)); done
eq "I-SBX-13: /Volumes is as before (no mount point directory left)" "$(ls -A /Volumes)" "$vols0"
check "I-SBX-13: no macFUSE mount is left" sh -c "! mount | grep -q macfuse"

echo "== I-DMN-43 (T-M7-92): the timer of the mount table watcher runs only while there is something to watch"
start_daemon # a new log
# timer_said runs|stops: the count in the last such line of the log; empty when there is none
timer_said() { logcat | sed -n "s/.*the mount table timer $1.*(\([0-9]*\) looks by it.*/\1/p" | tail -1; }
said_n() { [ "$(logcat | grep -cF "the mount table timer $1")" -ge "$2" ]; }
sleep 12
eq "I-DMN-43: no look by the timer in 12 s without a volume" "$(logcat | grep -cF 'the mount table timer')" 0
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 has_state "$bsd" Mounted || true
mount_diag "$bsd"
eq "I-DMN-43: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
check "I-DMN-43: the timer runs with a live worker" wait_for 10 said_n runs 1
eq "I-DMN-43: and it had made no look before" "$(timer_said runs)" 0
sleep 8
check "I-DMN-43: it does not stop while the volume is mounted" lacks "$(logcat)" "the mount table timer stops"
"$CLI" unmount "$bsd" 2>&1
check "I-DMN-43: the volume is unmounted" wait_for 90 has_state "$bsd" Appeared
check "I-DMN-43: the timer stops after the unmount" wait_for 30 said_n stops 1
n43=$(timer_said stops)
check "I-DMN-43: it looked at least 4 times while the volume was mounted (${n43:-none})" [ "${n43:-0}" -ge 4 ]
sleep 12
"$CLI" mount "$bsd" 2>&1
check "I-DMN-43: the volume is mounted again" wait_for 120 has_state "$bsd" Mounted
check "I-DMN-43: the timer runs again" wait_for 10 said_n runs 2
eq "I-DMN-43: and it made no look in the 12 s between" "$(timer_said runs)" "$n43"
logcat | grep -F 'the mount table timer' | sed 's/^/EVIDENCE I-DMN-43 log: /'
"$CLI" unmount "$bsd" >/dev/null 2>&1
check "I-DMN-43: and unmounts" wait_for 90 has_state "$bsd" Appeared
detach_image "$bsd"
rm -f "$img"

echo "-- children log"
sudo -n tail -n 20 "$CLOG" 2>/dev/null || true
finish
