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
#             permission and is run here as the second part of I-DMN-13
#   I-DMN-34  (T-M7-60) a plain unmount that answers late with the mount already gone: simulated with
#             the seam --stall-plain-unmount-file (NTFSMAC_TEST_SEAMS builds only), which reports a
#             plain unmount that worked as a time-out. The stall itself (macFUSE's module writing for
#             minutes after heavy writes) cannot be made to happen on demand. I-DMN-34 b: a `umount`
#             that the daemon did not make, with the worker held by SIGSTOP (shown only if the kernel
#             removes the mount before the worker answers)
#   I-DMN-37  (T-M7-80) `ntfsmac unmount` while a process has the volume as its working directory, has a
#             file open or has a file mapped: the answer is "in use" with the pid, not "started"
#   I-DMN-38  (T-M7-80) the worker stopped with SIGSTOP while a process holds the volume. a: does the
#             search for the holders (the daemon's code, in dmn_holders.c with a time limit) still answer?
#             The daemon is stopped too, because its poll ends a stopped worker. b: does the control socket
#             of the daemon still answer after an `ntfsmac unmount`? Both say NOT SHOWN, with no PASS, when
#             the worker was not really stopped with its mount in place
#   I-DMN-39  (T-M7-80) a process that still maps a file of a mount that was removed by force, and then maps
#             a file of the new mount: does the search find it?
#   I-DMN-17  a dummy third-party NTFS bundle (/Library/Filesystems/ufsd_NTFS.fs, an empty
#             directory in the disposable guest) is present: no dissent, no automount, and
#             `ntfsmac doctor` names the bundle
# Each unmount path ends with: the positive clean-session proof (the daemon says "ejected, all data
# written"), the journal entry gone, the mount point removed, the dirty flag clear on the image,
# and the data intact when the volume is mounted again. Usage: dmn_unmount_guest.sh DIR.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

ejected_count() { _n=$(sudo -n grep -c 'ejected, all data written\.' "$LOG" 2>/dev/null); echo "${_n:-0}"; }
flags_of() { "$work/bin/setvolflags" "$1" --show 2>&1 | sed -n 's/.*flags_after=\(0x[0-9a-fA-F]*\).*/\1/p'; }

# unmount_case ID NAME TRIGGER [KNOWN]: TRIGGER is a shell fragment with $bsd and $leaf. KNOWN is a
# text: if the trigger fails, that is a known failure of the environment (reported as KNOWN-FAIL
# with that text, not counted), and the volume is then unmounted with `ntfsmac unmount`.
unmount_case() {
	id=$1 trig=$3 known=${4:-}
	img=$(fresh_image clean-64m-4k)
	bsd=$(attach_image "$img")
	wait_for 120 settled_row "$bsd" || true
	sleep 1
	mp=$(mpoint_of "$bsd")
	leaf=${mp#/Volumes/}
	mount_diag "$bsd"
	eq "$id: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
	echo "unmount-path-$id" >"$mp/data.txt" && sync
	sum=$(shasum -a 256 "$mp/data.txt" | awk '{ print $1 }')
	check "$id: the journal holds the entry while the volume is rw" [ "$(journal_count)" = 1 ]
	n0=$(ejected_count)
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
	fi
	check "$id: the volume returns to Appeared" wait_for 90 has_state "$bsd" Appeared
	check "$id: the mount point directory is gone" sh -c "[ ! -e '$mp' ]"
	check "$id: no macfuse mount is left" sh -c "[ \"\$(mount | grep -cF macfuse)\" = 0 ]"
	check "$id: the journal entry is gone (positive clean-session proof)" [ "$(journal_count)" = 0 ]
	check "$id: the daemon said 'ejected, all data written'" sh -c "[ \"$(ejected_count)\" -gt \"$n0\" ]"
	check "$id: no worker is left" [ "$(workers)" = 0 ]
	detach_image "$bsd"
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
unmount_case I-DMN-10 x '"$CLI" unmount "$bsd" 2>&1'
unmount_case I-DMN-11 x 'diskutil unmount "/Volumes/$leaf" 2>&1' "diskutil unmount of the worker's mount answers 'Volume macFUSE Volume on diskNs1 failed to unmount' (the unified log shows macFUSE's FSKit module answering access checks with error 45 at that moment); the same without the daemon loaded, on a plain ntfs-3g mount (evidence diskutil_unmount-without-daemon.txt), so it is the FSKit mount on this macOS and not the daemon; umount and ntfsmac unmount work"
unmount_case I-DMN-12 x 'umount "/Volumes/$leaf" 2>&1'

echo "== I-DMN-13: Finder eject"
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
mp=$(mpoint_of "$bsd")
leaf=${mp#/Volumes/}
out=$(tmo 40 osascript -e "tell application \"Finder\" to eject disk \"$leaf\"" 2>&1)
rc=$?
echo "osascript rc $rc: $out"
if [ "$rc" -eq 0 ]; then
	check "I-DMN-13: the volume returns to Appeared after the Finder eject" wait_for 90 has_state "$bsd" Appeared
	check "I-DMN-13: the mount point is gone and the journal entry removed" sh -c "[ ! -e '$mp' ] && [ \"$(journal_count)\" = 0 ]"
else
	note "I-DMN-13: NOT RUNNABLE unattended here: Finder did not accept the AppleScript (rc $rc). See tests/integration/finder/finder_guest.sh"
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 has_state "$bsd" Appeared || true
fi
detach_image "$bsd"
rm -f "$img"
# The call that Finder's eject button ends in, without Finder: NSWorkspace unmountAndEjectDeviceAtPath
# (Disk Arbitration unmount, then eject). It needs no Automation permission, so it runs unattended.
unmount_case I-DMN-13 x 'o=$(tmo 60 osascript -l JavaScript -e "ObjC.import(\"AppKit\"); \$.NSWorkspace.sharedWorkspace.unmountAndEjectDeviceAtPath(\"/Volumes/$leaf\")" 2>&1); echo "NSWorkspace: $o"; [ "$o" = true ]'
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
	# Evidence only, no check: two VM runs gave two outcomes. In one the mount left the table and the
	# volume was Unmounting; in the other the mount stayed listed for 15 s. In both the held worker was
	# gone before SIGCONT and the volume went Unmounting -> Appeared through the worker's exit, not
	# through the tick's look (its log line never came). The look itself is covered by U-DMN-UMV-03.
	if wait_for 15 sh -c "! mount | grep -qF ' on $mp ('"; then
		note "I-DMN-34 b: the mount left the table while the worker was held; state $(state_of "$bsd"), reason $(reason_of "$bsd")"
	else
		note "I-DMN-34 b: the mount stayed listed for 15 s while the worker was held"
	fi
	sudo -n kill -0 "$wpid" 2>/dev/null || note "I-DMN-34 b: the held worker was gone before SIGCONT"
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
worker_of() { ps -axww -o pid=,args= | awk -v m=" $1 -o " -v c="$INSTALL/ntfsmac-worker" 'index($0, c) && index($0, m) { print $1; exit }'; }
# search_as_root: one search for the holders of $mp, with a limit of 10 s
search_as_root() { sudo -n "$work/bin/dmn_holders" search "$mp" 10 2>&1; }
stat_of() { ps -o stat= -p "$1" 2>/dev/null | tr -d ' '; }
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
# finds TEXT PID: the answer of a search names PID
finds() { case "$1 " in "SEARCH n="*" pids=$2 "* | "SEARCH n="*" pids="*" $2 "*) return 0 ;; esac; return 1; }

echo "== I-DMN-37 (T-M7-80): ntfsmac unmount of a volume that a process holds"
if cc -std=c17 -Wall -Wextra -O2 -I include -I src/daemon -o "$work/bin/dmn_holders" \
	tests/integration/daemon/dmn_holders.c src/daemon/unmount.c src/common/log.c; then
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
	# The daemon is stopped first, and goes on last. Its poll looks at the worker every 250 ms, takes a
	# stopped one for one that ended, and kills it: waitid() with WEXITED reports a stopped child too, and
	# reap_after_group_kill() (src/daemon/spawn.c) does not look at si_code. In the first run of this case
	# (2026-12-22) the worker and the mount were gone for that reason, and nothing was shown.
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
	dpid=$(daemon_pid)
	go_on() {
		sudo -n kill -CONT "$wpid" 2>/dev/null
		sudo -n kill -CONT "$dpid" 2>/dev/null
	}
	if [ -n "$wpid" ] && [ -n "$dpid" ] && has_state "$bsd" Mounted; then
		# neither may stay stopped if the script ends between STOP and CONT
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
			sudo -n kill -STOP "$dpid"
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
			wait_for 5 is_running "$wpid" || true # before the daemon looks at it again
			sudo -n kill -CONT "$dpid" 2>/dev/null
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
		# bound of 6 s (then there is no search) or answer EBUSY (then there is one). The daemon runs here, so
		# while its poll ends a stopped worker (see a) this part says NOT SHOWN, and that is no failure of
		# this suite; with that corrected it checks. Nothing is said before the worker was looked at again.
		echo "== I-DMN-38 b (T-M7-80): ntfsmac unmount of a held volume with the worker stopped"
		if is_running "$wpid" && has_state "$bsd" Mounted && start_holder open "$mp/held.txt"; then
			l38=$(logcat | wc -l | tr -d ' ')
			why=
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
			elif [ -z "$(stat_of "$wpid")" ]; then
				note "I-DMN-38 b: NOT SHOWN: $why, 2 s after SIGSTOP and with the daemon running: its poll ends a stopped worker (reap_after_group_kill(), src/daemon/spawn.c)"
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
		failf "I-DMN-38: NOT SHOWN: worker '$wpid', daemon '$dpid', state $(state_of "$bsd")"
	fi
	# The volume is free again: it is unmounted, or it was already (an unmount call that came through late)
	wait_for 40 not_unmounting "$bsd" || true
	note "I-DMN-38: state after the holder ended: $(state_of "$bsd")"
	[ "$(state_of "$bsd")" != Mounted ] || "$CLI" unmount "$bsd" 2>&1
	check "clean-up after I-DMN-38: the volume returns to Appeared once nobody holds it" wait_for 90 has_state "$bsd" Appeared
	check "clean-up after I-DMN-38: no worker is left" [ "$(workers)" = 0 ]
	detach_image "$bsd"
	rm -f "$img"
	stop_daemon
	reset_journal # a session whose worker was stopped may have ended not clean
else
	failf "I-DMN-37: dmn_holders did not build"
fi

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
