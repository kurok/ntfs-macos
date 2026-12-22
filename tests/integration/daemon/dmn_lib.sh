#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M4-11: shared guest code of the dmn_*_guest.sh suites. Sourced, never run. It builds the
# tools that need the guest's NTFS-3G, installs the daemon the way attach_vm_guest.sh does (the
# manifest paths, root-owned, the shipped launchd plist), and has the helpers to attach image
# FILES as virtual disks (hdiutil, inside the guest) and to read what the daemon says.
#
# The caller sets `d` (the directory with include/, integration/, src/, tests/, bin/ntfsmacd,
# bin/ntfsmac and fixtures/*.img) before sourcing. Nothing here touches a host disk: every image
# is a file in the guest and every mount is inside the guest, with norecover.
#
# Output vocabulary: PASS: / FAIL: / NOTE: lines; `fail` counts the failures.

# These suites mount, attach disks and install a daemon: a disposable guest only (H1)
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
# /sbin (mount) is not in the PATH of the guest exec shell
PATH=/sbin:/usr/sbin:/usr/bin:/bin:/usr/local/bin:$PATH
export PATH

fail=0
INSTALL=/usr/local/libexec/ntfs-macos
SBX="/Library/Application Support/ntfs-macos/sandbox"
CLI=$INSTALL/ntfsmac
LABEL=org.ntfs-macos.ntfsmacd
PLIST=/Library/LaunchDaemons/$LABEL.plist
LOG=/var/log/ntfsmacd.log
CLOG=/var/log/ntfsmacd-children.log
JDIR=/var/db/ntfs-macos/journal
# I-DMN-28 b (dmn_classes_guest.sh) records here the owner, group and mode of /usr/local/lib
# ("UID GID MODE") before it gives the directory to the guest user, and removes it after a
# verified restore; prepare() restores from it after a run that died in between
LIB_RECORD=/var/db/ntfsmac-test-usr-local-lib

pass() { echo "PASS: $*"; }
failf() { echo "FAIL: $*"; fail=$((fail + 1)); }
note() { echo "NOTE: $*"; }
contains() { case $1 in *"$2"*) return 0 ;; esac; return 1; }
# mount_diag BSD: when the volume is not Mounted, print what the daemon and the worker said
mount_diag() {
	[ "$(state_of "$1")" = Mounted ] && return 0
	echo "-- $1 is not Mounted (state '$(state_of "$1")', reason '$(reason_of "$1")'): daemon log, then the children"
	logcat | tail -40
	sudo -n tail -n 20 "$CLOG" 2>/dev/null
	echo "-- mount table (no apfs), /Volumes, the workers"
	mount | grep -v "apfs\|devfs\|^map "
	ls -la /Volumes
	ps -axo pid,ppid,etime,stat,args | grep -E "ntfsmac-worker|launchctl|exec-as" | grep -v grep | cut -c1-200
	return 0
}
# not_attached FILE: the image file is no longer a virtual disk
not_attached() { ! hdiutil info 2>/dev/null | grep -qF "$1"; }
# lacks TEXT PATTERN: TEXT does not contain PATTERN
lacks() { ! contains "$1" "$2"; }
# has_any TEXT PATTERN...: TEXT contains at least one PATTERN
has_any() {
	_t=$1
	shift
	for _p in "$@"; do contains "$_t" "$_p" && return 0; done
	return 1
}
# apple_mounted BSD: Apple's own (ntfs.fs, FSKit) mount of the disk, which the daemon does not hold back
# for a volume it refused: the mount table shows `ntfs`, not `macfuse`
apple_mounted() { mount | grep -F "/dev/$1 " | grep -F "(ntfs," || true; }
check() { desc=$1; shift; if "$@"; then pass "$desc"; else failf "$desc"; fi; }
# eq DESCRIPTION ACTUAL EXPECTED
eq() { if [ "$2" = "$3" ]; then pass "$1 ($2)"; else failf "$1: got '$2', expected '$3'"; fi; }

# wait_for SECONDS CMD...
wait_for() {
	t=$1
	shift
	i=0
	while [ "$i" -lt "$t" ]; do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1
		i=$((i + 1))
	done
	return 1
}
# tmo SECONDS CMD...: run with a time limit (a dead mount can block for good)
tmo() {
	t=$1
	shift
	perl -e 'alarm shift; exec @ARGV or exit 127' "$t" "$@"
}

sha() { shasum -a 256 "$1" | awk '{ print $1 }'; }

# ---- what the daemon says ----
list() { "$CLI" list 2>&1; }
# `ntfsmac status BSD`, asked again (up to 10 times, 1 s apart) while the daemon answers that the
# session journal is busy (reason journal_busy, T-M7-14: status waits at most 1 s for the journal).
status_of() {
	_n=0
	while :; do
		_o=$("$CLI" status "$1" 2>&1) || true
		case $_o in
		*"busy with the session journal"*) ;;
		*) printf '%s\n' "$_o"; return 0 ;;
		esac
		_n=$((_n + 1))
		[ "$_n" -lt 10 ] || { printf '%s\n' "$_o"; return 0; }
		sleep 1
	done
}
row() { list | awk -v b="$1" '$1 == b { print }'; } # BSD LABEL STATE MOUNT MOUNTPOINT REASON
# the fields come from `ntfsmac status` (a label or a mount point with a space breaks the columns of list)
state_of() { sget "$1" state; }
mount_of() { sget "$1" mount; }
mpoint_of() { sget "$1" mountpoint; }
# the token alone: `status` prints "reason: <token>: <text>" (T-M7-77)
reason_of() { sget "$1" reason | cut -d: -f1; }
has_state() { [ "$(state_of "$1")" = "$2" ]; }
transient() { case $1 in Probing | Deciding | Mounting | Unmounting) return 0 ;; esac; return 1; }
# the volume reached an end state of the attach: Mounted, or Failed (refused or failed)
settled_row() { s=$(state_of "$1"); [ "$s" = Mounted ] || [ "$s" = Failed ]; }
logcat() { sudo -n cat "$LOG" 2>/dev/null; }
# Each fixture has a volume serial of its own (tests/fixtures/gen/setserial.py), which is the journal key,
# but a case that leaves an entry (a refused marker, a kill) must still not decide the next case on the
# same image.
reset_journal() { sudo -n sh -c "rm -f $JDIR/* $JDIR/cleared/* 2>/dev/null"; }
# entries of format 2 (<serial>-<total_sectors>, T-M7-13) and of format 1 (<serial>)
journal_count() { sudo -n sh -c "ls $JDIR 2>/dev/null | grep -cE '^[0-9A-F]{16}(-[0-9A-F]{16})?\$'" || true; }
worker_pids() { ps -axo pid=,comm= | awk -v c="$INSTALL/ntfsmac-worker" '$2 == c { print $1 }'; }
workers() { worker_pids | wc -l | tr -d ' '; }
daemon_pid() { sudo -n launchctl print system/$LABEL 2>/dev/null | sed -n 's/^[[:space:]]*pid = //p'; }
kernel_mount_of() { mount | grep -F " on /Volumes/" | grep -F "$1" || true; }

# ---- images as virtual disks ----
# attach_image FILE: attach without the system's mount (-nomount): the daemon sees the Disk
# Arbitration event and does the rest. Prints the BSD name (disk7).
attach_image() {
	_o=$(hdiutil attach -nomount -imagekey diskimage-class=CRawDiskImage "$1" 2>&1) || { echo "hdiutil: $_o" >&2; return 1; }
	printf '%s\n' "$_o" | awk '/^\/dev\/disk/ && !done { sub("^/dev/", "", $1); print $1; done = 1 }'
}
# attach_image_auto FILE: attach with the system's automount allowed (the race with Apple's
# read-only driver that the dissenter of T-M4-02 closes). Prints the BSD name.
attach_image_auto() {
	_o=$(hdiutil attach -imagekey diskimage-class=CRawDiskImage "$1" 2>&1) || { echo "hdiutil: $_o" >&2; return 1; }
	printf '%s\n' "$_o" | awk '/^\/dev\/disk/ && !done { sub("^/dev/", "", $1); print $1; done = 1 }'
}
# durable_write FILE TEXT: write TEXT to FILE and fsync the file and its directory, which is what an
# application does to be sure that data has reached the device (`sync(1)` is not that)
durable_write() {
	perl -MIO::Handle -e '
		my ($f, $t) = @ARGV;
		open(my $h, ">", $f) or die "open $f: $!";
		print $h "$t\n";
		$h->flush; $h->sync or die "fsync: $!";
		close($h);
		(my $dir = $f) =~ s{/[^/]*$}{};
		open(my $dh, "<", $dir) or die "open dir: $!";
		$dh->sync or die "fsync dir: $!";
	' "$1" "$2"
}
# yank_image FILE: take the virtual disk away from under its users, as an unplug does: kill the
# process that serves the image (diskimages-helper, the only holder of the image file)
yank_image() {
	_p=$(sudo -n lsof -t "$1" 2>/dev/null | head -1)
	[ -n "$_p" ] || { echo "yank_image: no process holds $1" >&2; return 1; }
	sudo -n kill -9 "$_p"
}
# detach_image BSD: an image that is still mounted is unmounted through the daemon first (hdiutil
# cannot detach a disk whose device the worker holds, and an image left attached would be found
# again by the next daemon start)
detach_image() {
	_ds=$(state_of "$1" 2>/dev/null)
	if [ "$_ds" = Mounted ]; then
		"$CLI" unmount "$1" >/dev/null 2>&1
		_ds=$(state_of "$1" 2>/dev/null)
	fi
	# the daemon closes the device before it applies Appeared: wait for the state, then for the last holder
	if [ "$_ds" = Mounted ] || transient "$_ds"; then
		wait_for 90 has_state "$1" Appeared || true
	fi
	_dl=$(($(date +%s) + 60)) # wall-clock bound: a slow lsof must not stretch it
	while [ -n "$(dev_holders "$1")" ] && [ "$(date +%s)" -lt "$_dl" ]; do sleep 1; done
	_detach_raw "$1"
}
# _detach_raw BSD: detach, then force-detach. On failure the answers of hdiutil, what `hdiutil info` lists for the
# disk and who holds it (lsof) are printed as NOTE lines, and the status is 1 (callers that only clean up ignore it).
_detach_raw() {
	_o1=$(tmo 60 hdiutil detach "/dev/$1" 2>&1) && return 0
	_o2=$(tmo 60 hdiutil detach "/dev/$1" -force 2>&1) && return 0
	hdiutil info 2>/dev/null | grep -qE "^/dev/$1[[:space:]]" || return 0 # gone after all
	{
		echo "detach of /dev/$1 failed: $_o1"
		echo "force-detach of /dev/$1 failed: $_o2"
		echo "hdiutil info:"; hdiutil info 2>&1 | grep -E "image-path|^/dev/$1([[:space:]]|s)"
		echo "lsof /dev/$1*:"; sudo -n lsof -nP 2>/dev/null | grep -E "/dev/r?$1(s[0-9]+)?\$" || echo "(no holder found)"
	} | sed 's/^/NOTE: /'
	return 1
}
# dev_holders BSD: the lsof lines of every process that holds /dev/BSD, /dev/rBSD or one of their slices
dev_holders() { tmo 60 sudo -n lsof -nP 2>/dev/null | grep -E "/dev/r?$1(s[0-9]+)?\$"; }
no_device_holder() { [ -z "$(dev_holders "$1")" ]; }
# check_no_device_holder ID BSD SECONDS: no process at all holds the device within SECONDS (not the daemon, not a
# child of it; a zombie has released its descriptors and is not listed). On failure the holders and their ps lines are printed as NOTE lines.
check_no_device_holder() {
	if wait_for "$3" no_device_holder "$2"; then
		pass "$1: no process holds /dev/$2 within $3 s"
		return 0
	fi
	failf "$1: a process still holds /dev/$2 after $3 s"
	_h=$(dev_holders "$2")
	{
		echo "$_h"
		_pl=$(echo "$_h" | awk '{ print $2 }' | sort -u | paste -sd, -)
		[ -z "$_pl" ] || ps -axo pid,ppid,stat,etime,wchan,args -p "$_pl" 2>&1
	} | sed 's/^/NOTE: /'
	return 1
}
# our_images: the virtual disks of this run's work directory that are still attached (one /dev/diskN per line)
our_images() {
	hdiutil info 2>/dev/null | awk -v w="$work/" '/^image-path/ { p = $3 } /^\/dev\/disk[0-9]+[[:space:]]/ { if (index(p, w) == 1) print $1 }'
}
# free_mb: free space in MiB of the volume that holds the work directories (/private/tmp)
free_mb() { df -k /private/tmp | awk 'NR == 2 { print int($4 / 1024) }'; }
# every virtual disk of this run is detached at the end
detach_all() {
	hdiutil info 2>/dev/null | awk -v w="$work/" '/^image-path/ { p = $3 } /^\/dev\/disk[0-9]+[[:space:]]/ { if (index(p, w) == 1) print $1 }' |
		while read -r dev; do tmo 60 hdiutil detach "$dev" -force >/dev/null 2>&1 || true; done
}

# ---- tools ----
# build_tools: the probe, a probe stand-in that reports `clean`, volmark, setvolflags and
# logfile_mark against the guest's NTFS-3G, into $work/bin.
build_tools() {
	export PKG_CONFIG_PATH=$HOME/ntfsmac/deps/lib/pkgconfig
	mkdir -p "$work/bin"
	ntfs="$(pkg-config --cflags libntfs-3g)"
	nlibs="$(pkg-config --libs --static libntfs-3g)"
	psrc="src/probe/main.c src/probe/cli.c src/probe/probe.c src/probe/devio.c src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c src/common/mftmirr.c src/common/state_rank.c"
	# shellcheck disable=SC2086
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -o "$work/bin/ntfsmac-probe" $psrc $nlibs -framework CoreFoundation ||
		{ echo "FAIL: probe did not build"; exit 2; }
	# The stand-in: cli.c calls dmn_stub_run instead of ntfsmac_probe_run; the stand-in runs the
	# real check and then reports `clean` whatever it found (I-DMN-23).
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -Dntfsmac_probe_run=dmn_stub_run -c \
		-o "$work/bin/cli_stub.o" src/probe/cli.c || { echo "FAIL: probe stand-in did not build"; exit 2; }
	# shellcheck disable=SC2086
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -o "$work/bin/ntfsmac-probe-stub" src/probe/main.c \
		"$work/bin/cli_stub.o" tests/integration/daemon/dmn_probe_stub.c src/probe/probe.c src/probe/devio.c \
		src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c \
		src/common/mftmirr.c src/common/state_rank.c $nlibs -framework CoreFoundation ||
		{ echo "FAIL: probe stand-in did not link"; exit 2; }
	# the slow probe: the real verdict, 12 s late
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -DDMN_STUB_SLOW=12 -Dntfsmac_probe_run=dmn_stub_run -c \
		-o "$work/bin/cli_slow.o" src/probe/cli.c || { echo "FAIL: slow probe did not build"; exit 2; }
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -DDMN_STUB_SLOW=12 -c -o "$work/bin/stub_slow.o" \
		tests/integration/daemon/dmn_probe_stub.c || { echo "FAIL: slow probe stub did not build"; exit 2; }
	# shellcheck disable=SC2086
	cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -o "$work/bin/ntfsmac-probe-slow" src/probe/main.c \
		"$work/bin/cli_slow.o" "$work/bin/stub_slow.o" src/probe/probe.c src/probe/devio.c \
		src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c \
		src/common/mftmirr.c src/common/state_rank.c $nlibs -framework CoreFoundation ||
		{ echo "FAIL: slow probe did not link"; exit 2; }
	# shellcheck disable=SC2086
	cc -std=c17 -O2 -I include -I src/volmark -I src/common $ntfs -o "$work/bin/ntfsmac-volmark" \
		src/volmark/main.c src/volmark/cli.c src/volmark/volmark.c src/volmark/syncmirror.c src/volmark/vdev.c src/volmark/args.c \
		src/common/mftmirr.c $nlibs -framework CoreFoundation || { echo "FAIL: volmark did not build"; exit 2; }
	# the client that does not refuse a caller that is not root (I-DMN-19, the spawned peer)
	cc -std=c17 -O2 -I include -I src/daemon -I src/cli -o "$work/bin/dmn-peer-client" tests/integration/daemon/dmn_peer_client.c \
		src/cli/authz.c src/cli/cli.c src/cli/client.c src/cli/cmd_journal.c src/cli/cmd_repair.c src/cli/json.c \
		src/cli/priv.c src/cli/reasons.c src/cli/render.c src/cli/req.c src/cli/xpc_client.c src/daemon/ctl_parse.c \
		src/daemon/reason_text.c -framework Security -framework CoreFoundation || { echo "FAIL: dmn-peer-client did not build"; exit 2; }
	for t in setvolflags logfile_mark; do
		# shellcheck disable=SC2086
		cc -std=c17 -O2 -D_DARWIN_C_SOURCE=1 $ntfs -o "$work/bin/$t" "tests/tools/$t.c" $nlibs -framework CoreFoundation ||
			{ echo "FAIL: $t did not build"; exit 2; }
	done
}

# install_daemon: the manifest paths, root-owned; the CLI signed ad hoc with the hardened runtime
# and its cdhash recorded as the requirement (ADR-019 check 3), as the installer does. A daemon
# built with AddressSanitizer (dmn_vm.sh --daemon-from build/asan) comes with the ASan runtime
# (bin/libclang_rt.asan_osx_dynamic.dylib), which goes next to it: the daemon finds it through its
# @executable_path rpath. ASAN_DAEMON is then 1.
ASAN_RT=libclang_rt.asan_osx_dynamic.dylib
# shellcheck disable=SC2034 # read by the suites (dmn_slow_guest.sh)
ASAN_DAEMON=
install_daemon() {
	sudo -n install -d -m 755 -o root -g wheel "$INSTALL" "$SBX"
	sudo -n install -m 755 -o root -g wheel bin/ntfsmacd "$INSTALL/ntfsmacd"
	sudo -n rm -f "$INSTALL/$ASAN_RT"
	if [ -f "bin/$ASAN_RT" ]; then
		sudo -n install -m 755 -o root -g wheel "bin/$ASAN_RT" "$INSTALL/$ASAN_RT"
		# shellcheck disable=SC2034
		ASAN_DAEMON=1
		note "the daemon is an AddressSanitizer build: its reports go to $LOG"
	fi
	cp bin/ntfsmac "$work/ntfsmac"
	codesign --force -s - -o runtime "$work/ntfsmac" >/dev/null 2>&1 || failf "codesign of the CLI"
	hash=$(codesign -d -vvv "$work/ntfsmac" 2>&1 | sed -n "s/^CDHash=//p")
	sudo -n install -m 755 -o root -g wheel "$work/ntfsmac" "$CLI"
	printf 'cdhash H"%s"\n' "$hash" >"$work/req"
	sudo -n install -m 644 -o root -g wheel "$work/req" "/Library/Application Support/ntfs-macos/cli-requirement"
	use_probe real
	sudo -n install -m 755 -o root -g wheel "$work/bin/ntfsmac-volmark" "$INSTALL/ntfsmac-volmark"
	sudo -n install -m 755 -o root -g wheel "$HOME/ntfsmac/deps/bin/ntfs-3g" "$INSTALL/ntfsmac-worker"
	sudo -n install -m 644 -o root -g wheel integration/sandbox/*.sb "$SBX/"
	uid=$(id -u)
	if [ "$(stat -f %Su /dev/console)" = root ]; then
		note "no user is logged in at the console: the job gets --console-uid $uid (test seam)"
		CONSOLE_ARGS="--console-uid $uid"
	else
		CONSOLE_ARGS=
	fi
}
# use_probe real|stub: which program answers as /usr/local/libexec/ntfs-macos/ntfsmac-probe
use_probe() {
	case $1 in
	real) sudo -n install -m 755 -o root -g wheel "$work/bin/ntfsmac-probe" "$INSTALL/ntfsmac-probe" ;;
	stub) sudo -n install -m 755 -o root -g wheel "$work/bin/ntfsmac-probe-stub" "$INSTALL/ntfsmac-probe" ;;
	slow) sudo -n install -m 755 -o root -g wheel "$work/bin/ntfsmac-probe-slow" "$INSTALL/ntfsmac-probe" ;;
	esac
}
# use_volmark real|FILE: which program answers as ntfsmac-volmark
use_volmark() {
	case $1 in
	real) sudo -n install -m 755 -o root -g wheel "$work/bin/ntfsmac-volmark" "$INSTALL/ntfsmac-volmark" ;;
	*) sudo -n install -m 755 -o root -g wheel "$1" "$INSTALL/ntfsmac-volmark" ;;
	esac
}

# start_daemon [DAEMON ARGS...]: the shipped plist plus the seams the guest needs (a child log,
# the console uid when nobody is logged in, and the arguments given).
start_daemon() {
	stop_daemon
	extra=
	for a in $CONSOLE_ARGS --child-log $CLOG "$@"; do extra="$extra<string>$a</string>"; done
	sed "s|<string>$INSTALL/ntfsmacd</string>|&$extra|" integration/launchd/$LABEL.plist >"$work/job.plist"
	sudo -n install -m 644 -o root -g wheel "$work/job.plist" "$PLIST"
	sudo -n rm -f "$LOG" "$CLOG"
	sudo -n launchctl bootstrap system "$PLIST" || failf "launchctl bootstrap"
	wait_for 30 test -S /var/run/ntfs-macos/ntfsmacd.sock || failf "the control socket did not appear"
}
stop_daemon() { sudo -n launchctl bootout system/$LABEL >/dev/null 2>&1 || true; }

# prepare: the work directory, the tools, the installation
prepare() {
	cd "$d" || exit 2
	# /usr/local/lib must be root-only, or every attach is refused (T-M7-50, I-DMN-28 b)
	if sudo -n test -f "$LIB_RECORD"; then
		# shellcheck disable=SC2046
		set -- $(sudo -n cat "$LIB_RECORD")
		note "a record of I-DMN-28 b is left: restoring /usr/local/lib to uid gid mode $*"
		sudo -n chown "$1:$2" /usr/local/lib && sudo -n chmod "$3" /usr/local/lib && sudo -n rm -f "$LIB_RECORD"
	fi
	_ul=$(stat -f '%u %Lp' /usr/local/lib 2>/dev/null) || _ul=
	if [ -n "$_ul" ] && { [ "${_ul% *}" != 0 ] || [ $((0${_ul#* } & 022)) -ne 0 ]; }; then
		echo "FAIL: /usr/local/lib is not root-only (uid ${_ul% *}, mode ${_ul#* }): every attach would be refused; fix the guest"
		exit 2
	fi
	work=$(cd -P "$(mktemp -d /tmp/dmnvm.XXXXXX)" && pwd)
	chmod 755 "$work"
	build_tools
	install_daemon
	stop_daemon
	reset_journal # the suites share one guest and one journal
	echo "guest: $(sw_vers -productVersion) $(uname -m), user $(id -un) uid $(id -u), console owner $(stat -f %Su /dev/console)"
}
finish() {
	stop_daemon
	reset_journal
	detach_all
	sudo -n /usr/bin/pkill -9 -f "$work/" >/dev/null 2>&1
	sudo -n rm -rf "$work"
	echo "result: $fail check(s) failed"
	[ "$fail" -eq 0 ]
}

# fresh_image NAME: a private copy of fixture NAME in $work (the originals stay as generated)
fresh_image() {
	cp "$d/fixtures/$1.img" "$work/$1.img" && echo "$work/$1.img"
}

# ---- the same facts through `ntfsmac status`, for labels with spaces (list is column text) ----
sget() { "$CLI" status "$1" 2>&1 | sed -n "s/^  $2: //p" | head -1; } # sget BSD state|mount|mountpoint|reason
settled_s() { s=$(sget "$1" state); [ "$s" = Mounted ] || [ "$s" = Failed ]; }
