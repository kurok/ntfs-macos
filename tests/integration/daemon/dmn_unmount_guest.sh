#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11: I-DMN-10..13 (the four unmount paths) and I-DMN-17 (passive mode) with the real daemon;
# T-M7-60: I-DMN-34 (a late unmount answer with the mount gone, simulated); T-M7-80: I-DMN-37 to
# I-DMN-39 (a volume that a process holds, with the worker running and with the worker stopped).
#   I-DMN-10  `ntfsmac unmount`
#   I-DMN-11  `diskutil unmount`
#   I-DMN-12  `umount` (plain)
#   I-DMN-13  Finder eject (AppleScript `eject disk`) needs a Finder session and the Automation
#             permission of the calling process, which a guest without a person does not give
#             (osascript waits for the permission dialog), so that part is recorded as not runnable
#             unattended and `tests/integration/finder/finder_guest.sh --guided` covers it. The call
#             Finder's eject button ends in, NSWorkspace unmountAndEjectDeviceAtPath, needs no
#             permission and is run here as the second part of I-DMN-13. Both eject the disk too (T-M7-98)
#   I-DMN-44  (T-M7-98) one disk with two NTFS partitions: the eject of the first volume leaves the disk
#             and the second volume alone, the eject of the second one ejects the disk
#   I-DMN-34  (T-M7-60) a plain unmount that answers late with the mount already gone: simulated with
#             the seam --stall-plain-unmount-file (NTFSMAC_TEST_SEAMS builds only), which reports a
#             plain unmount that worked as a time-out. The stall itself (macFUSE's module writing for
#             minutes after heavy writes) cannot be made to happen on demand. I-DMN-34 b: a `umount`
#             that the daemon did not make, with the worker held by SIGSTOP (shown only if the kernel
#             removes the mount before the worker answers)
#   I-DMN-37  (T-M7-80) `ntfsmac unmount` while a process has the volume as its working directory, has a
#             file open or has a file mapped: the answer is "in use" with the pid, not "started"
#   I-DMN-38  (T-M7-80, T-M7-138) the worker stopped with SIGSTOP while a process holds the volume, with the
#             daemon running, which must not take it for one that ended. a: does the search for the holders
#             (the daemon's code, in dmn_holders.c with a time limit) still answer? b: does the control socket
#             of the daemon still answer after an `ntfsmac unmount`, and is what was written before the stop on
#             the volume afterwards? c: the daemon is stopped while the worker is: it kills the worker after its
#             wait and ends within its limit, although macOS is still busy with the unmount and every look at
#             the mount point directory waits for it. d: the same directory while the daemon goes on: the volume
#             settles at once, and the disk, attached again meanwhile, is mounted once the name answers. e: the
#             same for a second disk of the same name, which must stay mounted, and the old mount must go. f:
#             `ntfsmac mount`, and the daemon is stopped while that attach waits. g (T-M7-145): the daemon is
#             stopped and started again at once, and a second disk is mounted before the old mount is back: the
#             second disk keeps its worker, and the old mount is removed. h (T-M7-149): a process holds a file
#             of the volume, and the forced unmount and the kill of the worker follow. The daemon's look at that
#             open file (its search for who still has the device) then gets no answer until macOS has ended the
#             unmount: the daemon goes on, looks again later, and can be stopped meanwhile. i (T-M7-179): one mount
#             request, or a new start of the daemon, while the forced unmount at the same path is still in the
#             kernel: the attach waits for its end and then mounts the volume there. Each says NOT SHOWN, a FAIL, when the worker was not really stopped with its mount in place, or macOS was not busy
#   I-DMN-39  (T-M7-80) a process that still maps a file of a mount that was removed by force, and then maps
#             a file of the new mount: does the search find it?
#   I-DMN-40  (T-M7-140) a: a process that holds a directory or a file of the volume that was deleted
#             meanwhile: the search finds it, or it says that a look failed. b: a process with the name of an
#             indexer (a copy of dmn_holders) holds the volume: no look fails in this guest, so the daemon
#             waits ("started"), and it unmounts the volume when the process has ended
#   I-DMN-41  (T-M7-90) `ntfsmac unmount` while an attach holds the queue of the volume (the seam
#             --prespawn-delay): the answer is "started" within the limit of the control socket, and the
#             request is still carried out when the attach has ended
#   I-DMN-17  a dummy third-party NTFS bundle (/Library/Filesystems/ufsd_NTFS.fs, an empty
#             directory in the disposable guest) is present: no dissent, no automount, and
#             `ntfsmac doctor` names the bundle
# Each unmount path ends with: the positive clean-session proof (the daemon says "unmounted, all data
# written", or "ejected, ..." when it ejected the disk), the journal entry gone, the mount point removed, the dirty flag clear on the image,
# and the data intact when the volume is mounted again. Usage: dmn_unmount_guest.sh DIR.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

# told_count unmounted|ejected: how often the daemon told the user this end of a session
told_count() { _n=$(sudo -n grep -c "$1, all data written\\." "$LOG" 2>/dev/null); echo "${_n:-0}"; }
told_more() { [ "$(told_count "$1")" -gt "$2" ]; }
disk_there() { [ -b "/dev/$1" ]; }
# disk_left BSD: the disk was ejected: no device node, and the daemon has no such volume
disk_left() { ! disk_there "$1" && gone "$1"; }
flags_of() { "$work/bin/setvolflags" "$1" --show 2>&1 | sed -n 's/.*flags_after=\(0x[0-9a-fA-F]*\).*/\1/p'; }

# unmount_case ID ENDS TRIGGER [KNOWN]: ENDS is what becomes of the disk: "unmounted" (it stays) or "ejected". TRIGGER is a shell fragment with $bsd and $leaf. KNOWN is a
# text: if the trigger fails, that is a known failure of the environment (reported as KNOWN-FAIL
# with that text, not counted), and the volume is then unmounted with `ntfsmac unmount`.
unmount_case() {
	id=$1 ends=$2 trig=$3 known=${4:-}
	img=$(fresh_image clean-64m-4k)
	bsd=$(attach_image "$img")
	wait_settled 120 "$bsd" || true
	mp=$(mpoint_of "$bsd")
	leaf=${mp#/Volumes/}
	mount_diag "$bsd"
	eq "$id: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	echo "unmount-path-$id" >"$mp/data.txt" && sync
	sum=$(shasum -a 256 "$mp/data.txt" | awk '{ print $1 }')
	check "$id: the journal holds the entry while the volume is rw" [ "$(journal_count)" = 1 ]
	n0=$(told_count "$ends")
	echo "-- $id: trigger: $trig"
	tout=$(eval "$trig" 2>&1)
	trc=$?
	echo "$tout"
	note "$id: trigger returned $trc"
	if [ "$trc" -ne 0 ] && [ -n "$known" ] && { [ "$trc" -ne 1 ] || ! contains "$tout" "failed to unmount"; }; then
		failf "$id: the trigger failed in a way that is not the known one (rc $trc, expected rc 1 with 'failed to unmount')"
	elif [ "$trc" -ne 0 ] && [ -n "$known" ]; then
		echo "KNOWN-FAIL: $id: $known"
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		wait_for 90 has_state "$bsd" Appeared || true
		detach_image "$bsd"
		rm -f "$img"
		return
	elif [ -n "$known" ]; then
		# LIMITATIONS.md says what this path does not do, and the eject was measured without it
		failf "$id: '$trig' works now: measure the eject again (T-M7-98), then change this case and LIMITATIONS.md"
		logcat | grep -F "$bsd" | tail -n 15 | sed "s/^/EVIDENCE $id log: /"
	fi
	if [ "$ends" = ejected ]; then
		check "$id: the disk is ejected (no device, no volume in the daemon)" wait_for 90 disk_left "$bsd"
	else
		check "$id: the volume returns to Appeared" wait_for 90 has_state "$bsd" Appeared
		check "$id: the disk stays attached: this is no eject" disk_there "$bsd"
	fi
	check "$id: the mount point directory is gone" sh -c "[ ! -e '$mp' ]"
	check "$id: no macfuse mount is left" sh -c "[ \"\$(mount | grep -cF macfuse)\" = 0 ]"
	check "$id: the journal entry is gone (positive clean-session proof)" [ "$(journal_count)" = 0 ]
	check "$id: the daemon said '$ends, all data written'" wait_for 40 told_more "$ends" "$n0"
	check "$id: no worker is left" [ "$(workers)" = 0 ]
	disk_left "$bsd" || detach_image "$bsd"
	eq "$id: the dirty flag on the image is clear" "$(flags_of "$img")" 0x0000
	# the data is intact when the volume is mounted again
	bsd=$(attach_image "$img")
	wait_for 120 settled_row "$bsd" || true
	mp=$(mpoint_of "$bsd")
	eq "$id: the next attach is rw (the session ended clean)" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	eq "$id: the data is intact after the next mount" "$(shasum -a 256 "$mp/data.txt" 2>/dev/null | awk '{ print $1 }')" "$sum"
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 has_state "$bsd" Appeared || true
	detach_image "$bsd"
	rm -f "$img"
}

echo "== start the job"
start_daemon
unmount_case I-DMN-10 unmounted '"$CLI" unmount "$bsd" 2>&1'
unmount_case I-DMN-11 unmounted 'diskutil unmount "/Volumes/$leaf" 2>&1' "diskutil unmount of the worker's mount answers 'Volume NAME on diskNs1 failed to unmount' (the unified log shows macFUSE's FSKit module answering access checks with error 45 at that moment); the same without the daemon loaded, on a plain ntfs-3g mount (evidence diskutil_unmount-without-daemon.txt), so it is the FSKit mount on this macOS and not the daemon; umount and ntfsmac unmount work"
unmount_case I-DMN-12 unmounted 'umount "/Volumes/$leaf" 2>&1'

echo "== I-DMN-13: Finder eject"
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
mp=$(mpoint_of "$bsd")
leaf=${mp#/Volumes/}
# the longer limit when the run requires Finder: a person may have to click Allow
limit=
[ "${FINDER_REQUIRED:-0}" -eq 0 ] || limit=40
if apple_events $limit; then
	out=$(tmo 40 osascript -e "tell application \"Finder\" to eject disk \"$leaf\"" 2>&1)
	rc=$?
else
	out=$ae_out rc=$ae_rc
fi
echo "osascript rc $rc: $out"
if [ "$rc" -eq 0 ]; then
	check "I-DMN-13: the disk is ejected after the Finder eject" wait_for 90 disk_left "$bsd"
	check "I-DMN-13: the mount point is gone and the journal entry removed" sh -c "[ ! -e '$mp' ] && [ \"$(journal_count)\" = 0 ]"
else
	echo "NOT RUNNABLE: I-DMN-13: unattended here: Finder did not accept the AppleScript (rc $rc). See tests/integration/finder/finder_guest.sh"
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 has_state "$bsd" Appeared || true
fi
disk_left "$bsd" || detach_image "$bsd"
rm -f "$img"
# The call that Finder's eject button ends in, without Finder: NSWorkspace unmountAndEjectDeviceAtPath
# (Disk Arbitration unmount, then eject). It needs no Automation permission, so it runs unattended.
unmount_case I-DMN-13 ejected 'o=$(tmo 60 osascript -l JavaScript -e "ObjC.import(\"AppKit\"); \$.NSWorkspace.sharedWorkspace.unmountAndEjectDeviceAtPath(\"/Volumes/$leaf\")" 2>&1); echo "NSWorkspace: $o"; [ "$o" = true ]'

echo "== I-DMN-44 (T-M7-98): two NTFS partitions on one disk: only the eject of the last volume ejects the disk"
le32() { printf '\\%03o\\%03o\\%03o\\%03o' $(($1 & 255)) $((($1 >> 8) & 255)) $((($1 >> 16) & 255)) $((($1 >> 24) & 255)); }
# mbr_entry START COUNT: one partition of type 07 (NTFS), in sectors of 512 bytes
mbr_entry() { printf "\\000\\376\\377\\377\\007\\376\\377\\377$(le32 "$1")$(le32 "$2")"; }
# two_volumes OUT A B: a disk image with the volume images A and B as its partitions 1 and 2
two_volumes() {
	_s1=$(($(stat -f %z "$2") / 512))
	_s2=$(($(stat -f %z "$3") / 512))
	{ dd if=/dev/zero bs=512 count=2048 2>/dev/null && cat "$2" "$3"; } >"$1" &&
		{ mbr_entry 2048 "$_s1" && mbr_entry $((2048 + _s1)) "$_s2"; } | dd of="$1" bs=1 seek=446 conv=notrunc 2>/dev/null &&
		printf '\125\252' | dd of="$1" bs=1 seek=510 conv=notrunc 2>/dev/null
}
# ns_eject MOUNTPOINT: what Finder's eject button calls
ns_eject() {
	_o=$(tmo 60 osascript -l JavaScript -e "ObjC.import(\"AppKit\"); \$.NSWorkspace.sharedWorkspace.unmountAndEjectDeviceAtPath(\"$1\")" 2>&1)
	echo "NSWorkspace $1: $_o"
	[ "$_o" = true ]
}
log44() { logcat | grep -qF -e "$1"; }
both_rw() { [ "$(state_of "$1") $(mount_of "$1") $(state_of "$2") $(mount_of "$2")" = "Mounted rw Mounted rw" ]; }
end44() { # the disk away, whatever its volumes do
	for p in "$1" "$2"; do
		[ "$(state_of "$p")" != Mounted ] || "$CLI" unmount "$p" >/dev/null 2>&1
		wait_for 60 left_mounted "$p" || true
	done
	disk_left "$3" || detach_image "$3"
}
img=$work/two-volumes.img
two_volumes "$img" "$(fresh_image clean-64m-4k)" "$(fresh_image clean-256m-4k)" || failf "I-DMN-44: the image was not made"
rm -f "$work/clean-64m-4k.img" "$work/clean-256m-4k.img"
disk=$(attach_image "$img")
a=${disk}s1 b=${disk}s2
if [ -n "$disk" ] && wait_for 120 both_rw "$a" "$b" && ma=$(mpoint_of "$a") && mb=$(mpoint_of "$b") && [ "$ma" != "$mb" ]; then
	echo "first volume" >"$ma/data.txt" && echo "second volume" >"$mb/data.txt" && sync
	ns_eject "$ma" || failf "I-DMN-44: macOS did not eject the first volume"
	check "I-DMN-44: the first volume returns to Appeared" wait_for 90 has_state "$a" Appeared
	check "I-DMN-44: the daemon took it as an eject" log44 "$a: an unmount was asked through Disk Arbitration: it counts as an eject"
	check "I-DMN-44: the disk was not ejected, for the second volume" wait_for 40 log44 "$a: the disk was not ejected: other_volume, $b"
	check "I-DMN-44: the user is told so" wait_for 10 log44 "unmounted, all data written. The disk was not ejected: another volume on it is in use."
	check "I-DMN-44: macOS was not asked for the eject" sh -c '! printf "%s" "$1" | grep -qF "macOS is asked to eject"' _ "$(logcat | grep -F "$a:")"
	check "I-DMN-44: the disk is still attached" disk_there "$disk"
	eq "I-DMN-44: the second volume is still mounted, with its data" "$(state_of "$b") $(cat "$mb/data.txt" 2>&1)" "Mounted second volume"
	n0=$(told_count ejected)
	ns_eject "$mb" || failf "I-DMN-44: macOS did not eject the second volume"
	check "I-DMN-44: the eject of the second volume ejects the disk" wait_for 90 disk_left "$disk"
	check "I-DMN-44: no volume of it is left in the daemon" sh -c '[ "$1" = 0 ]' _ "$(list | grep -c "^$disk")"
	check "I-DMN-44: the user is told so (ejected)" wait_for 40 told_more ejected "$n0"
	eq "I-DMN-44: no journal entry is left" "$(journal_count)" 0
	logcat | grep -F "$disk" | tail -n 40 | sed 's/^/EVIDENCE I-DMN-44 log: /'
	end44 "$a" "$b" "$disk"
	disk=$(attach_image "$img")
	a=${disk}s1 b=${disk}s2
	check "I-DMN-44: both volumes mount rw again" wait_for 120 both_rw "$a" "$b"
	eq "I-DMN-44: the data of both is intact" "$(cat "$(mpoint_of "$a")/data.txt" "$(mpoint_of "$b")/data.txt" 2>&1 | tr '\n' ' ')" "first volume second volume "
else
	failf "I-DMN-44: NOT SHOWN: the disk '$disk' does not have two volumes mounted rw ($(state_of "$a") $(mount_of "$a"), $(state_of "$b") $(mount_of "$b"))"
	hdiutil info 2>&1 | grep '^/dev/' | sed 's/^/EVIDENCE I-DMN-44: /'
fi
end44 "$a" "$b" "$disk"
rm -f "$img"

echo "-- daemon log"
logcat | tail -30
stop_daemon

# I-DMN-34 (T-M7-60): while the seam file holds the volume's BSD name, the daemon reports its plain
# unmount (which worked: the mount is gone) as a time-out. The volume must not go back to Mounted:
# `ntfsmac unmount` answers "unmounting", the daemon logs that the unmount is still running, no
# UNMOUNT_BUSY -> Mounted follows, and the worker's end takes the volume to Appeared. If the volume
# is still Unmounting when looked at, `status` must show unmount_running and `mount` must be refused
# with it (the window is short here: the worker ends at once after a real unmount).
echo "== I-DMN-34 (T-M7-60): a plain unmount that answers late with the mount gone"
stallfile="$work/stall-plain-unmount"
: >"$stallfile"
chmod 644 "$stallfile"
start_daemon --stall-plain-unmount-file "$stallfile"
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
mp=$(mpoint_of "$bsd")
eq "I-DMN-34: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
printf '%s\n' "$bsd" >"$stallfile"
l34=$(logcat | wc -l | tr -d ' ')
out=$("$CLI" unmount "$bsd" 2>&1)
rc=$?
echo "$out"
s34=$(state_of "$bsd")
note "I-DMN-34: state right after the request: $s34"
check "I-DMN-34: ntfsmac unmount exits 0 and answers unmounting" sh -c '[ "$1" = 0 ] && case $2 in *unmounting*) true ;; *) false ;; esac' _ "$rc" "$out"
check "I-DMN-34: the state is not Mounted after the request" [ "$s34" != Mounted ]
if [ "$s34" = Unmounting ]; then
	r34=$(reason_of "$bsd")
	check "I-DMN-34: status shows the reason unmount_running (got: $r34)" sh -c 'case $1 in unmount_running | "unmount_running: "*) true ;; *) false ;; esac' _ "$r34"
	mout=$("$CLI" mount "$bsd" 2>&1)
	check "I-DMN-34: a mount request is refused with unmount_running" contains "$mout" "unmount_running"
fi
check "I-DMN-34: the volume returns to Appeared" wait_for 90 has_state "$bsd" Appeared
: >"$stallfile"
log34=$(logcat | tail -n +"$((l34 + 1))")
check "I-DMN-34: the seam reported the time-out" contains "$log34" "$bsd: test seam: the plain unmount worked and is reported as a time-out"
check "I-DMN-34: the daemon logged that the unmount is still running" contains "$log34" "$bsd: unmount by cli answered timeout but the mount is gone"
check "I-DMN-34: no UNMOUNT_BUSY -> Mounted" lacks "$log34" "$bsd: UNMOUNT_BUSY -> Mounted"
check "I-DMN-34: the mount point directory is gone" sh -c "[ -n '$mp' ] && [ ! -e '$mp' ]"
check "I-DMN-34: no worker is left" [ "$(workers)" = 0 ]
# the seam's unmount is real, so Disk Arbitration reports it and the session ends clean
check "I-DMN-34: the journal entry is gone (the session ended clean)" [ "$(journal_count)" = 0 ]
check "I-DMN-34: no 'not clean' line since the request" lacks "$log34" "not clean"
detach_image "$bsd"
rm -f "$img"

# I-DMN-34 b (T-M7-60): a mount that leaves the mount table without a call of the daemon (a `umount`
# in the guest) while the worker still runs. The worker is stopped (SIGSTOP) so that it cannot end
# at once; whether the kernel then removes the mount before the worker answers is not known for
# macFUSE 5.5.0, so the step checks the daemon only when the mount is gone, and says so otherwise.
# With the mount gone the tick must take the volume from Mounted to Unmounting (log "mount gone
# while the worker runs") and refuse a `mount` with unmount_running; after SIGCONT it ends Appeared.
stat_of() { ps -o stat= -p "$1" 2>/dev/null | tr -d ' '; }
is_held() { case $(stat_of "$1") in T*) ;; *) return 1 ;; esac; }
echo "== I-DMN-34 b (T-M7-60): a umount that the daemon did not make, with the worker held"
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
mp=$(mpoint_of "$bsd")
eq "I-DMN-34 b: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
wpid=$(ps -axww -o pid=,args= | awk -v m=" $mp -o " -v c="$INSTALL/ntfsmac-worker" 'index($0, c) && index($0, m) { print $1; exit }')
note "I-DMN-34 b: $bsd at '$mp', worker ${wpid:-none}"
if [ -n "$wpid" ] && [ -n "$mp" ]; then
	l34b=$(logcat | wc -l | tr -d ' ')
	# the worker must not stay stopped if the script ends between STOP and CONT
	trap 'sudo -n kill -CONT "$wpid" 2>/dev/null' EXIT
	trap 'sudo -n kill -CONT "$wpid" 2>/dev/null; exit 130' INT TERM
	sudo -n kill -STOP "$wpid"
	( tmo 60 umount "$mp" >"$work/umount34b.out" 2>&1; echo "umount rc $?" >>"$work/umount34b.out" ) &
	upid=$!
	# Evidence only, no check: whether the kernel removes the mount before the worker answers. The two VM
	# runs of T-M7-60 could not show the tick's look: the daemon took the held worker for one that had
	# ended and killed it (T-M7-138), so the volume went to Appeared through the worker's exit. The look
	# itself is covered by U-DMN-UMV-03.
	if wait_for 15 sh -c "! mount | grep -qF ' on $mp ('"; then
		note "I-DMN-34 b: the mount left the table while the worker was held; state $(state_of "$bsd"), reason $(reason_of "$bsd")"
	else
		note "I-DMN-34 b: the mount stayed listed for 15 s while the worker was held"
	fi
	check "I-DMN-34 b: the daemon has left the held worker alone (T-M7-138)" is_held "$wpid"
	sudo -n kill -CONT "$wpid" 2>/dev/null || true
	trap - EXIT INT TERM
	# evidence: what the daemon did while the worker was held
	logcat | tail -n +"$((l34b + 1))" | grep -F "$bsd" | head -n 40 | sed 's/^/I-DMN-34 b log: /'
	wait "$upid" 2>/dev/null
	cat "$work/umount34b.out"
	check "I-DMN-34 b: the volume returns to Appeared" wait_for 90 has_state "$bsd" Appeared
	check "I-DMN-34 b: no worker is left" [ "$(workers)" = 0 ]
else
	failf "I-DMN-34 b: the worker of '$mp' was not found"
fi
[ "$(state_of "$bsd")" = Appeared ] || { "$CLI" unmount "$bsd" >/dev/null 2>&1; wait_for 60 has_state "$bsd" Appeared || true; }
detach_image "$bsd"
rm -f "$img"
stop_daemon

# I-DMN-37 to I-DMN-39 (T-M7-80): one process holds the volume in one way at a time.
hpid=
# start_holder cwd|open|map PATH: sets hpid
start_holder() {
	: >"$work/holder.out"
	"$work/bin/dmn_holders" hold "$1" "$2" >"$work/holder.out" 2>&1 &
	hpid=$!
	wait_for 10 grep -q '^ready ' "$work/holder.out" && return 0
	failf "the holder ($1) did not start: $(cat "$work/holder.out")"
	return 1
}
stop_holder() {
	[ -z "$hpid" ] || { kill -9 "$hpid" 2>/dev/null; wait "$hpid" 2>/dev/null; }
	hpid=
}
now_ms() { perl -MTime::HiRes=time -e 'printf "%d", time * 1000'; }
# watch_wait BSD: dmn_watch.pl beside a wait with asked_state, from $t0 on. watch_end TEXT: all that it saw when
# something was late, else its last line only
watch_wait() {
	: >"$work/ask"
	sudo -n perl "$d/tests/integration/daemon/dmn_watch.pl" "$t0" "$work/ask" "$LOG" "$CLI" "$1" \
		"$(ps -o pgid= -p $$ | tr -d ' ')" >"$work/watch.out" 2>&1 &
}
watch_end() {
	echo end >>"$work/ask"
	wait_for 90 grep -q '^watch: end' "$work/watch.out" || echo "$1: the watcher did not end"
	if grep -q ' ms: LATE' "$work/watch.out"; then cat "$work/watch.out"; else tail -n 2 "$work/watch.out"; fi |
		grep -v '^watch: end' | sed "s/^/$1: /"
}
# asked_state BSD STATE: has_state, with the lines for dmn_watch.pl (no new program between them and the question)
asked_state() {
	echo question >>"$work/ask"
	_as=$(state_of "$1")
	echo "answer '$_as'" >>"$work/ask"
	[ "$_as" = "$2" ]
}
worker_of() { ps -axww -o pid=,args= | awk -v m=" $1 -o " -v c="$INSTALL/ntfsmac-worker" 'index($0, c) && index($0, m) { print $1; exit }'; }
# search_as_root: one search for the holders of $mp, with a limit of 10 s
search_as_root() { sudo -n "$work/bin/dmn_holders" search "$mp" 10 2>&1; }
is_running() { case $(stat_of "$1") in "" | T*) return 1 ;; esac; }
# The premise of I-DMN-38. Each part is false with the reason in $why.
# worker_held: the worker is in state T and its mount is in the table
worker_held() {
	case $(stat_of "$wpid") in
	T*) ;;
	"") why="the worker $wpid is gone"; return 1 ;;
	*) why="the worker $wpid is in state $(stat_of "$wpid"), not T"; return 1 ;;
	esac
	mount | grep -qF " on $mp (" || { why="the mount left the table while the worker was in state T"; return 1; }
}
# volume_silent PATH: an lstat of a name that nobody has asked for gets no answer in 5 s
volume_silent() {
	st=$("$work/bin/dmn_holders" stat "$1" 5)
	case $st in *blocked*) return 0 ;; esac
	why="the volume still answers: lstat of a new name gave $st"
	return 1
}
not_unmounting() { [ "$(state_of "$1")" != Unmounting ]; }
# no_process PID: no process of any user has this id (kill -0 of a root process fails for another user)
no_process() { [ -z "$(ps -o pid= -p "$1")" ]; }
# no_dir PATH: /Volumes has no such name. Only the list is read: a look at the name itself can wait for an unmount
no_dir() { ! /bin/ls -f /Volumes | grep -qxF -e "${1#/Volumes/}"; }
# finds TEXT PID: the answer of a search names PID
finds() { case "$1 " in "SEARCH n="*" pids=$2 "* | "SEARCH n="*" pids="*" $2 "*) return 0 ;; esac; return 1; }

echo "== I-DMN-37 (T-M7-80): ntfsmac unmount of a volume that a process holds"
if cc -std=c17 -Wall -Wextra -O2 -I include -I src/daemon -o "$work/bin/dmn_holders" \
	tests/integration/daemon/dmn_holders.c src/daemon/unmount.c src/daemon/unreaped.c src/common/log.c; then
	start_daemon
	# Not the fixture of I-DMN-34 b: that session can end unclean, and then its journal entry stays and
	# the next mount of the same volume (the same serial) is read-only.
	img=$(fresh_image clean-256m-4k)
	bsd=$(attach_image "$img")
	wait_for 120 settled_row "$bsd" || true
	mp=$(mpoint_of "$bsd")
	mount_diag "$bsd"
	eq "I-DMN-37: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	echo "held" >"$mp/held.txt" && sync
	note "I-DMN-37: $(ps -ax | wc -l | tr -d ' ') processes in the guest"
	for how in cwd open map; do
		target=$mp/held.txt
		[ "$how" != cwd ] || target=$mp
		start_holder "$how" "$target"
		l37=$(logcat | wc -l | tr -d ' ')
		t0=$(now_ms)
		out=$("$CLI" unmount "$bsd" 2>&1)
		rc=$?
		ms=$(($(now_ms) - t0))
		echo "$out"
		echo "EVIDENCE I-DMN-37 $how: ntfsmac unmount rc $rc after $ms ms, holder $hpid"
		check "I-DMN-37 $how: the request fails and says that the volume is in use" \
			sh -c '[ "$1" -ne 0 ] && case $2 in *"The volume is in use"*) true ;; *) false ;; esac' _ "$rc" "$out"
		check "I-DMN-37 $how: the answer names the process $hpid" contains "$out" "Process $hpid has"
		check "I-DMN-37 $how: the volume goes back to Mounted" wait_for 10 has_state "$bsd" Mounted
		# the duration in this line is that of the unmount call alone (4 retries: about 1.2 s)
		logcat | tail -n +"$((l37 + 1))" | grep -F -e "$bsd: unmount by cli" -e "the search for the processes" |
			sed "s/^/EVIDENCE I-DMN-37 $how log: /"
		stop_holder
	done

	echo "== I-DMN-40 a (T-M7-140): the search and a deleted directory or file"
	# The first search is the control. The last one comes later because the kernel can answer from attributes that
	# it has kept; whether it asked the file system by then is not known.
	for how in cwd open map; do
		target=$mp/deleted-$how
		if [ "$how" = cwd ]; then mkdir "$target"; else echo "deleted" >"$target"; fi
		start_holder "$how" "$target"
		r=$(search_as_root)
		check "I-DMN-40 a $how: before the delete the search finds the process" finds "$r" "$hpid"
		check "I-DMN-40 a $how: and no look failed ($r)" contains "$r" " unknown=0 "
		if [ "$how" = cwd ]; then rmdir "$target"; else rm -f "$target"; fi
		check "I-DMN-40 a $how: the name is gone" [ ! -e "$target" ]
		for after in 0 10; do
			sleep "$after"
			r=$(search_as_root)
			echo "EVIDENCE I-DMN-40 a $how, $after s after the delete: $r (holder $hpid)"
			check "I-DMN-40 a $how, $after s after the delete: the search finds the process" finds "$r" "$hpid"
		done
		stop_holder
	done

	echo "== I-DMN-40 b (T-M7-140): the wait for an indexer starts when every look works"
	cp "$work/bin/dmn_holders" "$work/bin/mdworker_held"
	: >"$work/holder.out"
	"$work/bin/mdworker_held" hold open "$mp/held.txt" >"$work/holder.out" 2>&1 &
	hpid=$!
	if wait_for 10 grep -q '^ready ' "$work/holder.out"; then
		l40=$(logcat | wc -l | tr -d ' ')
		out=$("$CLI" unmount "$bsd" 2>&1)
		rc=$?
		echo "$out"
		sleep 5 # two more steps of the wait
		st=$(state_of "$bsd")
		echo "EVIDENCE I-DMN-40 b: ntfsmac unmount rc $rc, state after 5 s $st, holder $hpid ($(ps -o comm= -p "$hpid"))"
		check "I-DMN-40 b: the request does not say that the volume is in use" lacks "$out" "in use"
		eq "I-DMN-40 b: the volume stays Unmounting while the process holds it" "$st" Unmounting
		check "I-DMN-40 b: the mount is still there" sh -c 'mount | grep -qF " on $1 ("' _ "$mp"
		stop_holder
		check "I-DMN-40 b: the volume is unmounted once the process has ended" wait_for 30 has_state "$bsd" Appeared
		log40=$(logcat | tail -n +"$((l40 + 1))")
		printf '%s\n' "$log40" | grep -F -e "$bsd: unmount" -e "the search for the processes" |
			sed 's/^/EVIDENCE I-DMN-40 b log: /'
		check "I-DMN-40 b: the log says that the daemon waits" contains "$log40" "held only by Spotlight or Quick Look"
		check "I-DMN-40 b: and no look at a process failed" lacks "$log40" "could not be looked at"
		"$CLI" mount "$bsd" 2>&1
		check "I-DMN-40 b: the volume is mounted again" wait_for 120 has_state "$bsd" Mounted
	else
		failf "I-DMN-40 b: the process did not start: $(cat "$work/holder.out")"
	fi
	stop_holder

	# I-DMN-39: the search asks for the regions with a file only (value 22, src/daemon/unmount.c). As the
	# kernel's source reads, that call answers EINVAL when the next file belongs to a mount that was removed
	# by force, and EINVAL is also the answer after the last region, so the walk ends there and a file
	# mapped after it is not seen. The "region" lines show what this kernel really does. The process is not
	# found only for that reason: KNOWN-FAIL (ADR-028, amendment of T-M7-80). For any other: FAIL.
	echo "== I-DMN-39 (T-M7-80): a process that also maps a file of an earlier mount"
	go=$work/remap.go
	rm -f "$go"
	"$work/bin/dmn_holders" remap "$mp/held.txt" "$go" >"$work/holder.out" 2>&1 &
	hpid=$!
	if wait_for 10 grep -q '^ready ' "$work/holder.out"; then
		"$CLI" unmount --force "$bsd" 2>&1
		check "I-DMN-39: the forced unmount works while the file is mapped" wait_for 90 has_state "$bsd" Appeared
		"$CLI" mount "$bsd" 2>&1
		check "I-DMN-39: the volume is mounted again at the same place" wait_for 120 has_state "$bsd" Mounted
		eq "I-DMN-39: the mount point" "$(mpoint_of "$bsd")" "$mp"
		: >"$go"
		if wait_for 10 grep -q '^mapped' "$work/holder.out"; then
			grep '^region ' "$work/holder.out" | sed 's/^/EVIDENCE I-DMN-39: /'
			r=$(search_as_root)
			echo "EVIDENCE I-DMN-39: $r (holder $hpid)"
			if finds "$r" "$hpid"; then
				pass "I-DMN-39: the search finds the process"
			elif grep -q '^region first value=22 rc=0 errno=22 ' "$work/holder.out" &&
				grep -qF "region second value=22 rc=1272 errno=0 same=1 path=$mp/held.txt" "$work/holder.out"; then
				echo "KNOWN-FAIL: I-DMN-39: the search does not find the process: value 22 answers EINVAL at the file of the earlier mount, as after the last region"
			else
				failf "I-DMN-39: the search finds the process"
			fi
		else
			failf "I-DMN-39: the second mapping was not made: $(cat "$work/holder.out")"
		fi
	else
		failf "I-DMN-39: the process did not start: $(cat "$work/holder.out")"
	fi
	stop_holder

	# I-DMN-38 a: the structures that the search reads carry the attributes of each file, so the kernel may
	# ask the file system for them. Does that wait for a worker that does not answer? SIGSTOP stands for
	# such a worker (one that waits for a failing disk looks the same from the kernel's side).
	#
	# The daemon runs, and its poll looks at the worker every 250 ms. Before T-M7-138 it took a stopped one
	# for one that had ended, and killed it (waitid() with WEXITED reports a stopped child too on macOS).
	#
	# For each way to hold the volume: a search with everything running, then at 1 s and at about 21 s after
	# SIGSTOP (attributes that the kernel keeps for a time can hide a wait). The premise is looked at before
	# the first search and after the last one: the worker in state T, the mount in the table, and at the end
	# an lstat of a new name that gets no answer. That lstat is last, because a request that waits in the
	# volume could itself hold up a search. PASS or FAIL about the search is said only when all of it is true.
	# The lstat of the held file tells whether the kernel still had its attributes: when that one waits and
	# the search does not, the search never asks; when both answer, only this time is shown.
	# The worker is stopped for less than 60 s (the default daemon_timeout of macFUSE).
	echo "== I-DMN-38 a (T-M7-80): the search for the holders with the worker stopped"
	wpid=$(worker_of "$mp")
	go_on() { sudo -n kill -CONT "$wpid" 2>/dev/null; }
	if [ -n "$wpid" ] && has_state "$bsd" Mounted; then
		# it must not stay stopped if the script ends between STOP and CONT
		trap 'go_on; stop_holder' EXIT
		trap 'go_on; stop_holder; exit 130' INT TERM
		for how in cwd open map; do
			target=$mp/held.txt
			[ "$how" != cwd ] || target=$mp
			start_holder "$how" "$target" || break
			la=$(logcat | wc -l | tr -d ' ')
			r0=$(search_as_root)
			echo "EVIDENCE I-DMN-38 a $how: all running: $r0 (holder $hpid)"
			shown=no why='' r1='' r2=''
			sudo -n kill -STOP "$wpid"
			sleep 1
			if ! finds "$r0" "$hpid"; then
				why="the search does not find the process with everything running"
			elif worker_held; then
				r1=$(search_as_root)
				echo "EVIDENCE I-DMN-38 a $how: worker stopped for 1 s: $r1"
				sleep 20
				r2=$(search_as_root)
				echo "EVIDENCE I-DMN-38 a $how: worker stopped for 21 s or more: $r2"
				echo "EVIDENCE I-DMN-38 a $how: lstat of the held file: $("$work/bin/dmn_holders" stat "$target" 5)"
				if worker_held && volume_silent "$mp/new-a-$how"; then
					shown=yes
					echo "EVIDENCE I-DMN-38 a $how: worker in state $(stat_of "$wpid"), mount in the table, lstat of a new name: $st"
				fi
			fi
			sudo -n kill -CONT "$wpid" 2>/dev/null
			if [ "$shown" = yes ]; then
				check "I-DMN-38 a $how: the search answers with the worker stopped" lacks "$r1 $r2" blocked
				check "I-DMN-38 a $how: and it finds the process" sh -c '[ "$1$2" = 00 ]' _ \
					"$(finds "$r1" "$hpid"; echo $?)" "$(finds "$r2" "$hpid"; echo $?)"
			else
				failf "I-DMN-38 a $how: NOT SHOWN: $why"
			fi
			sleep 2
			stop_holder
			logcat | tail -n +"$((la + 1))" | grep -F "$bsd" | head -n 20 | sed "s/^/EVIDENCE I-DMN-38 a $how log: /"
			if ! is_running "$wpid" || ! has_state "$bsd" Mounted; then
				failf "I-DMN-38 a $how: worker and mount did not go on after SIGCONT (worker '$(stat_of "$wpid")', state $(state_of "$bsd"))"
				break
			fi
		done

		# I-DMN-38 b: the request, and then the daemon itself, must answer whatever unmount(2) and the search
		# do. What the volume's queue does meanwhile is recorded, not checked: unmount(2) may run into its
		# bound of 6 s (then there is no search) or answer EBUSY (then there is one). Nothing is said before the
		# worker was looked at again. A file written right before the stop is compared after the next mount.
		echo "== I-DMN-38 b (T-M7-80): ntfsmac unmount of a held volume with the worker stopped"
		if is_running "$wpid" && has_state "$bsd" Mounted && start_holder open "$mp/held.txt"; then
			l38=$(logcat | wc -l | tr -d ' ')
			why=
			dd if=/dev/urandom of="$work/data-b.bin" bs=1m count=4 2>/dev/null
			cp "$work/data-b.bin" "$mp/data-b.bin" || failf "I-DMN-38 b: the file was not written"
			sudo -n kill -STOP "$wpid"
			sleep 2
			if worker_held && volume_silent "$mp/new-b"; then
				t0=$(now_ms)
				out=$(tmo 20 "$CLI" unmount "$bsd" 2>&1)
				rc=$?
				ums=$(($(now_ms) - t0))
				echo "$out"
				echo "EVIDENCE I-DMN-38 b: ntfsmac unmount rc $rc after $ums ms"
				slow=0 bad=0
				for i in 1 2 3 4; do
					t0=$(now_ms)
					lo=$(tmo 20 "$CLI" list 2>&1)
					ms=$(($(now_ms) - t0))
					echo "EVIDENCE I-DMN-38 b: list $i after $ms ms: $(printf '%s\n' "$lo" | awk -v b="$bsd" '$1 == b')"
					[ "$ms" -lt 5000 ] || slow=$((slow + 1))
					contains "$lo" "$bsd" || bad=$((bad + 1))
					sleep 4
				done
				# the mount may be gone by now (the unmount came through); the worker must still be stopped
				case $(stat_of "$wpid") in
				T*)
					check "I-DMN-38 b: the request is answered within 6 s ($ums ms)" [ "$ums" -lt 6000 ]
					check "I-DMN-38 b: the control socket answers each list within 5 s and shows the volume" \
						[ "$slow$bad" = 00 ]
					;;
				*) failf "I-DMN-38 b: NOT SHOWN: the worker did not stay stopped (state '$(stat_of "$wpid")')" ;;
				esac
			else
				failf "I-DMN-38 b: NOT SHOWN: $why"
			fi
			logcat | tail -n +"$((l38 + 1))" | grep -F -e "$bsd" -e "the search for the processes" | head -n 40 |
				sed 's/^/EVIDENCE I-DMN-38 b log: /'
			sudo -n kill -CONT "$wpid" 2>/dev/null || true
		else
			failf "I-DMN-38 b: NOT SHOWN: no running worker with a mounted, held volume to start with"
		fi
		stop_holder
		trap - EXIT INT TERM
	else
		failf "I-DMN-38: NOT SHOWN: worker '$wpid', state $(state_of "$bsd")"
	fi
	# The volume is free again: it is unmounted, or it was already (an unmount call that came through late)
	wait_for 40 not_unmounting "$bsd" || true
	note "I-DMN-38: state after the holder ended: $(state_of "$bsd")"
	[ "$(state_of "$bsd")" != Mounted ] || "$CLI" unmount "$bsd" 2>&1
	check "clean-up after I-DMN-38: the volume returns to Appeared once nobody holds it" wait_for 90 has_state "$bsd" Appeared
	check "clean-up after I-DMN-38: no worker is left" [ "$(workers)" = 0 ]
	note "I-DMN-38 b: journal entries after the session: $(journal_count)"

	# I-DMN-38 c (T-M7-138): the end of the daemon with the worker stopped. The worker answers no unmount, so
	# the daemon runs through both limits (6 s plain, 10 s forced) and then kills it at once. macOS can be busy
	# with the unmount for much longer, and every look at the mount point directory waits for that: the daemon
	# must end all the same. The directory can be left; it is removed here.
	echo "== I-DMN-38 c (T-M7-138): the daemon is stopped while the worker is"
	"$CLI" mount "$bsd" 2>&1
	wait_for 120 settled_row "$bsd" || true
	mp=$(mpoint_of "$bsd")
	mount_diag "$bsd"
	eq "I-DMN-38 b: the volume mounts rw again: the session with the stopped worker ended clean" \
		"$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	check "I-DMN-38 b: the file written before the stop is on the volume" cmp "$work/data-b.bin" "$mp/data-b.bin"
	wpid=$(worker_of "$mp")
	dpid=$(daemon_pid)
	if [ -n "$wpid" ] && [ -n "$dpid" ] && has_state "$bsd" Mounted; then
		trap go_on EXIT
		trap 'go_on; exit 130' INT TERM
		l38=$(logcat | wc -l | tr -d ' ')
		why=
		sudo -n kill -STOP "$wpid"
		sleep 2
		if worker_held; then
			t0=$(now_ms)
			stop_daemon
			check "I-DMN-38 c: the daemon ends" wait_for 70 no_process "$dpid"
			ms=$(($(now_ms) - t0))
			log38=$(logcat | tail -n +"$((l38 + 1))")
			printf '%s\n' "$log38" | head -n 30 | sed 's/^/EVIDENCE I-DMN-38 c log: /'
			echo "EVIDENCE I-DMN-38 c: the daemon ended after $ms ms"
			check "I-DMN-38 c: within its limit of 50 s ($ms ms)" [ "$ms" -lt 50000 ]
			check "I-DMN-38 c: it killed the worker only after its wait or a failed forced unmount" \
				contains "$log38" "$bsd: shutdown: the worker is still running after"
			check "I-DMN-38 c: it ended by itself, after the last step of its stop" contains "$log38" "ntfsmacd: stopped"
			check "I-DMN-38 c: every volume was settled" lacks "$log38" "not every volume was settled"
			check "I-DMN-38 c: no worker is left" wait_for 10 no_workers
			check "I-DMN-38 c: no mount is left" wait_for 30 no_fuse_mounts
			check "I-DMN-38 c: the journal entry stays: a session whose worker was killed is not clean" [ "$(journal_count)" = 1 ]
			echo "EVIDENCE I-DMN-38 c: the mount point directory is $(no_dir "$mp" && echo gone || echo left)"
			st=$("$work/bin/dmn_holders" stat "$mp" 120)
			echo "EVIDENCE I-DMN-38 c: lstat of it: $st, $((($(now_ms) - t0) / 1000)) s after the stop began"
			echo "EVIDENCE I-DMN-38 c: FUSE mounts after that: $(mount | grep -cF macfuse)"
		else
			failf "I-DMN-38 c: NOT SHOWN: $why"
		fi
		go_on
		trap - EXIT INT TERM
	else
		failf "I-DMN-38 c: NOT SHOWN: worker '$wpid', daemon '$dpid', state $(state_of "$bsd")"
	fi
	stop_daemon

	# I-DMN-38 d (T-M7-138): the same directory while the daemon goes on: the worker is stopped, the mount leaves
	# the table with the unmount, and the worker is then killed. The volume must not wait for the directory.
	echo "== I-DMN-38 d (T-M7-138): a worker that is killed while macOS is busy with the unmount"
	case ${st:-} in "STAT rc="*) sudo -n rmdir "$mp" 2>/dev/null ;; esac # only when the name answers: rmdir has no limit
	reset_journal
	start_daemon
	# hang_unmount PART [--force]: the volume is mounted, its worker is stopped, `ntfsmac unmount` (with --force: the
	# forced one at once) runs into its limit, the worker is killed, and the daemon settles the volume while macOS
	# is still busy with the unmount
	hang_unmount() {
		hang_make "$@" || return 1
		watch_wait "$bsd"
		[ -n "$why" ] || check "I-DMN-38 $1: the volume returns to Appeared within 15 s" wait_for 15 asked_state "$bsd" Appeared
		echo "EVIDENCE I-DMN-38 $1: $(state_of "$bsd") $(($(now_ms) - t0)) ms after the kill"
		watch_end "EVIDENCE I-DMN-38 $1 watch"
		# part h has a sign of its own: the name can answer while a look at an open file does not
		[ -n "$why" ] || [ "$1" = h ] || contains "$(new38)" "no answer about the directory $mp," ||
			why="macOS was not busy with the unmount"
		[ -n "$why" ] || return 0
		failf "I-DMN-38 $1: NOT SHOWN: $why"
		new38 | grep -F "$bsd" | tail -n 30 | sed "s/^/EVIDENCE I-DMN-38 $1 log: /"
		return 1
	}
	# hang_make PART [--force]: the same up to the kill, at $t0; $why is not empty when the state was not made.
	# $last_step: a function to call right before the worker is stopped
	last_step=
	hang_make() {
		wait_for 120 settled_row "$bsd" || true
		has_state "$bsd" Mounted || "$CLI" mount "$bsd" 2>&1
		wait_for 120 has_state "$bsd" Mounted || true
		mp=$(mpoint_of "$bsd")
		wpid=$(worker_of "$mp")
		l38=$(logcat | wc -l | tr -d ' ')
		if [ -z "$wpid" ] || ! has_state "$bsd" Mounted; then
			failf "I-DMN-38 $1: NOT SHOWN: worker '$wpid', state $(state_of "$bsd")"
			return 1
		fi
		[ -z "$last_step" ] || "$last_step" || return 1
		sudo -n kill -STOP "$wpid"
		sleep 2
		tmo 20 "$CLI" unmount "$bsd" ${2:+"$2"} 2>&1
		sleep 6 # the plain unmount has reached its limit (6 s, and 1 s for its child)
		[ -z "${2:-}" ] || sleep 5 # the forced one has 10 s
		# Spotlight can hold a new volume: the plain unmount is then refused and the daemon waits. A forced one is not
		if mount | grep -qF " on $mp ("; then
			echo "EVIDENCE I-DMN-38 $1: the mount is still there after the ${2:-plain} unmount, state $(state_of "$bsd")"
			new38 | grep -F "$bsd: unmount" | tail -n 4 | sed "s/^/EVIDENCE I-DMN-38 $1 log: /"
			"$CLI" unmount "$bsd" --force 2>&1
			sleep 10
		fi
		why=
		[ "$(state_of "$bsd")" = Unmounting ] || why="the state is $(state_of "$bsd"), not Unmounting"
		! mount | grep -qF " on $mp (" || why="the mount is still in the table"
		dpid=$(daemon_pid)
		t0=$(now_ms)
		sudo -n kill -KILL "$wpid"
		return 0
	}
	new38() { logcat | tail -n +"$((l38 + 1))"; }
	has_line() { new38 | grep -qF -e "$1"; }
	# waited_and_mounted PART BSD: the attach waited for the name, went on, and the volume is mounted
	waited_and_mounted() {
		check "I-DMN-38 $1: the attach waits for the name" wait_for 30 has_line "$2: macOS is still busy with an unmount"
		check "I-DMN-38 $1: the daemon answers meanwhile" sh -c '"$1" list >/dev/null' _ "$CLI"
		check "I-DMN-38 $1: the volume is mounted once the name answers" wait_for 120 has_state "$2" Mounted
		echo "EVIDENCE I-DMN-38 $1: $(state_of "$2") $(mount_of "$2") at $(mpoint_of "$2"), $((($(now_ms) - t0) / 1000)) s after the kill"
		check "I-DMN-38 $1: the log says that the attach went on" has_line "$2: the name of this volume answers again"
	}
	trap go_on EXIT
	trap 'go_on; exit 130' INT TERM
	if hang_unmount d; then
		old=$bsd
		tmo 60 hdiutil detach "/dev/$bsd" 2>&1 || tmo 60 hdiutil detach "/dev/$bsd" -force 2>&1
		bsd=$(attach_image "$img")
		echo "EVIDENCE I-DMN-38 d: $old is attached again as $bsd, $((($(now_ms) - t0) / 1000)) s after the kill"
		waited_and_mounted d "$bsd"
		new38 | grep -F disk | head -n 60 | sed 's/^/EVIDENCE I-DMN-38 d log: /'
	fi
	# A new copy of the image: the last one is dirty now, so its mount would be ro.
	echo "== I-DMN-38 e (T-M7-138): a second disk of the same name while macOS is busy with the unmount"
	go_on
	detach_image "$bsd"
	rm -f "$img"
	reset_journal
	img=$(fresh_image clean-256m-4k)
	bsd=$(attach_image "$img")
	# The second disk is attached before macOS is busy: a new attach can itself wait for the unmount.
	wait_for 120 has_state "$bsd" Mounted || true
	cp "$d/fixtures/clean-256m-4k.img" "$work/second.img"
	second=$(attach_image "$work/second.img")
	wait_for 120 has_state "$second" Mounted || true
	"$CLI" unmount "$second" 2>&1
	check "I-DMN-38 e: the second disk ($second) is attached and not mounted" wait_for 90 has_state "$second" Appeared
	if hang_unmount e; then
		# How the busy unmount ends is not ours to choose. With success: this rmdir takes the directory without the
		# record of the first disk, the second disk can be mounted at the same path, and the retries of the first
		# record must not touch it. Without success: the old mount is listed again, and a retry must remove it.
		# rmdir runs in the background and is never waited for: it has no limit.
		sudo -n rmdir "$mp" 2>/dev/null &
		"$CLI" mount "$second" 2>&1
		waited_and_mounted e "$second" # another record: it asks for the name before it makes a mount point
		mp2=$(mpoint_of "$second")
		wpid2=$(worker_of "$mp2")
		echo "EVIDENCE I-DMN-38 e: first disk at $mp, second at $mp2; FUSE mounts now:"
		mount | grep -F macfuse | sed 's/^/EVIDENCE I-DMN-38 e:   /'
		sleep 15 # longer than the time between two retries
		check "I-DMN-38 e: the second disk is still mounted after a retry for the first" has_state "$second" Mounted
		check "I-DMN-38 e: with the same worker ($wpid2)" [ "$(worker_of "$mp2")" = "${wpid2:-none}" ]
		check "I-DMN-38 e: only the mount of the second disk is left" [ "$(mount | grep -cF macfuse)" = 1 ]
		check "I-DMN-38 e: and it is that of the second disk" sh -c 'mount | grep -qF " on $1 ("' _ "$mp2"
		# "left: denied" is right when the second disk has the path: the directory is not that of the record
		[ "$mp2" = "$mp" ] || check "I-DMN-38 e: no directory was left" lacks "$(new38)" "$bsd: the mount point directory was left"
		check "I-DMN-38 e: the retry has settled the record of the first disk" has_line "$bsd: the mount left after the teardown is gone (retry)"
		"$CLI" mount "$bsd" 2>&1
		check "I-DMN-38 e: the first disk is mounted again" wait_for 60 has_state "$bsd" Mounted
		new38 | head -n 90 | sed 's/^/EVIDENCE I-DMN-38 e log: /'
	fi
	detach_image "$second"
	rm -f "$work/second.img"
	echo "== I-DMN-38 f (T-M7-138): the daemon is stopped while an attach waits for the name"
	go_on
	detach_image "$bsd"
	rm -f "$img"
	reset_journal
	img=$(fresh_image clean-256m-4k)
	bsd=$(attach_image "$img")
	if hang_unmount f; then
		"$CLI" mount "$bsd" 2>&1
		check "I-DMN-38 f: the attach waits for the name" wait_for 30 has_line "$bsd: macOS is still busy with an unmount"
		dpid=$(daemon_pid)
		t0=$(now_ms)
		stop_daemon
		check "I-DMN-38 f: the daemon ends" wait_for 60 no_process "$dpid"
		ms=$(($(now_ms) - t0))
		check "I-DMN-38 f: within 10 s ($ms ms)" [ "$ms" -le 10000 ]
		check "I-DMN-38 f: after the last step of its stop" has_line "ntfsmacd: stopped"
		check "I-DMN-38 f: every volume was settled" lacks "$(new38)" "not every volume was settled"
		check "I-DMN-38 f: the wait had not ended by itself" lacks "$(new38)" "$bsd: the name of this volume answers again"
		new38 | tail -n 12 | sed 's/^/EVIDENCE I-DMN-38 f log: /'
		echo "EVIDENCE I-DMN-38 f: lstat of the directory: $("$work/bin/dmn_holders" stat "$mp" 120)"
		back=$(mount | grep -cF " on $mp (macfuse")
		echo "EVIDENCE I-DMN-38 f: FUSE mounts after that: $(mount | grep -cF macfuse), of this volume: $back"
		# An unmount that ends without success leaves the mount in the table, without a worker, and here no daemon
		# is there to remove it. The journal entry of the session names it, so the next start does.
		l38=0 # a new log
		start_daemon
		if [ "$back" != 0 ]; then
			check "I-DMN-38 f: the next start removes the mount that came back" \
				wait_for 30 has_line "restart: forced unmount of a mount of the earlier daemon: ok"
		else
			echo "EVIDENCE I-DMN-38 f: NOT SHOWN: the mount did not come back, so the next start had none to remove"
		fi
		wait_for 120 settled_row "$bsd" || true
		has_state "$bsd" Mounted || "$CLI" mount "$bsd" 2>&1
		check "I-DMN-38 f: the volume is mounted again" wait_for 120 has_state "$bsd" Mounted
		eq "I-DMN-38 f: and it is the only FUSE mount" "$(mount | grep -cF macfuse)" 1
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		check "I-DMN-38 f: no mount is left at the end" wait_for 90 no_fuse_mounts # Spotlight can hold it for 60 s
	fi
	echo "== I-DMN-38 g (T-M7-145): the daemon is started again while macOS is busy with the unmount"
	go_on
	detach_image "$bsd"
	rm -f "$img"
	reset_journal
	img=$(fresh_image clean-256m-4k)
	bsd=$(attach_image "$img")
	wait_for 120 has_state "$bsd" Mounted || true
	# The second disk has another name: an attach for the same name waits until macOS has ended the unmount (part
	# e), and the disk would be mounted only after the old mount is back.
	img2=$(fresh_image clean-64m-4k)
	second=$(attach_image "$img2")
	wait_for 120 has_state "$second" Mounted || true
	"$CLI" unmount "$second" 2>&1
	check "I-DMN-38 g: the second disk ($second) is attached and not mounted" wait_for 90 has_state "$second" Appeared
	# old_back: a mount is at the path of the first disk, and it is not one that the new daemon made there
	old_back() { mount | grep -qF " on $mp (macfuse" && [ "$(mpoint_of "$bsd")" != "$mp" ]; }
	old_gone() { ! old_back; }
	if hang_unmount g; then
		dpid=$(daemon_pid)
		stop_daemon
		check "I-DMN-38 g: the daemon ends" wait_for 60 no_process "$dpid"
		l38=0 # a new log
		t0=$(now_ms)
		start_daemon
		wait_for 30 has_state "$second" Mounted || "$CLI" mount "$second" 2>&1
		check "I-DMN-38 g: the second disk is mounted by the new daemon" wait_for 60 has_state "$second" Mounted
		wpid2=$(worker_of "$(mpoint_of "$second")")
		echo "EVIDENCE I-DMN-38 g: the second disk is mounted $((($(now_ms) - t0) / 1000)) s after the start, worker ${wpid2:-none}; the old mount is $(old_back && echo back || echo "not in the table")"
		if wait_for 80 old_back; then
			echo "EVIDENCE I-DMN-38 g: the old mount is back $((($(now_ms) - t0) / 1000)) s after the start"
			check "I-DMN-38 g: the watcher leaves it to the later look" \
				wait_for 10 has_line "of the earlier daemon in the mount table, left to the later look"
			check "I-DMN-38 g: the later look removes it" \
				wait_for 120 has_line "restart: forced unmount of a mount of the earlier daemon: ok"
			check "I-DMN-38 g: it is gone from the table" wait_for 10 old_gone
			echo "EVIDENCE I-DMN-38 g: gone $((($(now_ms) - t0) / 1000)) s after the start"
		else
			echo "EVIDENCE I-DMN-38 g: NOT SHOWN: the old mount did not come back after the start"
		fi
		sleep 5 # longer than the time between two looks of the watcher
		check "I-DMN-38 g: the second disk is still mounted" has_state "$second" Mounted
		check "I-DMN-38 g: with the same worker (${wpid2:-none})" [ "$(worker_of "$(mpoint_of "$second")")" = "${wpid2:-none}" ]
		check "I-DMN-38 g: no mount was taken for a stray one" lacks "$(new38)" "is not a volume of this daemon"
		echo "EVIDENCE I-DMN-38 g: the first disk is $(state_of "$bsd") $(mount_of "$bsd") at $(mpoint_of "$bsd"); FUSE mounts:"
		mount | grep -F macfuse | sed 's/^/EVIDENCE I-DMN-38 g:   /'
		new38 | head -n 80 | sed 's/^/EVIDENCE I-DMN-38 g log: /'
		"$CLI" unmount "$second" >/dev/null 2>&1
		check "I-DMN-38 g: the session of the second disk ended clean" wait_for 90 has_line "unmounted, all data written."
	fi
	detach_image "$second"
	rm -f "$img2"

	# I-DMN-38 h (T-M7-149): once a worker has ended, the daemon asks about every open file of the user's processes,
	# to see whether one still has the device (look_run(), src/daemon/spawn.c). For a file of a volume whose forced
	# unmount macOS has not ended, that question gets no answer until it has (2026-12-23: 30 s and more; the lstat of
	# the mount point answers at once, so it is no sign here). The same question is asked here, as root like the
	# daemon and in a child with a limit of 10 s: once with everything running (the control), then from the end of
	# the worker on, every 0.5 s, until one gets no answer. None is asked while the worker is stopped: one that
	# waits there could itself hold up the unmount.
	#   EVIDENCE   the answers, and that one got none: the state is there
	#   PASS/FAIL  what the daemon does then. Its own looks have 2 s together, so the volume leaves Unmounting
	#              within 15 s as in the parts d to f (2 s for the end of the error channel, 3 s for the directory
	#              of the mount, and 3 to 5 s without a hang). It looks again once macOS has ended the unmount
	#   NOT SHOWN  (a FAIL) no look was without an answer, of this script or of the daemon
	mute="the look at the open files got no answer in its time"
	# has_ended PID: it is gone, or a zombie, which holds nothing any more
	has_ended() { case $(stat_of "$1") in "" | Z*) ;; *) return 1 ;; esac; }
	look_open() { sudo -n "$work/bin/dmn_holders" fdinfo "$hpid" "$hfd" 10 2>&1; }
	# looks_after_kill: 20 looks from the end of the worker on; the first one without an answer is the last
	looks_after_kill() {
		lk_end=$(($(date +%s) + 90))
		until has_ended "$wpid"; do
			[ "$(date +%s)" -le "$lk_end" ] || { echo "the worker $wpid did not end within 90 s"; return; }
			sleep 0.1
		done
		lk_n=0
		while [ "$lk_n" -lt 20 ]; do
			lk=$(look_open)
			echo "$(now_ms) $lk" # when it was answered
			case $lk in *blocked*) return ;; esac
			lk_n=$((lk_n + 1))
			sleep 0.5
		done
	}
	# h_ready: a new image is mounted rw. part: the name of the part in a message
	part=h
	h_ready() {
		go_on
		detach_image "$bsd"
		rm -f "$img"
		reset_journal
		img=$(fresh_image clean-256m-4k)
		bsd=$(attach_image "$img")
		wait_for 120 has_state "$bsd" Mounted || true
		mp=$(mpoint_of "$bsd")
		wpid=$(worker_of "$mp")
		if [ -z "$wpid" ] || ! has_state "$bsd" Mounted; then
			failf "I-DMN-38 $part: NOT SHOWN: worker '$wpid', state $(state_of "$bsd")"
			return 1
		fi
		if ! echo "data" >"$mp/data.txt" || ! sync; then
			failf "I-DMN-38 $part: NOT SHOWN: no file could be written to the volume"
			return 1
		fi
	}
	# h_hold: a process has a file of the volume open. T-M7-179: only a question about the newest file of the volume gets
	# no answer, the others say at once that the file is gone (measured 2027-01-02: of 8 held files it was the last
	# one made, in 4 rounds of 6, and none in the other two, which waited 6 s). Something else, Spotlight for
	# example, can use a newer file, so this one is made right before the worker is stopped: 6 rounds of 6.
	h_hold() {
		if ! echo "held" >"$mp/held.txt" || ! sync || ! start_holder dirty "$mp/held.txt"; then
			failf "I-DMN-38 h: NOT SHOWN: no process with an open file of the volume"
			return 1
		fi
		hfd=$(sed -n 's/^ready .* fd=//p' "$work/holder.out")
		control=$(look_open)
		held_id=$(stat -f 'dev=%d ino=%i' "$mp/held.txt")
		if [ "$looks" = yes ]; then
			looks_after_kill >"$work/looks.out" 2>&1 &
			lpid=$!
		fi
	}
	# h_end: the holder ends (its end closes the file, which waits too: no `wait` here, it has no limit), and the
	# volume can be mounted again
	h_end() {
		t1=$(now_ms)
		kill -9 "$hpid" 2>/dev/null
		check "I-DMN-38 h: the process with the open file ends" wait_for 120 has_ended "$hpid"
		echo "EVIDENCE I-DMN-38 h: it is $(has_ended "$hpid" && echo gone || echo "still there") $(($(now_ms) - t1)) ms after its kill"
		hpid=
		! has_state "$bsd" Appeared || "$CLI" mount "$bsd" 2>&1 # a daemon that has just started mounts it by itself
		wait_for 120 settled_row "$bsd" || true
		has_state "$bsd" Mounted || "$CLI" mount "$bsd" 2>&1
		check "I-DMN-38 h: the volume is mounted again" wait_for 120 has_state "$bsd" Mounted
		echo "EVIDENCE I-DMN-38 h: $(state_of "$bsd") $(mount_of "$bsd") at $(mpoint_of "$bsd"), $((($(now_ms) - t0) / 1000)) s after the kill"
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		check "clean-up after I-DMN-38 h: no mount is left" wait_for 90 no_fuse_mounts
	}
	echo "== I-DMN-38 h (T-M7-149): the look at an open file of the volume while macOS is busy with the unmount"
	if h_ready; then
		made=yes
		control=
		held_id=none
		hfd=
		lpid=
		looks=yes
		last_step=h_hold
		hang_unmount h --force || made=no
		echo "EVIDENCE I-DMN-38 h: all running: $control (holder $hpid, descriptor $hfd)"
		check "I-DMN-38 h: with everything running the look finds the held file" contains "$control " " $held_id "
		check "I-DMN-38 h: the daemon answers" answers
		[ -z "$lpid" ] || wait "$lpid"
		awk -v t="$t0" '$1 ~ /^[0-9]+$/ { $1 = $1 - t " ms after the kill:" } { print "EVIDENCE I-DMN-38 h: " $0 }' "$work/looks.out"
		if [ "$made" = no ]; then
			note "I-DMN-38 h: the looks above decide nothing: the state was not made"
		elif ! grep -q ' FDINFO blocked' "$work/looks.out" && ! has_line "$mute"; then
			failf "I-DMN-38 h: NOT SHOWN: every look got an answer: macOS was not busy with the unmount"
		else
			check "I-DMN-38 h: the daemon's own look got no answer, and the log names a process" \
				sh -c 'printf "%s\n" "$1" | grep -q "$2.*: pid [0-9][0-9]*, name ."' _ "$(new38)" "$mute"
			check "I-DMN-38 h: the device then counts as not proven free" has_line "$bsd: the device is not proven free (timeout)"
			check "I-DMN-38 h: the daemon looks again once macOS has ended the unmount, and the device is free" \
				wait_for 150 has_line "$bsd: the last check of the device had no whole answer; the device check says ok: free"
			echo "EVIDENCE I-DMN-38 h: that was $(($(now_ms) - t0)) ms after the kill"
		fi
		h_end
		new38 | grep -F -e "$bsd" -e "$mute" -e "open files (pid" | head -n 60 | sed 's/^/EVIDENCE I-DMN-38 h log: /'
	fi
	stop_holder
	echo "== I-DMN-38 h (T-M7-149): the daemon is stopped in that state"
	looks=no
	last_step=h_hold
	if h_ready && hang_make h --force; then
		stop_daemon
		check "I-DMN-38 h: the daemon ends" wait_for 70 no_process "$dpid"
		ms=$(($(now_ms) - t0))
		if [ -n "$why" ]; then
			failf "I-DMN-38 h: NOT SHOWN: $why"
		elif ! has_line "$mute"; then
			failf "I-DMN-38 h: NOT SHOWN: every look of the daemon got an answer"
		fi
		check "I-DMN-38 h: within its limit of 50 s ($ms ms)" [ "$ms" -lt 50000 ]
		check "I-DMN-38 h: after the last step of its stop" has_line "ntfsmacd: stopped"
		check "I-DMN-38 h: every volume was settled" lacks "$(new38)" "not every volume was settled"
		new38 | tail -n 20 | sed 's/^/EVIDENCE I-DMN-38 h log: /'
		l38=0 # a new log
		start_daemon
		h_end
	fi
	stop_holder

	# I-DMN-38 i (T-M7-179): the name is free again, but the forced unmount(2) is still in the kernel, and until it
	# ends macOS refuses every mount at the same path. One `ntfsmac mount` must be enough: the daemon waits for the
	# end of the unmount before it starts a worker. Then the same with a new daemon, which finds the unmount of the
	# daemon before it. NOT SHOWN, a FAIL, when the unmount had ended before the daemon asked.
	# one_mount TEXT: the attach of $bsd waited, and its first worker mounted the volume
	path_busy="the unmount of an earlier mount at"
	one_mount() {
		if ! wait_for 30 has_line "$bsd: $path_busy $mp still runs"; then
			failf "I-DMN-38 i: NOT SHOWN ($1): no attach met an unmount that still ran"
		else
			check "I-DMN-38 i: $1: the daemon answers meanwhile" answers
		fi
		wait_for 120 settled_row "$bsd" || true
		echo "EVIDENCE I-DMN-38 i: $1: $(state_of "$bsd") $(mount_of "$bsd") at $(mpoint_of "$bsd"), $((($(now_ms) - t0) / 1000)) s after the kill"
		check "I-DMN-38 i: $1: the volume is mounted, without a second request" has_state "$bsd" Mounted
		eq "I-DMN-38 i: $1: at the same path" "$(mpoint_of "$bsd")" "$mp"
		check "I-DMN-38 i: $1: no start of a worker failed" lacks "$(new38)" "before the mount appeared"
		new38 | grep -F "$bsd" | tail -n 25 | sed "s/^/EVIDENCE I-DMN-38 i log: /"
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		check "clean-up after I-DMN-38 i: no mount is left" wait_for 90 no_fuse_mounts
	}
	part=i
	last_step=
	echo "== I-DMN-38 i (T-M7-179): one mount request while the unmount of the same path is still in the kernel"
	if h_ready; then
		if hang_make i --force; then
			[ -z "$why" ] || failf "I-DMN-38 i: NOT SHOWN: $why"
			wait_for 15 has_state "$bsd" Appeared || true
			"$CLI" mount "$bsd" 2>&1
			one_mount "the same daemon"
		fi
	fi
	stop_holder
	echo "== I-DMN-38 i (T-M7-179): the same after a new start of the daemon"
	if h_ready; then
		if hang_make i --force; then
			[ -z "$why" ] || failf "I-DMN-38 i: NOT SHOWN: $why"
			wait_for 15 has_state "$bsd" Appeared || true
			stop_daemon
			check "I-DMN-38 i: the daemon ends" wait_for 70 no_process "$dpid"
			check "I-DMN-38 i: its unmount is still there, and launchd has taken it over" \
				sh -c 'ps -axo ppid=,comm= | grep -q "^ *1 .*ntfsmacd\$"'
			l38=0 # a new log
			start_daemon # it mounts the volume by itself
			one_mount "a new daemon"
		fi
	fi
	stop_holder
	go_on
	trap - EXIT INT TERM
	stop_daemon
	detach_image "$bsd"
	rm -f "$img"
	reset_journal # a session whose worker was stopped may have ended not clean
else
	failf "I-DMN-37: dmn_holders did not build"
fi

echo "== I-DMN-41 (T-M7-90): ntfsmac unmount while an attach holds the queue of the volume"
start_daemon --prespawn-delay 15 # a new log
# log41 TEXT: the log of this case has TEXT
log41() { logcat | grep -qF -e "$1"; }
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
if wait_for 60 log41 "$bsd: test seam: the worker's start waits 15 s"; then
	t0=$(now_ms)
	out=$("$CLI" unmount "$bsd" 2>&1)
	rc=$?
	ms=$(($(now_ms) - t0))
	echo "$out"
	check "I-DMN-41: the attach still ran when the request was answered" lacks "$(logcat)" "$bsd: unmount requested by cli"
	check "I-DMN-41: the request exits 0 and answers started" sh -c '[ "$1" = 0 ] && case $2 in *started*) true ;; *) false ;; esac' _ "$rc" "$out"
	check "I-DMN-41: after its wait of 4 s ($ms ms)" [ "$ms" -ge 3500 ]
	check "I-DMN-41: and within 6 s ($ms ms)" [ "$ms" -lt 6000 ]
	check "I-DMN-41: the request runs once the attach has ended" wait_for 90 log41 "$bsd: unmount requested by cli (plain)"
	check "I-DMN-41: the volume returns to Appeared" wait_for 90 has_state "$bsd" Appeared
	check "I-DMN-41: the session ended clean" log41 "unmounted, all data written."
	eq "I-DMN-41: no journal entry is left" "$(journal_count)" 0
	check "I-DMN-41: no worker is left" [ "$(workers)" = 0 ]
	logcat | grep -F "$bsd" | tail -n 15 | sed 's/^/EVIDENCE I-DMN-41 log: /'
else
	failf "I-DMN-41: NOT SHOWN: the attach did not reach the seam, state $(state_of "$bsd")"
fi
stop_daemon
detach_image "$bsd"
rm -f "$img"
reset_journal

echo "== I-DMN-17: passive mode with a dummy third-party NTFS bundle"
sudo -n mkdir -p /Library/Filesystems/ufsd_NTFS.fs
start_daemon
note "doctor output:"
"$CLI" doctor 2>&1 | sed -n '1,30p'
check "doctor names the bundle" sh -c "'$CLI' doctor 2>&1 | grep -qi 'ufsd_NTFS\|Paragon'"
check "the daemon says passive mode in its log" sh -c "sudo -n grep -q 'passive mode' $LOG"
img=$(fresh_image clean-64m-4k)
h0=$(sha "$img")
bsd=$(attach_image_auto "$img")
sleep 15
echo "-- list in passive mode"
list
check "the daemon did nothing with the disk: its state stays Appeared (no state machine was started)" has_state "$bsd" Appeared
check "the system's own driver mounted the disk: the daemon issued no dissent" [ -n "$(apple_mounted "$bsd")" ]
check "the daemon did not mount it: no macfuse mount" sh -c "[ \"\$(mount | grep -cF macfuse)\" = 0 ]"
check "no worker was started" [ "$(workers)" = 0 ]
detach_image "$bsd"
eq "I-DMN-17: image hash unchanged" "$(sha "$img")" "$h0"
stop_daemon
sudo -n rmdir /Library/Filesystems/ufsd_NTFS.fs
rm -f "$img"
finish
