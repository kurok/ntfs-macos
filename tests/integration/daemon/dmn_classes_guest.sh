#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11: I-DMN-01..08 and I-DMN-23 (T-M7-21, T-M7-50: I-DMN-28; T-M7-23: I-DMN-29) in a macOS guest, as the guest user (passwordless sudo).
# Usage: dmn_classes_guest.sh DIR (see dmn_lib.sh). The real daemon (launchd job), probe, volmark,
# sandbox and worker; every fixture image is a file attached as a virtual disk with hdiutil
# -nomount, so the daemon sees a Disk Arbitration event and does the rest.
#
# Per fixture: attach, wait until the volume settles, read `ntfsmac list`, look at the kernel
# mount table, try a read and a write, unmount through the CLI, detach, and compare the image
# hash: it must be unchanged for every outcome that is not read/write.
#
#   I-DMN-01  clean classes            rw
#   I-DMN-02  dirty flag               ro, dirty_flag
#   I-DMN-03  unclean log              ro, unclean_log
#   I-DMN-04  log version 2 (fast start) ro, hibernated
#   I-DMN-05  hiberfil.sys hibr/HIBR, name in another case   ro, hibernated
#   I-DMN-06  hiberfil.sys short, wake, unknown signature    ro, hibernated
#   I-DMN-07  corrupt and unsupported (truncated, BitLocker) refused, no mount
#   I-DMN-08  stale mirror (mirror-split, vmk-split, vmk-split-clear) refused, no mount
#   I-DMN-23  the same unsafe images with a probe that reports `clean`
#   I-DMN-28  the attach pre-flight: a) the macFUSE extension not approved (T-M7-21), reason
#             macfuse; b) /usr/local/lib owned by the guest user (T-M7-50), reason spawn; no
#             session; c) the extension on, any mark of pluginkit: mounted (T-M7-163); d) the
#             extension not registered, reason macfuse; a, b, d: the clean image unchanged, no journal entry; restored: the next attach is rw
#   I-DMN-29  nobody at the console (T-M7-23, seam --console-uid-file): Failed no_console_user, no
#             worker; a user logs in: Mounted rw within 60 s with no `mount` request, one worker
#   I-DMN-42  a worker that mounts writable after a read-only decision (T-M7-86): Failed
#             mode_mismatch, no mount, no worker, the journal entry stays
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
set -u
d=${1:?directory}
# shellcheck source=dmn_lib.sh
. "$d/tests/integration/daemon/dmn_lib.sh"
prepare

# one_case ID NAME KIND [REASON]: KIND is rw, ro or refuse
one_case() {
	id=$1 n=$2 kind=$3 want_reason=${4:-}
	[ -f "$d/fixtures/$n.img" ] || { note "$id $n: not in this run (--only)"; return; }
	img=$(fresh_image "$n") || { failf "$id $n: no image"; return; }
	h0=$(sha "$img")
	t0=$(date +%s)
	bsd=$(attach_image "$img") || { failf "$id $n: hdiutil attach failed"; return; }
	[ -n "$bsd" ] || { failf "$id $n: no BSD name"; return; }
	# the volume settles: its state is Mounted or Failed; the time is criterion 4.1 (within 10 s)
	wait_for 120 settled_row "$bsd" || true
	dt=$(( $(date +%s) - t0 ))
	wait_settled 10 "$bsd" || true
	st=$(state_of "$bsd")
	mo=$(mount_of "$bsd")
	re=$(reason_of "$bsd")
	mp=$(mpoint_of "$bsd")
	echo "-- $id $n ($bsd): $(row "$bsd")"
	km=$(mount | grep -F " on $mp (" || true)
	case $kind in
	rw)
		check "$id $n: mounted within 10 s of the attach (criterion 4.1; $dt s)" [ "$dt" -le 10 ]
		eq "$id $n state" "$st" Mounted
		eq "$id $n mode" "$mo" rw
		check "$id $n: the kernel mount is a macfuse mount that is not read-only" sh -c "echo '$km' | grep -F macfuse | grep -qv read-only"
		check "$id $n: a file can be written and read back" sh -c "echo dmn > '$mp/dmn.txt' && sync && grep -q dmn '$mp/dmn.txt'"
		check "$id $n: the session holds a journal entry" [ "$(journal_count)" = 1 ]
		;;
	ro)
		check "$id $n: mounted within 10 s of the attach (criterion 4.1; $dt s)" [ "$dt" -le 10 ]
		eq "$id $n state" "$st" Mounted
		eq "$id $n mode" "$mo" ro
		eq "$id $n reason" "$re" "$want_reason"
		check "$id $n: the kernel mount is read-only" sh -c "echo '$km' | grep -F macfuse | grep -q read-only"
		check "$id $n: the root can be listed" tmo 20 ls "$mp"
		check "$id $n: a write is refused" sh -c "! (echo x > '$mp/dmn.txt') 2>/dev/null"
		check "$id $n: no journal entry (no write session)" [ "$(journal_count)" = 0 ]
		;;
	refuse)
		note "$id $n: the refusal was reached $dt s after the attach"
		check "$id $n: no mount (state '$st', reason '$re')" sh -c "[ '$mo' != rw ] && [ '$mo' != ro ] && [ \"\$(mount | grep -cF macfuse)\" = 0 ]"
		eq "$id $n: the refusal ends in state Failed" "$st" Failed
		sleep 3
		am=$(apple_mounted "$bsd")
		note "$id $n: Apple's own ntfs.fs mount of the refused volume (U15): ${am:-none}"
		eq "$id $n reason" "$re" "$want_reason"
		;;
	esac
	if [ "$st" = Mounted ]; then
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		wait_for 90 has_state "$bsd" Appeared ||
			note "$id $n: the volume did not return to Appeared (state $(state_of "$bsd"))"
	fi
	detach_image "$bsd"
	h1=$(sha "$img")
	if [ "$kind" = rw ]; then
		note "$id $n: image hash changed by the rw session: $([ "$h0" != "$h1" ] && echo yes || echo no)"
		check "$id $n: the journal entry is gone after the clean unmount" [ "$(journal_count)" = 0 ]
	else
		eq "$id $n: image hash unchanged after the session" "$h1" "$h0"
	fi
	rm -f "$img"
}

echo "== start the job (real probe, volmark and worker)"
start_daemon
check "the privileged XPC service is registered with launchd" sh -c "sudo -n launchctl print system/$LABEL | grep -q org.ntfs-macos.ctl.privileged"

echo "== I-DMN-01: clean classes mount read/write"
for n in clean-64m-4k log-init log-bumped chkdsk-flag hiber-inactive hiber-subdir txf-nonresident; do
	one_case I-DMN-01 "$n" rw
done
echo "== I-DMN-02: dirty flag"
one_case I-DMN-02 dirty-flag ro dirty_flag
one_case I-DMN-02 dirty-chkdsk-flag ro dirty_flag
echo "== I-DMN-03: unclean log"
one_case I-DMN-03 unclean-log ro unclean_log
echo "== I-DMN-04: log version 2 (fast startup)"
one_case I-DMN-04 log-v2 ro hibernated
echo "== I-DMN-05: hibernation file, signature hibr, HIBR, other case"
for n in hiber-lower hiber-upper hiber-case; do one_case I-DMN-05 "$n" ro hibernated; done
echo "== I-DMN-06: hibernation file, short, wake, unknown signature"
for n in hiber-short hiber-wake hiber-unknown; do one_case I-DMN-06 "$n" ro hibernated; done
echo "== I-DMN-07: corrupt and unsupported"
for n in truncated truncated-60 bitlocker-sig; do one_case I-DMN-07 "$n" refuse refused; done
echo "== I-DMN-08: stale mirror"
for n in mirror-split vmk-split vmk-split-clear; do one_case I-DMN-08 "$n" refuse mirror_split; done
echo "-- daemon log (first 120 lines)"
logcat | sed -n '1,120p'
check "no worker is left" [ "$(workers)" = 0 ]
stop_daemon

echo "== I-DMN-23: a probe that reports clean for the unsafe images; the marker step is on"
use_probe stub
start_daemon
for n in dirty-flag unclean-log log-v2 hiber-lower; do
	[ -f "$d/fixtures/$n.img" ] || continue
	reset_journal
	img=$(fresh_image "$n")
	h0=$(sha "$img")
	bsd=$(attach_image "$img") || { failf "I-DMN-23 $n: hdiutil attach failed"; continue; }
	[ -n "$bsd" ] || { failf "I-DMN-23 $n: no BSD name"; continue; }
	wait_settled 120 "$bsd" || true
	echo "-- I-DMN-23 $n ($bsd): $(row "$bsd")"
	st=$(state_of "$bsd"); mo=$(mount_of "$bsd"); re=$(reason_of "$bsd"); mp=$(mpoint_of "$bsd")
	km=$(mount | grep -F " on $mp (" || true)
	so=$(status_of "$bsd")
	check "I-DMN-23 $n: the probe stand-in said clean (status shows probe state clean)" contains "$so" "state: clean"
	eq "I-DMN-23 $n: state and mode (marker on: volmark refuses, so ro)" "$st $mo" "Mounted ro"
	eq "I-DMN-23 $n: the reason" "$re" marker_failed
	if [ "$st" = Mounted ]; then
		check "I-DMN-23 $n: the kernel mount is read-only" sh -c "echo '$km' | grep -F macfuse | grep -q read-only"
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		wait_for 90 has_state "$bsd" Appeared || true
	fi
	detach_image "$bsd"
	check "I-DMN-23 $n: the image is no longer attached before it is hashed" not_attached "$img"
	eq "I-DMN-23 $n: image hash unchanged (no write reached the image)" "$(sha "$img")" "$h0"
	rm -f "$img"
done
echo "-- daemon log"
logcat | sed -n '1,80p'
stop_daemon

echo "== I-DMN-23 with the marker step disabled (--no-marker): the outcomes are recorded"
sudo -n rm -rf "$JDIR"/* 2>/dev/null
start_daemon --no-marker
for n in dirty-flag unclean-log log-v2 hiber-lower; do
	[ -f "$d/fixtures/$n.img" ] || continue
	reset_journal
	img=$(fresh_image "$n")
	h0=$(sha "$img")
	bsd=$(attach_image "$img") || { failf "I-DMN-23 (no marker) $n: hdiutil attach failed"; continue; }
	[ -n "$bsd" ] || { failf "I-DMN-23 (no marker) $n: no BSD name"; continue; }
	wait_settled 120 "$bsd" || true
	st=$(state_of "$bsd"); mo=$(mount_of "$bsd"); re=$(reason_of "$bsd")
	echo "-- I-DMN-23 (no marker) $n ($bsd): $(row "$bsd")"
	case $n in
	dirty-flag)
		note "I-DMN-23 (no marker) dirty-flag: state $st mode $mo reason '$re' (expected: written, rw: the engine does not check the flag)"
		;;
	*)
		eq "I-DMN-23 (no marker) $n: the engine's read-only fallback is reported as ro" "$st $mo" "Mounted ro"
		# the only place in all suites where this reason occurs
		eq "I-DMN-23 (no marker) $n: the reason" "$re" engine_ro
		;;
	esac
	if [ "$st" = Mounted ]; then
		"$CLI" unmount "$bsd" >/dev/null 2>&1
		wait_for 90 has_state "$bsd" Appeared || true
	fi
	detach_image "$bsd"
	check "I-DMN-23 (no marker) $n: the image is no longer attached before it is hashed" not_attached "$img"
	h1=$(sha "$img")
	if [ "$n" = dirty-flag ]; then
		note "I-DMN-23 (no marker) dirty-flag: image hash changed: $([ "$h0" != "$h1" ] && echo yes || echo no)"
	else
		eq "I-DMN-23 (no marker) $n: image hash unchanged" "$h1" "$h0"
	fi
	rm -f "$img"
done
echo "-- daemon log"
logcat | sed -n '1,80p'
use_probe real

# I-DMN-28 (T-M7-21, T-M7-50): the attach pre-flight refuses before any session, so nothing is
# written: no journal entry, no volmark, no worker, the image keeps its SHA-256.
#   a  the macFUSE extension turned off for the console user, as System Settings does: reason
#      macfuse. The guest suites need the extension on, so one that is off before the case is a
#      failure and part a is not run.
#   c  the extension on, whatever the election mark of pluginkit is: mounted (T-M7-163).
#   d  the extension not registered: reason macfuse, as part a.
#   b  /usr/local/lib given to the guest user (a Homebrew moved from an Intel Mac): only root may
#      be able to replace macFUSE's libfuse, which every worker loads; reason spawn, the log names
#      /usr/local/lib.
# Then, with everything restored, a fresh attach is mounted rw and unmounts clean. What a part
# changes (the switch, the election mark, the owner and mode of /usr/local/lib) is restored on every way out
# (the trap) and checked afterwards, so a later suite finds the guest as before. A new daemon is
# started after the extension change, so it keeps no earlier answer of the helper; a worker that
# did start anyway would end within the 30 s mount wait, which the settle wait of 120 s covers.
EXT=io.macfuse.app.fsmodule.macfuse-local
LIBDIR=/usr/local/lib
EXT_SET="$HOME/Library/Group Containers/group.com.apple.fskit.settings/enabledModules.plist"
# ext_mark: the election mark of the module for this user ('+', '-' or ' '); it is not the switch
ext_mark() { pluginkit -m -v -i "$EXT" 2>/dev/null | awk -v id="$EXT" 'index($0, id) == 6 { print substr($0, 1, 1); exit }'; }
# ext_state: on, off or unknown, asked as the daemon does; nothing can be mounted (no such source)
ext_state() {
	case $(/sbin/mount -F -t macfuse-local /var/empty/none /var/empty 2>&1) in
	*"Module $EXT is disabled!"*) echo off ;;
	*"mount: Probing resource: "*) echo on ;;
	*) echo unknown ;;
	esac
}
# ext_wait STATE: up to 20 s until the state is STATE
ext_wait() {
	_n=0
	while [ "$(ext_state)" != "$1" ] && [ "$_n" -lt 20 ]; do sleep 1; _n=$((_n + 1)); done
	[ "$(ext_state)" = "$1" ]
}
# fskit_reread: FSKit reads its settings when its agents start
fskit_reread() { killall fskit_agent 2>/dev/null; sudo -n killall fskitd 2>/dev/null; sleep 1; }
# ext_off: the switch off, with the settings as they were kept in $work/fskit_enabled.plist
ext_off() {
	cp "$EXT_SET" "$work/fskit_enabled.plist" || return 1
	ext_changed=1
	plutil -convert xml1 -o - "$work/fskit_enabled.plist" | grep -vF "<string>$EXT</string>" >"$work/fskit_off.plist"
	plutil -lint -s "$work/fskit_off.plist" && cat "$work/fskit_off.plist" >"$EXT_SET" && fskit_reread && ext_wait off
}
# ext_restore: the switch and the election mark as before; nothing when nothing was changed
ext_restore() {
	case ${mark_was:-none} in
	+) pluginkit -e use -i "$EXT" >/dev/null 2>&1 ;;
	-) pluginkit -e ignore -i "$EXT" >/dev/null 2>&1 ;;
	' ') pluginkit -e default -i "$EXT" >/dev/null 2>&1 ;;
	esac
	mark_was=none
	if [ -n "${ext_appex:-}" ]; then
		pluginkit -a "$ext_appex" || return 1
		ext_appex=
	fi
	[ "${ext_changed:-0}" = 1 ] || return 0
	cat "$work/fskit_enabled.plist" >"$EXT_SET" || return 1
	fskit_reread
	ext_wait on && ext_changed=0
}
# lib_restore: owner, group and mode of $LIBDIR as recorded in lib_was ("UID GID MODE"); the
# record file of the guest ($LIB_RECORD, which prepare() of dmn_lib.sh also reads after a run
# that died here) is removed only after the restore is verified
lib_restore() {
	[ -n "${lib_was:-}" ] || return 0
	# shellcheck disable=SC2086
	set -- $lib_was
	{ sudo -n chown "$1:$2" "$LIBDIR" && sudo -n chmod "$3" "$LIBDIR" &&
		[ "$(stat -f '%u %g %Lp' "$LIBDIR")" = "$lib_was" ]; } || return 1
	sudo -n rm -f "$LIB_RECORD"
	lib_was=
	return 0
}
i28_restore() { ext_restore; lib_restore; }
# i28_refused PART REASON LOGTEXT: one attach of a fresh clean-64m-4k that the pre-flight refuses
i28_refused() {
	img=$(fresh_image clean-64m-4k)
	h0=$(sha "$img")
	bsd=$(attach_image "$img") || { failf "I-DMN-28 $1: hdiutil attach failed"; bsd=; }
	if [ -n "$bsd" ]; then
		wait_settled 120 "$bsd" || true
		echo "-- I-DMN-28 $1 clean-64m-4k ($bsd): $(row "$bsd")"
		st=$(state_of "$bsd"); mo=$(mount_of "$bsd"); re=$(reason_of "$bsd")
		eq "I-DMN-28 $1: the attach ends in state Failed" "$st" Failed
		eq "I-DMN-28 $1: the reason is $2" "$re" "$2"
		check "I-DMN-28 $1: no macfuse mount (mode '$mo')" sh -c "[ '$mo' != rw ] && [ '$mo' != ro ] && [ \"\$(mount | grep -cF macfuse)\" = 0 ]"
		check "I-DMN-28 $1: no journal entry" [ "$(journal_count)" = 0 ]
		check "I-DMN-28 $1: no worker is running" [ "$(workers)" = 0 ]
		dl=$(logcat | grep -F "$bsd:")
		check "I-DMN-28 $1: the daemon log names the pre-flight refusal ('$3')" contains "$dl" "$3"
		check "I-DMN-28 $1: the daemon log shows no worker and no session for the disk" sh -c "! printf '%s\n' \"\$1\" | grep -q -e 'worker' -e 'session was refused'" sh "$dl"
		note "I-DMN-28 $1: Apple's own ntfs.fs mount of the disk after the refusal: $(apple_mounted "$bsd")"
		detach_image "$bsd"
		check "I-DMN-28 $1: the image is no longer attached before it is hashed" not_attached "$img"
		eq "I-DMN-28 $1: image hash unchanged (no dirty flag written)" "$(sha "$img")" "$h0"
	fi
	rm -f "$img"
}
if [ -f "$d/fixtures/clean-64m-4k.img" ]; then
	reset_journal
	ext_changed=0
	ext_appex=
	lib_was=
	trap 'i28_restore' EXIT
	trap 'i28_restore; exit 2' INT TERM HUP PIPE

	echo "== I-DMN-28 a: the macFUSE extension is not approved: no session, nothing written"
	mark_was=none
	x=$(ext_state)
	if [ "$x" != on ]; then
		failf "I-DMN-28 a: the extension must be on for $(id -un) before the case (it is '$x'); parts a and c not run"
		start_daemon
	else
		check "I-DMN-28 a: the extension is off for $(id -un) (mark of pluginkit '$(ext_mark)')" ext_off
		start_daemon
		"$CLI" doctor >"$work/i28_doctor.out" 2>&1
		check "I-DMN-28 a: doctor says the extension is not approved (the daemon's helper sees it)" grep -q '^problem: The macFUSE file system extension is not approved' "$work/i28_doctor.out"
		i28_refused a macfuse "the macFUSE extension is not approved: no session"
		check "I-DMN-28 a: the extension is on again within 20 s" ext_restore

		echo "== I-DMN-28 c: the extension on, whatever the mark of pluginkit says (T-M7-163)"
		mark_was=$(ext_mark)
		for e in default ignore; do
			pluginkit -e "$e" -i "$EXT"
			sleep 2
			m=$(ext_mark)
			check "I-DMN-28 c: $e: the mark is not '+' ('$m')" [ "$m" != + ]
			start_daemon # it keeps no earlier answer
			"$CLI" doctor >"$work/i28c_doctor.out" 2>&1
			check "I-DMN-28 c: $e: doctor says the extension is enabled" grep -q '^ok: The macFUSE file system extension is enabled' "$work/i28c_doctor.out"
		done
		img=$(fresh_image clean-64m-4k)
		bsd=$(attach_image "$img") || { failf "I-DMN-28 c: hdiutil attach failed"; bsd=; }
		if [ -n "$bsd" ]; then
			wait_settled 120 "$bsd" || true
			eq "I-DMN-28 c: the volume is mounted rw with the mark '$(ext_mark)'" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
			detach_image "$bsd"
			check "I-DMN-28 c: the journal entry is gone after the clean unmount" [ "$(journal_count)" = 0 ]
		fi
		rm -f "$img"
		m=$mark_was
		ext_restore
		eq "I-DMN-28 c: the mark is as before" "$(ext_mark)" "$m"

		echo "== I-DMN-28 d: macOS does not know the extension (not registered, T-M7-163)"
		appex=$(pluginkit -m -v -i "$EXT" | sed -n 's/^[^/]*\(\/.*\.appex\).*$/\1/p' | head -1)
		if [ -d "$appex" ]; then
			# macOS turns the switch off with it: the settings are kept for ext_restore
			cp "$EXT_SET" "$work/fskit_enabled.plist" && ext_changed=1 && ext_appex=$appex && pluginkit -r "$appex"
			check "I-DMN-28 d: mount no longer finds the extension" ext_wait unknown
			start_daemon
			"$CLI" doctor >"$work/i28d_doctor.out" 2>&1
			check "I-DMN-28 d: doctor says macOS does not know the extension" grep -q '^problem: macOS does not know the macFUSE file system extension' "$work/i28d_doctor.out"
			i28_refused d macfuse "macOS does not know the macFUSE extension: no session"
			check "I-DMN-28 d: the extension is registered and on again" ext_restore
		else
			failf "I-DMN-28 d: the path of the extension was not found ('$appex'); part d not run"
		fi
	fi

	echo "== I-DMN-28 b: $LIBDIR owned by $(id -un): no session, nothing written (T-M7-50)"
	lib_now=$(stat -f '%u %g %Lp' "$LIBDIR" 2>/dev/null)
	x=$(ext_state)
	if [ "$x" != on ]; then
		note "I-DMN-28 b: the extension is '$x': an attach would be refused for macfuse first"
		failf "I-DMN-28 b: the extension must be on for $(id -un) (it is '$x'); part b not run"
	elif [ -z "$lib_now" ]; then
		failf "I-DMN-28 b: $LIBDIR cannot be read; part b not run"
	elif ! printf '%s\n' "$lib_now" | sudo -n tee "$LIB_RECORD" >/dev/null; then
		failf "I-DMN-28 b: the record $LIB_RECORD could not be written; part b not run"
	else
		note "I-DMN-28 b: $LIBDIR before the case: uid gid mode $lib_now (recorded in $LIB_RECORD)"
		lib_was=$lib_now
		if ! sudo -n chown "$(id -u)" "$LIBDIR"; then
			lib_was=
			sudo -n rm -f "$LIB_RECORD"
			failf "I-DMN-28 b: sudo chown of $LIBDIR failed"
		else
			eq "I-DMN-28 b: $LIBDIR is owned by the guest user now" "$(stat -f %u "$LIBDIR")" "$(id -u)"
			"$CLI" doctor >"$work/i28b_doctor.out" 2>&1
			check "I-DMN-28 b: doctor names the libfuse problem" grep -q '^problem: The macFUSE library /usr/local/lib/libfuse.2.dylib' "$work/i28b_doctor.out"
			i28_refused b spawn "$LIBDIR is a directory that a user other than root can change"
			check "I-DMN-28 b: $LIBDIR restored and verified" lib_restore
		fi
		eq "I-DMN-28 b: $LIBDIR has its owner, group and mode again" "$(stat -f '%u %g %Lp' "$LIBDIR")" "$lib_now"
		# shellcheck disable=SC2016 # $1 is expanded by the inner shell
		check "I-DMN-28 b: the record $LIB_RECORD is gone" sh -c '! sudo -n test -e "$1"' sh "$LIB_RECORD"
	fi
	trap - EXIT INT TERM HUP PIPE

	echo "== I-DMN-28: everything restored: the next attach is rw"
	"$CLI" doctor >"$work/i28_doctor_after.out" 2>&1
	# shellcheck disable=SC2016 # $1 is expanded by the inner shell
	check "I-DMN-28: doctor: the extension is enabled again" sh -c 'grep -q "^ok: The macFUSE file system extension is enabled" "$1" && ! grep -q "^problem: The macFUSE file system extension" "$1"' sh "$work/i28_doctor_after.out"
	# shellcheck disable=SC2016 # $1 is expanded by the inner shell
	check "I-DMN-28: doctor: only root can replace libfuse again" sh -c 'grep -q "^ok: Only root can replace the macFUSE library" "$1" && ! grep -q -e "^problem: The macFUSE library" -e "^problem: The path of the macFUSE library" "$1"' sh "$work/i28_doctor_after.out"
	grep '^problem:' "$work/i28_doctor_after.out" | sed "s/^/NOTE: I-DMN-28: other doctor finding: /"
	img=$(fresh_image clean-64m-4k)
	bsd=$(attach_image "$img") || { failf "I-DMN-28: hdiutil attach (restored) failed"; bsd=; }
	if [ -n "$bsd" ]; then
		wait_settled 120 "$bsd" || true
		echo "-- I-DMN-28 restored ($bsd): $(row "$bsd")"
		mount_diag "$bsd"
		eq "I-DMN-28: the next attach is mounted rw" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
		check "I-DMN-28: the rw session holds a journal entry" [ "$(journal_count)" = 1 ]
		detach_image "$bsd"
		check "I-DMN-28: the journal entry is gone after the clean unmount" [ "$(journal_count)" = 0 ]
	fi
	rm -f "$img"
	echo "-- daemon log"
	logcat | sed -n '1,80p'
	stop_daemon
fi

# I-DMN-29 (T-M7-23): a disk attached while nobody is logged in waits, and is attached when a user
# logs in. The seam --console-uid-file names the console uid, which the daemon reads at every look
# and watches (it wins over the --console-uid that start_daemon passes when nobody is logged in at
# the guest's console): empty means nobody. The attach ends Failed with reason no_console_user and
# no worker; nothing retries while the file stays empty (longer than two polls of 5 s). Then the
# uid is written twice in a row (two changes, one attach): the volume is mounted rw within 60 s
# with no `mount` request, by exactly one worker.
# Part b (T-M7-23 review): the attach at login repeats what was asked. With nobody at the console
# again, a fresh copy waits, then `ntfsmac mount --ro` (the guest user is an administrator) also
# ends no_console_user; at "login" the volume is mounted ro, not rw, by a worker started with `ro`,
# and the image keeps its SHA-256.
# Part c: the dummy third-party bundle of I-DMN-17 is made after the attach waits, so passive mode
# holds only at "login": the volume goes to Failed passive_mode (which promises nothing), with no
# worker and the image unchanged. The bundle is removed on every way out (the trap), and the seam
# file emptied, so no later case or run finds the guest in passive mode.
PASSIVE_BUNDLE=/Library/Filesystems/ufsd_NTFS.fs
has_reason() { [ "$(reason_of "$1")" = "$2" ]; }
i29_bundle=0
# i29_restore: remove the bundle of part c (only if part c made it) and empty the seam file
i29_restore() {
	if [ "$i29_bundle" = 1 ]; then
		sudo -n rmdir "$PASSIVE_BUNDLE" || return 1
		i29_bundle=0
	fi
	[ -z "${cuf:-}" ] || [ ! -e "$cuf" ] || : >"$cuf"
	[ ! -e "$PASSIVE_BUNDLE" ]
}
if [ -f "$d/fixtures/clean-64m-4k.img" ]; then
	echo "== I-DMN-29: a disk attached while nobody is at the console is attached at login"
	reset_journal
	cuf=$work/console-uid
	: >"$cuf"
	chmod 644 "$cuf"
	start_daemon --console-uid-file "$cuf"
	img=$(fresh_image clean-64m-4k)
	bsd=$(attach_image "$img") || { failf "I-DMN-29: hdiutil attach failed"; bsd=; }
	if [ -n "$bsd" ]; then
		wait_settled 120 "$bsd" || true
		echo "-- I-DMN-29 nobody at the console ($bsd): $(row "$bsd")"
		re=$(sget "$bsd" reason) # the token and its text
		eq "I-DMN-29: with nobody at the console the attach ends Failed" "$(state_of "$bsd")" Failed
		eq "I-DMN-29: the reason is no_console_user" "${re%%:*}" no_console_user
		check "I-DMN-29: status says the volume is attached when a user logs in" contains "$re" "attached when a user logs in"
		check "I-DMN-29: no worker is running" [ "$(workers)" = 0 ]
		check "I-DMN-29: no journal entry" [ "$(journal_count)" = 0 ]
		check "I-DMN-29: the daemon log says nobody is at the console" contains "$(logcat)" "no user at the console"
		# shellcheck disable=SC2016 # $1 and $2 are expanded by the inner shell
		check "I-DMN-29: list keeps the token in its column and adds the note under the table" sh -c '[ "$(printf "%s\n" "$1" | awk -v b="$2" "\$1 == b { print \$6 }")" = no_console_user ] && printf "%s\n" "$1" | grep -q "^no_console_user: No user is logged in"' sh "$(list)" "$bsd"
		note "I-DMN-29: Apple's own mount of the disk while it waits: '$(apple_mounted "$bsd")'"
		sleep 12
		eq "I-DMN-29: still waiting 12 s later (no attach without a user)" "$(state_of "$bsd") $(workers)" "Failed 0"
		printf '%s\n' "$(id -u)" >"$cuf"
		printf '%s\n' "$(id -u)" >"$cuf"
		t0=$(date +%s)
		wait_for 60 has_state "$bsd" Mounted || true
		echo "-- I-DMN-29 after the login ($bsd, $(($(date +%s) - t0)) s): $(row "$bsd")"
		mount_diag "$bsd"
		eq "I-DMN-29: mounted rw within 60 s of the login, with no mount request" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
		eq "I-DMN-29: exactly one worker" "$(workers)" 1
		eq "I-DMN-29: the daemon log shows one automatic attach at login" "$(logcat | grep -c "$bsd: a user is at the console now: attaching (automatic)")" 1
		check "I-DMN-29: the rw session holds a journal entry" [ "$(journal_count)" = 1 ]
		detach_image "$bsd"
		check "I-DMN-29: the journal entry is gone after the clean unmount" [ "$(journal_count)" = 0 ]
	fi
	rm -f "$img"

	echo "== I-DMN-29 b: a mount --ro made while nobody is at the console is mounted ro at login"
	: >"$cuf"
	img=$(fresh_image clean-64m-4k)
	h0=$(sha "$img")
	bsd=$(attach_image "$img") || { failf "I-DMN-29 b: hdiutil attach failed"; bsd=; }
	if [ -n "$bsd" ]; then
		wait_settled 120 "$bsd" || true
		eq "I-DMN-29 b: the automatic attach waits" "$(state_of "$bsd") $(reason_of "$bsd" | cut -d: -f1)" "Failed no_console_user"
		"$CLI" mount --ro "$bsd" >"$work/i29b_mount.out" 2>&1
		echo "-- I-DMN-29 b: ntfsmac mount --ro $bsd (exit $?): $(tr '\n' ' ' <"$work/i29b_mount.out")"
		wait_settled 60 "$bsd" || true
		eq "I-DMN-29 b: the ro request with nobody at the console ends with the same reason" "$(state_of "$bsd") $(reason_of "$bsd" | cut -d: -f1)" "Failed no_console_user"
		check "I-DMN-29 b: no worker is running" [ "$(workers)" = 0 ]
		printf '%s\n' "$(id -u)" >"$cuf"
		t0=$(date +%s)
		wait_for 60 has_state "$bsd" Mounted || true
		echo "-- I-DMN-29 b after the login ($bsd, $(($(date +%s) - t0)) s): $(row "$bsd")"
		mount_diag "$bsd"
		eq "I-DMN-29 b: mounted ro (not rw) within 60 s of the login" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted ro"
		note "I-DMN-29 b: reason of the ro mount: '$(reason_of "$bsd")', journal entries: $(journal_count)"
		# shellcheck disable=SC2009 # the full arguments of the worker are wanted, as in dmn_labels_guest.sh
		wline=$(ps -axww -o args= | grep -F "$INSTALL/ntfsmac-worker" | grep -v grep | head -1)
		echo "-- I-DMN-29 b: worker: $wline"
		# shellcheck disable=SC2016 # $1 and $2 are expanded by the inner shell
		check "I-DMN-29 b: the worker is started with the option ro" sh -c 'printf "%s\n" "$1" | grep -Eq -- "-o (ro|ro,[^ ]*|[^ ]*,ro|[^ ]*,ro,[^ ]*)( |\$)"' sh "$wline"
		# a macFUSE mount is listed by its mount point, not by /dev/<bsd> (as km= of the ro classes above)
		i29_km=$(mount | grep -F " on $(mpoint_of "$bsd") (" || true)
		echo "-- I-DMN-29 b: kernel mount: $i29_km"
		check "I-DMN-29 b: the kernel mount is read-only" sh -c "echo '$i29_km' | grep -F macfuse | grep -q read-only"
		eq "I-DMN-29 b: the daemon log shows the earlier request repeated read-only" "$(logcat | grep -c "$bsd: a user is at the console now: attaching (the earlier mount request, read-only)")" 1
		eq "I-DMN-29 b: exactly one worker" "$(workers)" 1
		detach_image "$bsd"
		check "I-DMN-29 b: the image is no longer attached before it is hashed" not_attached "$img"
		eq "I-DMN-29 b: image hash unchanged (nothing written)" "$(sha "$img")" "$h0"
	fi
	rm -f "$img"

	echo "== I-DMN-29 c: passive mode at login: no attach, and no promise of one"
	: >"$cuf"
	trap 'i29_restore' EXIT
	trap 'i29_restore; exit 2' INT TERM HUP PIPE
	img=$(fresh_image clean-64m-4k)
	h0=$(sha "$img")
	bsd=$(attach_image "$img") || { failf "I-DMN-29 c: hdiutil attach failed"; bsd=; }
	if [ -n "$bsd" ]; then
		wait_settled 120 "$bsd" || true
		eq "I-DMN-29 c: the automatic attach waits" "$(state_of "$bsd") $(reason_of "$bsd" | cut -d: -f1)" "Failed no_console_user"
		if sudo -n mkdir "$PASSIVE_BUNDLE"; then
			i29_bundle=1
			n0=$(logcat | wc -l | tr -d ' ') # parts a and b may have used the same BSD name
			printf '%s\n' "$(id -u)" >"$cuf"
			wait_for 60 has_reason "$bsd" passive_mode || true
			echo "-- I-DMN-29 c after the login ($bsd): $(row "$bsd")"
			eq "I-DMN-29 c: Failed passive_mode within 60 s of the login" "$(state_of "$bsd") $(reason_of "$bsd")" "Failed passive_mode"
			check "I-DMN-29 c: list adds no note for passive_mode" lacks "$(list)" "passive_mode:"
			check "I-DMN-29 c: no worker is running" [ "$(workers)" = 0 ]
			check "I-DMN-29 c: no journal entry" [ "$(journal_count)" = 0 ]
			lc=$(logcat | tail -n +"$((n0 + 1))")
			eq "I-DMN-29 c: the daemon log has one line for the change" "$(printf '%s\n' "$lc" | grep -c "$bsd: -> Failed passive_mode (a user is at the console, but passive mode allows no attach now)")" 1
			check "I-DMN-29 c: no attach was started at login" lacks "$lc" "$bsd: a user is at the console now: attaching"
			check "I-DMN-29 c: no Probing was logged for the change" lacks "$lc" "$bsd: START -> Probing"
		else
			failf "I-DMN-29 c: sudo mkdir $PASSIVE_BUNDLE failed; part c not run"
		fi
		detach_image "$bsd"
		check "I-DMN-29 c: the image is no longer attached before it is hashed" not_attached "$img"
		eq "I-DMN-29 c: image hash unchanged (nothing written)" "$(sha "$img")" "$h0"
	fi
	check "I-DMN-29 c: the dummy bundle is removed and the seam emptied" i29_restore
	trap - EXIT INT TERM HUP PIPE
	rm -f "$img" "$cuf"
	echo "-- daemon log"
	logcat | sed -n '1,60p'
	stop_daemon
fi

# I-DMN-42 (T-M7-86): the mode that the mount really has decides, not what was asked. The worker is the
# stand-in of sandbox_fuse.c, which mounts on the volume's mount point and is writable whatever its
# options say. Its first session, on a clean image, is decided rw and is Mounted: the daemon takes the
# stand-in for a worker. It writes no `U 0`, so that session does not end clean and its entry stays; the
# next attach of the same image is therefore decided ro, and the writable mount is a failure.
if [ -f "$d/fixtures/clean-64m-4k.img" ]; then
	echo "== I-DMN-42: a read-only decision and a worker that mounts writable"
	reset_journal
	# libfuse's pkg-config file comes with macFUSE (build_tools set PKG_CONFIG_PATH to NTFS-3G's)
	PKG_CONFIG_PATH=$PKG_CONFIG_PATH:/usr/local/lib/pkgconfig
	# shellcheck disable=SC2046
	if cc -std=c17 -Wall -Wextra -Werror -O2 $(pkg-config --cflags fuse) -DFUSE2_WORKER -o "$work/bin/standin-rw" \
		tests/integration/daemon/sandbox_fuse.c $(pkg-config --libs fuse); then
		sudo -n install -m 755 -o root -g wheel "$work/bin/standin-rw" "$INSTALL/ntfsmac-worker"
		start_daemon
		img=$(fresh_image clean-64m-4k)
		bsd=$(rw_mount "$img")
		eq "I-DMN-42: precondition: the stand-in is accepted as the worker of a rw session" "$(state_of "$bsd") $(mount_of "$bsd")" "Mounted rw"
		detach_image "$bsd"
		eq "I-DMN-42: precondition: that session left its journal entry" "$(journal_count)" 1
		n0=$(logcat | wc -l | tr -d ' ')
		bsd=$(rw_mount "$img")
		# The notice comes after the clean-up, and its forced unmount can need its whole limit of 10 s: wait for it
		# (T-M7-179). notice42: the log of this attach has the notice of a volume that was not mounted
		notice42() { logcat | tail -n +"$((n0 + 1))" | grep -F 'notification: ' | grep -qF 'was not mounted'; }
		wait_for 60 notice42 || true
		lc=$(logcat | tail -n +"$((n0 + 1))")
		eq "I-DMN-42: the attach ends Failed, reason mode_mismatch" "$(state_of "$bsd") $(reason_of "$bsd")" "Failed mode_mismatch"
		check "I-DMN-42: the daemon log says why" contains "$lc" "$bsd: a read-only decision gave a writable mount: stopping it"
		check "I-DMN-42: the volume was never Mounted" lacks "$lc" "$bsd: MOUNTED -> Mounted"
		check "I-DMN-42: the notice says that the volume was not mounted, and why" \
			contains "$(printf '%s\n' "$lc" | grep -F 'notification: ')" "was not mounted: the mount did not have the mode that was decided"
		check "I-DMN-42: no macFUSE mount is left" wait_for 30 no_fuse_mounts
		check "I-DMN-42: no worker is left" wait_for 30 no_workers
		eq "I-DMN-42: the journal entry stays" "$(journal_count)" 1
		detach_image "$bsd"
		rm -f "$img"
		echo "-- daemon log"
		logcat | sed -n '1,80p'
		stop_daemon
		sudo -n install -m 755 -o root -g wheel "$HOME/ntfsmac/deps/bin/ntfs-3g" "$INSTALL/ntfsmac-worker"
	else
		failf "I-DMN-42: the stand-in did not build"
	fi
fi
finish
