#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11: I-DMN-14 (SIGKILL of the worker and of the daemon), I-DMN-15 (restart reconciliation,
# the daemon-level run; 15 c, T-M7-43: the second look) and I-DMN-16 (force-detach of the image during a write) with the real
# daemon, probe, volmark, sandbox and worker in a macOS guest. Usage: dmn_kill_guest.sh DIR.
#
# After each failure: no worker, no mount left, the journal entry and the on-disk marker stay
# (silence is never success), the next attach is read-only with a reason, the data that was
# synced before the failure is intact, and the image is not changed by the read-only session.
#
# I-DMN-15 c (T-M7-43): the daemon is killed after the worker of a rw attach was started but before
# the worker's mount appeared (seam --worker-mount-delay 20: the worker's program starts 20 s late).
# The restarted daemon looks again MOUNT_WAIT_S + 5 s (35 s) after its start; then either no
# read/write mount of the volume is left, or `doctor` and `status` report the one left mounted; the
# next attach of the image is read-only.
#
# I-DMN-30 (T-M7-27): with the seam --fail-forced-unmount-file the forced unmount of A's teardown
# fails; B, of the same user, keeps its worker and no stray-mount line appears; once the seam is
# released, the bounded retry removes A's mount and directory within 70 s.
#
# I-DMN-30b (T-M7-67): as I-DMN-30, and with the seam --fail-mount-look-file the daemon's own looks at
# A's mount report a mount table that cannot be read; the record keeps A's mount point, B keeps its
# worker and no stray-mount line appears; once both seams are released, the retry cleans up.
#
# I-DMN-30a (T-M7-27 "Not verified" (a), observation only: it passes whatever it measures): up to 20 runs
# (bounded also to 15 minutes and by the free space)
# of a rw volume whose worker gets SIGKILL followed at once by unmount(2) with MNT_FORCE of its mount
# point (tests/integration/daemon/dmn_umount_time.c); each run records how long the row stays in
# getfsstat(MNT_NOWAIT) after the call returned, and whether it is still listed at the first look
# at or after 100 ms (the one look of the daemon's teardown). The daemon's own forced unmount races
# with the helper's; a run where the daemon came first says so (rc=-1). `EVIDENCE I-DMN-30a:` lines.
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
# shellcheck source=dmn_lib.sh
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

gone() { [ -z "$(row "$1")" ]; }
no_fuse_mounts() { [ "$(mount | grep -cF macfuse)" = 0 ]; }
# the dirty flag as the probe sees it: `ntfsmac status` of the volume shows the probe state
probe_state() { "$CLI" status "$1" 2>&1 | sed -n 's/^  state: //p' | tail -1; }
# mount_ro_check BSD IMG FILE EXPECTED: the next attach is read-only, with a reason, the synced
# file is intact, and a read-only session leaves the image as it was
next_attach_ro() {
	id=$1 img=$2 f=$3 want=$4
	h0=$(sha "$img")
	bsd=$(attach_image "$img")
	wait_for 120 settled_row "$bsd" || true
	sleep 2
	echo "-- $id next attach ($bsd): $(row "$bsd")"
	eq "$id next attach: state" "$(state_of "$bsd")" Mounted
	eq "$id next attach: mode" "$(mount_of "$bsd")" ro
	note "$id next attach: reason '$(reason_of "$bsd")'"
	check "$id next attach: the reason is unclean_session or dirty_flag_journal (the volume was left open by this Mac)" sh -c "case '$(reason_of "$bsd")' in unclean_session|dirty_flag_journal) exit 0 ;; esac; exit 1"
	mp=$(mpoint_of "$bsd")
	check "$id next attach: the file synced before the failure is intact" sh -c "[ \"\$(cat '$mp/$f' 2>/dev/null)\" = '$want' ]"
	check "$id next attach: the journal entry is still there" [ "$(journal_count)" = 1 ]
	"$CLI" unmount "$bsd" >/dev/null 2>&1
	wait_for 60 has_state "$bsd" Appeared || true
	detach_image "$bsd"
	eq "$id next attach: the read-only session left the image unchanged" "$(sha "$img")" "$h0"
}
rw_mount() { # rw_mount IMG: attach, wait, print the BSD name; the volume must be Mounted rw
	_bsd=$(attach_image "$1")
	wait_for 120 settled_row "$_bsd" || true
	sleep 1
	mount_diag "$_bsd" >&2
	echo "$_bsd"
}

echo "== start the job"
start_daemon

# ---------------------------------------------------------------- I-DMN-14 a: SIGKILL of the worker
echo "== I-DMN-14 a: SIGKILL of the worker during a rw session"
img=$(fresh_image clean-64m-4k)
bsd=$(rw_mount "$img")
eq "I-DMN-14 a: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
mp=$(mpoint_of "$bsd")
durable_write "$mp/keep.txt" synced-before-the-kill
check "the journal holds the entry of the rw session" [ "$(journal_count)" = 1 ]
wp=$(worker_pids | head -1)
note "worker pid $wp, killed with SIGKILL"
sudo -n kill -9 "$wp"
check "the volume leaves Mounted within 60 s" wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(state_of $bsd)\" != Mounted ]"
sleep 3
echo "-- after the kill: $(row "$bsd")"
check "no worker is left" [ "$(workers)" = 0 ]
check "the mount of the dead worker is gone from the mount table" wait_for 60 no_fuse_mounts
check "the mount point directory is gone" sh -c "[ ! -e '$mp' ]"
check_no_device_holder "I-DMN-14 a" "$bsd" 60
check "the journal entry stays (the session is not reported clean)" [ "$(journal_count)" = 1 ]
check "the daemon told the user that the session did not end cleanly" sh -c "sudo -n grep -q 'notification: ' $LOG"
logcat | grep -i "notification" | tail -3
detach_image "$bsd"
next_attach_ro "I-DMN-14 a" "$img" keep.txt synced-before-the-kill
rm -f "$img"
sudo -n sh -c "rm -f $JDIR/*" 2>/dev/null

# ---------------------------------------------------------------- I-DMN-14 b / I-DMN-15: SIGKILL of the daemon
echo "== I-DMN-14 b and I-DMN-15: SIGKILL of the daemon with a rw volume mounted, then the launchd restart"
img=$(fresh_image clean-64m-4k)
bsd=$(rw_mount "$img")
eq "I-DMN-14 b: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
mp=$(mpoint_of "$bsd")
durable_write "$mp/keep.txt" synced-before-the-daemon-kill
# #9 (T-M7-12): under real macFUSE the entry records the mount: owner (f_owner) is the console
# user the worker runs as, then f_fsid and the source, both hex
cu=$(stat -f %u /dev/console)
[ "$cu" = 0 ] && cu=$(id -u)
mline=$(sudo -n sh -c "cat $JDIR/*" 2>/dev/null | grep '^mount ' | head -1)
note "journal mount line: '$mline' (console uid $cu)"
check "#9: the entry records the mount with owner = console uid $cu" sh -c "printf '%s\n' '$mline' | grep -Eq '^mount $cu [0-9A-F]{16} [0-9a-f]+\$'"
loglines=$(logcat | wc -l | tr -d ' ')
dp=$(daemon_pid)
oldw=$(worker_pids | tr '\n' ' ')
note "daemon pid $dp, killed with SIGKILL; worker pids: $oldw"
sudo -n kill -9 "$dp"
# launchd (KeepAlive, ThrottleInterval 10) starts it again
check "launchd starts the daemon again (new pid)" wait_for 90 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; p=\$(daemon_pid); [ -n \"\$p\" ] && [ \"\$p\" != '$dp' ]"
check "the control socket answers again" wait_for 60 sh -c "'$CLI' list >/dev/null 2>&1"
sleep 5
echo "-- after the restart: list"
list
echo "-- mount table"
mount | grep -F macfuse || echo "(no macfuse mount)"
echo "-- workers: $(worker_pids | tr '\n' ' ')"
# the restarted daemon mounts the disk again (read-only), with a worker of its own, so the
# assertion is about the workers of the dead daemon: none of them may be alive
none_alive() { for _p in $1; do kill -0 "$_p" 2>/dev/null && return 1; done; return 0; }
check "after the restart no worker of the dead daemon is alive (pids: ${oldw:-none})" wait_for 60 none_alive "$oldw"
mount_is_ro() { [ "$(mount_of "$1")" = ro ]; }
check "the restarted daemon holds no read/write mount: its volume is ro" wait_for 90 mount_is_ro "$bsd"
check "the journal entry is still there" [ "$(journal_count)" = 1 ]
rwleft=$(mount | grep -F macfuse | grep -vc read-only)
eq "no read/write macfuse mount of the image is left after the restart" "$rwleft" 0
# #9: the recorded mount was the earlier session's, so the restart force-unmounted it (and left
# nothing mounted with a warning)
newlog=$(logcat | tail -n +"$((loglines + 1))")
check "#9: reconcile force-unmounted the recorded mount of the earlier daemon" contains "$newlog" "restart: forced unmount of a mount of the earlier daemon: ok"
check "#9: reconcile left no writable mount mounted" sh -c "! printf '%s' \"\$1\" | grep -q 'left mounted; the entry stays'" _ "$newlog"
check "#9: doctor reports no mount left mounted at the restart" sh -c "'$CLI' doctor 2>&1 | grep -q 'No read/write volume was left mounted'"
echo "-- daemon log after the restart"
logcat | tail -25
# bring the system to a known state: stop the job, detach, start again
stop_daemon
check "after the stop no macfuse mount is left" wait_for 60 no_fuse_mounts
detach_image "$bsd"
start_daemon
next_attach_ro "I-DMN-14 b" "$img" keep.txt synced-before-the-daemon-kill
rm -f "$img"
sudo -n sh -c "rm -f $JDIR/*" 2>/dev/null

# ---------------------------------------------------------------- I-DMN-15 c (T-M7-43): the second look
# The daemon is started with the seam --worker-mount-delay 20 (NTFSMAC_TEST_SEAMS builds only): the
# --exec-as step of each worker sleeps 20 s, and says so in the child log, before it starts the
# program, so the worker process (and the device it holds) exists 20 s before its mount. The daemon
# gets SIGKILL 1 s after that line: its journal entry has marker=set and no mount record. Timing:
# launchd restarts the daemon within its ThrottleInterval (10 s) and the first look runs at once,
# before the worker's program starts (19 s after the kill); the mount follows a second or two later;
# the second look runs 35 s (MOUNT_WAIT_S + 5) after the restart, so 35 s or more after the kill:
# after the mount. 20 s also stays inside MOUNT_WAIT_S (30 s) for the restarted daemon's own
# read-only attach, which gets the same seam. Accepted outcomes: no read/write macFUSE mount is
# left (the earlier worker may die, or be removed as a stray mount), or the one left is reported
# (doctor RECONCILE_LEFT_MOUNTED with value 1, and the warning of `ntfsmac status`). NOTE lines say
# which look counted the mount and whether the earlier worker outlived the kill. Every mount is
# inside the guest, with norecover.
echo "== I-DMN-15 c (T-M7-43): SIGKILL of the daemon before its worker's mount appears; the restart looks again"
reset_journal
v15c_before=$(ls -A /Volumes)
start_daemon --worker-mount-delay 20
img=$(fresh_image clean-64m-4k)
bsd=$(attach_image "$img")
seam_started() { sudo -n grep -q 'test seam: the program starts in' "$CLOG" 2>/dev/null; }
# the --exec-as step of a worker: ps fields "PID PATH --exec-as UID GID PROGRAM ..." (it keeps its pid
# when it starts the program)
exec_as_pids() { ps -axo pid=,args= | awk -v x="$INSTALL/ntfsmacd" '$2 == x && $3 == "--exec-as" { print $1 }'; }
# a finer poll than wait_for: the kill must come well before the program starts
w15=0
while [ "$w15" -lt 600 ] && ! seam_started; do sleep 0.2; w15=$((w15 + 1)); done
if seam_started; then
	pass "I-DMN-15 c: the worker of the rw attach was started with its program 20 s late (child log)"
	sleep 1
	dp=$(daemon_pid)
	ew15=$(exec_as_pids | tr '\n' ' ')
	l15=$(logcat | wc -l | tr -d ' ')
	note "I-DMN-15 c: daemon pid $dp gets SIGKILL; the earlier worker (--exec-as step): ${ew15:-none}; mount table now: $(mount | grep -F macfuse | tr '\n' '|')"
	sudo -n kill -9 "$dp"
	check "I-DMN-15 c: launchd starts the daemon again (new pid)" wait_for 90 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; p=\$(daemon_pid); [ -n \"\$p\" ] && [ \"\$p\" != '$dp' ]"
	check "I-DMN-15 c: the control socket answers again" wait_for 60 sh -c "'$CLI' list >/dev/null 2>&1"
	check "I-DMN-15 c: the restarted daemon plans a second look in 35 s" wait_for 30 sh -c "sudo -n grep -q 'may still get a mount; second look in 35 s' $LOG"
	check "I-DMN-15 c: the second look ran" wait_for 120 sh -c "sudo -n grep -q 'restart reconciliation, second look:' $LOG"
	sleep 2
	echo "-- I-DMN-15 c after the second look: list"
	list
	echo "-- I-DMN-15 c mount table: $(mount | grep -F macfuse | tr '\n' '|')"
	new15=$(logcat | tail -n +"$((l15 + 1))")
	printf '%s\n' "$new15" | grep -E 'restart|reconcil|left mounted|notification|stray' | tail -15
	# which look counted it: a left-mounted line before the plan of the second look is the first look's
	first15=$(printf '%s\n' "$new15" | awk '/second look in 35 s/ { exit } /left mounted; the entry stays/ { n++ } END { print n + 0 }')
	second15=$(printf '%s\n' "$new15" | sed -n 's/.*restart reconciliation, second look: \([0-9]*\) writable mount(s) left mounted.*/\1/p' | tail -1)
	note "I-DMN-15 c: the first look counted ${first15} mount(s) left mounted; the second look ${second15:-(no count: it failed)}"
	alive15=
	for p in $ew15; do kill -0 "$p" 2>/dev/null && alive15="$alive15 $p"; done
	if [ -n "$alive15" ]; then
		note "I-DMN-15 c: the earlier worker outlived the kill (alive now:$alive15: $(ps -o args= -p "$(echo $alive15 | tr " " ,)" 2>/dev/null | cut -c1-120))"
	else
		note "I-DMN-15 c: the earlier worker is gone (pids ${ew15:-none} not alive)"
	fi
	rw15=$(mount | grep -F macfuse | grep -vc read-only)
	doc15=$("$CLI" doctor 2>&1)
	st15=$(status_of "$bsd")
	if [ "$rw15" = 0 ]; then
		note "I-DMN-15 c: outcome: no read/write macFUSE mount is left (the earlier worker died or its mount was removed; see the lines above)"
	elif [ "${second15:-0}" -ge 1 ] && [ "$first15" = 0 ]; then
		note "I-DMN-15 c: outcome: the second look counted the late mount ($rw15 read/write mount(s): $(mount | grep -F macfuse | grep -v read-only | tr '\n' '|'))"
	else
		note "I-DMN-15 c: outcome: the first look already counted the mount ($rw15 read/write mount(s): $(mount | grep -F macfuse | grep -v read-only | tr '\n' '|'))"
	fi
	c15_reported() {
		[ "$rw15" = 0 ] && return 0
		[ "$rw15" = 1 ] &&
			contains "$doc15" "1 read/write volume(s) were left mounted since the last daemon start" &&
			contains "$st15" "warning: 1 read/write volume(s) were left mounted since the last daemon start"
	}
	check "I-DMN-15 c: no read/write mount of the volume is left, or doctor (RECONCILE_LEFT_MOUNTED 1) and status report it" c15_reported
	check "I-DMN-15 c: doctor says the restart read the journal and the mount table (not incomplete)" contains "$doc15" "The last daemon start read the session journal and the list of mounted volumes without an error."
	check "I-DMN-15 c: the journal entry is still there" [ "$(journal_count)" = 1 ]
else
	failf "I-DMN-15 c: the worker of the attach was not started within 120 s (no seam line in the child log)"
	sudo -n tail -n 20 "$CLOG" 2>/dev/null
fi
# clean up inside the guest: the daemon stops its own sessions; then whatever the earlier daemon's
# worker left (the process and its mount) is removed by hand, and only that: workers and --exec-as
# steps of the installed daemon, and macFUSE mounts at /Volumes names that were not there before
stop_daemon
for p in $(worker_pids) $(exec_as_pids); do
	sudo -n kill -9 "$p" 2>/dev/null
done
mount | grep -F macfuse | sed -n 's|^.* on \(/Volumes/.*\) (macfuse.*$|\1|p' | while IFS= read -r m15; do
	if printf '%s\n' "$v15c_before" | grep -qxF "${m15#/Volumes/}"; then
		note "I-DMN-15 c: '$m15' was there before the case: left alone"
		continue
	fi
	sudo -n /sbin/umount -f "$m15" >/dev/null 2>&1 || note "I-DMN-15 c: umount -f '$m15' failed"
done
check "I-DMN-15 c: no macFUSE mount is left after the clean-up" wait_for 60 no_fuse_mounts
[ -z "$bsd" ] || detach_image "$bsd"
# mount point directories that the killed daemon made and nobody removed (empty: rmdir only)
for m15 in /Volumes/*; do
	b15=${m15#/Volumes/}
	printf '%s\n' "$v15c_before" | grep -qxF "$b15" || sudo -n rmdir "$m15" 2>/dev/null || true
done
# the next attach of the image is read-only (the entry stays)
start_daemon
bsd=$(attach_image "$img")
wait_for 120 settled_row "$bsd" || true
sleep 2
echo "-- I-DMN-15 c next attach ($bsd): $(row "$bsd")"
eq "I-DMN-15 c next attach: state" "$(state_of "$bsd")" Mounted
eq "I-DMN-15 c next attach: mode" "$(mount_of "$bsd")" ro
note "I-DMN-15 c next attach: reason '$(reason_of "$bsd")'"
"$CLI" unmount "$bsd" >/dev/null 2>&1
wait_for 60 has_state "$bsd" Appeared || true
detach_image "$bsd"
rm -f "$img"
reset_journal
check "I-DMN-15 c: the guest is left as found (no image of the run attached, /Volumes unchanged, journal empty)" \
	sh -c '[ -z "$1" ] && [ "$2" = "$3" ] && [ "$4" = 0 ]' _ "$(our_images)" "$v15c_before" "$(ls -A /Volumes)" "$(journal_count)"

# ---------------------------------------------------------------- I-DMN-16: force-detach during a write
echo "== I-DMN-16: force-detach of the image during a write"
img=$(fresh_image clean-64m-4k)
bsd=$(rw_mount "$img")
eq "I-DMN-16: the volume mounts rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
mp=$(mpoint_of "$bsd")
durable_write "$mp/keep.txt" synced-before-the-detach
# One process rewrites a 10 MiB file from offset 0 until a write fails (the yank), so it is still
# writing however long the refused detach below takes (up to 60 s; a writer of fixed size, one dd of
# 37.5 MiB, ended first). As in tests/stress/kill/kill_guest.sh: the file is made first and opened once
# without O_CREAT, so nothing is created on the system volume under /Volumes after the mount is gone.
: >"$mp/big.bin" || failf "I-DMN-16: cannot create the writer's file"
perl -MFcntl -e 'sysopen(my $h, $ARGV[0], O_WRONLY) or exit 200; my $b = "\0" x 65536;
	for (;;) { defined sysseek($h, 0, 0) or exit(($! + 0) || 201);
		for (1 .. 160) { my $n = syswrite($h, $b); defined $n or exit(($! + 0) || 202);
			$n == 65536 or exit 203; } }' "$mp/big.bin" &
wpid=$!
sleep 1
note "writer pid $wpid is running; force-detach of /dev/$bsd now"
# `hdiutil detach -force` and `diskutil eject force` both answer "Resource busy" while the worker
# holds the device open, so the image is yanked the way an unplug would take it: the process that
# serves the virtual disk (diskimages-helper) is killed and the disk vanishes under the open files
tmo 60 hdiutil detach "/dev/$bsd" -force >/dev/null 2>&1
hrc=$?
eq "hdiutil detach -force is refused while the worker holds the device (rc 16, EBUSY)" "$hrc" 16
check "the writer is still running at the moment of the yank" kill -0 "$wpid"
yank_image "$img"
check "the yank (kill of the process that serves the image) worked" test $? -eq 0
check "the volume row goes away within 120 s" wait_for 120 gone "$bsd"
echo "-- after the force-detach: row '$(row "$bsd")'"
sleep 2
kill -9 "$wpid" >/dev/null 2>&1
check "no worker is left" wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(workers)\" = 0 ]"
check "no macfuse mount is left" wait_for 60 no_fuse_mounts
check "the mount point directory is gone" wait_for 30 sh -c "[ ! -e '$mp' ]"
check "the journal entry stays" [ "$(journal_count)" = 1 ]
logcat | grep -i "notification" | tail -3
echo "-- ntfsfix -n of the image after the force-detach (read-only check)"
tmo 120 "$HOME/ntfsmac/deps/bin/ntfsfix" -n "$img" >"$work/nf.txt" 2>&1
nfrc=$?
sed -n '1,12p' "$work/nf.txt"
eq "ntfsfix -n exit status on the yanked image" "$nfrc" 0
fl=$("$work/bin/setvolflags" "$img" --show 2>&1)
check "the dirty flag is still set on the yanked image ($fl)" contains "$fl" "flags_after=0x0001"
next_attach_ro "I-DMN-16" "$img" keep.txt synced-before-the-detach
rm -f "$img"

# ---------------------------------------------------------------- I-DMN-30a (T-M7-27, observation)
# The run counter has a name of its own: wait_for (dmn_lib.sh) uses `i` and `t`, and rw_mount calls it, so a loop on
# `i` restarted after every wait (the 507caa8 run made 3,627 runs and filled the guest's disk). Bounded by
# DMN30A_RUNS runs, DMN30A_MINUTES minutes in all, and a floor of free space on the system volume.
DMN30A_RUNS=20 DMN30A_MINUTES=15 DMN30A_FREE_MB=2048
echo "== I-DMN-30a (T-M7-27, observation): SIGKILL of a rw worker and a forced unmount at once; time until the row leaves getfsstat, at most $DMN30A_RUNS runs, $DMN30A_MINUTES min"
sudo -n sh -c "rm -f $JDIR/*" 2>/dev/null
v30_before=$(ls -A /Volumes)
echo "EVIDENCE I-DMN-30a: before: free space $(free_mb) MiB; attached images of this run: $(our_images | tr '\n' ' ')"
if cc -std=c17 -Wall -Wextra -O2 -o "$work/bin/dmn_umount_time" tests/integration/daemon/dmn_umount_time.c; then
	: >"$work/umt.txt"
	r30=1
	r30_end=$(($(date +%s) + DMN30A_MINUTES * 60))
	while [ "$r30" -le "$DMN30A_RUNS" ]; do
		if [ "$(date +%s)" -ge "$r30_end" ]; then
			note "I-DMN-30a: stopped before run $r30: the bound of $DMN30A_MINUTES minutes is reached"
			break
		fi
		if [ "$(free_mb)" -lt "$DMN30A_FREE_MB" ]; then
			note "I-DMN-30a: stopped before run $r30: less than $DMN30A_FREE_MB MiB free ($(free_mb) MiB)"
			break
		fi
		img=$(fresh_image clean-64m-4k) || { note "I-DMN-30a run $r30: no copy of the image"; break; }
		reset_journal
		bsd=$(rw_mount "$img")
		sm="$(state_of "$bsd") $(mount_of "$bsd")"
		if [ "$sm" = "Mounted rw" ]; then
			mp=$(mpoint_of "$bsd")
			wp=$(worker_pids | head -1)
			r=$(tmo 30 sudo -n "$work/bin/dmn_umount_time" "$mp" "${wp:-0}" 2>&1)
			echo "EVIDENCE I-DMN-30a: run $r30: $r"
			case $r in UMT\ *) echo "$r" >>"$work/umt.txt" ;; esac
			wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(state_of $bsd)\" != Mounted ]" || note "I-DMN-30a run $r30: the volume is still Mounted after 60 s"
			wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(workers)\" = 0 ]" || note "I-DMN-30a run $r30: a worker is left after 60 s"
			wait_for 60 no_fuse_mounts || note "I-DMN-30a run $r30: a macfuse mount is left after 60 s"
			echo "EVIDENCE I-DMN-30a: run $r30: the daemon's line: $(logcat | grep -i 'forced unmount' | tail -1)"
		else
			note "I-DMN-30a run $r30: the volume did not mount rw ('$sm'); not measured"
		fi
		[ -z "$bsd" ] || detach_image "$bsd"
		# an image file removed while attached keeps its space until the detach
		if our_images | grep -q .; then note "I-DMN-30a run $r30: an image of the run is still attached: $(our_images | tr '\n' ' ')"; fi
		rm -f "$img"
		r30=$((r30 + 1))
	done
	awk '
		{ for (k = 2; k <= NF; k++) { split($k, kv, "="); v[kv[1]] = kv[2] } }
		v["rc"] != 0 { daemon_first++; next }
		{ n++; g = v["gone_ms"] + 0; if (g < 0) never++; else { t[n - never] = g } if (v["at_100ms"] + 0 > 0) late++
		  if (v["rows_at_return"] + 0 > 0) atret++ }
		END {
			m = n - never
			for (a = 1; a <= m; a++) for (b = a + 1; b <= m; b++) if (t[b] < t[a]) { x = t[a]; t[a] = t[b]; t[b] = x }
			printf "EVIDENCE I-DMN-30a: summary: %d run(s) measured by the helper, %d where the daemon unmounted first; ", n, daemon_first
			printf "row still listed right after the return: %d; still listed at the first look at or after 100 ms: %d; never gone within 15 s: %d", atret, late, never
			if (m > 0) printf "; gone after (ms) min %.1f median %.1f max %.1f", t[1], t[int((m + 1) / 2)], t[m]
			printf "\n"
		}' "$work/umt.txt"
	nm=$(grep -c '^UMT ' "$work/umt.txt" || true)
	check "I-DMN-30a: the measurement ran ($nm of $DMN30A_RUNS runs gave a line; observation, the times are in the EVIDENCE lines)" [ "$nm" -ge 1 ]
	check "I-DMN-30a: no more than $DMN30A_RUNS runs were made ($((r30 - 1)))" [ "$((r30 - 1))" -le "$DMN30A_RUNS" ]
else
	failf "I-DMN-30a: the timing helper did not build"
fi
# the guest as it was found: no image of the run attached, /Volumes unchanged, the journal empty
for x in $(our_images); do tmo 60 hdiutil detach "$x" -force >/dev/null 2>&1 || true; done
reset_journal
v30_after=$(ls -A /Volumes)
echo "EVIDENCE I-DMN-30a: after: free space $(free_mb) MiB; attached images of this run: $(our_images | tr '\n' ' '); journal entries $(journal_count)"
check "I-DMN-30a: the guest is left as found (no image of the run attached, /Volumes unchanged, journal empty)" \
	sh -c '[ -z "$1" ] && [ "$2" = "$3" ] && [ "$4" = 0 ]' _ "$(our_images)" "$v30_before" "$v30_after" "$(journal_count)"

# ---------------------------------------------------------------- I-DMN-30 (T-M7-27)
# A mount that outlives its volume's teardown must not stop the user's other volumes. The daemon is
# started with the seam --fail-forced-unmount-file (NTFSMAC_TEST_SEAMS builds only): while the file
# holds A's BSD name, the forced unmount of A's mount point reports a failure and unmounts nothing.
# A's worker gets SIGKILL; B, of the same user, must stay Mounted with the same worker and no
# stray-mount line may appear; then the file is emptied and A's mount and directory must be gone
# within 70 s (the retry runs every 10 s, at most 6 times). Before T-M7-27 B's worker was killed.
echo "== I-DMN-30 (T-M7-27): a mount left by A's teardown does not stop B; the retry removes it later"
fufile="$work/fail-forced-unmount"
: >"$fufile"
chmod 644 "$fufile"
start_daemon --fail-forced-unmount-file "$fufile"
reset_journal
v30b_before=$(ls -A /Volumes)
ia30=$(fresh_image clean-64m-4k)
ib30=$(fresh_image label-dup-a)
ba30=$(rw_mount "$ia30")
bb30=$(rw_mount "$ib30")
ma30=$(mpoint_of "$ba30")
mb30=$(mpoint_of "$bb30")
eq "I-DMN-30: A is mounted" "$(state_of "$ba30")" Mounted
eq "I-DMN-30: B is mounted rw" "$(state_of "$bb30") $(mount_of "$bb30")" "Mounted rw"
# the worker of a mount point: its vector holds "/dev/fd/N <mount point> -o ..."
wpid_of() { ps -axww -o pid=,args= | awk -v m=" $1 -o " -v c="$INSTALL/ntfsmac-worker" 'index($0, c) && index($0, m) { print $1; exit }'; }
wa30=$(wpid_of "$ma30")
wb30=$(wpid_of "$mb30")
note "I-DMN-30: A $ba30 at '$ma30' (worker ${wa30:-none}), B $bb30 at '$mb30' (worker ${wb30:-none})"
if [ -n "$wa30" ] && [ -n "$wb30" ] && [ "$wa30" != "$wb30" ]; then
	printf '%s\n' "$ba30" >"$fufile"
	l30=$(logcat | wc -l | tr -d ' ')
	sudo -n kill -9 "$wa30"
	check "I-DMN-30: A leaves Mounted within 60 s" wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(state_of $ba30)\" != Mounted ]"
	sleep 10
	new30=$(logcat | tail -n +"$((l30 + 1))")
	echo "-- I-DMN-30 after the kill: A: $(row "$ba30"); B: $(row "$bb30")"
	echo "-- I-DMN-30 mount table: $(mount | grep -F macfuse | tr '\n' '|')"
	# the precondition: the forced unmount of the teardown was refused by the seam and the mount stayed
	check "I-DMN-30: precondition: the teardown's forced unmount of A was not made (test seam)" contains "$new30" "test seam: the forced unmount of $ma30 is not made"
	check "I-DMN-30: precondition: A's mount is still listed 10 s after the kill" sh -c "mount | grep -qF ' on $ma30 ('"
	check "I-DMN-30: the record keeps A's mount point while the mount is there" contains "$new30" "$ma30 is still mounted: the record keeps it"
	eq "I-DMN-30: B is still Mounted rw" "$(state_of "$bb30") $(mount_of "$bb30")" "Mounted rw"
	check "I-DMN-30: B's worker is the same process ($wb30)" sh -c "kill -0 $wb30 2>/dev/null && [ \"\$(ps -o comm= -p $wb30)\" = '$INSTALL/ntfsmac-worker' ]"
	check "I-DMN-30: no stray-mount line in the daemon log since the kill" lacks "$new30" "is not a volume of this daemon"
	# the hook released: the retry (every 10 s, at most 6) removes A's mount and its directory
	: >"$fufile"
	gone30() { ! mount | grep -qF " on $ma30 (" && [ ! -e "$ma30" ]; }
	check "I-DMN-30: after the hook is released, A's mount and its directory are gone within 70 s" wait_for 70 gone30
	echo "-- I-DMN-30 daemon lines since the kill:"
	logcat | tail -n +"$((l30 + 1))" | grep -E "$ba30|$bb30" | tail -20
	eq "I-DMN-30: B is still Mounted rw after the clean-up" "$(state_of "$bb30") $(mount_of "$bb30")" "Mounted rw"
	check "I-DMN-30: B's worker is still the same process after the clean-up" sh -c "kill -0 $wb30 2>/dev/null"
else
	failf "I-DMN-30: the workers of A and B were not found (A '${wa30:-}', B '${wb30:-}')"
fi
: >"$fufile"
"$CLI" unmount "$bb30" >/dev/null 2>&1
wait_for 60 has_state "$bb30" Appeared || note "I-DMN-30: B did not return to Appeared"
[ -z "$ba30" ] || detach_image "$ba30"
[ -z "$bb30" ] || detach_image "$bb30"
rm -f "$ia30" "$ib30"
for x in $(our_images); do tmo 60 hdiutil detach "$x" -force >/dev/null 2>&1 || true; done
reset_journal
check "I-DMN-30: the guest is left as found (no image of the run attached, /Volumes unchanged, journal empty)" \
	sh -c '[ -z "$1" ] && [ "$2" = "$3" ] && [ "$4" = 0 ]' _ "$(our_images)" "$v30b_before" "$(ls -A /Volumes)" "$(journal_count)"

# ---------------------------------------------------------------- I-DMN-30b (T-M7-67)
# As I-DMN-30, and the daemon's own looks at A's mount report a mount table that cannot be read
# (seam --fail-mount-look-file; the mount-table watcher still reads the real table). The record must
# keep A's mount point (an unreadable table is no proof that the mount is gone), so B keeps its
# worker and no stray-mount line appears. Before T-M7-67 the record forgot A's mount after such a
# look, and the watcher then stopped B for it as a stray mount.
echo "== I-DMN-30b (T-M7-67): an unreadable mount table in A's teardown does not make A's mount stray"
mlfile="$work/fail-mount-look"
: >"$fufile"
: >"$mlfile"
chmod 644 "$fufile" "$mlfile"
start_daemon --fail-forced-unmount-file "$fufile" --fail-mount-look-file "$mlfile"
reset_journal
v30c_before=$(ls -A /Volumes)
ia30c=$(fresh_image clean-64m-4k)
ib30c=$(fresh_image label-dup-a)
ba30c=$(rw_mount "$ia30c")
bb30c=$(rw_mount "$ib30c")
ma30c=$(mpoint_of "$ba30c")
mb30c=$(mpoint_of "$bb30c")
eq "I-DMN-30b: A is mounted" "$(state_of "$ba30c")" Mounted
eq "I-DMN-30b: B is mounted rw" "$(state_of "$bb30c") $(mount_of "$bb30c")" "Mounted rw"
wa30c=$(wpid_of "$ma30c")
wb30c=$(wpid_of "$mb30c")
note "I-DMN-30b: A $ba30c at '$ma30c' (worker ${wa30c:-none}), B $bb30c at '$mb30c' (worker ${wb30c:-none})"
if [ -n "$wa30c" ] && [ -n "$wb30c" ] && [ "$wa30c" != "$wb30c" ]; then
	printf '%s\n' "$ba30c" >"$fufile"
	printf '%s\n' "$ba30c" >"$mlfile"
	l30c=$(logcat | wc -l | tr -d ' ')
	sudo -n kill -9 "$wa30c"
	check "I-DMN-30b: A leaves Mounted within 60 s" wait_for 60 sh -c ". '$d/tests/integration/daemon/dmn_lib.sh' >/dev/null 2>&1; [ \"\$(state_of $ba30c)\" != Mounted ]"
	sleep 10
	new30c=$(logcat | tail -n +"$((l30c + 1))")
	echo "-- I-DMN-30b after the kill: A: $(row "$ba30c"); B: $(row "$bb30c")"
	check "I-DMN-30b: precondition: the teardown's looks at A's mount failed (test seam)" contains "$new30c" "test seam: the mount table read for $ma30c reports a failure"
	check "I-DMN-30b: precondition: A's mount is still listed 10 s after the kill" sh -c "mount | grep -qF ' on $ma30c ('"
	check "I-DMN-30b: the teardown counts the unreadable table as still mounted" contains "$new30c" "the mount table cannot be read: $ma30c counts as still mounted"
	check "I-DMN-30b: the record keeps A's mount point" contains "$new30c" "$ma30c is still mounted: the record keeps it"
	eq "I-DMN-30b: B is still Mounted rw" "$(state_of "$bb30c") $(mount_of "$bb30c")" "Mounted rw"
	check "I-DMN-30b: B's worker is the same process ($wb30c)" sh -c "kill -0 $wb30c 2>/dev/null && [ \"\$(ps -o comm= -p $wb30c)\" = '$INSTALL/ntfsmac-worker' ]"
	check "I-DMN-30b: no stray-mount line in the daemon log since the kill" lacks "$new30c" "is not a volume of this daemon"
	# both hooks released: the bounded retry removes A's mount and its directory
	: >"$mlfile"
	: >"$fufile"
	gone30c() { ! mount | grep -qF " on $ma30c (" && [ ! -e "$ma30c" ]; }
	check "I-DMN-30b: after the hooks are released, A's mount and its directory are gone within 70 s" wait_for 70 gone30c
	# M7-D02: the mount kept the device busy; the retry that removed it must also check the device again
	revised30c() { contains "$(logcat | tail -n +"$((l30c + 1))")" "$ba30c: the kept mount is gone; the device check says ok: free"; }
	check "I-DMN-30b: after the mount is gone, A's device is checked again and is free (M7-D02)" wait_for 10 revised30c
	echo "-- I-DMN-30b daemon lines since the kill:"
	logcat | tail -n +"$((l30c + 1))" | grep -E "$ba30c|$bb30c" | tail -20
	eq "I-DMN-30b: B is still Mounted rw after the clean-up" "$(state_of "$bb30c") $(mount_of "$bb30c")" "Mounted rw"
else
	failf "I-DMN-30b: the workers of A and B were not found (A '${wa30c:-}', B '${wb30c:-}')"
fi
: >"$mlfile"
: >"$fufile"
"$CLI" unmount "$bb30c" >/dev/null 2>&1
wait_for 60 has_state "$bb30c" Appeared || note "I-DMN-30b: B did not return to Appeared"
[ -z "$ba30c" ] || detach_image "$ba30c"
[ -z "$bb30c" ] || detach_image "$bb30c"
rm -f "$ia30c" "$ib30c"
for x in $(our_images); do tmo 60 hdiutil detach "$x" -force >/dev/null 2>&1 || true; done
reset_journal
check "I-DMN-30b: the guest is left as found (no image of the run attached, /Volumes unchanged, journal empty)" \
	sh -c '[ -z "$1" ] && [ "$2" = "$3" ] && [ "$4" = 0 ]' _ "$(our_images)" "$v30c_before" "$(ls -A /Volumes)" "$(journal_count)"

echo "-- daemon log"
logcat | sed -n '1,100p'
echo "-- children log"
sudo -n tail -n 20 "$CLOG" 2>/dev/null || true
finish
