#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-PKG-16 (T-M7-127): the checks of packaging/dev-install.sh at its start, and its stop of a running
# daemon. dev-install.sh itself is never run: each part is cut out of its text and runs under set -eu
# with paths below a temporary directory and with stand-ins for launchctl, sleep and priv, so nothing
# of the system is read or changed.
#   1. the macFUSE check, with made-up Info.plist files: 5.4.9 is refused with both versions named;
#      5.5, 5.5.0, 5.5.1-beta and 6.0 pass; an empty version, no Info.plist, no macfuse.fs and a link in
#      its place are refused (macOS only: plutil exists nowhere else)
#   2. another NTFS driver gives a warning with its name and no refusal; macFUSE alone gives none
#   3. both come before the first sudo and before anything is built
#   4. the stop: a bootout with an error status and a job that is gone after 2 s let the install go on;
#      a job that is still there after 70 s is refused with the command that starts it again; a refused
#      sudo is named as such, at once and without a bootout
#
# Usage: dev_install_test.sh ROOT [DEV-INSTALL]
#   DEV-INSTALL defaults to ROOT/packaging/dev-install.sh (the script of an earlier commit shows which
#   cases it fails).
# Exit: 0 all cases passed, 1 a case failed, 2 usage or setup error.
# The awk and sed programs hold a literal $.
# shellcheck disable=SC2016
set -u

root=${1:?usage: dev_install_test.sh ROOT [DEV-INSTALL]}
dev=${2:-$root/packaging/dev-install.sh}
[ -f "$dev" ] || { echo "dev_install_test: no $dev" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/dev_install.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
fail=0
pass() { echo "PASS: $*"; }
bad() { echo "FAIL: $*"; fail=1; }
# expect NAME WANTED-STATUS TEXT: the last run gave this status, and its output has TEXT
expect() {
	if [ "$rc" -eq "$2" ] && grep -qF -- "$3" "$tmp/out"; then pass "$1"; else
		bad "$1 (exit $rc, wanted $2 and '$3'):"
		sed 's/^/    /' "$tmp/out"
	fi
}
line() { grep -n -- "$1" "$dev" | head -n 1 | cut -d: -f1; }

# ---- the parts of the script ----
sed -n -e '/^min_[a-z]*=/p' -e '/^refuse() {/p' "$dev" >"$tmp/min.sh"
awk '/^if \[ -L "\$macfuse" \]/ { on = 1 } on { print } on && /is too old/ { last = 1 } last && /^fi$/ { exit }' "$dev" >"$tmp/version.sh"
sed -n '/^conflict() {$/,/^}$/p' "$dev" >"$tmp/conflict.sh"
awk '/^for e in "\$(fs|ext)_dir"\/\*; do$/ { on = 1; n++ } on { print } on && /^done$/ { on = 0; if (n == 2) exit }' "$dev" >"$tmp/warn.sh"
awk '/^\tlog "booting out the loaded job/ { on = 1 } on && /^fi$/ { exit } on { print }' "$dev" >"$tmp/stop.sh"

# run PART: run the cut text with the script's own names; the status in rc, the output in $tmp/out
# shellcheck disable=SC1090,SC1091,SC2329,SC2034 # the cut text calls the stand-ins and reads the names
run() {
	(
		set -eu
		die() { printf 'DIE: %s\n' "$1"; exit 1; }
		log() { printf 'LOG: %s\n' "$*"; }
		priv() { [ "$sudo_rc" -eq 0 ] || return "$sudo_rc"; "$@"; }
		sleep() { echo "$1" >>"$tmp/slept"; }
		launchctl() {
			case $1 in
			bootout) echo "bootout" >>"$tmp/booted"; return "$bootout_rc" ;;
			print) [ "$(grep -c . "$tmp/slept")" -lt "$gone_after" ] ;;
			*) die "launchctl $1 was not expected" ;;
			esac
		}
		fs_dir=$tmp/Filesystems
		macfuse=$fs_dir/macfuse.fs
		ext_dir=$tmp/Extensions
		job=org.ntfs-macos.ntfsmacd
		plist=/Library/LaunchDaemons/$job.plist
		. "$tmp/min.sh"
		. "$tmp/conflict.sh"
		. "$tmp/$1.sh"
		echo "went on"
	) >"$tmp/out" 2>&1
	rc=$?
}
bootout_rc=0
gone_after=0
sudo_rc=0
: >"$tmp/slept"

# ---- 1. the macFUSE check ----
info=$tmp/Filesystems/macfuse.fs/Contents/Info.plist
mkdir -p "${info%/*}"
if [ ! -s "$tmp/version.sh" ]; then
	bad "dev-install.sh does not check the version of macFUSE"
elif [ ! -x /usr/bin/plutil ]; then
	echo "SKIP: no /usr/bin/plutil on $(uname -s): the macFUSE check of dev-install.sh"
else
	version() { # VERSION: an Info.plist with this version, then the check
		printf '<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>CFBundleShortVersionString</key><string>%s</string></dict></plist>\n' "$1" >"$info"
		run version
	}
	version 5.4.9
	expect "macFUSE 5.4.9 is refused, with the version that is there and the one that is needed" 1 "DIE: macFUSE 5.4.9 is too old; ntfs-macos needs macFUSE 5.5.0 or newer"
	for v in 5.5 5.5.0 5.5.1-beta 6.0; do
		version "$v"
		expect "macFUSE $v passes" 0 "went on"
	done
	version ''
	expect "an empty version is refused" 1 "DIE: cannot read the version of macFUSE ($info)"
	rm -f "$info"
	run version
	expect "a macFUSE without Info.plist is refused" 1 "DIE: cannot read the version of macFUSE ($info)"
	mv "$tmp/Filesystems/macfuse.fs" "$tmp/aside"
	run version
	expect "no macFUSE is refused" 1 "DIE: macFUSE is not installed"
	ln -s "$tmp/aside" "$tmp/Filesystems/macfuse.fs"
	run version
	expect "a link in the place of macFUSE is refused" 1 "DIE: macFUSE is not installed"
	rm -f "$tmp/Filesystems/macfuse.fs"
	mv "$tmp/aside" "$tmp/Filesystems/macfuse.fs"
fi

# ---- 2. another NTFS driver ----
if [ ! -s "$tmp/warn.sh" ] || [ ! -s "$tmp/conflict.sh" ]; then
	bad "dev-install.sh does not look for another NTFS driver"
else
	run warn
	if [ "$rc" -eq 0 ] && [ "$(cat "$tmp/out")" = "went on" ]; then pass "macFUSE alone gives no warning"; else bad "macFUSE alone: exit $rc, $(cat "$tmp/out")"; fi
	mkdir -p "$tmp/Filesystems/ufsd_NTFS.fs" "$tmp/Filesystems/ntfs-3g.fs"
	run warn
	expect "another driver gives a warning with its name" 0 "LOG: WARNING: Paragon NTFS is installed ($tmp/Filesystems/ufsd_NTFS.fs)"
	expect "a second one is named too, and the install goes on" 0 "LOG: WARNING: another NTFS driver is installed ($tmp/Filesystems/ntfs-3g.fs)"
	grep -q '^went on$' "$tmp/out" || bad "the warning stopped the install"
	! grep -q 'kernel extension' "$tmp/out" || bad "a kernel extension is named that is not there"
	mkdir -p "$tmp/Extensions/Vendor_NTFS.kext" "$tmp/Extensions/other.kext"
	run warn
	expect "an NTFS kernel extension gives a warning, and the install goes on" 0 "LOG: WARNING: an NTFS kernel extension is installed ($tmp/Extensions/Vendor_NTFS.kext)"
	if grep -q 'other\.kext' "$tmp/out" || ! grep -q '^went on$' "$tmp/out"; then bad "the look for kernel extensions: $(cat "$tmp/out")"; fi
fi

# ---- 3. the place of both checks ----
l_v=$(line '^if \[ -L "$macfuse" \]')
l_w=$(line '^for e in "$fs_dir"/\*; do$')
l_sudo=$(line 'sudo -n true')
l_build=$(line '^# ---- 1. NTFS-3G')
if [ -n "$l_v" ] && [ -n "$l_w" ] && [ -n "$l_sudo" ] && [ -n "$l_build" ] && [ "$l_v" -lt "$l_sudo" ] && [ "$l_w" -lt "$l_sudo" ] && [ "$l_sudo" -lt "$l_build" ]; then
	pass "both checks come before the first sudo and before the build"
else
	bad "the checks of macFUSE (line ${l_v:-none}) and of other drivers (line ${l_w:-none}) are not before the first sudo (line ${l_sudo:-none}) and the build (line ${l_build:-none})"
fi

# ---- 4. the stop of a running daemon ----
[ -s "$tmp/stop.sh" ] || bad "dev-install.sh: the stop of the running daemon cannot be taken from the text"
slept() { grep -c . "$tmp/slept"; }
stop() { # BOOTOUT-STATUS SECONDS-UNTIL-GONE
	bootout_rc=$1
	gone_after=$2
	: >"$tmp/slept"
	run stop
}
stop 36 2
expect "a bootout with an error status, the job gone after 2 s: the install goes on" 0 "went on"
[ "$(slept)" -eq 2 ] || bad "the stop waited $(slept) times, not 2"
stop 0 0
expect "a job that is gone at once: the install goes on" 0 "went on"
[ "$(slept)" -eq 0 ] || bad "the stop waited $(slept) times for a job that was gone"
stop 0 1000
expect "a job that does not end is refused, with the command that starts it again" 1 "sudo launchctl bootstrap system /Library/LaunchDaemons/org.ntfs-macos.ntfsmacd.plist"
[ "$(slept)" -eq 70 ] || bad "the stop waited $(slept) times for a job that does not end, not 70"
rm -f "$tmp/booted"
sudo_rc=1
stop 0 1000
sudo_rc=0
expect "a refused sudo is named as such" 1 "DIE: sudo is needed to stop the daemon"
[ "$(slept)" -eq 0 ] || bad "the stop waited $(slept) times after a refused sudo"
[ ! -e "$tmp/booted" ] || bad "a bootout ran after a refused sudo"

[ "$fail" -ne 0 ] || echo "ALL PASSED"
exit "$fail"
