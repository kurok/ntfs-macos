#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# T-M6-01: the part of pkg_release_vm.sh that runs inside a fresh clone of the golden VM, as the
# guest user (passwordless sudo). Usage: pkg_release_vm_guest.sh DIR, where DIR/pkg holds the
# built package (ntfs-macos-*.pkg) and DIR/tree the files of the source tree that the checks
# compare with (packaging/manifest.txt, packaging/uninstall.sh, packaging/payload-check.sh,
# integration/launchd/*.plist). The fixture clean-64m-4k is attached to the guest as a disk.
# Everything here changes only the guest; mounts are made by the installed daemon, always with
# norecover.
#
# I-PKG-03: `installer -pkg` of the package with the quarantine attribute set (a NOTE says whether
#           the command-line installer accepts it; if not, it is installed without the attribute)
#           installs; `pkgutil --files org.ntfs-macos.pkg.v2` agrees with the manifest;
#           every dir and file of the manifest is there with its owner, group and mode and nothing
#           else is below the owned directories; the installed manifest, uninstaller and plist are
#           the tree's; the daemon has no test seams; the recorded requirement is the cdhash of
#           the installed CLI /usr/local/libexec/ntfs-macos/ntfsmac (written by postinstall) and the
#           CLI has the hardened runtime; postinstall made the link /usr/local/bin/ntfsmac; the
#           right reads back as defined; the job is loaded and the daemon serves its socket and
#           XPC service; every installed program runs; `ntfsmac doctor` is green; the privileged
#           door answers the installed CLI; the fixture volume is attached and mounted rw by the
#           daemon with norecover (no recover, no remove_hiberfile), a file written there reads
#           back, `ntfsmac unmount` and `ntfsmac mount` work; the shared parent directories keep
#           their owner and mode; installing the package again (an upgrade of our own install,
#           with the volume mounted) passes the preflight, gives the same state and mounts the
#           volume again (preinstall unmounts the idle volume itself before it stops the daemon).
#           T-M7-50: NOTE lines record the form of /usr/local/lib/libfuse.2.dylib (ls -l, and the
#           link target if it is a link), and the root-only check of preinstall accepted it.
# I-PKG-09: (T-M7-22, owner decision 2026-12-02) the read-only automount setting survives an
#           upgrade. With the volume unmounted, `--automount-mode=ro` is added to the installed
#           plist (plutil -insert) and the job reloaded: the volume attaches read-only. Installing
#           the package again exits 0, preinstall logs "kept the read-only automount setting",
#           /var/db/ntfs-macos/automount-mode holds ro (root, 0644), the installed plist is the
#           shipped one again, the daemon log names the mode ro from the file, the volume attaches
#           read-only with no session journal entry, and `ntfsmac mount` then mounts it rw with
#           norecover (so its probe found no dirty flag: a dirty flag would make it ro). A third
#           install keeps the file and the volume attaches read-only again. With the file removed
#           and the daemon restarted, the volume attaches rw (the default) for I-PKG-08.
# I-PKG-08: (T-M7-26) with a writer that keeps a file open on the volume, mounted rw by the daemon:
#           `installer -pkg` again is refused, its log names the volume in use, and the daemon
#           pid, the worker pid, the rw mount, the session journal entry and the installed set are
#           unchanged; `uninstall.sh --dry-run` names the volume it would unmount, and the installed
#           uninstall.sh exits 1 with the same reason and the same state. After the writer ends the
#           install exits 0, the new daemon mounts the volume rw again, and after `ntfsmac unmount`
#           no open journal entry is left (then it is mounted again for I-PKG-04).
#           T-M7-63: the volume is relabelled with the installed ntfslabel to Café in NFC, then to
#           Q + U+0307 (no precomposed form; NTFS-3G for macOS stores labels in NFC, so an NFD
#           label cannot be written here), and mounted again; the relabel is checked through the
#           mount table and `ntfsmac list`. NOTE lines give the bytes of the worker's mount point
#           under `ps` in en_US.UTF-8 and in the C locale and of the mount table. For NFC the
#           en_US.UTF-8 bytes equal the mount table's, an install with the volume idle unmounts it
#           itself and the new daemon mounts it again, and with a writer on it the install and
#           uninstall.sh are refused with the volume named, the daemon pid unchanged and the volume
#           mounted; Q + U+0307 the same when its bytes match, else the idle install must be
#           refused as a worker that cannot be matched (fail closed). Then the label is clean64m4k
#           again.
# I-PKG-04: the installed packaging/uninstall.sh removes it: the job is unloaded, no macFUSE mount
#           is left, the right is removed, the receipt is forgotten, every dir and file of the
#           manifest is gone (uninstall.sh unmounts the idle volume itself first); nothing else was touched (the non-directory files below /usr/local,
#           /Library/LaunchDaemons, /Library/Filesystems, /Library/Extensions and the support
#           directory equal those before the install; the state is kept, then removed by
#           --purge-state).
#
# Prints PASS, FAIL and NOTE lines; exit 0 only if no FAIL.
# Test script run as the guest user: the output of sudo commands goes to the user's own files on purpose.
# shellcheck disable=SC2024,SC2012,SC2009,SC2015
set -u
# installs and removes the product with sudo: a disposable guest only (H1)
[ "$(/usr/sbin/sysctl -n kern.hv_vmm_present 2>/dev/null)" = 1 ] || { echo "$0: guest only" >&2; exit 2; }
PATH=/opt/homebrew/bin:/usr/local/bin:/sbin:/usr/sbin:/usr/bin:/bin:$PATH
export PATH

d=${1:?directory}
cd "$d" || exit 2
fail=0
LIBEXEC=/usr/local/libexec/ntfs-macos
CLI=$LIBEXEC/ntfsmac
LINK=/usr/local/bin/ntfsmac
DOC="/Library/Application Support/ntfs-macos/doc"
LABEL=org.ntfs-macos.ntfsmacd
PLIST=/Library/LaunchDaemons/$LABEL.plist
RIGHT=org.ntfs-macos.journal-modify
SUPPORT="/Library/Application Support/ntfs-macos"
SOCK=/var/run/ntfs-macos/ntfsmacd.sock
LOG=/var/log/ntfsmacd.log
PKGID=org.ntfs-macos.pkg.v2
MANIFEST=$d/tree/packaging/manifest.txt
VOL=clean64m4k
work=$(cd -P "$(mktemp -d /tmp/pkgrel.XXXXXX)" && pwd)
pkg=$(ls "$d"/pkg/ntfs-macos-*.pkg 2>/dev/null | head -n 1)

pass() { echo "PASS: $*"; }
failf() { echo "FAIL: $*"; fail=$((fail + 1)); }
note() { echo "NOTE: $*"; }
check() { desc=$1; shift; if "$@"; then pass "$desc"; else failf "$desc"; fi; }
nocheck() { desc=$1; shift; if "$@"; then failf "$desc"; else pass "$desc"; fi; }
wait_for() { # SECONDS CMD...
	t=$1; shift; i=0
	while [ "$i" -lt "$t" ]; do
		if "$@" >/dev/null 2>&1; then return 0; fi
		sleep 1; i=$((i + 1))
	done
	return 1
}

job_loaded() { sudo -n launchctl print "system/$LABEL" >/dev/null 2>&1; }
right_key() { sudo -n security authorizationdb read "$RIGHT" 2>/dev/null | plutil -extract "$1" raw -o - - 2>/dev/null || true; }
right_is_ours() { [ "$(right_key class)" = user ] && [ "$(right_key group)" = admin ]; }
manifest_paths() { # KIND...
	awk -v kinds="$*" 'BEGIN { n = split(kinds, k, " "); for (i = 1; i <= n; i++) want[k[i]] = 1 }
		/^[ \t]*(#|$)/ { next }
		{ p = $0; for (i = 0; i < 4; i++) sub(/^[ \t]*[^ \t]+/, "", p); sub(/^[ \t]+/, "", p); sub(/[ \t]+$/, "", p)
		  if ($1 in want) print p }' "$MANIFEST"
}
entries_match() {
	bad=0
	while read -r kind mode owner group path || [ -n "$kind" ]; do
		case $kind in dir | file) ;; *) continue ;; esac
		got=$(stat -f '%Lp %Su %Sg' "$path" 2>/dev/null) || { echo "  missing: $path"; bad=$((bad + 1)); continue; }
		[ "$got" = "${mode#0} $owner $group" ] || { echo "  $path: $got, the manifest says ${mode#0} $owner $group"; bad=$((bad + 1)); }
		case $kind in
		file) { [ -f "$path" ] && [ ! -L "$path" ]; } || { echo "  not a regular file: $path"; bad=$((bad + 1)); } ;;
		dir) { [ -d "$path" ] && [ ! -L "$path" ]; } || { echo "  not a directory: $path"; bad=$((bad + 1)); } ;;
		esac
	done <"$MANIFEST"
	[ "$bad" -eq 0 ]
}
set_equal() {
	manifest_paths dir file | sort >"$work/want.set"
	{
		find "$LIBEXEC" "$SUPPORT" \( -type f -o -type d -o -type l \) -print 2>/dev/null
		ls -d "$PLIST" 2>/dev/null
	} | sort >"$work/have.set"
	cmp -s "$work/want.set" "$work/have.set" && return 0
	diff "$work/want.set" "$work/have.set" | sed 's/^/  /'
	return 1
}
installed_ok() { entries_match && set_equal; }
receipt_ok() {
	pkgutil --files "$PKGID" >"$work/receipt.list" 2>/dev/null || { echo "  no receipt"; return 1; }
	sh tree/packaging/payload-check.sh "$MANIFEST" "$work/receipt.list"
}
# files (not directories) below the places the project writes to, and the shared parents' owner and mode
snapshot() {
	{
		find /usr/local /Library/LaunchDaemons /Library/Filesystems /Library/Extensions "$SUPPORT" /var/db/ntfs-macos -not -type d -print 2>/dev/null
		ls -d "$LOG" 2>/dev/null
	} | sort
}
# every directory below /usr/local and /Library/LaunchDaemons, and the first level of
# /Library/Application Support, with owner, group and mode: the shared parents included, also the
# empty ones (a removed directory is a line that is missing afterwards)
dirsnap() {
	{
		find /usr/local /Library/LaunchDaemons -type d 2>/dev/null
		find "/Library/Application Support" -maxdepth 1 -type d 2>/dev/null
	} | sort | while IFS= read -r p; do printf '%s %s\n' "$p" "$(stat -f '%Su:%Sg %Lp' "$p")"; done
}
# kept_dirs BEFORE AFTER: every directory of BEFORE is in AFTER with the same owner, group and mode
kept_dirs() {
	_miss=$(awk 'NR == FNR { a[$0] = 1; next } !($0 in a) { print "  changed or removed: " $0 }' "$2" "$1")
	[ -z "$_miss" ] && return 0
	echo "$_miss"
	return 1
}

list() { "$CLI" list 2>&1; }
col() { list | awk -v l="$1" -v c="$2" '$2 == l { print $c }'; } # BSD LABEL STATE MOUNT MOUNTPOINT REASON
state_of() { col "$1" 3; }
mount_of() { col "$1" 4; }
bsd_of() { col "$1" 1; }
vol_mounted_rw() { [ "$(state_of $VOL)" = Mounted ] && [ "$(mount_of $VOL)" = rw ] && mount | grep -F "/Volumes/$VOL " | grep -qF macfuse; }
worker_args() { ps -axo args= | grep -F "$LIBEXEC/ntfsmac-worker" | grep -v grep; }
macfuse_mounts() { mount | grep -cF macfuse || true; }
daemon_pid() { sudo -n launchctl print "system/$LABEL" 2>/dev/null | sed -n 's/^[[:space:]]*pid = \([0-9][0-9]*\)$/\1/p' | head -n 1; }
# the open session entries of the journal (not the cleared ones): file name and content
journal_snap() { sudo -n sh -c 'for f in /var/db/ntfs-macos/journal/*; do [ -f "$f" ] || continue; echo "== $f"; cat "$f"; done' 2>/dev/null; }
journal_open() { journal_snap | grep -c '^== ' || true; }
console=$(stat -f %Su /dev/console)

echo "guest: $(sw_vers -productVersion) $(uname -m), user $(id -un) uid $(id -u), console owner $console"
echo "package: ${pkg##*/} ($(stat -f %z "$pkg" 2>/dev/null) bytes); manifest $(grep -cv '^[[:space:]]*\(#\|$\)' "$MANIFEST") entries"
[ -n "$pkg" ] || { failf "no package in $d/pkg"; exit 1; }
[ ! -e "$LIBEXEC" ] && [ ! -e "$LINK" ] && [ ! -e "$PLIST" ] && ! pkgutil --pkg-info "$PKGID" >/dev/null 2>&1 ||
	{ failf "the guest already has an install; use a fresh clone"; exit 1; }
[ "$console" != root ] || note "nobody is logged in at the console: the product daemon cannot start a worker, so the mount checks will fail"
echo "-- macFUSE: $(plutil -extract CFBundleShortVersionString raw -o - /Library/Filesystems/macfuse.fs/Contents/Info.plist 2>/dev/null)"
echo "-- disks"
diskutil list external 2>/dev/null | sed -n '1,12p'
mount | grep -i -e ntfs -e "/Volumes/$VOL" || true
snapshot >"$work/snap.before"
dirsnap >"$work/dirs.before"
note "before the install: $(wc -l <"$work/snap.before" | tr -d ' ') files below /usr/local, the launchd, file system, extension and support directories"

# =====================================================================================
echo "== I-PKG-03: install from the package"
# =====================================================================================
# The package as a browser leaves it: the quarantine attribute on an unsigned package. INSTALL.md
# depends on whether the command-line installer accepts it; the answer is printed as a NOTE and
# the test goes on without the attribute if it does not.
xattr -w com.apple.quarantine "0083;$(printf '%x' "$(date +%s)");Safari;$(uuidgen)" "$pkg"
echo "quarantine attribute on the package: $(xattr -p com.apple.quarantine "$pkg" 2>&1)"
pkgutil --check-signature "$pkg" 2>&1 | sed 's/^/  /'
logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install1.out" 2>&1
rc=$?
cat "$work/install1.out"
if [ "$rc" -eq 0 ]; then
	note "QUARANTINE: sudo installer -pkg accepts the quarantined, unsigned package on macOS $(sw_vers -productVersion) (exit 0)"
	pass "installer -pkg of the quarantined package exits 0"
else
	note "QUARANTINE: sudo installer -pkg refuses the quarantined, unsigned package on macOS $(sw_vers -productVersion) (exit $rc); installing without the attribute"
	sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -i -E 'quarantine|gatekeeper|signature|trust|assess' | tail -n 10 | sed 's/^/  /'
	xattr -d com.apple.quarantine "$pkg"
	logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
	sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install1.out" 2>&1
	rc=$?
	cat "$work/install1.out"
	if [ "$rc" -eq 0 ]; then pass "installer -pkg exits 0 (without the quarantine attribute)"; else failf "installer -pkg exits $rc"; fi
fi
xattr -d com.apple.quarantine "$pkg" 2>/dev/null || true
sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts1.log"
cat "$work/scripts1.log"
check "the preflight passed (install log)" grep -q 'preinstall: preflight passed$' "$work/scripts1.log"
# T-M7-50: the form of macFUSE's library in a stock install (ARCHITECTURE section 10 records it);
# preinstall refuses a library that is not root-only before it says "macFUSE ... found"
LIBFUSE=/usr/local/lib/libfuse.2.dylib
note "LIBFUSE: $(ls -ld /usr/local/lib)"
note "LIBFUSE: $(ls -l "$LIBFUSE" 2>&1)"
if [ -L "$LIBFUSE" ]; then
	lt=$(readlink "$LIBFUSE")
	case $lt in /*) ;; *) lt=/usr/local/lib/$lt ;; esac
	note "LIBFUSE: a symbolic link to $(readlink "$LIBFUSE"): $(ls -l "$lt" 2>&1)"
else
	note "LIBFUSE: a regular file, not a link"
fi
check "the root-only check of macFUSE's library accepts the stock macFUSE install (T-M7-50; install log)" grep -q 'preinstall: macFUSE .* found$' "$work/scripts1.log"
check "postinstall recorded the CLI requirement and started the daemon (install log)" sh -c "grep -q 'recorded the requirement' '$work/scripts1.log' && grep -q 'is running' '$work/scripts1.log'"
[ "$rc" -eq 0 ] || { echo "-- install log"; sudo -n tail -n 60 /var/log/install.log; echo "result: $fail failure(s)"; exit 1; }
pkgutil --pkg-info "$PKGID"

echo "-- the receipt, the manifest and the installed files"
if out=$(receipt_ok); then pass "pkgutil --files $PKGID matches the manifest ($(grep -c . "$work/receipt.list") receipt paths)"; else failf "the receipt differs from the manifest"; echo "$out"; fi
if out=$(entries_match); then pass "every dir and file of the manifest is installed with its owner, group and mode ($(manifest_paths dir file | wc -l | tr -d ' ') paths)"; else failf "manifest paths differ from the install"; echo "$out"; fi
if out=$(set_equal); then pass "the installed set below the owned directories equals the manifest (nothing extra)"; else failf "installed set differs from the manifest"; echo "$out"; fi
ls -lde "$LIBEXEC" "$LIBEXEC"/* "$CLI" "$PLIST" "$SUPPORT" "$SUPPORT"/* "$SUPPORT"/sandbox/* "$DOC" "$DOC"/* "$LINK" 2>&1 |
	awk '{ $2 = $5 = $6 = $7 = $8 = ""; print }' | sed 's/  */ /g'
check "the installed manifest and uninstaller are the tree's" sh -c "cmp -s '$MANIFEST' $LIBEXEC/manifest.txt && cmp -s tree/packaging/uninstall.sh $LIBEXEC/uninstall.sh"
check "the installed plist is the shipped one" cmp -s "tree/integration/launchd/$LABEL.plist" "$PLIST"
nocheck "the installed daemon has none of the test-seam options" sh -c "strings $LIBEXEC/ntfsmacd | grep -q -e '--console-uid' -e '--child-log' -e '--journal-dir' -e '--worker-mount-delay' -e '--prespawn-delay' -e '--fail-mount-look-file' -e '--decided-delay'"
check "BUILD-INFO says preset product" grep -q '^preset .*product' "$DOC/BUILD-INFO"
check "postinstall made the link $LINK -> $CLI (/usr/local/bin is root-only in the guest)" [ "$(readlink "$LINK")" = "$CLI" ]
check "the link works: ntfsmac by its name on PATH runs the installed CLI" sh -c "PATH=/usr/local/bin:/usr/bin:/bin ntfsmac list >/dev/null 2>&1"
dirsnap >"$work/dirs.after"
if out=$(kept_dirs "$work/dirs.before" "$work/dirs.after"); then pass "every directory that existed below /usr/local, /Library/LaunchDaemons and /Library/Application Support kept its owner and mode"; else failf "a directory that existed before changed"; echo "$out"; fi

echo "-- the CLI requirement (ADR-019 check 3), recorded by postinstall"
req=$(cat "$SUPPORT/cli-requirement" 2>/dev/null)
hash=$(codesign -d -vvv "$CLI" 2>&1 | sed -n 's/^CDHash=//p')
echo "recorded: $req"
check "cli-requirement is the cdhash of the installed CLI" [ "$req" = "cdhash H\"$hash\"" ]
check "the installed CLI has the hardened runtime" sh -c "codesign -d --verbose=2 $CLI 2>&1 | grep -q 'flags=.*runtime'"
check "no temporary requirement file is left" sh -c "! ls -a '$SUPPORT' | grep -q '^\.cli-requirement'"

echo "-- the authorization right (ADR-019)"
check "right $RIGHT: class user, group admin, shared false, timeout 0" sh -c "[ '$(right_key class) $(right_key group) $(right_key shared) $(right_key timeout)' = 'user admin false 0' ]"

echo "-- the launchd job"
check "the job is loaded" job_loaded
check "the control socket is there" wait_for 30 test -S "$SOCK"
check "the privileged XPC service is registered" sh -c "sudo -n launchctl print system/$LABEL | grep -q org.ntfs-macos.ctl.privileged"
check "the job runs the installed daemon" sh -c "sudo -n launchctl print system/$LABEL | grep -qF 'program = $LIBEXEC/ntfsmacd'"

echo "-- every installed program runs (exit below 126: no dyld or signature failure)"
for p in "ntfsmac-worker --help" "ntfsmac-probe --version" "ntfsmac-volmark" "mkntfs --version" "ntfsfix --version" "ntfsinfo --version" "ntfslabel --version"; do
	# shellcheck disable=SC2086 # the program and its argument
	"$LIBEXEC"/$p >/dev/null 2>&1
	prc=$?
	if [ "$prc" -lt 126 ]; then pass "runs: ${p%% *} (exit $prc)"; else failf "does not run: ${p%% *} (exit $prc)"; fi
done
for f in "$LIBEXEC"/* "$CLI"; do
	case $f in *.sh | */manifest.txt) continue ;; esac
	codesign --verify "$f" 2>/dev/null || failf "signature of $f does not verify"
done

echo "-- ntfsmac doctor"
"$CLI" doctor >"$work/doctor.out" 2>&1
rc=$?
cat "$work/doctor.out"
if [ "$rc" -eq 0 ] && ! grep -q '^problem:' "$work/doctor.out"; then pass "ntfsmac doctor exits 0 with no problem"; else failf "ntfsmac doctor exits $rc or reports a problem"; fi
sudo -n "$CLI" journal-clear --label x --serial 00000000 disk99s1 >"$work/priv.out" 2>&1
check "sudo ntfsmac journal-clear is answered by the daemon (the privileged door accepts the installed CLI)" grep -q "The daemon does not know this volume" "$work/priv.out"

echo "-- the fixture volume: attached and mounted by the daemon"
if wait_for 150 vol_mounted_rw; then pass "$VOL is Mounted rw by the daemon (macfuse, /Volumes/$VOL)"; else failf "$VOL is not mounted rw"; fi
list
mount | grep -F macfuse || true
worker_args >"$work/worker.args"
sed 's/^/  worker: /' "$work/worker.args"
check "a worker serves the volume with norecover" grep -q 'norecover' "$work/worker.args"
nocheck "...and with no recover and no remove_hiberfile option" grep -q -E '(^|[ ,=])(recover|remove_hiberfile)([ ,]|$)' "$work/worker.args"
check "a file written on the volume reads back" sh -c "echo m6pkg > '/Volumes/$VOL/m6pkg.txt' && sync && [ \"\$(cat '/Volumes/$VOL/m6pkg.txt')\" = m6pkg ]"
bsd=$(bsd_of $VOL)
dev=$(mount | awk -v m="/Volumes/$VOL" '$3 == m { sub("^/dev/", "", $1); print $1 }')
note "ntfsmac list names the volume $bsd; the kernel mount table names $dev"
diskutil list 2>&1 | sed -n '1,40p'
"$CLI" status "$bsd" 2>&1 | sed -n '1,30p'
"$CLI" unmount "$bsd" >"$work/unmount.out" 2>&1
echo "ntfsmac unmount $bsd (exit $?): $(tr '\n' ' ' <"$work/unmount.out")"
check "ntfsmac unmount $bsd: the volume is unmounted" wait_for 60 sh -c "! mount | grep -qF '/Volumes/$VOL '"
# the daemon settles the session after the mount is gone (journal, notification): mount after that
check "...and the daemon has settled it (state Appeared)" wait_for 60 sh -c "[ \"\$('$CLI' list 2>&1 | awk -v l=$VOL '\$2 == l { print \$3 }')\" = Appeared ]"
list
"$CLI" mount "$bsd" >"$work/mount.out" 2>&1
echo "ntfsmac mount $bsd (exit $?): $(tr '\n' ' ' <"$work/mount.out")"
if ! wait_for 90 vol_mounted_rw; then
	list
	echo "-- daemon log (last 40 lines)"
	sudo -n tail -n 40 "$LOG"
fi
check "ntfsmac mount $bsd: mounted rw again" vol_mounted_rw
check "the file is still there" sh -c "[ \"\$(cat '/Volumes/$VOL/m6pkg.txt' 2>/dev/null)\" = m6pkg ]"
worker_args | grep -q norecover && pass "the new worker has norecover too" || failf "the new worker has no norecover"

echo "-- installing the package again: an upgrade of our own install, with the volume mounted"
logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install2.out" 2>&1
rc=$?
cat "$work/install2.out"
sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts2.log"
cat "$work/scripts2.log"
if [ "$rc" -eq 0 ]; then pass "the second install exits 0"; else failf "the second install exits $rc"; fi
check "the preflight saw the earlier package and stopped its daemon" sh -c "grep -q 'preflight passed (upgrading the package' '$work/scripts2.log' && grep -q 'stopping the running daemon' '$work/scripts2.log'"
check "...after it unmounted the idle volume itself (T-M7-26)" grep -q "unmounted the idle NTFS volumes \"/Volumes/$VOL\"" "$work/scripts2.log"
if out=$(installed_ok); then pass "the same installed state after the upgrade"; else failf "the upgrade changed the installed set"; echo "$out"; fi
if out=$(receipt_ok); then pass "the receipt still matches the manifest"; else failf "the receipt differs after the upgrade"; echo "$out"; fi
check "the daemon is up again" wait_for 30 test -S "$SOCK"
check "the requirement is still the installed CLI's" sh -c "[ \"\$(cat '$SUPPORT/cli-requirement')\" = 'cdhash H\"$(codesign -d -vvv "$CLI" 2>&1 | sed -n 's/^CDHash=//p')\"' ]"
check "the right is still ours" right_is_ours
if wait_for 150 vol_mounted_rw; then pass "$VOL is mounted rw again by the new daemon"; else failf "$VOL is not mounted again after the upgrade"; list; fi
check "the file written before the upgrade is there" sh -c "[ \"\$(cat '/Volumes/$VOL/m6pkg.txt' 2>/dev/null)\" = m6pkg ]"

# =====================================================================================
echo "== I-PKG-09: the read-only automount setting survives an upgrade (T-M7-22)"
# =====================================================================================
# Before the change the setting was an argument in the installed plist, which every upgrade
# replaced: the volume was mounted rw after the upgrade. Now preinstall keeps it once in the
# root-only file AMFILE, which the daemon reads at start (ARCHITECTURE.md section 3.6).
AMFILE=/var/db/ntfs-macos/automount-mode
vol_mounted_ro() { [ "$(state_of $VOL)" = Mounted ] && [ "$(mount_of $VOL)" = ro ] && mount | grep -F "/Volumes/$VOL " | grep -F macfuse | grep -qF read-only; }
vol_settled() { [ "$(state_of $VOL)" = Appeared ]; }
# the daemon log after line MARK
dlog_since() { sudo -n tail -n "+$(($1 + 1))" "$LOG" 2>/dev/null; }
dlog_mark() { sudo -n wc -l <"$LOG" | tr -d ' '; }
# unmount the fixture with the CLI and wait until the daemon has settled the session
cli_unmount() { # TAG
	_b=$(bsd_of $VOL)
	"$CLI" unmount "$_b" >"$work/unmount9.out" 2>&1
	echo "ntfsmac unmount $_b (exit $?): $(tr '\n' ' ' <"$work/unmount9.out")"
	check "$1: the volume is unmounted and settled (state Appeared)" wait_for 60 vol_settled
}
# install the package again; the preinstall and postinstall lines go to $work/scripts9-TAG.log
install_again() { # TAG (one word)
	logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
	sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install9-$1.out" 2>&1
	irc=$?
	cat "$work/install9-$1.out"
	sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts9-$1.log"
	cat "$work/scripts9-$1.log"
	if [ "$irc" -eq 0 ]; then pass "$1: the install exits 0"; else failf "$1: the install exits $irc"; fi
}
amfile_is_ro() { [ "$(sudo -n cat "$AMFILE" 2>/dev/null)" = ro ] && [ "$(sudo -n stat -f '%Su %Lp %HT' "$AMFILE" 2>/dev/null)" = 'root 644 Regular File' ]; }

echo "-- 1. the argument in the installed plist, as the earlier documentation said"
check "the volume is mounted rw after I-PKG-03" vol_mounted_rw
cli_unmount "step 1"
check "step 1: no open journal entry is left after the clean unmount" [ "$(journal_open)" = 0 ]
check "step 1: there is no automount mode file yet" sh -c "! sudo -n test -e $AMFILE"
sudo -n plutil -insert ProgramArguments.1 -string --automount-mode=ro "$PLIST"
check "step 1: the installed plist has --automount-mode=ro after the program path" [ "$(plutil -extract ProgramArguments.1 raw -o - "$PLIST" 2>/dev/null)" = --automount-mode=ro ]
dmark=$(dlog_mark)
sudo -n launchctl bootout "system/$LABEL" >/dev/null 2>&1
check "step 1: the job is unloaded" wait_for 70 sh -c "! sudo -n launchctl print system/$LABEL >/dev/null 2>&1"
sudo -n launchctl bootstrap system "$PLIST"
check "step 1: the job is loaded again" wait_for 30 job_loaded
if wait_for 150 vol_mounted_ro; then pass "step 1: $VOL attaches read-only"; else failf "step 1: $VOL is not mounted read-only"; list; fi
check "step 1: the daemon log names the mode ro from the argument" sh -c "sudo -n tail -n +$((dmark + 1)) $LOG | grep -q 'automount mode ro (source argument'"
check "step 1: no session journal entry for the read-only attach" [ "$(journal_open)" = 0 ]

echo "-- 2. an upgrade"
dmark=$(dlog_mark)
install_again step2
check "step 2: preinstall kept the setting (install log)" grep -q "preinstall: kept the read-only automount setting of the earlier plist in $AMFILE\$" "$work/scripts9-step2.log"
check "step 2: $AMFILE holds ro, a regular file of root with mode 0644" amfile_is_ro
check "step 2: the installed plist is the shipped one again" cmp -s "tree/integration/launchd/$LABEL.plist" "$PLIST"
if out=$(installed_ok); then pass "step 2: the installed set is the manifest's"; else failf "step 2: the installed set differs"; echo "$out"; fi
if wait_for 150 vol_mounted_ro; then pass "step 2: $VOL attaches read-only after the upgrade"; else failf "step 2: $VOL is not mounted read-only after the upgrade"; list; fi
dlog_since "$dmark" | grep 'automount mode' | sed 's/^/  daemon: /' || true
check "step 2: the daemon log names the mode ro from the file" sh -c "sudo -n tail -n +$((dmark + 1)) $LOG | grep -q 'automount mode ro (source file, $AMFILE)'"
check "step 2: no session journal entry for the read-only attach" [ "$(journal_open)" = 0 ]
cli_unmount "step 2"
bsd=$(bsd_of $VOL)
"$CLI" mount "$bsd" >"$work/mount9.out" 2>&1
echo "ntfsmac mount $bsd (exit $?): $(tr '\n' ' ' <"$work/mount9.out")"
# a dirty flag (or a journal entry) left by the read-only session would make this mount ro
if wait_for 90 vol_mounted_rw; then pass "step 2: ntfsmac mount mounts it rw (the probe found no dirty flag and no entry)"; else failf "step 2: ntfsmac mount did not mount it rw"; list; fi
worker_args | grep -q norecover && pass "step 2: the rw worker has norecover" || failf "step 2: the rw worker has no norecover"
cli_unmount "step 2 rw"
check "step 2: no open journal entry is left after the clean unmount" [ "$(journal_open)" = 0 ]

echo "-- 3. a further upgrade keeps the file"
install_again step3
nocheck "step 3: nothing is migrated again (install log)" grep -q 'kept the read-only automount setting' "$work/scripts9-step3.log"
check "step 3: $AMFILE still holds ro, root, 0644" amfile_is_ro
if wait_for 150 vol_mounted_ro; then pass "step 3: $VOL still attaches read-only"; else failf "step 3: $VOL is not mounted read-only"; list; fi
check "step 3: no session journal entry" [ "$(journal_open)" = 0 ]

echo "-- 4. without the file the default comes back"
sudo -n rm -f "$AMFILE"
dmark=$(dlog_mark)
sudo -n launchctl kickstart -k "system/$LABEL"
if wait_for 150 vol_mounted_rw; then pass "step 4: $VOL attaches rw again (the default)"; else failf "step 4: $VOL is not mounted rw"; list; fi
check "step 4: the daemon log names the mode auto, the default" sh -c "sudo -n tail -n +$((dmark + 1)) $LOG | grep -q 'automount mode auto (source default, $AMFILE)'"
worker_args | grep -q norecover && pass "step 4: the worker has norecover" || failf "step 4: the worker has no norecover"

# =====================================================================================
echo "== I-PKG-08: an upgrade and an uninstall are refused while the volume is in use (T-M7-26)"
# =====================================================================================
# A writer keeps a file open on the volume, which the daemon serves read/write (norecover). The
# package install and the installed uninstall.sh must refuse with the volume named, change nothing
# and leave the daemon, the worker, the mount and the session journal entry as they were.
worker_pid() { ps -axww -o pid=,args= | awk -v w="$LIBEXEC/ntfsmac-worker" -v m="/Volumes/$VOL" '$2 == w && index($0, " " m " -o ") { print $1 }' | head -n 1; }
# the installed set with size and modification time: a refused install or uninstall changes none
inst_snap() { sudo -n find "$LIBEXEC" "$SUPPORT" "$PLIST" -exec stat -f '%N %Sp %Su:%Sg %z %m' {} + 2>/dev/null | sort; pkgutil --pkg-info "$PKGID" 2>/dev/null; }
same_state() { # TAG: the daemon, the worker, the mount, the journal entry and the installed set are as recorded
	[ "$(daemon_pid)" = "$d_pid" ] && pass "$1: the daemon pid is unchanged ($d_pid)" || failf "$1: the daemon pid is $(daemon_pid), was $d_pid"
	[ "$(worker_pid)" = "$w_pid" ] && pass "$1: the worker pid is unchanged ($w_pid)" || failf "$1: the worker pid is $(worker_pid), was $w_pid"
	check "$1: $VOL is still mounted rw" vol_mounted_rw
	journal_snap >"$work/journal.now"
	if cmp -s "$work/journal.held" "$work/journal.now"; then pass "$1: the journal entry of the session is the same"; else failf "$1: the journal entry changed"; diff "$work/journal.held" "$work/journal.now" | sed 's/^/  /'; fi
	inst_snap >"$work/inst.now"
	if cmp -s "$work/inst.held" "$work/inst.now"; then pass "$1: the installed set is unchanged"; else failf "$1: the installed set changed"; diff "$work/inst.held" "$work/inst.now" | sed 's/^/  /'; fi
	check "$1: the writer still holds its file" kill -0 "$writer"
}
check "the volume is mounted rw before the writer starts" vol_mounted_rw
sh -c 'exec 3>"$1"; exec sleep 300' sh "/Volumes/$VOL/hold" &
writer=$!
check "the writer holds /Volumes/$VOL/hold open" wait_for 10 sh -c "lsof -p $writer 2>/dev/null | grep -qF '/Volumes/$VOL/hold'"
d_pid=$(daemon_pid)
w_pid=$(worker_pid)
note "daemon pid $d_pid, worker pid $w_pid"
[ -n "$d_pid" ] && [ -n "$w_pid" ] || failf "the daemon or the worker pid cannot be read"
journal_snap >"$work/journal.held"
sed 's/^/  /' "$work/journal.held"
check "the read/write session has its journal entry" [ "$(journal_open)" = 1 ]
inst_snap >"$work/inst.held"

echo "-- the package install, with the volume in use"
logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install3.out" 2>&1
rc=$?
cat "$work/install3.out"
sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts3.log"
cat "$work/scripts3.log"
if [ "$rc" -ne 0 ]; then pass "the install is refused (exit $rc)"; else failf "the install exits 0 with the volume in use"; fi
check "the install log has the refusal with the volume name" grep -q "REFUSED: an NTFS volume is in use and cannot be unmounted: \"/Volumes/$VOL\"" "$work/scripts3.log"
check "...and says that nothing changed" grep -q 'No file was installed or removed and the daemon is still running' "$work/scripts3.log"
nocheck "...and the daemon was not stopped" grep -q 'stopping the running daemon' "$work/scripts3.log"
same_state "after the refused install"

echo "-- the installed uninstall.sh, with the volume in use"
sudo -n "$LIBEXEC/uninstall.sh" --dry-run >"$work/un0.out" 2>&1
cat "$work/un0.out"
check "uninstall.sh --dry-run names the volume it would unmount" grep -q "would unmount the NTFS volumes \"/Volumes/$VOL\"" "$work/un0.out"
sudo -n "$LIBEXEC/uninstall.sh" >"$work/un-busy.out" 2>&1
rc=$?
cat "$work/un-busy.out"
if [ "$rc" -eq 1 ]; then pass "uninstall.sh exits 1"; else failf "uninstall.sh exits $rc with the volume in use (want 1)"; fi
check "uninstall.sh names the volume in use and says that nothing was removed" sh -c "grep -q 'an NTFS volume is in use and cannot be unmounted: \"/Volumes/$VOL\"' '$work/un-busy.out' && grep -q 'Nothing was removed and the daemon is still running' '$work/un-busy.out'"
check "the job is still loaded" job_loaded
same_state "after the refused uninstall"

echo "-- the writer ends; the install goes through"
kill "$writer" 2>/dev/null
wait "$writer" 2>/dev/null
logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install4.out" 2>&1
rc=$?
cat "$work/install4.out"
sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts4.log"
cat "$work/scripts4.log"
if [ "$rc" -eq 0 ]; then pass "the install exits 0 once the volume is idle"; else failf "the install exits $rc with the volume idle"; fi
check "preinstall unmounted the idle volume itself before it stopped the daemon" grep -q "unmounted the idle NTFS volumes \"/Volumes/$VOL\"" "$work/scripts4.log"
if wait_for 150 vol_mounted_rw; then pass "$VOL is mounted rw again by the new daemon"; else failf "$VOL is not mounted again after the install"; list; fi
nocheck "the new daemon is another process" [ "$(daemon_pid)" = "$d_pid" ]
check "the file written before is there" sh -c "[ \"\$(cat '/Volumes/$VOL/m6pkg.txt' 2>/dev/null)\" = m6pkg ]"
bsd=$(bsd_of $VOL)
"$CLI" unmount "$bsd" >"$work/unmount8.out" 2>&1
echo "ntfsmac unmount $bsd (exit $?): $(tr '\n' ' ' <"$work/unmount8.out")"
check "ntfsmac unmount $bsd: the volume is unmounted and settled (state Appeared)" wait_for 60 sh -c "[ \"\$('$CLI' list 2>&1 | awk -v l=$VOL '\$2 == l { print \$3 }')\" = Appeared ]"
check "no open journal entry is left after the clean unmount" [ "$(journal_open)" = 0 ]
"$CLI" mount "$bsd" >"$work/mount8.out" 2>&1
echo "ntfsmac mount $bsd (exit $?): $(tr '\n' ' ' <"$work/mount8.out")"
check "mounted rw again for I-PKG-04" wait_for 90 vol_mounted_rw

echo "-- T-M7-63: the same with a non-ASCII label (Café in NFC, then Q + U+0307)"
# The volume is relabelled in the guest (the attached disk is a copy of the fixture) with the
# installed ntfslabel, while it is unmounted, and mounted again: the daemon probes the label
# again and makes /Volumes/LABEL. The relabel is checked through the daemon (the mount table and
# `ntfsmac list`), not by reading the label back with ntfslabel: NTFS-3G for macOS (nfconv)
# stores a label in NFC and reads it back in NFD. For the same reason an NFD label cannot be
# written here (Cafe + U+0301 is stored as NFC Café); a label that Windows wrote in NFD is
# covered only by the unit tests of the block. The second label, Q + U+0307 (51 cc 87), has no
# precomposed form, so its combining mark stays through NFC.
# The bytes of the mount point in the worker's arguments as `ps` shows them under
# LC_ALL=en_US.UTF-8 (what the block of the three scripts runs) must be those of /sbin/mount; then
# an install with the volume idle unmounts it itself, and with a writer on it the install and
# uninstall.sh are refused with the volume named and nothing changed. Afterwards the label is set
# back to clean64m4k for I-PKG-04.
# from `ntfsmac status`, one field a line: a label with a space shifts the columns of `ntfsmac list`
f_bsd() { "$CLI" status "$1" 2>/dev/null | sed -n "s/^  $2: //p" | head -n 1; } # BSD FIELD
st_bsd() { f_bsd "$1" state; }
md_bsd() { f_bsd "$1" mount; }
at_rw() { [ "$(st_bsd "$bsd")" = Mounted ] && [ "$(md_bsd "$bsd")" = rw ] && mount | LC_ALL=C grep -qF " on $1 (macfuse,"; }
hex() { printf '%s' "$1" | od -An -v -tx1 | tr -d ' \n'; }
cur_mp=/Volumes/$VOL
relabel_to() { # LABEL: 0 when the volume was unmounted, relabelled and is mounted rw at /Volumes/LABEL again
	"$CLI" unmount "$bsd" >"$work/rl.out" 2>&1
	wait_for 60 sh -c "'$CLI' status $bsd 2>&1 | grep -qx '  state: Appeared'" ||
		{ echo "  not settled after ntfsmac unmount: $(tr '\n' ' ' <"$work/rl.out")"; ls /Volumes | od -c; return 1; }
	# the daemon removes its mount point; an old directory left there would make the next one "LEAF 2"
	if ! wait_for 10 sh -c "[ ! -e '$cur_mp' ]"; then
		note "the mount point $(hex "$cur_mp") is still there after the unmount; it is removed (rmdir) before the next label"
		ls /Volumes | od -c
		sudo -n rmdir "$cur_mp" 2>/dev/null || true
	fi
	sudo -n env LC_ALL=en_US.UTF-8 "$LIBEXEC/ntfslabel" "/dev/$bsd" "$1" >"$work/rl.out" 2>&1 ||
		{ echo "  ntfslabel failed: $(tr '\n' ' ' <"$work/rl.out")"; return 1; }
	"$CLI" mount "$bsd" >"$work/rl.out" 2>&1
	if ! wait_for 90 at_rw "/Volumes/$1"; then
		echo "  not mounted rw at /Volumes/$1 ($(hex "/Volumes/$1")): $(tr '\n' ' ' <"$work/rl.out")"
		list
		mount | grep -F macfuse
		ls /Volumes | od -c
		return 1
	fi
	cur_mp=/Volumes/$1
	rl_lab=$(f_bsd "$bsd" label)
	[ "$rl_lab" = "$1" ] || { echo "  ntfsmac status names the label $(hex "$rl_lab"), want $(hex "$1")"; return 1; }
}
run_install() { # TAG: rc and $work/scripts-TAG.log
	logmark=$(sudo -n wc -l </var/log/install.log | tr -d ' ')
	sudo -n /usr/sbin/installer -pkg "$pkg" -target / >"$work/install-$1.out" 2>&1
	rc=$?
	cat "$work/install-$1.out"
	sudo -n tail -n "+$((logmark + 1))" /var/log/install.log | grep -E 'ntfs-macos (pre|post)install' | sed -E 's/^.*(ntfs-macos (pre|post)install:)/  \1/' >"$work/scripts-$1.log"
	cat "$work/scripts-$1.log"
}
# space (T-M7-164): the worker's options end with volname=LABEL, so they hold a space too
for form in space nfc mark; do
	case $form in space) L='My Disk 2' ;; nfc) L=$(printf 'Caf\303\251') ;; mark) L=$(printf 'Q\314\207') ;; esac
	mp=/Volumes/$L
	shown=$(printf '%s' "$mp" | LC_ALL=C tr -c 'A-Za-z0-9 /._,:@+=-' '?')
	note "$form: label bytes $(hex "$L"), mount point $mp in messages as \"$shown\""
	if ! relabel_to "$L"; then failf "$form: the volume could not be relabelled to $(hex "$L") and mounted again"; continue; fi
	pass "$form: the volume is mounted rw at /Volumes/<label> ($(hex "$mp"))"
	# the bytes: ps under LC_ALL=en_US.UTF-8, ps in the C locale, the mount table
	env -i LC_ALL=en_US.UTF-8 /bin/ps -axww -o args= | grep -F "$LIBEXEC/ntfsmac-worker" | grep -v grep >"$work/ps-utf8.$form"
	env -i /bin/ps -axww -o args= | grep -F "$LIBEXEC/ntfsmac-worker" | grep -v grep >"$work/ps-c.$form"
	note "$form: ps under en_US.UTF-8: $(LC_ALL=C sed -n "s|^$LIBEXEC/ntfsmac-worker /dev/fd/[0-9]* \(.*\) -o [^ ]*,volname=.*\$|\1|p" "$work/ps-utf8.$form" | while IFS= read -r x; do hex "$x"; echo; done | tr '\n' ' ')"
	note "$form: ps in the C locale: $(LC_ALL=C sed -n "s|^$LIBEXEC/ntfsmac-worker /dev/fd/[0-9]* \(.*\) -o [^ ]*,volname=.*\$|\1|p" "$work/ps-c.$form" | tr '\n' ' ')"
	note "$form: mount table: $(mount | LC_ALL=C grep -F '(macfuse,' | LC_ALL=C sed -n 's|^.* on \(/Volumes/[^/]*\) (macfuse,.*$|\1|p' | while IFS= read -r x; do hex "$x"; echo; done | tr '\n' ' ')"
	same=0
	LC_ALL=C grep -qF " $mp -o " "$work/ps-utf8.$form" && mount | LC_ALL=C grep -qF " on $mp (macfuse," && same=1
	if [ "$same" -eq 1 ]; then
		pass "$form: the worker's mount point under LC_ALL=en_US.UTF-8 has the bytes of the mount table"
	elif [ "$form" != mark ]; then
		failf "$form: ps under LC_ALL=en_US.UTF-8 does not show the bytes of the mount table"
	else
		note "$form: ps under LC_ALL=en_US.UTF-8 shows the mount point otherwise (a code point it does not count as printable); the scripts must refuse (fail closed)"
	fi
	echo "-- $form: the package install with the volume idle"
	run_install "$form-idle"
	if [ "$same" -eq 1 ]; then
		[ "$rc" -eq 0 ] && pass "$form: the install exits 0 with the volume idle" || failf "$form: the install exits $rc with the volume idle"
		check "$form: preinstall unmounted the idle volume itself" grep -qF "unmounted the idle NTFS volumes \"$shown\"" "$work/scripts-$form-idle.log"
		if wait_for 150 at_rw "$mp"; then pass "$form: the new daemon mounts it rw again at the same mount point"; else failf "$form: not mounted again after the install"; list; continue; fi
	else
		[ "$rc" -ne 0 ] && pass "$form: the install is refused (exit $rc)" || failf "$form: the install exits 0 although the worker cannot be matched"
		check "$form: the refusal names the worker that cannot be matched" grep -qF "REFUSED: a worker of the running daemon serves an NTFS volume that cannot be matched to the mount table" "$work/scripts-$form-idle.log"
		continue
	fi
	echo "-- $form: the package install and uninstall.sh with a writer on the volume"
	sh -c 'exec 3>"$1"; exec sleep 300' sh "$mp/hold" &
	writer=$!
	# lsof prints non-ASCII path bytes escaped, so match the writer's fd 3 by its inode instead of its name
	# shellcheck disable=SC2016 # expanded by the inner sh, from its own arguments
	check "$form: the writer holds $shown/hold open" wait_for 10 sh -c 'i=$(stat -f %i "$1" 2>/dev/null) && [ -n "$i" ] &&
		lsof -a -p "$2" -d 3 -Fi 2>/dev/null | grep -qx "i$i"' sh "$mp/hold" "$writer"
	d_pid=$(daemon_pid)
	run_install "$form-busy"
	[ "$rc" -ne 0 ] && pass "$form: the install is refused (exit $rc)" || failf "$form: the install exits 0 with the volume in use"
	check "$form: the install log names the volume in use" grep -qF "REFUSED: an NTFS volume is in use and cannot be unmounted: \"$shown\"" "$work/scripts-$form-busy.log"
	sudo -n "$LIBEXEC/uninstall.sh" >"$work/un-$form.out" 2>&1
	rc=$?
	cat "$work/un-$form.out"
	[ "$rc" -eq 1 ] && pass "$form: uninstall.sh exits 1" || failf "$form: uninstall.sh exits $rc with the volume in use (want 1)"
	check "$form: uninstall.sh names the volume in use" grep -qF "an NTFS volume is in use and cannot be unmounted: \"$shown\"" "$work/un-$form.out"
	[ "$(daemon_pid)" = "$d_pid" ] && pass "$form: the daemon pid is unchanged ($d_pid)" || failf "$form: the daemon pid is $(daemon_pid), was $d_pid"
	check "$form: the volume is still mounted rw" at_rw "$mp"
	check "$form: the job is still loaded" job_loaded
	kill "$writer" 2>/dev/null
	wait "$writer" 2>/dev/null
done
if relabel_to "$VOL" && vol_mounted_rw; then
	pass "the label is $VOL again and the volume is mounted rw for I-PKG-04"
else
	failf "the label could not be set back to $VOL"
	ls /Volumes | od -c
fi

# =====================================================================================
echo "== I-PKG-04: packaging/uninstall.sh (the installed copy)"
# =====================================================================================
sudo -n "$LIBEXEC/uninstall.sh" >"$work/un1.out" 2>&1
rc=$?
cat "$work/un1.out"
if [ "$rc" -eq 0 ]; then pass "uninstall.sh exits 0"; else failf "uninstall.sh exits $rc"; fi
check "the job is unloaded" sh -c "! sudo -n launchctl print system/$LABEL >/dev/null 2>&1"
check "the control socket is gone" wait_for 20 sh -c "! [ -S $SOCK ]"
check "uninstall.sh unmounted the idle volume before it stopped the daemon (T-M7-26)" grep -q "unmounted the NTFS volumes \"/Volumes/$VOL\"" "$work/un1.out"
check "no macFUSE mount is left" wait_for 60 sh -c "[ \"\$(mount | grep -cF macfuse)\" = 0 ]"
nocheck "the right is removed" right_is_ours
check "the receipt is forgotten" sh -c "! pkgutil --pkg-info $PKGID >/dev/null 2>&1"
check "the link $LINK is gone" sh -c "[ ! -e $LINK ] && [ ! -L $LINK ]"
left=$(manifest_paths dir file | while IFS= read -r p; do if [ -e "$p" ] || [ -L "$p" ]; then echo "  left: $p"; fi; done)
if [ -z "$left" ]; then pass "every dir and file of the manifest is gone"; else failf "manifest paths are left"; echo "$left"; fi
snapshot | grep -v -e '^/var/db/ntfs-macos/' -e "^$LOG\$" >"$work/snap.after"
grep -v -e '^/var/db/ntfs-macos/' -e "^$LOG\$" "$work/snap.before" >"$work/snap.before.nostate"
if cmp -s "$work/snap.before.nostate" "$work/snap.after"; then
	pass "nothing else was touched: the files below /usr/local, /Library/LaunchDaemons, /Library/Filesystems, /Library/Extensions and the support directory equal those before the install"
else
	failf "files differ from before the install"; diff "$work/snap.before.nostate" "$work/snap.after" | sed 's/^/  /'
fi
dirsnap >"$work/dirs.final"
if out=$(kept_dirs "$work/dirs.before" "$work/dirs.final"); then pass "every directory that existed before the install is still there with its owner and mode (empty shared parents included)"; else failf "a directory that existed before was removed or changed"; echo "$out"; fi
awk 'NR == FNR { a[$0] = 1; next } !($0 in a) { print "NOTE: directory made by the install and kept (shared, never removed): " $0 }' "$work/dirs.before" "$work/dirs.final"
check "the state is kept without --purge-state" grep -q 'kept state' "$work/un1.out"
sudo -n sh tree/packaging/uninstall.sh --purge-state >"$work/un2.out" 2>&1
rc=$?
cat "$work/un2.out"
if [ "$rc" -eq 0 ]; then pass "uninstall.sh --purge-state exits 0"; else failf "uninstall.sh --purge-state exits $rc"; fi
snapshot >"$work/snap.final"
if cmp -s "$work/snap.before" "$work/snap.final"; then pass "after --purge-state the files equal those before the install (state included)"; else failf "files differ after --purge-state"; diff "$work/snap.before" "$work/snap.final" | sed 's/^/  /'; fi
diskutil list external 2>/dev/null | grep -q -i ntfs && pass "the fixture disk is still there (only unmounted)" || note "the fixture disk is not listed as NTFS"

sudo -n rm -rf "$work"
echo "result: $fail failure(s)"
[ "$fail" -eq 0 ]
