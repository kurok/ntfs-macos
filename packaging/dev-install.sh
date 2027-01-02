#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Developer installer (T-M4-10; docs/ARCHITECTURE.md section 10). Builds the product (CMake preset
# `product`: no test seams, check 4 of ADR-019 as the root-peer fallback) and NTFS-3G, installs
# every file of packaging/manifest.txt with the owner, group and mode the manifest gives, records
# the code requirement of the CLI (ADR-019 check 3), installs the authorization right
# org.ntfs-macos.journal-modify, and loads the launchd job org.ntfs-macos.ntfsmacd. packaging/
# uninstall.sh removes all of it again.
#
# Run it as your own user, not as root: the build must not leave root-owned files in the checkout;
# the install steps call sudo. Run it only on a Mac you mean to install on (this changes
# /usr/local, /Library and the launchd system domain). It installs over an earlier install: the
# NTFS volumes that the job's workers serve are unmounted (a volume in use stops the install with
# nothing changed; T-M7-26), the job is booted out (a job that is still there after 70 s stops the
# install) and the files are replaced.
#
# The CLI is signed ad hoc with the hardened runtime, and the daemon accepts the privileged
# requests only from that exact build: the file /Library/Application Support/ntfs-macos/
# cli-requirement holds `cdhash H"<hash>"`. Installing a rebuilt CLI by hand without recording its
# new hash makes `journal-clear` and `repair` fail; run this script again instead.
#
# Prerequisites: macOS 27 on arm64, macFUSE 5.5.0 or newer (the version is checked before anything is
# built, T-M7-127; the worker links its libfuse, which only root may be able to replace: refused
# otherwise, T-M7-50), cmake, a C compiler. Ninja is used if present (the preset needs it); otherwise
# the same options are given to the Unix Makefiles generator. Another NTFS driver gives a warning here,
# while the package refuses to install next to it.
#
# Usage: packaging/dev-install.sh [--deps DIR] [--build-dir DIR] [--jobs N] [--no-build] [--no-load]
#                                 [--job-arg ARG]... [--allow-seams] [--allow-downgrade]
#   --deps DIR       NTFS-3G install prefix (default build/deps); scripts/build-ntfs3g.sh builds or
#                    brings it up to date on every run (it is idempotent)
#   --build-dir DIR  CMake build tree (default build/product)
#   --jobs N         parallel jobs (default 4)
#   --no-build       use the existing build tree and deps prefix as they are (still refused if the
#                    build is not a product build or the engine has the test-only fault layer)
#   --no-load        install the files, the right and the plist but do not load the job
#   --job-arg ARG    add ARG to the daemon's arguments in the installed plist, after the program
#                    path (for example --automount-mode=ro); repeatable; the plist is then not the
#                    shipped file byte for byte
#   --allow-seams    for the VM test drivers only: accept a build tree with test seams (a daemon
#                    with --console-uid, --child-log, --journal-dir, no sandbox switch...), which
#                    the default refuses. The result is not a product install.
#   --allow-downgrade  install although this checkout's version is older than the installed one
#                    (T-M7-48, owner decision 2026-12-10). Without it, that is refused before
#                    anything is built or changed, as the package's preinstall refuses it: the
#                    receipt org.ntfs-macos.pkg.v2 and the installed BUILD-INFO are compared, and
#                    the newer readable one decides.
# Exit: 0 installed, 1 error, 2 usage error.
set -eu

# Privileged steps and checks use the system tools only. The build runs with the caller's PATH
# (cmake, ninja and pkg-config usually live in /opt/homebrew/bin).
user_path=$PATH
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$here/.." && pwd)

die() { printf 'dev-install: error: %s\n' "$1" >&2; exit "${2:-1}"; }
log() { printf 'dev-install: %s\n' "$*"; }
usage() { printf 'usage: %s [--deps DIR] [--build-dir DIR] [--jobs N] [--no-build] [--no-load] [--job-arg ARG] [--allow-seams] [--allow-downgrade]\n' "$0" >&2; }

deps=$root/build/deps
build=$root/build/product
jobs=4
do_build=1
do_load=1
allow_seams=0
allow_downgrade=0
job_args=
manifest=$here/manifest.txt
job=org.ntfs-macos.ntfsmacd
right=org.ntfs-macos.journal-modify
plist=/Library/LaunchDaemons/$job.plist
sock=/var/run/ntfs-macos/ntfsmacd.sock

while [ $# -gt 0 ]; do
	case "$1" in
	--deps) [ $# -ge 2 ] || { usage; die "--deps needs a directory" 2; }; deps=$2; shift ;;
	--build-dir) [ $# -ge 2 ] || { usage; die "--build-dir needs a directory" 2; }; build=$2; shift ;;
	--jobs) [ $# -ge 2 ] || { usage; die "--jobs needs a number" 2; }; jobs=$2; shift ;;
	--no-build) do_build=0 ;;
	--no-load) do_load=0 ;;
	--allow-seams) allow_seams=1 ;;
	--allow-downgrade) allow_downgrade=1 ;;
	--job-arg)
		[ $# -ge 2 ] || { usage; die "--job-arg needs a value" 2; }
		case $2 in '' | *[!A-Za-z0-9._=/:,@+-]*) die "--job-arg: only letters, digits and . _ = / : , @ + - are accepted: $2" 2 ;; esac
		job_args="$job_args$2
"
		shift
		;;
	-h | --help) usage; exit 0 ;;
	*) usage; die "unknown option: $1" 2 ;;
	esac
	shift
done
case $jobs in '' | *[!0-9]*) die "--jobs needs a number" 2 ;; esac
case $deps$build in *[[:space:]]*) die "paths with whitespace are not supported" ;; esac

stage=$(mktemp -d "${TMPDIR:-/tmp}/dev-install.XXXXXX")
trap 'rm -rf "$stage"' EXIT
trap 'exit 130' INT TERM HUP

# ---- preflight ----
[ "$(uname -s)" = Darwin ] || die "this installs on macOS only"
[ "$(uname -m)" = arm64 ] || die "the product target is arm64 (ARCHITECTURE.md section 10)"
major=$(sw_vers -productVersion | sed 's/\..*//')
[ "$major" -ge 27 ] 2>/dev/null || die "macOS 27 or newer is required (this is $(sw_vers -productVersion))"
# macFUSE: the check of step 2 of the package's preinstall, the same text (U-PKG-03 keeps both equal)
refuse() { die "$1"; }
fs_dir=/Library/Filesystems
ext_dir=/Library/Extensions
macfuse=$fs_dir/macfuse.fs
# NTFSMAC_MACFUSE_MIN_* of src/daemon/internal.h (U-PKG-03 keeps them equal)
min_major=5
min_minor=5
min_patch=0
if [ -L "$macfuse" ] || [ ! -d "$macfuse" ]; then
	refuse "macFUSE is not installed ($macfuse is missing). Install macFUSE $min_major.$min_minor.$min_patch or newer from https://macfuse.github.io and turn its file system extension on in System Settings, then run this installer again. ntfs-macos does not include macFUSE."
fi
fv=$(/usr/bin/plutil -extract CFBundleShortVersionString raw -o - "$macfuse/Contents/Info.plist" 2>/dev/null) ||
	fv=$(/usr/bin/plutil -extract CFBundleVersion raw -o - "$macfuse/Contents/Info.plist" 2>/dev/null) || fv=
# "5.5.0", "5.5" or "5.5.1-beta" as the daemon reads it: the text after the digits is ignored
fv_num=$(/usr/bin/printf '%s\n' "$fv" | /usr/bin/sed -n 's/^\([0-9][0-9]*\(\.[0-9][0-9]*\)\{0,2\}\).*/\1/p')
[ -n "$fv_num" ] || refuse "cannot read the version of macFUSE ($macfuse/Contents/Info.plist); reinstall macFUSE $min_major.$min_minor.$min_patch or newer"
if ! /usr/bin/printf '%s\n' "$fv_num" | /usr/bin/awk -F. -v a="$min_major" -v b="$min_minor" -v c="$min_patch" \
	'{ x = $1 * 1000000 + $2 * 1000 + $3; exit (x >= a * 1000000 + b * 1000 + c) ? 0 : 1 }'; then
	refuse "macFUSE $fv is too old; ntfs-macos needs macFUSE $min_major.$min_minor.$min_patch or newer. Update macFUSE, then run this installer again."
fi
# Another NTFS driver: a warning, not the refusal of preinstall, because a developer can have a reason.
# conflict NAME: the kind of driver a bundle name in /Library/Filesystems is, empty when it is none; the
# same text as in preinstall
conflict() {
	_n=$(/usr/bin/printf '%s' "$1" | /usr/bin/tr '[:upper:]' '[:lower:]')
	case $_n in
	'') ;;
	ufsd_ntfs.fs) /usr/bin/printf 'Paragon NTFS' ;;
	tuxera_ntfs.fs) /usr/bin/printf 'Tuxera NTFS' ;;
	ntfs.fs | ntfsmac*) ;;
	*ntfs*.fs) /usr/bin/printf 'another NTFS driver' ;;
	esac
}
for e in "$fs_dir"/*; do
	k=$(conflict "${e##*/}")
	[ -z "$k" ] || log "WARNING: $k is installed ($e). The ntfs-macos daemon stays passive while it is there and mounts no NTFS volume by itself. Remove it with its own uninstaller to use ntfs-macos."
done
# the check of step 3 of preinstall
for e in "$ext_dir"/*; do
	[ -e "$e" ] || [ -L "$e" ] || continue
	n=$(/usr/bin/printf '%s' "${e##*/}" | /usr/bin/tr '[:upper:]' '[:lower:]')
	case $n in *ntfs*.kext) log "WARNING: an NTFS kernel extension is installed ($e). Two drivers could write to one volume, and the ntfs-macos daemon does not notice this one. Remove it with its own uninstaller." ;; esac
done
for t in codesign install launchctl security plutil pkgutil sudo awk sed strings stat env mktemp; do
	command -v "$t" >/dev/null 2>&1 || die "missing tool: $t"
done
if [ "$do_build" -eq 1 ]; then
	(PATH=$user_path; command -v cmake >/dev/null 2>&1) || die "missing tool: cmake"
fi
if [ "$(id -u)" -eq 0 ] && [ "$do_build" -eq 1 ]; then
	die "run as your own user, not as root (the install steps call sudo); --no-build allows root"
fi
[ -f "$manifest" ] || die "manifest not found: $manifest"

priv() { if [ "$(id -u)" -eq 0 ]; then "$@"; else sudo "$@"; fi; }
[ "$(id -u)" -eq 0 ] || sudo -n true 2>/dev/null || sudo -v || die "sudo is needed for the install"

# ---- the paths the manifest may name: the same list as uninstall.sh ----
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

# lib_root_only FILE (T-M7-50): 0 when only root can replace the library FILE that a program loads
# (the worker loads macFUSE's libfuse for every NTFS volume). The directory of FILE passes
# root_only_chain, and FILE is either a regular file owned by root, not writable by group or
# others and without an access control entry that allows anything, or a symbolic link whose
# target is an absolute path or a bare name in the same directory, whose target's directory passes
# root_only_chain and whose target is such a regular file. No other link is followed (a link to a
# link fails). The same text in packaging/scripts/preinstall and packaging/dev-install.sh (U-PKG-08
# keeps them equal). On failure ro_bad is the component that failed and ro_why the reason.
lib_root_only() {
	lr_d=${1%/*}
	[ -n "$lr_d" ] || lr_d=/
	root_only_chain "$lr_d" || return 1
	lr_f=$1
	if [ -L "$lr_f" ]; then
		lr_t=$(/usr/bin/readlink "$lr_f") || { ro_bad=$lr_f; ro_why='cannot be read'; return 1; }
		case $lr_t in
		/*) lr_f=$lr_t ;;
		'' | */* | '.' | '..') ro_bad=$lr_f; ro_why='is a symbolic link to a relative path that is not a name in its own directory'; return 1 ;;
		*) lr_f=$lr_d/$lr_t ;;
		esac
		lr_d=${lr_f%/*}
		[ -n "$lr_d" ] || lr_d=/
		root_only_chain "$lr_d" || return 1
		if [ -L "$lr_f" ]; then ro_bad=$lr_f; ro_why='is a symbolic link (a link to a link is not followed)'; return 1; fi
	fi
	if [ ! -f "$lr_f" ]; then ro_bad=$lr_f; ro_why='is not a regular file'; return 1; fi
	lr_st=$(/usr/bin/stat -f '%Su %Lp' "$lr_f") || { ro_bad=$lr_f; ro_why='cannot be read'; return 1; }
	if [ "${lr_st% *}" != root ] || [ $((0${lr_st#* } & 022)) -ne 0 ]; then
		ro_bad=$lr_f
		ro_why="is owned by ${lr_st% *} with mode ${lr_st#* }"
		return 1
	fi
	lr_acl=$(/bin/ls -lde "$lr_f") || { ro_bad=$lr_f; ro_why='cannot be read'; return 1; }
	case $lr_acl in
	*"
"*" allow "*)
		ro_bad=$lr_f
		ro_why='has an access control entry that allows changes to it (ls -le shows it)'
		return 1
		;;
	esac
	return 0
}

# vol_umount MOUNTPOINT: the plain unmount that release_volumes calls, with the rights of priv
# (this script runs as the user)
vol_umount() { priv /sbin/umount "$1"; }
# vol_run COMMAND...: a command that reads the root-only session journal of the daemon, with the
# rights of priv
vol_run() { priv "$@"; }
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

entries=
nl='
'
n=0
while read -r kind mode owner group path || [ -n "$kind" ]; do
	n=$((n + 1))
	case $kind in '' | '#'*) continue ;; esac
	[ -n "$path" ] || die "$manifest:$n: malformed entry"
	case $kind in dir | file | statedir | statefile | right | link) ;; *) die "$manifest:$n: unknown entry type: $kind" ;; esac
	[ "$kind" = right ] || case $path in /*) ;; *) die "$manifest:$n: path is not absolute: $path" ;; esac
	case $path in *..* | *//* | */ | *[[:cntrl:]]*) die "$manifest:$n: refusing path: $path" ;; esac
	allowed "$kind" "$path" || die "$manifest:$n: refusing $kind outside the paths of ntfs-macos: $path"
	case $kind in
	dir | file)
		# no setuid, setgid or sticky bit (first digit 0), root:wheel only
		case $mode in 0[0-7][0-7][0-7]) ;; *) die "$manifest:$n: bad mode (setuid, setgid and sticky are refused): $mode" ;; esac
		{ [ "$owner" = root ] && [ "$group" = wheel ]; } || die "$manifest:$n: owner and group must be root wheel: $path"
		;;
	esac
	# Root runs or reads every dir and file: every directory above it must be a real directory that
	# only root can change, walked from / down without following a symbolic link (M6-F01). A
	# user-owned /usr/local/libexec (an old Homebrew, a `chown -R`), or a link there in a user-owned
	# /usr/local, would let a user process rename the directory and plant a binary. The optional
	# link is checked when it is made (step 6).
	case $kind in
	right | link) ;;
	*)
		an=${path%/*}
		# /var is the system's own link to private/var (the state entries): checked at its real path
		case $an in
		/var | /var/*)
			if [ "$(readlink /var)" = private/var ]; then an=/private$an; fi
			;;
		esac
		if ! root_only_chain "$an"; then
			die "the directory $(ro_show "$ro_bad") above $(ro_show "$path") $ro_why. Every directory above a path that this installs must be a real directory (not a symbolic link), owned by root and not writable by group or others, or a user could plant a program that runs as root. Replace a symbolic link by a real directory, or give the directory to root and remove the write permission of group and others, then run this again."
		fi
		;;
	esac
	entries="$entries$kind $mode $owner $group $path$nl"
done <"$manifest"
# The worker loads macFUSE's library for every NTFS volume, so only root may be able to replace it
# (T-M7-50, the check of step 2 of the package's preinstall).
libfuse=/usr/local/lib/libfuse.2.dylib
[ -f "$libfuse" ] || die "macFUSE $fv is installed but its library $libfuse is missing; reinstall macFUSE"
if ! lib_root_only "$libfuse"; then
	die "the macFUSE library $(ro_show "$libfuse") is not root-only: $(ro_show "$ro_bad") $ro_why. The ntfs-macos worker loads this library for every NTFS volume, so the library and every directory above it must be owned by root and not writable by group or others, with no symbolic link on the way (the library itself may be a link to an absolute path or to a name in its own directory, whose directory and file pass the same test); otherwise another user could replace the code that runs for every NTFS volume. Homebrew is a common cause: when it installs or updates macFUSE it makes you the owner of /usr/local/lib. Give the directory to root and remove the write permission of group and others, then run this again. The command is in docs/INSTALL.md, \"If the installer refuses\"."
fi

# ---- no downgrade (T-M7-48, owner decision 2026-12-10): the check of step 6 of preinstall ----
# Before anything is built or changed, this checkout's version is compared with the installed one:
# the receipt org.ntfs-macos.pkg.v2 of a package install and the installed BUILD-INFO (written by
# a package or by this script, which leaves the receipt as it is) are both read, and the newer
# readable one decides. An older ntfs-macos does not read the session journal that a newer one
# wrote, so it could mount read/write a volume that was left open. --allow-downgrade installs it
# anyway. An installed version that cannot be read is named and not compared.
pkg_id=org.ntfs-macos.pkg.v2
build_info='/Library/Application Support/ntfs-macos/doc/BUILD-INFO'
version=$(sed -n 's/^project(ntfs-macos VERSION \([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt")

# ver_older A B: 0 when version A is older than version B, 1 when it is not, 2 when either is not
# 1 to 4 numbers separated by dots (a missing number counts as 0, so 0.1 equals 0.1.0)
ver_older() {
	/usr/bin/awk -v a="$1" -v b="$2" 'function ok(v,  n, i, c) {
		if (v !~ /^[0-9]+(\.[0-9]+)*$/) return 0
		n = split(v, c, ".")
		if (n > 4) return 0
		for (i = 1; i <= n; i++) if (length(c[i]) > 9) return 0
		return 1
	}
	BEGIN {
		if (!ok(a) || !ok(b)) exit 2
		na = split(a, x, "."); nb = split(b, y, ".")
		for (i = 1; i <= 4; i++) {
			p = (i <= na) ? x[i] + 0 : 0; q = (i <= nb) ? y[i] + 0 : 0
			if (p < q) exit 0
			if (p > q) exit 1
		}
		exit 1
	}'
}

# installed_pick R_VER B_VER (T-M7-48, owner decision 2026-12-10): the installed version that the
# downgrade check compares. R_VER is the version of the receipt $pkg_id, B_VER that of the
# installed BUILD-INFO; an empty one is absent. Sets inst_ver, inst_from (empty when both are
# absent: nothing is compared) and inst_note (a line for the log, or empty). The newer readable
# one decides, the receipt when both are equal, and inst_from then names both; a value that
# ver_older cannot read decides only when no other is readable (inst_note names it otherwise), so
# that "cannot be read" is logged and nothing is compared. Only a readable value is put into
# inst_from. The same text in packaging/scripts/preinstall and packaging/dev-install.sh (U-PKG-14
# keeps them equal).
installed_pick() {
	inst_ver=
	inst_from=
	inst_note=
	ip_r=
	ip_b=
	if [ -n "$1" ]; then ver_older "$1" 0 && ip_r=1 || ip_r=$?; fi
	if [ -n "$2" ]; then ver_older "$2" 0 && ip_b=1 || ip_b=$?; fi
	case $ip_r/$ip_b in
	/) ;;
	?/) inst_ver=$1; inst_from="the receipt $pkg_id" ;;
	/?) inst_ver=$2; inst_from="the installed BUILD-INFO" ;;
	1/1)
		if ver_older "$1" "$2"; then
			inst_ver=$2; inst_from="the installed BUILD-INFO; the receipt $pkg_id says $1"
		else
			inst_ver=$1; inst_from="the receipt $pkg_id; the installed BUILD-INFO says $2"
		fi
		;;
	2/1) inst_ver=$2; inst_from="the installed BUILD-INFO"; inst_note="the version in the receipt $pkg_id cannot be read; the installed BUILD-INFO decides" ;;
	1/2) inst_ver=$1; inst_from="the receipt $pkg_id"; inst_note="the version in the installed BUILD-INFO cannot be read; the receipt $pkg_id decides" ;;
	*) inst_ver=$1; inst_from="the receipt $pkg_id and the installed BUILD-INFO" ;;
	esac
}

ver_older "$version" 0 && rc_v=0 || rc_v=$?
if [ "$rc_v" -eq 2 ]; then
	[ "$allow_downgrade" -eq 1 ] || die "the version of this checkout cannot be read from $root/CMakeLists.txt ('$version'), so it cannot be compared with the installed one; run again with --allow-downgrade to install it anyway"
	log "WARNING: --allow-downgrade: the version of this checkout cannot be read; it is not compared with the installed one"
fi
r_ver=
if pkgutil --pkg-info "$pkg_id" >/dev/null 2>&1; then
	r_ver=$(pkgutil --pkg-info "$pkg_id" | sed -n 's/^version: //p' | head -n 1)
	[ -n "$r_ver" ] || r_ver=none
fi
b_ver=
if [ -f "$build_info" ] && [ ! -L "$build_info" ] && [ "$(stat -f %Su "$build_info")" = root ] &&
	root_only_dir "${build_info%/*}"; then
	b_ver=$(sed -n 's/^version[[:space:]][[:space:]]*//p' "$build_info" | head -n 1)
	[ -n "$b_ver" ] || b_ver=none
fi
installed_pick "$r_ver" "$b_ver"
if [ -n "$inst_from" ] && [ "$rc_v" -ne 2 ]; then
	[ -z "$inst_note" ] || log "$inst_note"
	ver_older "$version" "$inst_ver" && rc_v=0 || rc_v=$?
	case $rc_v in
	0)
		[ "$allow_downgrade" -eq 1 ] || die "this checkout is ntfs-macos $version, older than the installed $inst_ver ($inst_from). A downgrade is refused: an older ntfs-macos does not read the session journal that a newer one wrote, so it could mount read/write a volume that was left open. Nothing was built or changed. Install from a checkout of version $inst_ver or newer, or run again with --allow-downgrade to install it anyway (then check every NTFS volume that was left open with Windows chkdsk before you attach it)."
		# What decides afterwards (T-M7-71): this script leaves the receipt as it is and writes a new
		# BUILD-INFO with $version, so $inst_ver stays recorded only when the receipt gave it; else
		# the receipt decides when it is readable and newer than $version, and $version otherwise.
		case $inst_from in
		"the receipt "*)
			log "WARNING: --allow-downgrade: installing ntfs-macos $version over the newer installed $inst_ver ($inst_from). The receipt keeps $inst_ver, so it still decides afterwards: a later run of this checkout needs --allow-downgrade again, and a package older than $inst_ver is refused, until you uninstall (uninstall.sh) or install version $inst_ver or newer"
			;;
		*)
			if [ -n "$r_ver" ] && ver_older "$version" "$r_ver"; then
				log "WARNING: --allow-downgrade: installing ntfs-macos $version over the newer installed $inst_ver ($inst_from). The new BUILD-INFO says $version, so $inst_ver is no longer recorded: afterwards the receipt $pkg_id ($r_ver) decides. A later run of this checkout needs --allow-downgrade again and a package older than $r_ver is refused, but a package of $r_ver or newer that is older than $inst_ver is not refused"
			else
				log "WARNING: --allow-downgrade: installing ntfs-macos $version over the newer installed $inst_ver ($inst_from). The new BUILD-INFO says $version, so $inst_ver is no longer recorded: afterwards only $version is compared, and a later install of a version older than $inst_ver (but not older than $version) is not refused"
			fi
			;;
		esac
		;;
	2) log "the installed version ($inst_from) cannot be read; it is not compared with $version" ;;
	*) log "installed version $inst_ver ($inst_from); this checkout is $version" ;;
	esac
fi

# ---- 1. NTFS-3G (worker and ntfsprogs) ----
# always called when building is allowed: a prefix that another build filled is built again (its
# prefix stamp differs, T-M7-44); nothing is done when it is up to date
if [ "$do_build" -eq 1 ]; then
	log "building NTFS-3G (external FUSE) into $deps"
	env PATH="$user_path" sh "$root/scripts/build-ntfs3g.sh" --fuse external --jobs "$jobs" --prefix "$deps" --build-dir "$root/build/ntfs-3g-dev"
fi
[ -x "$deps/bin/ntfs-3g" ] || die "no NTFS-3G in $deps (run without --no-build)"

# ---- 2. the product build: no test seams ----
if [ "$do_build" -eq 1 ]; then
	log "configuring the product build in $build"
	if (PATH=$user_path; command -v ninja >/dev/null 2>&1); then
		env PATH="$user_path" PKG_CONFIG_PATH="$deps/lib/pkgconfig" cmake -S "$root" --preset product -B "$build"
	else
		# the options of the `product` preset in CMakePresets.json
		env PATH="$user_path" PKG_CONFIG_PATH="$deps/lib/pkgconfig" cmake -S "$root" -B "$build" -G "Unix Makefiles" \
			-DCMAKE_BUILD_TYPE=Release -DNTFSMAC_TEST_SEAMS=OFF -DNTFSMAC_AUTHZ_FALLBACK_ROOT=ON
	fi
	log "building"
	env PATH="$user_path" cmake --build "$build" --parallel "$jobs" --target ntfsmacd ntfsmac ntfsmac-probe ntfsmac-volmark
fi
if [ "$allow_seams" -eq 0 ]; then
	for v in NTFSMAC_TEST_SEAMS NTFSMAC_AUTHZ_FALLBACK_ROOT; do
		want=OFF
		[ "$v" = NTFSMAC_AUTHZ_FALLBACK_ROOT ] && want=ON
		grep -q "^$v:BOOL=$want\$" "$build/CMakeCache.txt" 2>/dev/null || die "$build is not a product build ($v is not $want); use the preset product"
	done
else
	log "WARNING: --allow-seams: this is a test install, not a product install"
fi
bin_daemon=$build/src/daemon/ntfsmacd
bin_cli=$build/src/cli/ntfsmac
bin_probe=$build/src/probe/ntfsmac-probe
bin_volmark=$build/src/volmark/ntfsmac-volmark
for f in "$bin_daemon" "$bin_cli" "$bin_probe" "$bin_volmark"; do
	[ -x "$f" ] || die "not built: $f"
done
# Two checks that do not trust the cache file: the strings of the binary, and its own usage text
# (the test seams add options to the usage line; `--bogus` makes the daemon print it and exit 2
# before it does anything else).
if [ "$allow_seams" -eq 0 ]; then
	strings "$bin_daemon" >"$stage/daemon.strings" || die "strings failed on $bin_daemon"
	[ -s "$stage/daemon.strings" ] || die "no strings in $bin_daemon"
	if grep -q -e '--console-uid' -e '--child-log' -e '--journal-dir' "$stage/daemon.strings"; then
		die "$bin_daemon contains test seams (--console-uid, --child-log or --journal-dir); build with the preset product"
	fi
	"$bin_daemon" --bogus >"$stage/daemon.usage" 2>&1 || true
	grep -q '^usage: ntfsmacd' "$stage/daemon.usage" || die "$bin_daemon printed no usage line for --bogus; cannot tell whether it has test seams"
	if grep -q -e '--console-uid' -e '--child-log' -e '--journal-dir' -e '--socket' -e '--no-marker' "$stage/daemon.usage"; then
		die "$bin_daemon lists test seams in its usage line; build with the preset product"
	fi
fi

# ---- 3. stage what is generated ----

# The privileged XPC service accepts only the CLI this build produced (ADR-019 check 3): signed ad
# hoc with the hardened runtime, and its cdhash is the recorded requirement.
cp "$bin_cli" "$stage/ntfsmac"
codesign --force -s - -o runtime "$stage/ntfsmac" >/dev/null 2>&1 || die "codesign of the CLI failed"
hash=$(codesign -d -vvv "$stage/ntfsmac" 2>&1 | sed -n 's/^CDHash=//p')
[ -n "$hash" ] || die "no cdhash for the CLI"
printf 'cdhash H"%s"\n' "$hash" >"$stage/cli-requirement"

ntfs3g_ver=$(awk '$1 == "ntfs-3g" { print $2 }' "$root/third_party/deps.lock")
{
	printf 'install      developer install (packaging/dev-install.sh)\n'
	printf 'version      %s\n' "${version:-unknown}"
	printf 'source       %s\n' "$(git -C "$root" rev-parse HEAD 2>/dev/null || echo unknown)"
	printf 'built        %s\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
	printf 'build-host   macOS %s %s\n' "$(sw_vers -productVersion)" "$(uname -m)"
	printf 'ntfs-3g      %s (patch series third_party/patches/ntfs-3g)\n' "${ntfs3g_ver:-unknown}"
	if [ "$allow_seams" -eq 0 ]; then
		printf 'preset       product (no test seams)\n'
	else
		printf 'preset       test build (--allow-seams)\n'
	fi
	printf 'cli          ad-hoc signature, hardened runtime, cdhash %s\n' "$hash"
} >"$stage/BUILD-INFO"

# the right as ADR-019 and U17 define it: its own definition, class user, group admin, not shared,
# timeout 0 (a pointer to the built-in rule would inherit its timeout)
cat >"$stage/right.plist" <<'EOF'
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
	<key>class</key><string>user</string>
	<key>comment</key><string>Clear a session journal entry or repair an NTFS volume with ntfsmac.</string>
	<key>group</key><string>admin</string>
	<key>shared</key><false/>
	<key>timeout</key><integer>0</integer>
	<key>authenticate-user</key><true/>
	<key>version</key><integer>1</integer>
</dict></plist>
EOF

# the job plist: the shipped file, or with the --job-arg values after the program path
job_plist=$root/integration/launchd/$job.plist
if [ -n "$job_args" ]; then
	extra=
	while IFS= read -r a; do
		[ -n "$a" ] && extra="$extra<string>$a</string>"
	done <<EOF
$job_args
EOF
	sed "s|<string>/usr/local/libexec/ntfs-macos/ntfsmacd</string>|&$extra|" "$job_plist" >"$stage/job.plist"
	cmp -s "$job_plist" "$stage/job.plist" && die "could not add the job arguments to the plist"
	job_plist=$stage/job.plist
fi

find_tool() { # name: the NTFS-3G tool in the deps prefix
	for d in "$deps/bin" "$deps/sbin"; do
		[ -x "$d/$1" ] && { printf '%s\n' "$d/$1"; return 0; }
	done
	return 1
}

source_of() { # installed path: where the file comes from
	case $1 in
	/usr/local/libexec/ntfs-macos/ntfsmacd) echo "$bin_daemon" ;;
	/usr/local/libexec/ntfs-macos/ntfsmac-worker) echo "$deps/bin/ntfs-3g" ;;
	/usr/local/libexec/ntfs-macos/ntfsmac-probe) echo "$bin_probe" ;;
	/usr/local/libexec/ntfs-macos/ntfsmac-volmark) echo "$bin_volmark" ;;
	/usr/local/libexec/ntfs-macos/mkntfs | /usr/local/libexec/ntfs-macos/ntfsfix | /usr/local/libexec/ntfs-macos/ntfsinfo | /usr/local/libexec/ntfs-macos/ntfslabel)
		find_tool "${1##*/}" ;;
	/usr/local/libexec/ntfs-macos/uninstall.sh) echo "$here/uninstall.sh" ;;
	/usr/local/libexec/ntfs-macos/manifest.txt) echo "$manifest" ;;
	/usr/local/libexec/ntfs-macos/ntfsmac) echo "$stage/ntfsmac" ;;
	"/Library/Application Support/ntfs-macos/cli-requirement") echo "$stage/cli-requirement" ;;
	"/Library/Application Support/ntfs-macos/sandbox/"*.sb) echo "$root/integration/sandbox/${1##*/}" ;;
	"/Library/LaunchDaemons/$job.plist") echo "$job_plist" ;;
	"/Library/Application Support/ntfs-macos/doc/COPYING") echo "$root/COPYING" ;;
	"/Library/Application Support/ntfs-macos/doc/Unicode-3.0.txt") echo "$root/LICENSES/Unicode-3.0.txt" ;;
	"/Library/Application Support/ntfs-macos/doc/README.md") echo "$root/README.md" ;;
	"/Library/Application Support/ntfs-macos/doc/BUILD-INFO") echo "$stage/BUILD-INFO" ;;
	"/Library/Application Support/ntfs-macos/ntfs-macos.app/"*) echo "$build/app/ntfs-macos.app${1#"/Library/Application Support/ntfs-macos/ntfs-macos.app"}" ;;
	*) return 1 ;;
	esac
}

[ "$do_build" -eq 0 ] && [ -d "$build/app/ntfs-macos.app" ] || sh "$root/app/build-app.sh" "$build" "$build/app" || die "the Mac app could not be built"

# every file of the manifest must have a source before anything is changed
while read -r kind mode owner group path || [ -n "$kind" ]; do
	[ "$kind" = file ] || continue
	src=$(source_of "$path") || die "the installer has no source for $path (manifest and installer out of step)"
	[ -f "$src" ] || die "source of $path is missing: $src"
done <<EOF
$entries
EOF

# Refuse the test-only fault layer (patch 0004, --enable-faultio; T-M7-44) in the library of the
# deps prefix and in every program that goes to /usr/local/libexec/ntfs-macos, before anything is
# changed, with --no-build too
set -- "$deps/lib/libntfs-3g.a"
while read -r kind mode owner group path || [ -n "$kind" ]; do
	[ "$kind" = file ] || continue
	case $path in
	/usr/local/libexec/ntfs-macos/uninstall.sh | /usr/local/libexec/ntfs-macos/manifest.txt) ;;
	/usr/local/libexec/ntfs-macos/*) set -- "$@" "$(source_of "$path")" ;;
	esac
done <<EOF
$entries
EOF
sh "$here/faultio-check.sh" "$@" || die "the engine carries the test-only fault layer (--enable-faultio), or a file is missing or cannot be read (faultio-check.sh above names it); nothing was changed"

# ---- 4. stop an earlier install, then install ----
# The NTFS volumes that the job's workers serve are unmounted first, each by a plain unmount
# (release_volumes, T-M7-26): a volume in use stops the install with nothing changed. After each
# unmount the stop waits until the worker has exited and, for a read/write mount, the session
# journal entry of its device is gone (read through priv; if that fails, a note says so and only
# the worker is waited for). ps shows the arguments of the workers that run as this user, the
# console user; a worker of another user shows only as "(ntfsmac-worker)", and unmatched_workers
# makes that refuse the install as a volume in use (T-M7-63).
if launchctl print "system/$job" >/dev/null 2>&1; then
	release_volumes && vm_rc=0 || vm_rc=$?
	vm_each_note log
	[ "$vm_rc" -ne 2 ] || die "cannot list the running processes or the mount table (/bin/ps or /sbin/mount failed); nothing was changed"
	[ "$vm_rc" -eq 0 ] || die "$(vm_why) Nothing was installed or removed and the daemon is still running."
	[ -z "$vm_freed" ] || log "unmounted the idle NTFS volumes $(vm_show "$vm_freed")"
	log "booting out the loaded job $job"
	# The time stamp of sudo can end during the build. A refused sudo is not an error of bootout.
	priv true || die "sudo is needed to stop the daemon $job. It was not asked to stop, and no file was installed or removed."
	# The rule of preinstall, postinstall and uninstall.sh: the status of bootout does not decide (it can
	# be an error while the daemon still ends its work, up to 60 s); the job must be gone.
	priv launchctl bootout "system/$job" || log "launchctl bootout reported an error; waiting for the job to end"
	i=0
	while launchctl print "system/$job" >/dev/null 2>&1 && [ "$i" -lt 70 ]; do
		sleep 1
		i=$((i + 1))
	done
	if launchctl print "system/$job" >/dev/null 2>&1; then
		die "the running daemon $job was asked to stop but did not stop within 70 s; no file was installed or removed. It may still be stopping or may be stopped now. Unmount the NTFS volumes and run this again; to restart the earlier daemon instead: sudo launchctl bootstrap system $plist"
	fi
fi

# Paths of the earlier layout (the CLI as a file in /usr/local/bin, the documents in
# /usr/local/share/doc/ntfs-macos) that the installed manifest of an earlier install lists: removed
# when their directory is root-only, else left with a note (root does not delete in a directory a
# user can change).
old_manifest=/usr/local/libexec/ntfs-macos/manifest.txt
if [ -f "$old_manifest" ] && [ ! -L "$old_manifest" ] && [ "$(stat -f %Su "$old_manifest")" = root ]; then
	for lp in /usr/local/bin/ntfsmac /usr/local/share/doc/ntfs-macos/COPYING /usr/local/share/doc/ntfs-macos/README.md /usr/local/share/doc/ntfs-macos/BUILD-INFO; do
		grep -q -E "^file[[:space:]]+[0-7]+[[:space:]]+root[[:space:]]+wheel[[:space:]]+$lp\$" "$old_manifest" || continue
		{ [ -f "$lp" ] && [ ! -L "$lp" ]; } || continue
		if root_only_dir "${lp%/*}"; then
			priv rm -f "$lp"
			log "removed $lp (earlier layout)"
		else
			log "NOTE: left $lp of the earlier layout: ${lp%/*} is not root-only; remove it yourself"
		fi
	done
	if root_only_dir /usr/local/share/doc/ntfs-macos; then priv rmdir /usr/local/share/doc/ntfs-macos 2>/dev/null || true; fi
fi

log "installing the files of $(basename "$manifest")"
while read -r kind mode owner group path || [ -n "$kind" ]; do
	case $kind in
	dir)
		[ ! -L "$path" ] || die "$path is a symbolic link; remove it first"
		priv install -d -m "$mode" -o "$owner" -g "$group" "$path"
		;;
	file)
		src=$(source_of "$path")
		priv install -m "$mode" -o "$owner" -g "$group" "$src" "$path"
		;;
	esac
done <<EOF
$entries
EOF

# ---- 5. the authorization right (ADR-019) ----
log "installing the authorization right $right"
priv security authorizationdb write "$right" <"$stage/right.plist" >/dev/null 2>&1 || die "could not install the right $right"
priv security authorizationdb read "$right" >"$stage/right.read" 2>/dev/null || die "cannot read back the right $right"
for kv in class=user group=admin shared=false timeout=0; do
	got=$(plutil -extract "${kv%%=*}" raw -o - "$stage/right.read" 2>/dev/null || true)
	[ "$got" = "${kv#*=}" ] || die "the stored right $right has ${kv%%=*}='$got', not '${kv#*=}'"
done
# what the daemon also requires (ctl_sys.c real_right_definition): no `rule`, `allow-root` and
# `session-owner` absent or false, `authenticate-user` absent or true
if plutil -extract rule raw -o - "$stage/right.read" >/dev/null 2>&1; then die "the stored right $right has a rule key"; fi
for kv in allow-root=false session-owner=false authenticate-user=true; do
	got=$(plutil -extract "${kv%%=*}" raw -o - "$stage/right.read" 2>/dev/null || true)
	[ -z "$got" ] || [ "$got" = "${kv#*=}" ] || die "the stored right $right has ${kv%%=*}='$got', not '${kv#*=}'"
done

# ---- 6. the convenience link /usr/local/bin/ntfsmac (manifest kind `link`) ----
link=/usr/local/bin/ntfsmac
target=/usr/local/libexec/ntfs-macos/ntfsmac
if root_only_dir /usr/local/bin; then
	if [ -L "$link" ]; then
		if [ "$(readlink "$link")" = "$target" ]; then
			log "the link $link -> $target is in place"
		else
			log "NOTE: $link points to $(ro_show "$(readlink "$link")"), not to $target; left as it is"
		fi
	elif [ -e "$link" ]; then
		log "NOTE: $link exists and is not ours; left as it is. Run the CLI as $target"
	else
		priv ln -s "$target" "$link"
		log "linked $link -> $target"
	fi
else
	log "NOTE: /usr/local/bin is missing or not root-only (a Homebrew directory?): no link. Run the CLI as $target, or add /usr/local/libexec/ntfs-macos to PATH"
fi

# the link to the Mac app (ADR-033)
link=/Applications/ntfs-macos.app
target="/Library/Application Support/ntfs-macos/ntfs-macos.app"
if [ -L "$link" ] && [ "$(readlink "$link")" = "$target" ]; then
	log "the link $link is in place"
elif [ -e "$link" ] || [ -L "$link" ]; then
	log "NOTE: $link exists and is not ours; left as it is. The app is $target"
else
	priv ln -shn "$target" "$link"
	log "linked $link"
fi

# ---- 7. the launchd job ----
if [ "$do_load" -eq 1 ]; then
	plutil -lint "$plist" >/dev/null || die "the installed plist is not valid"
	log "loading $job"
	priv launchctl bootstrap system "$plist" || die "launchctl bootstrap failed"
	i=0
	while [ ! -S "$sock" ] && [ "$i" -lt 30 ]; do sleep 1; i=$((i + 1)); done
	if [ -S "$sock" ]; then
		log "the daemon is up ($sock)"
	else
		log "WARNING: no control socket after 30 s; see /var/log/ntfsmacd.log"
		priv tail -n 20 /var/log/ntfsmacd.log 2>/dev/null || true
	fi
else
	log "the job is not loaded (--no-load): sudo launchctl bootstrap system $plist"
fi

log "done. Check it with: $target doctor"
log "remove it with:     sudo /usr/local/libexec/ntfs-macos/uninstall.sh"
