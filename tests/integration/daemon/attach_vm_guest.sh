#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-08: the part of attach_vm.sh that runs inside the macOS guest, as the guest user (who has
# passwordless sudo). Usage: attach_vm_guest.sh DIR, where DIR holds the sources (include,
# integration, src, tests), bin/ntfsmacd and bin/ntfsmac (built on the host) and where NTFS-3G was
# built into ~/ntfsmac/deps by the host script. Two NTFS disks are attached: the fixtures `clean-64m-4k`
# (label clean64m4k) and `dirty-flag`. Section 3b is I-DMN-32 (T-M7-20): the job is stopped while
# a program writes to the rw volume.
#
# Prints PASS, FAIL and NOTE lines; exit 0 only if no FAIL.
set -u
# installs the daemon and attaches disks: a disposable guest only (H1)
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
d=${1:?directory}
# the tools, the installation, the questions to the daemon and the waits are those of the dmn_*_guest.sh suites (T-M7-134)
# shellcheck source=dmn_lib.sh
. "$d/tests/integration/daemon/dmn_lib.sh"
CLEAN=clean64m4k
DIRTY=dirty-flag
# the BSD names of the two volumes (both_settled)
cb=
db=

bsd_of() { list | awk -v l="$1" '$2 == l { print $1 }'; } # bsd_of LABEL
# listed BSD PATTERN: the row of the volume in `ntfsmac list` matches the shell pattern, as "STATE MOUNT REASON"
listed() {
	# shellcheck disable=SC2254 # it is a pattern
	case $(row "$1" | awk '{ print $3, $4, $6 }') in $2) return 0 ;; esac
	return 1
}
# the daemon knows both volumes, and the attach of each has ended
both_settled() {
	cb=$(bsd_of "$CLEAN")
	db=$(bsd_of "$DIRTY")
	[ -n "$cb" ] && [ -n "$db" ] && steady_row "$cb" && steady_row "$db"
}
worker_ppids() { ps -axo ppid=,comm= | awk -v c="$INSTALL/ntfsmac-worker" '$2 == c { print $1 }'; }
job_gone() { ! sudo -n launchctl print system/$LABEL >/dev/null 2>&1; }
# the job is unloaded and its process $dp, read before the stop, has ended
daemon_gone() { [ -n "$dp" ] && job_gone && ! ps -p "$dp" >/dev/null 2>&1; }
# every tracked worker pid is the worker itself and its parent is the daemon (kill-group, the
# parent walk of ADR-019 check 2 and the exit status depend on it)
workers_are_children() { dp=$(daemon_pid); [ -n "$dp" ] && [ "$(worker_ppids | grep -vx "$dp" | wc -l | tr -d ' ')" = 0 ] && [ "$(workers)" -ge 1 ]; }

prepare

echo "== disks the guest sees"
diskutil list | sed -n '1,40p'

# ---- 0. a FUSE mount of the same user that exists BEFORE the daemon attaches anything ----
# (an sshfs, another macFUSE volume): the H1 watcher must never touch it (review item 2).
echo "== 0. a FUSE mount of the user before the attach"
pre=$work/pre.img
truncate -s 16m "$pre"
"$HOME/ntfsmac/deps/sbin/mkntfs" -F -Q -L pretrap "$pre" >/dev/null 2>&1 || failf "mkntfs of the pre-existing image"
mkdir -p "$HOME/pre"
"$HOME/ntfsmac/deps/bin/ntfs-3g" -o "backend=fskit,local,norecover,uid=$uid,gid=$(id -g),ro" "$pre" "$HOME/pre" >"$work/pre.log" 2>&1
check "the user's own FUSE mount is there before the daemon starts" wait_for 30 sh -c "mount | grep -qF \"$HOME/pre\""
premounts() { mount | grep -F macfuse | grep -vcF "$HOME/pre"; }
no_premounts() { [ "$(premounts)" = 0 ]; }

# ---- 1. start the job; both fixtures attach by themselves ----
echo "== 1. launchd job and automatic attach"
start_daemon
check "plist is valid" plutil -lint "$PLIST"
check "the control socket appears" wait_for 30 test -S /var/run/ntfs-macos/ntfsmacd.sock
check "the privileged XPC service is registered with launchd" sh -c "sudo -n launchctl print system/$LABEL | grep -q org.ntfs-macos.ctl.privileged"
check "both volumes settle" wait_for 150 both_settled
echo "-- ntfsmac list"
list
echo "-- ntfsmac status (clean)"
"$CLI" status "$cb" 2>&1 | sed -n '1,40p'
check "clean-64m-4k is Mounted" listed "$cb" "Mounted *"
check "clean-64m-4k mounts rw" listed "$cb" "* rw *"
check "dirty-flag is Mounted" listed "$db" "Mounted *"
check "dirty-flag mounts ro" listed "$db" "* ro *"
check "dirty-flag says why: dirty_flag" listed "$db" "* dirty_flag"
echo "-- mount table"
mount | grep -F macfuse || true
check "the user's earlier FUSE mount survived the attach of both volumes" sh -c "mount | grep -qF \"$HOME/pre\""
check "the kernel table shows the clean volume as a macfuse mount that is not read-only" sh -c "mount | grep -F '/Volumes/$CLEAN ' | grep -F macfuse | grep -qv read-only"
check "the kernel table shows the dirty volume read-only" sh -c "mount | grep -F '/Volumes/$DIRTY ' | grep -F macfuse | grep -q read-only"
check "the clean volume holds a journal entry while it is mounted rw" [ "$(journal_count)" = 1 ]
check "two workers run" [ "$(workers)" -ge 2 ]
check "every worker process is the worker binary and a direct child of the daemon" workers_are_children
check "the chain of launchctl and --exec-as left no process behind" sh -c "! ps -axo comm= | grep -q '^/bin/launchctl$' || ! ps -axo args= | grep -v grep | grep -q 'launchctl asuser.*--exec-as'"
check "a file can be written on the rw volume" sh -c "echo m408 > '/Volumes/$CLEAN/m408.txt' && sync && cat '/Volumes/$CLEAN/m408.txt' | grep -q m408"
check "a file cannot be written on the ro volume" sh -c "! (echo x > '/Volumes/$DIRTY/m408.txt') 2>/dev/null"
echo "-- daemon log so far"
logcat | sed -n '1,60p'
check "the daemon logged the notifications" sh -c "sudo -n grep -q 'notification: ' $LOG"

# ---- 2. unmount, a clean session, mount again ----
echo "== 2. unmount of the rw volume (section 4.5), and mounting it again"
"$CLI" unmount "$cb" 2>&1
check "the clean volume returns to Appeared" wait_for 60 listed "$cb" "Appeared *"
check "its mount point directory is gone" sh -c "[ ! -e '/Volumes/$CLEAN' ]"
check "the journal entry was removed by the clean session" [ "$(journal_count)" = 0 ]
check "the daemon told the user: unmounted, all data written (the full text, so the drive flush was confirmed)" sh -c "sudo -n grep -q 'unmounted, all data written\\.' $LOG"
check "no notification says that the drive did not confirm its cache flush" sh -c "! sudo -n grep -q 'did not confirm' $LOG"
check "the worker's drive flush is not refused by its sandbox" sh -c "! sudo -n grep -q 'DKIOCSYNCHRONIZE failed' $CLOG"
"$CLI" mount "$cb" 2>&1
check "the clean volume mounts rw again" wait_for 90 listed "$cb" "Mounted rw *"
check "the second session holds a journal entry again" [ "$(journal_count)" = 1 ]
"$CLI" unmount "$cb" 2>&1
check "and ends cleanly again" wait_for 60 listed "$cb" "Appeared *"
check "with no journal entry" [ "$(journal_count)" = 0 ]

# ---- 3. stop and start the job ----
echo "== 3. stopping the job unmounts what it serves; starting it attaches again"
"$CLI" mount "$cb" 2>&1
wait_for 90 listed "$cb" "Mounted rw *"
# bootout does not wait for the daemon: it returned after about 15 ms, and the daemon ended after 100 to 190 ms
# (15 stops, 2026-12-23). So the checks wait for the end of the job and of its process. launchd kills a daemon that
# hangs after 60 s, so the end alone is not enough: the daemon must also have logged that it stopped.
dp=$(daemon_pid)
log3=$(logcat | wc -l | tr -d ' ')
sudo -n launchctl bootout system/$LABEL
check "after the stop the daemon (pid ${dp:-none}) has ended" wait_for 70 daemon_gone
check "it ended by itself (it logged its stop)" contains "$(logcat | sed -n "$((log3 + 1)),\$p")" "ntfsmacd: stopped"
check "after the stop no macfuse mount is left" wait_for 60 no_premounts
check "after the stop no worker runs" [ "$(workers)" = 0 ]
check "the stop settled the rw session (no journal entry)" [ "$(journal_count)" = 0 ]
sudo -n launchctl bootstrap system "$PLIST" || failf "launchctl bootstrap (second)"
check "both volumes settle again" wait_for 150 both_settled
check "clean-64m-4k is Mounted rw again" listed "$cb" "Mounted rw *"
check "dirty-flag is Mounted ro again" listed "$db" "Mounted ro *"

# ---- 3b. I-DMN-32 (T-M7-20): stopping the job while a program writes to the rw volume ----
# The plain unmount at the stop is refused (the file is open), so the daemon must force-unmount with
# the worker still alive, and the worker must end by itself (FUSE_DESTROY), not by SIGKILL. The test
# waits for the end of the job and of the worker, not for a fixed time.
echo "== 3b. I-DMN-32: stopping the job while a program writes to the rw volume"
log0=$(logcat | wc -l | tr -d ' ')
# one 1 KiB line every 50 ms on a descriptor held open for writing; ends when a write fails
sh -c 'exec 3>>"$1" || exit 1; while :; do printf "%01023d\n" 0 >&3 || exit 0; sleep 0.05; done' sh \
	"/Volumes/$CLEAN/idmn32.bin" 2>/dev/null &
writer=$!
check "I-DMN-32: the writer is writing to the rw volume" wait_for 10 sh -c "[ -s '/Volumes/$CLEAN/idmn32.bin' ]"
check "I-DMN-32: the writer still runs when the stop begins" kill -0 "$writer"
sudo -n launchctl bootout system/$LABEL
check "I-DMN-32: the job ended" wait_for 70 job_gone
check "I-DMN-32: no worker is left" wait_for 30 no_workers
kill "$writer" 2>/dev/null
wait "$writer" 2>/dev/null
new=$(logcat | sed -n "$((log0 + 1)),\$p")
echo "-- daemon log of the stop"
printf '%s\n' "$new" | grep -F "$cb:" | sed -n '1,40p'
check "I-DMN-32: the daemon force-unmounted the busy volume at the stop" \
	contains "$new" "$cb: unmount requested by shutdown (force)"
# The only kill of a worker at the stop is announced by this line; there must be none.
check "I-DMN-32: no kill of the worker (before or after the forced unmount)" \
	sh -c "! printf '%s\n' \"\$1\" | grep -qF \"$cb: shutdown: the worker is still running\"" sh "$new"
st32=$(printf '%s\n' "$new" | sed -n "s/^.*$cb: shutdown: the worker ended (status \(-\{0,1\}[0-9]*\)).*\$/\1/p" | tail -n 1)
note "I-DMN-32: worker end status: ${st32:-none} (128 + n is signal n)"
check "I-DMN-32: the worker ended by exit, not by a signal (status ${st32:-none})" \
	sh -c "[ -n '$st32' ] && [ '$st32' -ge 0 ] && [ '$st32' -lt 128 ]"
check "I-DMN-32: no macfuse mount is left but the user's earlier one" [ "$(premounts)" = 0 ]
check "I-DMN-32: the mount point directory is gone" sh -c "[ ! -e '/Volumes/$CLEAN' ]"
# The image after the stop, read by the probe built above (read-only descriptor of the device).
pj=$(sudo -n sh -c "\"\$1\" --fd 3 --bsd-name \"\$2\" 3<\"/dev/r\$2\"" sh "$work/bin/ntfsmac-probe" "$cb" 2>&1)
pst=$(printf '%s\n' "$pj" | sed -n 's/^ *"state": "\([^"]*\)".*$/\1/p' | head -n 1)
note "I-DMN-32: probe state after the stop: ${pst:-none}"
check "I-DMN-32: the probe reads the volume after the stop" [ -n "$pst" ]
check "I-DMN-32: the probe finds the volume neither corrupt nor mirror_split" \
	sh -c "[ '$pst' != corrupt ] && [ '$pst' != mirror_split ]"
# Observation, not a pass condition: a session that the stop ended with the positive clean-session
# proof had `U 0` as its last channel record (rule 1); the daemon then removed the journal entry
# and told the user "unmounted, all data written".
if [ "$(journal_count)" = 0 ] && contains "$new" "unmounted, all data written"; then
	note "I-DMN-32: the session channel ended with U 0 (clean session: journal entry removed, unmounted, all data written)"
else
	note "I-DMN-32: the session was not proven clean (journal entries: $(journal_count)); U 0 not shown"
fi
sudo -n launchctl bootstrap system "$PLIST" || failf "launchctl bootstrap (after I-DMN-32)"
check "I-DMN-32: both volumes settle again" wait_for 150 both_settled
note "I-DMN-32: after the restart: $CLEAN $(row "$cb" | awk '{ print $3, $4, $6 }')"

# ---- 4. H1: a second FUSE mount of the worker's user ----
echo "== 4. H1: another macFUSE mount owned by the user of the workers"
img=$work/stray.img
truncate -s 16m "$img"
"$HOME/ntfsmac/deps/sbin/mkntfs" -F -Q -L straytrap "$img" >/dev/null 2>&1 || failf "mkntfs of the stray image"
mkdir -p "$HOME/trap"
workers_before=$(workers)
note "workers before: $workers_before"
"$HOME/ntfsmac/deps/bin/ntfs-3g" -o "backend=fskit,local,norecover,uid=$uid,gid=$(id -g),ro" "$img" "$HOME/trap" >"$work/stray.log" 2>&1
stray_rc=$?
wait_for 30 sh -c "mount | grep -qF \"$HOME/trap\""
note "the stray mount (rc $stray_rc): $(mount | grep -F "$HOME/trap" | head -1)"
check "the daemon stops the workers (no worker left)" wait_for 30 no_workers
check "the stray mount is gone" wait_for 30 sh -c "! mount | grep -qF \"$HOME/trap\""
check "the clean volume is Failed with the reason stray_mount" wait_for 30 listed "$cb" "Failed * stray_mount"
check "the dirty volume is Failed with the reason stray_mount" listed "$db" "Failed * stray_mount"
check "no macfuse mount is left but the user's earlier one" [ "$(premounts)" = 0 ]
check "the user's earlier FUSE mount is still there after the stray handling and the stop" sh -c "mount | grep -qF \"$HOME/pre\""
check "the killed rw session left its journal entry and marker (silence is never success)" [ "$(journal_count)" = 1 ]
check "the daemon told the user" sh -c "sudo -n grep -q 'mounted another file system' $LOG"
check "the mount point directories are gone" sh -c "[ ! -e '/Volumes/$CLEAN' ] && [ ! -e '/Volumes/$DIRTY' ]"
echo "-- ntfsmac list after the stray mount"
list
echo "-- journal"
sudo -n ls -la /var/db/ntfs-macos/journal 2>&1 | sed -n '1,10p'

# ---- 5. the privileged request reaches the daemon (ROOT_PEER: sudo) ----
echo "== 5. sudo ntfsmac journal-clear reaches the daemon"
serial=$(status_of "$cb" | sed -n 's/^  serial: 0x//p')
serial=${serial#????????} # the CLI asks for the last 8 hex digits
note "serial of the clean volume: $serial"
check "the journal still holds the entry of the killed session" [ "$(journal_count)" = 1 ]
# The killed rw session left the dirty flag too, so the daemon refuses with its own reason (a fresh
# check must find the volume clean first): an answer of the daemon, over the privileged XPC service.
# The success of the operation on a clean volume is covered by journal_vm.sh (T-M4-14).
jc=$(sudo -n "$CLI" journal-clear --label "$CLEAN" --serial "$serial" "$cb" 2>&1)
jrc=$?
echo "$jc"
check "journal-clear was refused (exit $jrc)" test "$jrc" -ne 0
check "the refusal is the daemon's: the volume is not clean" contains "$jc" "The volume is not clean"
check "the refused request left the entry in place" [ "$(journal_count)" = 1 ]
check "no warning about a missing right" sh -c "! sudo -n grep -q 'right org.ntfs-macos.journal-modify' $LOG"

echo "== daemon log"
logcat | sed -n '1,200p'
echo "== worker and probe stderr"
sudo -n tail -n 20 $CLOG 2>/dev/null || true

stop_daemon
sudo -n /usr/bin/pkill -9 -f "ntfs-3g.*stray.img" >/dev/null 2>&1
sudo -n /sbin/umount -f "$HOME/trap" >/dev/null 2>&1
sudo -n /sbin/umount -f "$HOME/pre" >/dev/null 2>&1
sudo -n rm -rf "$HOME/trap" "$HOME/pre"
finish
