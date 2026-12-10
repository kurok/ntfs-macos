#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-PKG-15 (T-M7-49): a failed postinstall leaves no launchd job that runs or loads. Never runs as
# root and never touches the system: a copy of postinstall in a temporary directory has every
# program that changes or reads the system (launchctl, security, codesign, plutil, stat, ls, chown,
# sleep) and every fixed path (the plist, the CLI, /usr/local/bin, the support directory, the
# socket, the daemon's log) rewritten to stand-ins below that directory. The stand-ins record their
# calls in a file; sleep returns at once. Each case runs the copy as `sh copy pkg / /`:
#   1. security authorizationdb write fails: exit 1, no launchctl bootout, the plist is gone, the
#      remedy line is printed
#   2. codesign reports no hardened runtime: the same
#   3. bootstrap succeeds and the socket never appears: exit 1, the calls (the read-only queries
#      launchctl print, stat and ls left out) end with launchctl bootout
#      system/org.ntfs-macos.ntfsmacd, the plist is gone
#   4. bootstrap fails: exit 1, the plist is gone
#   5. the target is not /: exit 1, nothing recorded, the plist is still there
#   6. every stand-in succeeds: exit 0, the plist is still there, no bootout after the bootstrap
#   7. the directory of the plist is group-writable (through the stat stand-in) and the case of 1
#      fails: the plist is kept and the output says that it could not be removed, naming it
#   8. bootstrap succeeds and the first sleep of the start wait fails, which ends the script under
#      set -e outside fail: the EXIT trap still boots the job out and removes the plist (exit
#      not 0, a "a command failed" FAILED line, the remedy line)
#
# Usage: postinstall_fail_test.sh ROOT [POSTINSTALL]
#   POSTINSTALL defaults to ROOT/packaging/scripts/postinstall (another copy, such as the script of
#   an earlier commit, shows which cases it fails).
# Exit: 0 all cases passed, 1 a case failed, 2 usage or setup error (or run as root on macOS),
#   77 skipped: run as root on another system (the Linux container of linux-build-test).
# The stand-ins and the sed scripts hold a literal $.
# shellcheck disable=SC2016
set -u

root=${1:?usage: postinstall_fail_test.sh ROOT [POSTINSTALL]}
src=${2:-$root/packaging/scripts/postinstall}
[ -f "$src" ] || { echo "postinstall_fail_test: no $src" >&2; exit 2; }
# Never as root: the copy must not be able to change the system. On macOS (the only system that
# runs postinstall) a root run is a mistake and fails. Elsewhere root is how the Linux container
# of linux-build-test runs ctest: the case cannot run there, so it is a skip (exit 77).
if [ "$(id -u)" -eq 0 ]; then
	if [ "$(uname -s)" != Darwin ]; then
		echo "SKIP: running as root on $(uname -s) (the copy of postinstall is never run as root)"
		exit 77
	fi
	echo "postinstall_fail_test: refusing to run as root (the copy of postinstall must not be able to change the system)" >&2
	exit 2
fi
tmp=$(mktemp -d "${TMPDIR:-/tmp}/postinstall_fail.XXXXXX") || exit 2
# a short directory for the socket (a socket path has at most 103 bytes)
stmp=$(mktemp -d /tmp/pif.XXXXXX) || { rm -rf "$tmp"; exit 2; }
trap 'rm -rf "$tmp" "$stmp"' EXIT
# the physical path: /var is a link on macOS, and the root-only check of postinstall follows none
tmp=$(CDPATH='' cd -P -- "$tmp" && pwd -P)
stmp=$(CDPATH='' cd -P -- "$stmp" && pwd -P)
fail=0
pass() { echo "PASS: $*"; }
bad() { echo "FAIL: $*"; fail=1; }

job=org.ntfs-macos.ntfsmacd
F=$tmp/fake
mkdir -p "$F"

# ---- the stand-ins: each records "NAME ARGS" in $T/calls; $T/flags/* select a failure ----
stand_in() { # NAME BODY
	{
		echo '#!/bin/sh'
		echo "T='$tmp/t'"
		echo "echo \"$1 \$*\" >>\"\$T/calls\""
		printf '%s\n' "$2"
	} >"$F/$1"
	chmod 755 "$F/$1"
}
stand_in launchctl '
case $1 in
print) [ -e "$T/loaded" ] || exit 113
	[ -e "$T/flags/norun" ] && echo "	state = waiting" || echo "	state = running"
	exit 0 ;;
bootstrap) [ ! -e "$T/flags/bootstrap" ] || exit 5
	: >"$T/loaded"; exit 0 ;;
bootout) rm -f "$T/loaded"; exit 0 ;;
esac
exit 1'
stand_in security '
case "$1 $2" in
"authorizationdb write") cat >/dev/null; [ ! -e "$T/flags/security" ] || exit 1; exit 0 ;;
"authorizationdb read") echo "<plist>the stored right</plist>"; exit 0 ;;
esac
exit 1'
stand_in plutil '
case $1 in
-lint) exit 0 ;;
-extract) cat >/dev/null
	case $2 in
	class) echo user ;; group) echo admin ;; shared) echo false ;; timeout) echo 0 ;;
	authenticate-user) echo true ;; *) exit 1 ;;
	esac
	exit 0 ;;
esac
exit 1'
stand_in codesign '
flags="0x10000(runtime)"
[ ! -e "$T/flags/noruntime" ] || flags="0x2(adhoc)"
echo "Executable=$3" >&2
echo "Identifier=ntfsmac" >&2
echo "CodeDirectory v=20500 size=1000 flags=$flags hashes=20+7 location=embedded" >&2
echo "CDHash=0123456789abcdef0123456789abcdef01234567" >&2
exit 0'
stand_in stat '
p=$3
if [ -e "$T/flags/groupwritable" ] && [ "$p" = "$T/Library/LaunchDaemons" ]; then echo "root 775"; else echo "root 755"; fi'
stand_in ls '
echo "drwxr-xr-x  2 root  wheel  64 Jan  1 00:00 $2"'
stand_in chown 'exit 0'
stand_in sleep '[ ! -e "$T/flags/sleep" ] || exit 1
exit 0'

# ---- the copy: programs and fixed paths below $tmp ----
T=$tmp/t
sed -e "s|/bin/launchctl |$F/launchctl |g" \
	-e "s|/usr/bin/security |$F/security |g" \
	-e "s|/usr/bin/codesign |$F/codesign |g" \
	-e "s|/usr/bin/plutil |$F/plutil |g" \
	-e "s|/usr/bin/stat |$F/stat |g" \
	-e "s|/bin/ls |$F/ls |g" \
	-e "s|/usr/sbin/chown |$F/chown |g" \
	-e "s|/bin/sleep |$F/sleep |g" \
	-e "s|^plist=/|plist=$T/|" \
	-e "s|^cli=/|cli=$T/|" \
	-e "s|^bin=/|bin=$T/|" \
	-e "s|^link=/|link=$T/|" \
	-e "s|^support='/|support='$T/|" \
	-e "s|^sock=/.*|sock=$stmp/s.sock|" \
	-e "s|/var/log/ntfsmacd.log|$T/ntfsmacd.log|g" \
	"$src" >"$tmp/postinstall"
# the copy must not reach a program or a fixed path of the system that the cases change or read
left=$(grep -n -E '(/bin/launchctl|/usr/bin/security|/usr/bin/codesign|/usr/bin/plutil|/usr/bin/stat|/bin/ls|/usr/sbin/chown|/bin/sleep) ' "$tmp/postinstall" |
	grep -v "$F/")
vars=$(grep -c -E "^(plist|cli|bin|link)=$T/|^support='$T/|^sock=$stmp/" "$tmp/postinstall")
if [ -n "$left" ] || [ "$vars" -ne 6 ]; then
	echo "postinstall_fail_test: the copy still names a system program or path (or a fixed path was not found):" >&2
	printf '%s\n' "$left" >&2
	exit 2
fi

# reset: a fresh stand-in tree, the payload's files in place, no job loaded, no flag, no socket
reset() {
	rm -rf "$T" "$stmp/s.sock"
	mkdir -p "$T/flags" "$T/Library/LaunchDaemons" "$T/usr/local/libexec/ntfs-macos" "$T/usr/local/bin" \
		"$T/Library/Application Support/ntfs-macos"
	echo '<plist/>' >"$T/Library/LaunchDaemons/$job.plist"
	printf '#!/bin/sh\n' >"$T/usr/local/libexec/ntfs-macos/ntfsmac"
	: >"$T/calls"
}
# the control socket of the daemon (made only for the case in which it starts)
make_sock() {
	perl -MSocket -e 'socket(S, PF_UNIX, SOCK_STREAM, 0) or die; bind(S, pack_sockaddr_un($ARGV[0])) or die' "$stmp/s.sock" 2>/dev/null &&
		[ -S "$stmp/s.sock" ]
}
# run [TARGET]: the copy as the Installer runs it; output in $tmp/out, exit status in rc
run() {
	sh "$tmp/postinstall" "$tmp/x.pkg" / "${1:-/}" / >"$tmp/out" 2>&1
	rc=$?
}
remedy='the launchd job was unloaded and its plist removed, so the daemon does not run; run the installer again, or remove the rest with /usr/local/libexec/ntfs-macos/uninstall.sh'
show() { sed 's/^/    /' "$tmp/out"; echo "    calls: $(grep -c . "$T/calls")"; }
# case NAME CHECK...: PASS when every CHECK (a shell command) holds
verdict() {
	v_n=$1
	shift
	v_ok=1
	for v_c in "$@"; do
		if ! sh -c "$v_c" >/dev/null 2>&1; then
			v_ok=0
			echo "  $v_n: not true: $v_c"
		fi
	done
	if [ "$v_ok" -eq 1 ]; then pass "$v_n"; else bad "$v_n"; show; fi
}
export T job tmp

# 1. the right cannot be installed
reset
: >"$T/flags/security"
run
verdict "1. authorizationdb write fails: exit 1, no bootout, the plist removed, the remedy printed" \
	"[ $rc -eq 1 ]" \
	"! grep -q '^launchctl bootout' \"\$T/calls\"" \
	"[ ! -e \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: could not install the authorization right' \"\$tmp/out\"" \
	"grep -q -F '$remedy' \"\$tmp/out\""

# 2. the CLI has no hardened runtime
reset
: >"$T/flags/noruntime"
run
verdict "2. no hardened runtime: exit 1, no bootout, the plist removed, the remedy printed" \
	"[ $rc -eq 1 ]" \
	"! grep -q '^launchctl bootout' \"\$T/calls\"" \
	"[ ! -e \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: .* has no hardened runtime' \"\$tmp/out\"" \
	"grep -q -F '$remedy' \"\$tmp/out\""

# 3. the job loads but the daemon never serves its socket
reset
run
verdict "3. the socket never appears: exit 1, the calls end with the bootout, the plist removed" \
	"[ $rc -eq 1 ]" \
	"grep -q '^launchctl bootstrap system ' \"\$T/calls\"" \
	"[ \"\$(grep -v -E '^(launchctl print|stat|ls) ' \"\$T/calls\" | tail -n 1)\" = 'launchctl bootout system/$job' ]" \
	"[ ! -e \"\$T/loaded\" ]" \
	"[ ! -e \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: the daemon $job did not start in 30 s' \"\$tmp/out\"" \
	"grep -q -F '$remedy' \"\$tmp/out\""

# 4. the bootstrap fails
reset
: >"$T/flags/bootstrap"
run
verdict "4. bootstrap fails: exit 1, the plist removed" \
	"[ $rc -eq 1 ]" \
	"[ ! -e \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: could not load $job' \"\$tmp/out\"" \
	"grep -q -F '$remedy' \"\$tmp/out\""

# 5. not the startup volume: nothing changes
reset
run /Volumes/Other
verdict "5. the target is not /: exit 1, nothing recorded, the plist still there" \
	"[ $rc -eq 1 ]" \
	"[ ! -s \"\$T/calls\" ]" \
	"[ -f \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: ntfs-macos installs only on the startup volume /' \"\$tmp/out\"" \
	"! grep -q 'launchd job' \"\$tmp/out\""

# 6. everything succeeds
reset
if make_sock; then
	run
	verdict "6. every stand-in succeeds: exit 0, the plist still there, no bootout after the bootstrap" \
		"[ $rc -eq 0 ]" \
		"[ -f \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
		"[ -e \"\$T/loaded\" ]" \
		"grep -q '^launchctl bootstrap system ' \"\$T/calls\"" \
		"! sed -n '/^launchctl bootstrap /,\$p' \"\$T/calls\" | grep -q '^launchctl bootout'" \
		"grep -q 'the daemon $job is running' \"\$tmp/out\"" \
		"! grep -q 'FAILED' \"\$tmp/out\""
else
	bad "6. cannot make a Unix socket with perl for the case in which the daemon starts"
fi

# 7. /Library/LaunchDaemons is not root-only: the plist is kept and named
reset
: >"$T/flags/security"
: >"$T/flags/groupwritable"
run
verdict "7. a group-writable directory of the plist: exit 1, the plist kept, the output says so and names it" \
	"[ $rc -eq 1 ]" \
	"[ -f \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q -F 'its plist $T/Library/LaunchDaemons/$job.plist could not be removed' \"\$tmp/out\"" \
	"grep -q -F 'with mode 775' \"\$tmp/out\"" \
	"! grep -q -F 'and its plist removed' \"\$tmp/out\""

# 8. a command that fails under set -e outside fail (the EXIT trap)
reset
: >"$T/flags/sleep"
run
verdict "8. sleep fails in the start wait (set -e, not fail): the EXIT trap boots the job out and removes the plist" \
	"[ $rc -ne 0 ]" \
	"grep -q '^launchctl bootstrap system ' \"\$T/calls\"" \
	"[ \"\$(grep -v -E '^(launchctl print|stat|ls|sleep) ' \"\$T/calls\" | tail -n 1)\" = 'launchctl bootout system/$job' ]" \
	"[ ! -e \"\$T/loaded\" ]" \
	"[ ! -e \"\$T/Library/LaunchDaemons/\$job.plist\" ]" \
	"grep -q 'FAILED: a command failed (exit ' \"\$tmp/out\"" \
	"grep -q -F '$remedy' \"\$tmp/out\""

[ "$fail" -eq 0 ] && echo "postinstall_fail_test: all cases passed" || echo "postinstall_fail_test: a case failed"
exit "$fail"
