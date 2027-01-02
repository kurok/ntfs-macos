#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Remove an installed ntfs-macos (T-M4-10). Removes exactly the paths that manifest.txt lists, boots
# out the launchd job org.ntfs-macos.ntfsmacd and removes the authorization right
# org.ntfs-macos.journal-modify (ADR-019). Before the job is booted out, the NTFS volumes that its
# workers serve are unmounted, each by a plain unmount; while one is in use the run stops with
# nothing removed and the daemon still running (T-M7-26). Nothing else is touched: macFUSE, the NTFS
# disks and every path the manifest does not list stay as they are.
#
# The manifest is read from the file next to this script (the installed copy is
# /usr/local/libexec/ntfs-macos/manifest.txt) or from --manifest. It is checked completely before
# anything is removed: an entry that is not absolute, holds `..`, a control character or a double
# slash, or lies outside the paths below stops the script with nothing removed. A `dir` is removed
# only if it is empty then (a foreign file keeps it), and never if it is a symbolic link. The
# `link` /usr/local/bin/ntfsmac is removed only when it is a symbolic link to exactly
# /usr/local/libexec/ntfs-macos/ntfsmac. A shared directory is never removed.
#
# A package installed with `installer` is removed the same way: the files of its receipt are
# removed if each lies below a `dir` of the manifest or is exactly a `file` or `link` of the
# manifest (anything else in the receipt refuses the whole run), then the receipt is forgotten.
# Two receipts are ours: org.ntfs-macos.pkg.v2, the release package of the current layout, and
# org.ntfs-macos.pkg, the earlier layout (the published pre-release v0.1.0-dev.20261116 and the
# earlier developer packages; owner decision 2026-11-26 for audit M6-F02). For the earlier receipt
# the exact files that the pre-release put in /usr/local/share/doc/ntfs-macos are accepted too, and
# removed by the same rules (audit M6-F04): this replaces the pre-release's own uninstaller, which
# follows symbolic links. With --old-receipt only the earlier layout is removed (what the current
# install does not use) and its receipt forgotten; the current install stays.
#
# The journal of unsafe volumes (/var/db/ntfs-macos, which also holds the daemon's instance lock
# ntfsmacd.lock, T-M7-35) and the daemon log are state: they stay unless --purge-state is given,
# which removes the whole directory, the lock file with it.
#
# Root removes nothing below a directory that a user could change (audit M6-F01, M6-F05, issue
# #6). Before any change, every directory from / down to each path of the manifest is checked
# without following a symbolic link: when one is a symbolic link, or is not a real directory owned
# by root and not writable by group or others, the run stops and nothing is removed. Whoever could
# write there could also have replaced this script, so run the uninstall.sh of the release that
# you downloaded and checked against its SHA256SUMS; the installed copy is a convenience. With
# --allow-unsafe-ancestors the run goes on, but still removes a path only when every directory
# from / down to it passes the check; every other path is kept and named, the receipt is then
# kept, and the exit status is 1. The same per-path rule applies to the files of the earlier
# layout, which are not manifest paths (a user-owned /usr/local/share/doc keeps them, named).
#
# Usage: sudo uninstall.sh [--dry-run] [--purge-state] [--manifest FILE] [--allow-unsafe-ancestors]
#        sudo uninstall.sh --old-receipt [--dry-run] [--manifest FILE]
# Exit:  0 removed (or nothing installed), 1 error or a path kept (named), 2 usage error.
set -eu

# system tools only: a root script must not run a program that a user put early in PATH
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH

# the receipt of the current layout, and the receipt of the earlier layout (audit M6-F02)
pkg_id=org.ntfs-macos.pkg.v2
old_pkg_id=org.ntfs-macos.pkg
job=org.ntfs-macos.ntfsmacd
right=org.ntfs-macos.journal-modify

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
manifest=$here/manifest.txt
dry=0
purge=0
unsafe=0
old_only=0

die() { printf 'uninstall: %s\n' "$1" >&2; exit "${2:-1}"; }
usage() { printf 'usage: sudo %s [--dry-run] [--purge-state] [--manifest FILE] [--allow-unsafe-ancestors] | --old-receipt [--dry-run] [--manifest FILE]\n' "$0" >&2; }

while [ $# -gt 0 ]; do
	case "$1" in
	--dry-run) dry=1 ;;
	--purge-state) purge=1 ;;
	--allow-unsafe-ancestors) unsafe=1 ;;
	--old-receipt) old_only=1 ;;
	--manifest) [ $# -ge 2 ] || { usage; exit 2; }; manifest=$2; shift ;;
	-h | --help) usage; exit 0 ;;
	*) usage; exit 2 ;;
	esac
	shift
done

[ "$old_only" -eq 0 ] || [ "$purge" -eq 0 ] || { usage; die "--old-receipt removes only the earlier layout; --purge-state does not go with it" 2; }
# --old-receipt skips the check that --allow-unsafe-ancestors relaxes (it removes no path of the
# manifest), and every path of the earlier layout is checked one by one in any case
[ "$old_only" -eq 0 ] || [ "$unsafe" -eq 0 ] || { usage; die "--allow-unsafe-ancestors does not go with --old-receipt" 2; }
[ -f "$manifest" ] || die "manifest not found: $manifest"
[ "$dry" -eq 1 ] || [ "$(id -u)" -eq 0 ] || die "run with sudo"

# ---- the paths a manifest may name (nothing else is ever removed) ----
allowed() { # kind path
	case $1 in
	dir | file)
		case $2 in
		/usr/local/libexec/ntfs-macos | /usr/local/libexec/ntfs-macos/*) return 0 ;;
		"/Library/Application Support/ntfs-macos" | "/Library/Application Support/ntfs-macos/"*) return 0 ;;
		"/Library/LaunchDaemons/$job.plist") [ "$1" = file ] && return 0 ;;
		esac
		;;
	link) case $2 in /usr/local/bin/ntfsmac | /Applications/ntfs-macos.app) return 0 ;; esac ;;
	statedir) [ "$2" = /var/db/ntfs-macos ] && return 0 ;;
	statefile) [ "$2" = /var/log/ntfsmacd.log ] && return 0 ;;
	right) [ "$2" = "$right" ] && return 0 ;;
	esac
	return 1
}

# ---- read and check the whole manifest first ----
dirs=
files=
sdirs=
sfiles=
links=
nl='
'
link_target=/usr/local/libexec/ntfs-macos/ntfsmac
app_link=/Applications/ntfs-macos.app
app_target="/Library/Application Support/ntfs-macos/ntfs-macos.app"
has_right=0
n=0
while read -r kind _ _ _ path || [ -n "$kind" ]; do
	n=$((n + 1))
	case $kind in '' | '#'*) continue ;; esac
	[ -n "$path" ] || die "$manifest:$n: malformed entry"
	if [ "$kind" != right ]; then
		case $path in
		/*) ;;
		*) die "$manifest:$n: refusing a path that is not absolute: $path" ;;
		esac
		case $path in
		*..* | *//* | */) die "$manifest:$n: refusing path: $path" ;;
		esac
	fi
	case $path in *[[:cntrl:]]*) die "$manifest:$n: refusing path with a control character" ;; esac
	allowed "$kind" "$path" || die "$manifest:$n: refusing $kind outside the paths of ntfs-macos: $path"
	case $kind in
	dir)
		[ ! -L "$path" ] || die "$manifest:$n: refusing a symbolic link as a directory: $path"
		dirs="$dirs$path
"
		;;
	file) files="$files$path
" ;;
	statedir)
		[ ! -L "$path" ] || die "$manifest:$n: refusing a symbolic link: $path"
		sdirs="$sdirs$path
"
		;;
	statefile) sfiles="$sfiles$path
" ;;
	right) has_right=1 ;;
	link) links="$links$path
" ;;
	esac
done <"$manifest"
[ -n "$files" ] || die "$manifest lists no file"

say() { printf 'uninstall: %s\n' "$*"; }

# >>> root-only check (M6-F01). The same text in packaging/scripts/preinstall,
# packaging/scripts/postinstall, packaging/uninstall.sh and packaging/dev-install.sh: a package
# script cannot source a file of the repository, so each carries a copy, and the unit test
# packaging.root_only (tests/unit/packaging/root_only_test.sh) keeps the copies equal.
#
# root_only_chain PATH: 0 when every component of the absolute PATH that exists, from / down to
# PATH itself, is a real directory owned by root, not writable by group or others and without an
# access control entry that allows anything (`ls -lde` shows "allow"; a deny-only list is fine,
# audit M6 review). PATH must not hold an empty, "." or ".." component. A symbolic link is never
# followed: a link at any component fails, so the directory that holds a link is
# always checked as well (a user-owned /usr/local with /usr/local/libexec a link to a root-only
# directory fails at /usr/local). The components below the first missing one do not exist yet,
# which is allowed. On failure ro_bad is the component that failed and ro_why the reason.
root_only_chain() {
	ro_bad=
	ro_why=
	case $1 in
	/*) ;;
	*) ro_bad=$1; ro_why='is not an absolute path'; return 1 ;;
	esac
	if [ "$1" != / ]; then
		case "$1/" in
		*/../* | */./* | *//*) ro_bad=$1; ro_why='has an empty component or a component that is a dot or two dots'; return 1 ;;
		esac
	fi
	ro_rest=${1#/}
	ro_p=/
	while :; do
		if [ -L "$ro_p" ]; then ro_bad=$ro_p; ro_why='is a symbolic link'; return 1; fi
		[ -e "$ro_p" ] || return 0
		if [ ! -d "$ro_p" ]; then ro_bad=$ro_p; ro_why='is not a directory'; return 1; fi
		ro_st=$(/usr/bin/stat -f '%Su %Lp' "$ro_p") || { ro_bad=$ro_p; ro_why='cannot be read'; return 1; }
		if [ "${ro_st% *}" != root ] || [ $((0${ro_st#* } & 022)) -ne 0 ]; then
			ro_bad=$ro_p
			ro_why="is owned by ${ro_st% *} with mode ${ro_st#* }"
			return 1
		fi
		ro_acl=$(/bin/ls -lde "$ro_p") || { ro_bad=$ro_p; ro_why='cannot be read'; return 1; }
		case $ro_acl in
		*"
"*" allow "*)
			ro_bad=$ro_p
			ro_why='has an access control entry that allows changes to it (ls -le shows it)'
			return 1
			;;
		esac
		[ -n "$ro_rest" ] || return 0
		ro_c=${ro_rest%%/*}
		case $ro_rest in */*) ro_rest=${ro_rest#*/} ;; *) ro_rest= ;; esac
		case $ro_c in '' | '.' | '..') ro_bad=$1; ro_why='has an empty component or a component that is a dot or two dots'; return 1 ;; esac
		if [ "$ro_p" = / ]; then ro_p=/$ro_c; else ro_p=$ro_p/$ro_c; fi
	done
}
# root_only_dir DIR: 0 when DIR exists and root_only_chain accepts it (DIR included)
root_only_dir() {
	ro_bad=
	ro_why=
	[ -d "$1" ] || { ro_bad=$1; ro_why='is missing'; return 1; }
	root_only_chain "$1"
}
# ro_show PATH: PATH for a message, in double quotes, for reading only. Each character other than
# a letter, a digit, a space or / . _ , : @ + = - is shown as ?, so a name that a user chose
# cannot end the quotes or add a command or a line to the log.
ro_show() {
	/usr/bin/printf '"%s"' "$(/usr/bin/printf '%s' "$1" | LC_ALL=C /usr/bin/tr -c 'A-Za-z0-9 /._,:@+=-' '?')"
}
# <<< root-only check

# vol_umount MOUNTPOINT: the plain unmount that release_volumes calls (this script runs as root)
vol_umount() { /sbin/umount "$1"; }
# vol_run COMMAND...: a command that reads the session journal of the daemon (root already)
vol_run() { "$@"; }
# >>> volumes in use (T-M7-26). The same text in packaging/scripts/preinstall,
# packaging/uninstall.sh and packaging/dev-install.sh (U-PKG-12 keeps the copies equal). Before the
# daemon is stopped, the NTFS volumes that its workers serve are unmounted here, so that a volume
# in use refuses the change instead of losing a copy or an open file under a running program. The
# unmount itself is vol_umount MOUNTPOINT, and vol_run COMMAND... runs a reading command with the
# rights to read the root-only session journal; each script defines both before this block (the
# package scripts run as root; dev-install.sh asks for the rights first). Never a forced unmount.
vm_job=org.ntfs-macos.ntfsmacd
#
# vm_workers: one line for each mount point that a real worker of the running daemon serves. The
# daemon starts the worker with a fixed vector (ARCHITECTURE.md section 3.3):
#   /usr/local/libexec/ntfs-macos/ntfsmac-worker /dev/fd/N /Volumes/LEAF -o OPTIONS
# where OPTIONS end with ",volname=LEAF", the one option that may hold a space (T-M7-164); an older
# version has no volname, and its worker can still run during an upgrade. `ps -o args=` of an installed
# worker shows exactly that line (I-PKG-03, worker.args). vm_leaf takes the mount point whose name
# volname repeats; without volname, the text between "/dev/fd/N " and the last " -o ".
# A real worker descends from the daemon (the pid that launchctl prints for the job): the chain is
# launchctl asuser, ntfsmacd --exec-as and sandbox-exec, each of which is expected to exec, but the
# parent links are walked up to 6 steps in case one of them forks. A process of any other user
# that only looks like a worker is ignored. Only /Volumes/LEAF is accepted: no further /, no
# control character, and the leaf not "." or ".." (a ".." inside a leaf, as in Backup..2024, is a
# label the daemon keeps, T-M7-63). ps runs with LC_ALL=en_US.UTF-8, whatever locale the script
# got: in the C locale ps shows each byte of a non-ASCII name in vis(3) form (/Volumes/Café as
# /Volumes/CafM-CM-)), which no line of /sbin/mount matches; awk and sed then work on bytes
# (LC_ALL=C). A worker whose volume still does not match (a code point that ps does not print as
# it is, a worker of another user whose arguments ps cannot read) is not dropped:
# unmatched_workers names it and release_volumes refuses. Nothing is printed when the job has no
# running daemon. The output of the installed CLI is not read: its format may differ in an older
# version. Returns 2 when ps fails.
vm_workers() {
	vm_l=$(vm_wlines) || return 2
	[ -n "$vm_l" ] || return 0
	/usr/bin/printf '%s\n' "$vm_l" | LC_ALL=C /usr/bin/sed 's/^[0-9][0-9]* //' | vm_leaf
	return 0
}
# vm_wlines: "PID ARGS", one line for each worker process that descends from the running daemon:
# its arguments start with the worker path, or ps shows only its name, "(ntfsmac-worker)" (the
# arguments of a process of another user, which ps cannot read when this script does not run as
# root). Nothing when the job has no running daemon. Returns 2 when ps fails.
vm_wlines() {
	vm_dpid=$(vm_daemon)
	case $vm_dpid in '' | 0 | 1) return 0 ;; esac
	vm_ps=$(LC_ALL=en_US.UTF-8 /bin/ps -axww -o pid=,ppid=,args=) || return 2
	/usr/bin/printf '%s\n' "$vm_ps" |
		LC_ALL=C /usr/bin/awk -v d="$vm_dpid" -v w=/usr/local/libexec/ntfs-macos/ntfsmac-worker '{
			a = $0
			if (!sub(/^[ \t]*[0-9]+[ \t]+[0-9]+ /, "", a)) next
			n++; id[n] = $1 + 0; up[$1 + 0] = $2 + 0; args[n] = a
		}
		END {
			for (i = 1; i <= n; i++) {
				if (index(args[i], w " ") != 1 && args[i] != w && args[i] != "(ntfsmac-worker)") continue
				q = up[id[i]]
				for (k = 0; k < 6 && q > 1; k++) {
					if (q == d + 0) { print id[i] " " args[i]; break }
					q = up[q]
				}
			}
		}'
	return 0
}
# vm_leaf: for each line of worker arguments on stdin, the mount point that vm_workers accepts,
# or nothing
vm_leaf() {
	LC_ALL=C /usr/bin/sed -n \
		-e 's|^/usr/local/libexec/ntfs-macos/ntfsmac-worker /dev/fd/[0-9][0-9]* /Volumes/\(.*\) -o [^ ][^ ]*,volname=\1$|/Volumes/\1|p' -e t \
		-e 's|^/usr/local/libexec/ntfs-macos/ntfsmac-worker /dev/fd/[0-9][0-9]* \(.*\) -o [^ ][^ ]*$|\1|p' |
		while IFS= read -r vm_p; do
			case $vm_p in
			*[[:cntrl:]]* | /Volumes/*/* | /Volumes/. | /Volumes/..) continue ;;
			/Volumes/?*) /usr/bin/printf '%s\n' "$vm_p" ;;
			esac
		done
}
# vm_daemon: the pid that launchctl prints for the job, or nothing
vm_daemon() {
	/bin/launchctl print "system/$vm_job" 2>/dev/null | LC_ALL=C /usr/bin/sed -n 's/^[[:space:]]*pid = \([0-9][0-9]*\)$/\1/p' | /usr/bin/head -n 1
}
# served_mounts: the mount points of vm_workers that the mount table lists as macfuse mounts, one
# per line. Returns 2 when ps or mount fails (nothing may be unmounted then).
served_mounts() {
	vm_t=$(/sbin/mount) || return 2
	vm_w=$(vm_workers) || return 2
	while IFS= read -r vm_p; do
		[ -n "$vm_p" ] || continue
		case $vm_t in
		*" on $vm_p (macfuse,"*) /usr/bin/printf '%s\n' "$vm_p" ;;
		esac
	done <<VM_EOF
$vm_w
VM_EOF
	return 0
}
# unmatched_workers: fail closed (T-M7-63). While the daemon runs, one line for each worker of
# vm_wlines whose volume the mount table does not list as a macfuse mount: its mount point as ps
# shows it when vm_leaf accepts it (a name that ps shows otherwise than the mount table, a mount
# not made yet or already gone), else "worker pid PID" (arguments that cannot be read or have
# another form). Such a worker may serve a volume, so it counts as in use, never left out. A
# macfuse mount with no worker of the daemon is not looked at: under the FSKit backend every
# libfuse mount (sshfs, another NTFS driver) has a /dev/diskN source, so the mount table alone
# cannot tell a volume of ours. Nothing when no daemon runs. Returns 2 when ps or mount fails.
unmatched_workers() {
	vm_t=$(/sbin/mount) || return 2
	vm_l=$(vm_wlines) || return 2
	while IFS= read -r vm_x; do
		[ -n "$vm_x" ] || continue
		vm_p=$(/usr/bin/printf '%s\n' "${vm_x#* }" | vm_leaf)
		if [ -n "$vm_p" ]; then
			case $vm_t in *" on $vm_p (macfuse,"*) continue ;; esac
			/usr/bin/printf '%s\n' "$vm_p"
		else
			/usr/bin/printf 'worker pid %s\n' "${vm_x%% *}"
		fi
	done <<VM_EOF
$vm_l
VM_EOF
	return 0
}
# vm_mounted MOUNTPOINT: 0 when the mount table lists MOUNTPOINT as a macfuse mount, 1 when it
# does not, 2 when /sbin/mount fails
vm_mounted() {
	vm_t=$(/sbin/mount) || return 2
	case $vm_t in
	*" on $1 (macfuse,"*) return 0 ;;
	esac
	return 1
}
# vm_alive MOUNTPOINT: 0 while a real worker still serves MOUNTPOINT, 1 when none does, 2 when ps
# fails
vm_alive() {
	vm_a=$(vm_workers) || return 2
	case "$vm_nl$vm_a$vm_nl" in
	*"$vm_nl$1$vm_nl"*) return 0 ;;
	esac
	return 1
}
# The session journal of the daemon (src/journal/journal.c): one regular file per session,
# named <16 hex> or <16 hex>-<16 hex> (temporary files start with a dot, the removed entries are
# in cleared/), with the lines "created <decimal>" and "mount <uid> <fsid> <lower-case hex of the
# device path>". The daemon removes the entry of a read/write session when it ends it cleanly; an
# unclean end keeps it, with its first mount line. So an older entry may name the same device
# path for another volume, or for this volume while it is mounted read-only: a read-only mount
# waits for no entry, and a read/write mount waits only for the newest matching entry (a volume
# with an older unclean entry is never mounted read/write). The directory is root-only: it is read
# through vol_run, which each script defines before this block.
vm_jdir=/var/db/ntfs-macos/journal
# vm_hex TEXT: the lower-case hex of the bytes of TEXT
vm_hex() {
	/usr/bin/printf '%s' "$1" | /usr/bin/od -An -v -tx1 | /usr/bin/tr -d ' \n'
}
# vm_ro_of MOUNTPOINT TABLE: 0 when the macfuse mount MOUNTPOINT in TABLE (the output of
# /sbin/mount) is read-only, 1 when it is not
vm_ro_of() {
	while IFS= read -r vm_l; do
		case $vm_l in
		*" on $1 (macfuse,"*)
			case ${vm_l#*" on $1 (macfuse,"} in *" read-only,"* | *" read-only)"*) return 0 ;; esac
			return 1
			;;
		esac
	done <<VM_EOF
$2
VM_EOF
	return 1
}
# vm_dev_of MOUNTPOINT TABLE: the device of the macfuse mount MOUNTPOINT in TABLE, only when it is
# /dev/diskN or /dev/diskNsM...; else nothing
vm_dev_of() {
	while IFS= read -r vm_l; do
		case $vm_l in
		*" on $1 (macfuse,"*)
			vm_d=${vm_l%%" on $1 (macfuse,"*}
			if /usr/bin/printf '%s\n' "$vm_d" | /usr/bin/grep -q -x -E '/dev/disk[0-9]+(s[0-9]+)*'; then
				/usr/bin/printf '%s' "$vm_d"
			fi
			return 0
			;;
		esac
	done <<VM_EOF
$2
VM_EOF
	return 0
}
# vm_sessions DEVICE: in vm_ents, the path of the newest journal entry (the largest created) whose
# mount line names DEVICE, or nothing. Only regular files with an entry name count (find -type f
# follows no symbolic link); an entry whose created is not 1 to 18 digits is skipped. Returns 1
# when the journal cannot be read (vol_run fails, or the directory cannot be listed; vm_ents is
# then empty), 0 otherwise (also when there is no journal directory).
vm_sessions() {
	vm_ents=
	vol_run /usr/bin/true || return 1
	vol_run /bin/test -d "$vm_jdir" && vm_r=0 || vm_r=$?
	[ "$vm_r" -ne 1 ] || return 0
	[ "$vm_r" -eq 0 ] || return 1
	vm_h=$(vm_hex "$1")
	vm_f=$(vol_run /usr/bin/find "$vm_jdir" -maxdepth 1 -type f \( -name '[0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F]' -o -name '[0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F]-[0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F][0-9A-F]' \)) || return 1
	vm_best=-1
	while IFS= read -r vm_l; do
		[ -n "$vm_l" ] || continue
		vol_run /usr/bin/grep -q -x -E "mount [0-9]+ [0-9A-F]{16} $vm_h" "$vm_l" || continue
		vm_c=$(vol_run /usr/bin/sed -n 's/^created \([0-9][0-9]*\)$/\1/p' "$vm_l") || continue
		case $vm_c in '' | *[!0-9]* | ???????????????????*) continue ;; esac
		if [ "$vm_c" -gt "$vm_best" ]; then
			vm_best=$vm_c
			vm_ents=$vm_l$vm_nl
		fi
	done <<VM_EOF
$vm_f
VM_EOF
	return 0
}
# vm_ended MOUNTPOINT: 0 when no real worker serves MOUNTPOINT any more and the journal entry in
# vm_ents is gone (test -e exits 1); 1 while one is there or this cannot be told
vm_ended() {
	vm_alive "$1" && vm_r=0 || vm_r=$?
	[ "$vm_r" -eq 1 ] || return 1
	while IFS= read -r vm_l; do
		[ -n "$vm_l" ] || continue
		vol_run /bin/test -e "$vm_l" && vm_r=0 || vm_r=$?
		[ "$vm_r" -eq 1 ] || return 1
	done <<VM_EOF
$vm_ents
VM_EOF
	return 0
}
# release_volumes: vol_umount each mount point of served_mounts, a plain unmount. A plain unmount
# can return EBUSY once on a volume that then unmounts (ARCHITECTURE.md section 4.5; the daemon's
# own stop asks 3 times), so a failed call is tried again after 2 s while the mount point is still
# in the mount table, at most 3 calls for one volume. A mount point that left the table after a
# failed call counts as unmounted. After the unmount the daemon must end the session itself: it
# counts as clean only when the Disk Arbitration report of the unmount reaches the daemon before it
# is told to stop (ARCHITECTURE.md section 7), and the daemon stops waiting for that report once it
# is stopping. So before the unmount of a read/write volume the newest journal entry of its
# device is found, and after it the stop waits, checked each second for at most 15 s, until the
# volume's worker has exited and that entry is gone (the daemon removes it when it ends the
# session cleanly). For a read-only mount, or without an entry, only the worker is waited for.
# First unmatched_workers: when it names a worker, nothing is unmounted and vm_unknown holds its
# lines (fail closed, T-M7-63).
# Sets vm_freed (unmounted, session ended), vm_busy (still mounted after the third call),
# vm_late (unmounted, but the session not ended after 15 s) and vm_unknown, one mount point per
# line, and vm_notes, one line for each failed unmount call with its error text and for a journal
# that cannot be read. Returns 0 when every volume was released, 1 when one is busy, late or
# unmatched, 2 when ps or mount fails (nothing was unmounted then).
release_volumes() {
	vm_freed=
	vm_busy=
	vm_late=
	vm_unknown=
	vm_notes=
	vm_tab=$(/sbin/mount) || return 2
	vm_all=$(served_mounts) || return 2
	vm_unknown=$(unmatched_workers) || return 2
	if [ -n "$vm_unknown" ]; then
		vm_unknown=$vm_unknown$vm_nl
		return 1
	fi
	while IFS= read -r vm_p; do
		[ -n "$vm_p" ] || continue
		case "$vm_nl$vm_freed$vm_busy$vm_late" in *"$vm_nl$vm_p$vm_nl"*) continue ;; esac
		vm_ents=
		vm_dev=$(vm_dev_of "$vm_p" "$vm_tab")
		if vm_ro_of "$vm_p" "$vm_tab"; then
			vm_dev=
		fi
		if [ -n "$vm_dev" ] && ! vm_sessions "$vm_dev"; then
			vm_notes="$vm_notes""cannot read the session journal $vm_jdir; for $(ro_show "$vm_p") only the exit of its worker is waited for$vm_nl"
		fi
		vm_try=1
		while :; do
			if vm_err=$(vol_umount "$vm_p" 2>&1); then break; fi
			vm_notes="$vm_notes""unmount of $(ro_show "$vm_p") failed (call $vm_try of 3): $(ro_show "$vm_err")$vm_nl"
			vm_mounted "$vm_p" && vm_r=0 || vm_r=$?
			[ "$vm_r" -ne 1 ] || break
			if [ "$vm_try" -ge 3 ]; then
				vm_busy="$vm_busy$vm_p$vm_nl"
				continue 2
			fi
			/bin/sleep 2
			vm_try=$((vm_try + 1))
		done
		vm_n=0
		until vm_ended "$vm_p"; do
			if [ "$vm_n" -ge 15 ]; then
				vm_late="$vm_late$vm_p$vm_nl"
				continue 2
			fi
			/bin/sleep 1
			vm_n=$((vm_n + 1))
		done
		vm_freed="$vm_freed$vm_p$vm_nl"
	done <<VM_EOF
$vm_all
VM_EOF
	[ -z "$vm_busy" ] && [ -z "$vm_late" ]
}
# vm_show LIST: the mount points of LIST (one per line) for a message, each through ro_show,
# separated by commas
vm_show() {
	vm_s=
	while IFS= read -r vm_l; do
		[ -n "$vm_l" ] || continue
		vm_s="$vm_s${vm_s:+, }$(ro_show "$vm_l")"
	done <<VM_EOF
$1
VM_EOF
	/usr/bin/printf '%s' "$vm_s"
}
# vm_why: the reason of a refusal after release_volumes returned 1, for the caller's message
vm_why() {
	vm_y=
	[ -z "$vm_unknown" ] || vm_y="a worker of the running daemon serves an NTFS volume that cannot be matched to the mount table, so it is taken as in use and nothing was unmounted: $(vm_show "$vm_unknown"). The process list may show the volume's name otherwise (a character that ps does not print as it is), the worker may run for another user, or a mount may be under way. Quit the programs that use the volume, eject it in Finder (or wait a minute for a mount to end), then run it again."
	[ -z "$vm_busy" ] || vm_y="an NTFS volume is in use and cannot be unmounted: $(vm_show "$vm_busy"). A program is using it; quit the program or wait for the copy to end, eject the volume in Finder, then run it again."
	if [ -n "$vm_late" ]; then
		if [ -n "$vm_y" ]; then vm_y="$vm_y An"; else vm_y=an; fi
		vm_y="$vm_y NTFS volume was unmounted, but the daemon did not end its session within 15 s (its worker or its journal entry is still there): $(vm_show "$vm_late"). Wait a minute, then run it again."
	fi
	[ -z "$vm_freed" ] || vm_y="$vm_y The volumes $(vm_show "$vm_freed") were unmounted cleanly; attach them again or run: ntfsmac mount."
	/usr/bin/printf '%s' "$vm_y"
}
# vm_each_note FUNCTION: FUNCTION LINE for each line of vm_notes (the caller's say or log)
vm_each_note() {
	while IFS= read -r vm_l; do
		[ -z "$vm_l" ] || "$1" "$vm_l"
	done <<VM_EOF
$vm_notes
VM_EOF
}
vm_nl='
'
# <<< volumes in use
# remove_link PATH: the manifest's link, also when a receipt names it. Removed only when it is a
# symbolic link to exactly the CLI of the manifest and its directory is root-only; anything else
# at that path (a file, a link elsewhere, a link in a user-owned directory) is left and named.
remove_link() {
	if [ "$1" = "$app_link" ]; then
		# /Applications belongs to the administrators. Only a link to our app is removed, and rm does not follow it.
		if [ -L "$1" ] && [ "$(readlink "$1")" = "$app_target" ]; then
			if [ "$dry" -eq 1 ]; then say "would remove the link $1"; else rm -f "$1"; fi
		elif [ -e "$1" ] || [ -L "$1" ]; then
			say "kept $1: it is not the link to $app_target"
		fi
		return 0
	fi
	if [ -L "$1" ]; then
		if [ "$(readlink "$1")" != "$link_target" ]; then
			say "kept $1: it points to $(ro_show "$(readlink "$1")"), not to $link_target"
		elif ! root_only_dir "${1%/*}"; then
			say "kept $1: ${1%/*} is not root-only or is reached through a symbolic link; remove it yourself"
		elif [ "$dry" -eq 1 ]; then
			say "would remove the link $1"
		else
			rm -f "$1"
		fi
	elif [ -e "$1" ]; then
		say "kept $1: it is not a symbolic link to $link_target (an earlier CLI or another program); remove it yourself if it is the CLI of an earlier ntfs-macos"
	fi
}
# ---- what may be removed (M6-F05) ----
# Root removes a path only when every directory from / down to the directory that holds it is a
# real directory (no symbolic link) owned by root and not writable by group or others: whoever can
# write in a directory on the way could have replaced what lies below it, or could point the
# removal at another directory. Any other path is kept and named, the rest is removed, and the run
# exits 1. /var is the system's own link to private/var: the state below it is checked at its real
# path.
kept=0
kept_list=
may_remove() { # PATH: 0 when PATH may be removed; else names it (once), counts it, returns 1
	mr_d=${1%/*}
	[ -n "$mr_d" ] || mr_d=/
	case $mr_d in
	/var | /var/*)
		if [ "$(readlink /var)" = private/var ]; then mr_d=/private$mr_d; fi
		;;
	esac
	if root_only_dir "$mr_d"; then return 0; fi
	case "$nl$kept_list" in *"$nl$1$nl"*) return 1 ;; esac
	kept_list="$kept_list$1$nl"
	kept=$((kept + 1))
	mr_w=kept
	[ "$dry" -eq 0 ] || mr_w='would keep'
	say "$mr_w $(ro_show "$1"): the directory $(ro_show "$ro_bad") $ro_why, so a user may have replaced what is there; it is not removed. Check it, make every directory on its way a real directory owned by root and not writable by group or others, then run this again"
	return 1
}

# ---- the earlier layout (audit M6-F02, M6-F04) ----
# The files outside the manifest's directories that the published pre-release v0.1.0-dev.20261116
# (receipt org.ntfs-macos.pkg) installed, exactly as its bill of materials lists them, and the
# directories that held them. /usr/local/share/doc itself is shared and never removed.
old_doc=/usr/local/share/doc/ntfs-macos
old_files="$old_doc/BUILD-INFO
$old_doc/COPYING
$old_doc/README.md
$old_doc/._COPYING
$old_doc/._README.md
$old_doc/LICENSES/GPL-2.0-or-later.txt
$old_doc/LICENSES/LGPL-2.1.txt
$old_doc/LICENSES/LicenseRef-macFUSE-notice.txt
$old_doc/LICENSES/README.md
$old_doc/LICENSES/._GPL-2.0-or-later.txt
$old_doc/LICENSES/._LGPL-2.1.txt
$old_doc/LICENSES/._LicenseRef-macFUSE-notice.txt
$old_doc/LICENSES/._README.md
"
old_dirs="$old_doc/LICENSES
$old_doc
"

# ---- package receipts: every file must be a path of ours (checked before any change) ----
# receipt_files ID OLD: 1 when there is no receipt ID; else 0 with its files (as pkgutil prints
# them, without the leading /) in rc_files. A file must lie below a dir of the manifest or be
# exactly a `file` or `link` of it (the plist in /Library/LaunchDaemons; the CLI file
# /usr/local/bin/ntfsmac of an earlier layout); with OLD 1 also one of old_files. Anything else
# stops the run with nothing removed.
receipt_files() {
	rc_files=
	pkgutil --pkg-info "$1" >/dev/null 2>&1 || return 1
	rc_vol=$(pkgutil --pkg-info "$1" | sed -n 's/^volume: //p')
	rc_loc=$(pkgutil --pkg-info "$1" | sed -n 's/^location: //p')
	case "$rc_vol|$rc_loc" in
	'/|' | '/|/') ;;
	*) die "unexpected install location '$rc_vol' '$rc_loc' of $1" ;;
	esac
	rc_files=$(pkgutil --only-files --files "$1")
	while IFS= read -r f; do
		[ -n "$f" ] || continue
		case $f in *..* | *[[:cntrl:]]*) die "refusing receipt path of $1 with '..' or a control character" ;; esac
		ok=0
		while IFS= read -r d; do
			[ -n "$d" ] || continue
			case /$f in "$d"/*) ok=1 ;; esac
		done <<EOF2
$dirs
EOF2
		case "$nl$files$links" in *"$nl/$f$nl"*) ok=1 ;; esac
		if [ "$2" -eq 1 ]; then
			case "$nl$old_files" in *"$nl/$f$nl"*) ok=1 ;; esac
		fi
		[ "$ok" -eq 1 ] || die "refusing receipt path of $1 outside the paths of ntfs-macos: /$f"
	done <<EOF2
$rc_files
EOF2
	return 0
}
have_new=0
new_rfiles=
have_old=0
old_rfiles=
if [ "$old_only" -eq 0 ] && receipt_files "$pkg_id" 0; then
	have_new=1
	new_rfiles=$rc_files
fi
if receipt_files "$old_pkg_id" 1; then
	have_old=1
	old_rfiles=$rc_files
fi
if [ "$old_only" -eq 1 ] && [ "$have_old" -eq 0 ]; then
	say "no receipt $old_pkg_id: nothing of the earlier layout to remove"
	exit 0
fi

# ---- every directory above a path of the manifest is root-only (M6-F01, issue #6) ----
# Checked before any change, without following a symbolic link. /var is the system's own link to
# private/var: the state below it is checked at its real path.
if [ "$old_only" -eq 0 ]; then
	bad_chain=0
	pf_seen=
	while IFS= read -r p; do
		[ -n "$p" ] || continue
		pf_d=${p%/*}
		case $pf_d in
		/var | /var/*)
			if [ "$(readlink /var)" = private/var ]; then pf_d=/private$pf_d; fi
			;;
		esac
		case "$nl$pf_seen" in *"$nl$pf_d$nl"*) continue ;; esac
		pf_seen="$pf_seen$pf_d$nl"
		root_only_chain "$pf_d" && continue
		bad_chain=1
		say "the directory $(ro_show "$ro_bad") above $(ro_show "$p") $ro_why, so a user could have replaced what lies below it"
	done <<EOF2
$dirs$files$sdirs$sfiles
EOF2
	if [ "$bad_chain" -eq 1 ]; then
		if [ "$unsafe" -eq 0 ]; then
			die "nothing was removed. Every directory above the install must be a real directory (not a symbolic link), owned by root and not writable by group or others. Replace a symbolic link by a real directory, or give each directory named above to root and remove the write permission of group and others, then run this again. This script may itself have been replaced: run the uninstall.sh of the release you downloaded and checked against its SHA256SUMS. With --allow-unsafe-ancestors the rest is removed and every path below those directories is kept and named."
		fi
		say "--allow-unsafe-ancestors: the rest is removed; every path below those directories is kept and named"
	fi
fi

# ---- the launchd job ----
# First the NTFS volumes that its workers serve are unmounted, each by a plain unmount
# (release_volumes, T-M7-26): an idle volume is unmounted cleanly (the stop waits until its worker
# has exited and, for a read/write mount, the session journal entry of its device is gone, so that
# the daemon has ended the session cleanly first); a volume in use (an open file, a
# copy that runs) cannot be unmounted, and the run stops with nothing removed and the daemon still
# running. Then the daemon is stopped; on SIGTERM it unmounts what is still mounted.
if [ "$old_only" -eq 0 ] && launchctl print "system/$job" >/dev/null 2>&1; then
	if [ "$dry" -eq 1 ]; then
		vm_all=$(served_mounts) || die "cannot list the running processes or the mount table (/bin/ps or /sbin/mount failed); nothing was removed"
		[ -z "$vm_all" ] || say "would unmount the NTFS volumes $(vm_show "$vm_all") (a volume in use stops the run)"
		vm_unk=$(unmatched_workers) || die "cannot list the running processes or the mount table (/bin/ps or /sbin/mount failed); nothing was removed"
		[ -z "$vm_unk" ] || say "would stop the run: workers of the running daemon serve volumes that cannot be matched to the mount table and are taken as in use: $(vm_show "$vm_unk"); eject them in Finder first"
		say "would boot out system/$job"
	else
		release_volumes && vm_rc=0 || vm_rc=$?
		vm_each_note say
		[ "$vm_rc" -ne 2 ] || die "cannot list the running processes or the mount table (/bin/ps or /sbin/mount failed), so the NTFS volumes in use cannot be found; nothing was removed and the daemon is still running. Run this again."
		[ "$vm_rc" -eq 0 ] || die "$(vm_why) Nothing was removed and the daemon is still running."
		[ -z "$vm_freed" ] || say "unmounted the NTFS volumes $(vm_show "$vm_freed")"
		launchctl bootout "system/$job" >/dev/null 2>&1 || launchctl bootout system "/Library/LaunchDaemons/$job.plist" >/dev/null 2>&1 || true
		i=0
		while launchctl print "system/$job" >/dev/null 2>&1 && [ "$i" -lt 70 ]; do sleep 1; i=$((i + 1)); done
		if launchctl print "system/$job" >/dev/null 2>&1; then
			die "could not boot out system/$job; nothing was removed (a running daemon would keep serving files that are about to go)"
		fi
	fi
fi

# ---- the directory of the control socket (T-M7-36) ----
# The daemon makes /var/run/ntfs-macos at each start and removes its socket in it when it stops;
# a socket file left by a daemon that did not stop cleanly is removed (a socket, never a link),
# then the empty directory (rmdir only: a directory that is not empty, or a link, is kept).
sockdir=/var/run/ntfs-macos
if [ "$old_only" -eq 0 ] && [ -d "$sockdir" ] && [ ! -L "$sockdir" ]; then
	if [ "$dry" -eq 1 ]; then
		say "would remove $sockdir if it is empty (after a stale socket file in it)"
	elif { ! [ -S "$sockdir/ntfsmacd.sock" ] || [ -L "$sockdir/ntfsmacd.sock" ] || rm -f "$sockdir/ntfsmacd.sock"; } && rmdir "$sockdir" 2>/dev/null; then
		:
	else
		say "kept $sockdir: it is not empty"
	fi
fi

# ---- the authorization right ----
if [ "$old_only" -eq 0 ] && [ "$has_right" -eq 1 ]; then
	if [ "$dry" -eq 1 ]; then
		say "would remove the authorization right $right"
	else
		security authorizationdb remove "$right" >/dev/null 2>&1 || true
	fi
fi

# ---- the package receipts: remove their files ----
# remove_receipt ID FILES OLD: removes the files of a checked receipt (each through may_remove; the
# manifest's link by its own rule), then the empty directories that held them: only directories
# strictly below a dir of the manifest (the dirs of the manifest go in the step below) or, for the
# earlier receipt, the directories of old_dirs, and only in a root-only directory. A shared
# directory (/usr/local/bin, /usr/local/share/doc, /Library/LaunchDaemons) is never removed. The
# receipt is forgotten when nothing of it was kept. With --old-receipt a path that the current
# install uses (a `file` or `link` of the manifest) is left to it.
remove_receipt() {
	rr_k=$kept
	while IFS= read -r f; do
		[ -n "$f" ] || continue
		if [ "$old_only" -eq 1 ]; then
			case "$nl$files$links" in *"$nl/$f$nl"*) continue ;; esac
		fi
		# a receipt path that is the manifest's link follows the rule of the link
		case "$nl$links" in *"$nl/$f$nl"*) remove_link "/$f"; continue ;; esac
		[ -e "/$f" ] || [ -L "/$f" ] || continue
		may_remove "/$f" || continue
		if [ "$dry" -eq 1 ]; then
			say "would remove /$f (receipt $1)"
		else
			rm -f "/$f"
		fi
	done <<EOF2
$2
EOF2
	if [ "$dry" -eq 1 ]; then
		say "would forget $1"
		return 0
	fi
	printf '%s\n' "$2" | while IFS= read -r f; do
		[ -n "$f" ] || continue
		dd=/${f%/*}
		while [ "$dd" != / ]; do
			case "$nl$dirs" in *"$nl$dd$nl"*) break ;; esac
			below=0
			while IFS= read -r od; do
				[ -n "$od" ] || continue
				case $dd in "$od"/*) below=1 ;; esac
			done <<EOF2
$dirs
EOF2
			if [ "$3" -eq 1 ]; then
				case "$nl$old_dirs" in *"$nl$dd$nl"*) below=1 ;; esac
			fi
			[ "$below" -eq 1 ] || break
			root_only_dir "${dd%/*}" || break
			rmdir "$dd" 2>/dev/null || break
			dd=${dd%/*}
		done
	done
	if [ "$kept" -eq "$rr_k" ]; then
		pkgutil --forget "$1" >/dev/null
		say "forgot the receipt $1"
	else
		say "kept the receipt $1: paths of it are still there (named above); run this again after the fix"
	fi
}
[ "$have_new" -eq 0 ] || remove_receipt "$pkg_id" "$new_rfiles" 0
[ "$have_old" -eq 0 ] || remove_receipt "$old_pkg_id" "$old_rfiles" 1
if [ "$old_only" -eq 1 ]; then
	if [ "$dry" -eq 1 ]; then
		say "dry run: nothing was removed"
		exit 0
	fi
	[ "$kept" -eq 0 ] || die "the earlier layout is removed except $kept path(s) named above"
	say "removed the earlier layout; the current install is unchanged"
	exit 0
fi

# ---- files ----
while IFS= read -r f; do
	[ -n "$f" ] || continue
	if [ -d "$f" ] && [ ! -L "$f" ]; then
		say "WARNING: $f is a directory, not removed"
	elif [ -e "$f" ] || [ -L "$f" ]; then
		may_remove "$f" || continue
		if [ "$dry" -eq 1 ]; then say "would remove $f"; else rm -f "$f"; fi
	fi
done <<EOF2
$files
EOF2

# ---- the convenience link: only a symbolic link to exactly the CLI of the manifest ----
printf '%s' "$links" | while IFS= read -r l; do
	[ -n "$l" ] || continue
	remove_link "$l"
done

# ---- directories, deepest first, only when empty ----
sorted=$(printf '%s' "$dirs" | awk 'NF { print length($0) "\t" $0 }' | sort -rn | cut -f2-)
while IFS= read -r d; do
	[ -n "$d" ] && [ -d "$d" ] || continue
	may_remove "$d" || continue
	if [ "$dry" -eq 1 ]; then
		say "would remove $d if empty"
	elif rmdir "$d" 2>/dev/null; then
		:
	else
		say "kept $d: it holds files that ntfs-macos did not install"
	fi
done <<EOF2
$sorted
EOF2

# ---- state ----
if [ "$purge" -eq 1 ]; then
	while IFS= read -r f; do
		[ -n "$f" ] || continue
		if [ -e "$f" ] || [ -L "$f" ]; then
			may_remove "$f" || continue
			if [ "$dry" -eq 1 ]; then say "would remove $f"; else rm -f "$f"; fi
		fi
	done <<EOF2
$sfiles
EOF2
	while IFS= read -r d; do
		[ -n "$d" ] || continue
		if [ -d "$d" ] && [ ! -L "$d" ]; then
			may_remove "$d" || continue
			# the directory itself too, before its tree is removed: a link or another owner in it is kept
			sd=$d
			case $sd in
			/var/*)
				if [ "$(readlink /var)" = private/var ]; then sd=/private$sd; fi
				;;
			esac
			if ! root_only_dir "$sd"; then
				kept=$((kept + 1))
				say "kept $(ro_show "$d"): the directory $(ro_show "$ro_bad") $ro_why; it is not removed"
				continue
			fi
			if [ "$dry" -eq 1 ]; then say "would remove $d and everything in it"; else rm -rf "$d"; fi
		fi
	done <<EOF2
$sdirs
EOF2
else
	printf '%s' "$sdirs$sfiles" | while IFS= read -r p; do
		[ -n "$p" ] && { [ -e "$p" ] || [ -L "$p" ]; } && say "kept state $p (--purge-state removes it)" || true
	done
fi

if [ "$dry" -eq 1 ]; then
	[ "$kept" -eq 0 ] || say "dry run: $kept path(s) would be kept (named above)"
	say "dry run: nothing was removed"
	exit 0
fi
if [ "$kept" -ne 0 ]; then
	say "removed ntfs-macos except $kept path(s) named above: each lies below a directory that is a symbolic link or is not owned by root and protected from other users"
	exit 1
fi
say "removed ntfs-macos"
