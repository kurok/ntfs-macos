#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-PKG-03 (T-M6-01): the release package and the manifest agree, and the root-run package scripts
# keep their rules. Reads files and runs `build-pkg.sh --plan` (which builds nothing); it never
# runs the installer, the package scripts or the uninstaller.
#
#   a. build-pkg.sh --plan names a source for every file and stages exactly the manifest's dirs and
#      files, with the manifest's modes
#   b. packaging/payload-check.sh accepts the manifest's own list (pkgutil --payload-files and
#      pkgutil --files spelling) and refuses a missing file, an extra file in an owned directory,
#      an extra file in a shared directory and a licence directory the manifest does not list
#   c. the path list of preinstall is the manifest's, in its order
#   d. the minimum macFUSE version of preinstall, distribution.xml and dev-install.sh is the daemon's,
#      and dev-install.sh has the macFUSE check of preinstall as the same text (T-M7-127)
#   e. preinstall classifies /Library/Filesystems names like src/daemon/conflict.c, and dev-install.sh
#      has the same function (T-M7-127)
#   f. postinstall installs the right with the definition of dev-install.sh
#   g. preinstall and postinstall: `set -eu`, a fixed PATH, no environment variable, no argument
#      but $3, no eval, and every program by its absolute path
#   h. the package identifier is org.ntfs-macos.pkg.v2 in build-pkg.sh, preinstall, uninstall.sh,
#      release-local.sh and the VM tests, and the earlier layout's org.ntfs-macos.pkg is named as
#      old_pkg_id in preinstall and uninstall.sh (owner decision 2026-11-26, audit M6-F02)
#   i. preinstall refuses a downgrade (owner decision 2026-11-26, issue #10): build-pkg.sh writes the
#      package version into its placeholder, ver_older orders versions numerically and rejects what
#      it cannot read, and the check comes before the running daemon is stopped
#   j. T-M7-44: packaging/faultio-check.sh accepts a stand-in engine object without the markers of
#      the test-only fault layer, refuses (exit 1, the file named) one that holds NTFSMAC_FAULT_PLAN
#      (the mutant) and exits 2 for a missing file and for a file that nm cannot read; build-pkg.sh calls it before pkgbuild, and dev-install.sh
#      calls it, outside any if, before its first change (release_volumes, priv launchctl, install,
#      rm, security or ln)
#   k. U-PKG-12 (T-M7-26): the block "# >>> volumes in use" ... "# <<< volumes in use" is in
#      preinstall, uninstall.sh and dev-install.sh exactly once and the same text; it has no
#      umount and no priv of its own; each script defines vol_umount once, outside the block and
#      before its first release_volumes call (/sbin/umount, through priv in dev-install.sh); the
#      call comes after "preflight passed" in preinstall and before the first launchctl bootout in
#      all three; and the block, with /bin/ps, /sbin/mount, /bin/sleep and vol_umount replaced by
#      stand-ins, finds the served mount points in a table of ps lines (among them the line of an
#      installed worker recorded by I-PKG-03) and unmounts with a bounded retry, never forced;
#      T-M7-63: a ".." inside the leaf and a non-ASCII name (ps in vis(3) form unless the block
#      sets LC_ALL=en_US.UTF-8) are served, and a macfuse disk mount in /Volumes that no worker
#      worker of the daemon whose volume the mount table does not list refuses (unmatched_workers,
#      fail closed); a macfuse mount with no worker of the daemon does not
#   l. U-PKG-13 (T-M7-22, owner decision 2026-12-02): plist_arg_kind, extracted from preinstall,
#      prints ro only for exactly --automount-mode=ro, auto only for exactly --automount-mode=auto
#      and other for every other string of a table; keep_automount, the migration of the
#      read-only automount setting, is called for the directory of the file that the daemon reads
#      (NTFSMAC_CFG_AUTOMOUNT_FILE) after "preflight passed" and before the first launchctl
#      bootout, writes only the fixed text ro (mktemp, mode 0644, renamed into place) at the real
#      path (var_real: /var is a link to private/var on macOS) and logs the line I-PKG-09 looks
#      for; on macOS keep_automount and var_real, taken from preinstall, run on a temporary tree
#      with a var -> private/var link and plists made by plutil (written at the real path, the
#      last automount entry counts, other entries named, an existing file kept, a state directory
#      below another link refused); the shipped plist has exactly one ProgramArguments entry and
#      its comment names the file and no longer tells the reader to add an argument
#   m. U-PKG-14 (T-M7-48, owner decision 2026-12-10): installed_pick, extracted from preinstall
#      with ver_older, picks the installed version from the receipt and the installed BUILD-INFO
#      on a table (each source alone, both with either newer, both equal, one unreadable and the
#      other readable, both unreadable, both absent; run under set -eu); preinstall calls it in
#      step 6 with both sources; dev-install.sh carries the same text of ver_older and
#      installed_pick, compares before its first launchctl bootout (and before it builds) and
#      refuses with the way out --allow-downgrade; T-M7-71: its downgrade check, run with
#      stand-ins, gives a WARNING of --allow-downgrade that says what decides afterwards (the
#      receipt only when it gave the newer version; else the newer version is no longer recorded)
#
# The tool list of rule g has ps, mount and umount as well (T-M7-26), and ls and readlink (T-M7-50).
#
# Usage: payload_lint.sh ROOT
# Exit: 0 all checks passed, 1 a check failed, 2 usage error.
set -u

root=${1:?usage: payload_lint.sh ROOT}
manifest=$root/packaging/manifest.txt
pre=$root/packaging/scripts/preinstall
dev=$root/packaging/dev-install.sh
post=$root/packaging/scripts/postinstall
tmp=$(mktemp -d "${TMPDIR:-/tmp}/payload_lint.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
fail=0
pass() { echo "PASS: $*"; }
bad() { echo "FAIL: $*"; fail=1; }

# the manifest's dir and file entries, "kind mode path"
awk '/^[ \t]*(#|$)/ { next } $1 == "dir" || $1 == "file" {
	p = $0; for (i = 0; i < 4; i++) sub(/^[ \t]*[^ \t]+/, "", p); sub(/^[ \t]+/, "", p); sub(/[ \t]+$/, "", p)
	print $1 " " $2 " " p }' "$manifest" >"$tmp/want"
[ -s "$tmp/want" ] || { echo "no dir or file in $manifest"; exit 2; }

# ---- a. the plan of build-pkg.sh ----
if sh "$root/packaging/build-pkg.sh" --plan >"$tmp/plan" 2>"$tmp/plan.err"; then
	pass "build-pkg.sh --plan has a source for every file of the manifest"
else
	bad "build-pkg.sh --plan: $(cat "$tmp/plan.err")"
fi
sed 's/ <- .*$//' "$tmp/plan" >"$tmp/plan.paths"
if cmp -s "$tmp/want" "$tmp/plan.paths"; then
	pass "the payload plan is the manifest's dirs and files with their modes ($(wc -l <"$tmp/want" | tr -d ' ') entries)"
else
	bad "the payload plan differs from the manifest"
	diff "$tmp/want" "$tmp/plan.paths" | sed 's/^/  /'
fi
# the installed paths only: a source may come from LICENSES/ (the Unicode notice), but no installed
# path may be a LICENSES directory
if grep -q -e 'LICENSES' "$tmp/plan.paths" || grep -q -e '<- *$' "$tmp/plan"; then bad "the plan has an entry without a source or outside the manifest"; fi

# ---- b. payload-check.sh ----
cut -d' ' -f3- "$tmp/want" >"$tmp/paths"
{
	echo .
	awk '{ p = $0; while (sub(/\/[^\/]*$/, "", p) && p != "") print "." p }' "$tmp/paths"
	sed 's|^|.|' "$tmp/paths"
} | sort -u >"$tmp/payload.list"
pc() { sh "$root/packaging/payload-check.sh" "$manifest" "$1" >"$tmp/pc.out" 2>&1; }
if pc "$tmp/payload.list"; then pass "payload-check accepts the manifest's paths with their parents (pkgutil --payload-files form)"; else bad "payload-check refuses the manifest's own list: $(cat "$tmp/pc.out")"; fi
sed -e 's|^\./||' -e '/^\.$/d' "$tmp/payload.list" >"$tmp/files.list"
if pc "$tmp/files.list"; then pass "payload-check accepts the same list in pkgutil --files form"; else bad "payload-check refuses the pkgutil --files form: $(cat "$tmp/pc.out")"; fi
mutant() { # NAME SED-SCRIPT | NAME "" EXTRA-LINE
	if [ -n "$2" ]; then sed "$2" "$tmp/payload.list" >"$tmp/m.list"; else { cat "$tmp/payload.list"; echo "$3"; } >"$tmp/m.list"; fi
	if pc "$tmp/m.list"; then bad "payload-check accepted: $1"; else pass "payload-check refuses $1 ($(head -n 1 "$tmp/pc.out"))"; fi
}
mutant "a missing worker" '/ntfsmac-worker$/d'
mutant "a missing launchd plist" '/LaunchDaemons\/org.ntfs-macos.ntfsmacd.plist$/d'
mutant "an extra file in an owned directory" "" "./usr/local/libexec/ntfs-macos/extra"
mutant "an extra file in a shared directory" "" "./usr/local/bin/ntfs-3g"
mutant "a licence directory the manifest does not list" "" "./Library/Application Support/ntfs-macos/doc/LICENSES"
mutant "the CLI as a file in the shared bin directory" "" "./usr/local/bin/ntfsmac"
mutant "documents in the user-writable /usr/local/share" "" "./usr/local/share/doc/ntfs-macos/COPYING"
mutant "a file outside the project" "" "./etc/hosts"
: >"$tmp/empty.manifest"
printf '# comments only\nright - - - org.ntfs-macos.journal-modify\n' >"$tmp/nodir.manifest"
for m in empty nodir; do
	if sh "$root/packaging/payload-check.sh" "$tmp/$m.manifest" "$tmp/payload.list" >"$tmp/pc.out" 2>&1 || ! grep -q -e 'no dir or file entry' -e 'the manifest is empty' "$tmp/pc.out"; then bad "payload-check accepted a manifest with no dir or file entry ($m)"; else pass "payload-check refuses a manifest with no dir or file entry ($m: $(head -n 1 "$tmp/pc.out"))"; fi
done
: >"$tmp/empty.list"
if sh "$root/packaging/payload-check.sh" "$tmp/nodir.manifest" "$tmp/empty.list" >"$tmp/pc.out" 2>&1; then bad "payload-check accepted an empty list against a manifest with no dir or file entry"; else pass "payload-check refuses an empty list against a manifest with no dir or file entry ($(head -n 1 "$tmp/pc.out"))"; fi

# ---- c. the path list of preinstall ----
sed -n "/^paths='/,/'\$/p" "$pre" | sed -e "s/^paths='//" -e "s/'\$//" >"$tmp/pre.paths"
awk '{ k = $1; $2 = ""; sub(/^[^ ]+  /, ""); print k " " $0 }' "$tmp/want" >"$tmp/want.kp"
if [ -s "$tmp/pre.paths" ] && cmp -s "$tmp/want.kp" "$tmp/pre.paths"; then
	pass "the path list of preinstall is the manifest's"
else
	bad "the path list of preinstall differs from the manifest"
	diff "$tmp/want.kp" "$tmp/pre.paths" | sed 's/^/  /'
fi

# ---- d. minimum macFUSE version ----
dmin=$(awk '/^#define NTFSMAC_MACFUSE_MIN_(MAJOR|MINOR|PATCH)/ { printf "%s%s", sep, $3; sep = "." }' "$root/src/daemon/internal.h")
script_min() { awk -F= '/^min_major=/ { a = $2 } /^min_minor=/ { b = $2 } /^min_patch=/ { c = $2 } END { print a "." b "." c }' "$1"; }
pmin=$(script_min "$pre")
imin=$(script_min "$dev")
xmin=$(sed -n "s/.*var MACFUSE_MIN = '\\([0-9.]*\\)'.*/\\1/p" "$root/packaging/distribution.xml")
if [ -n "$dmin" ] && [ "$pmin" = "$dmin" ] && [ "$xmin" = "$dmin" ] && [ "$imin" = "$dmin" ]; then
	pass "minimum macFUSE $dmin in the daemon, preinstall, distribution.xml and dev-install.sh"
else
	bad "minimum macFUSE differs: daemon '$dmin', preinstall '$pmin', distribution.xml '$xmin', dev-install.sh '$imin'"
fi
# the check itself: from the test for macfuse.fs to the end of the refusal of an old version
# shellcheck disable=SC2016 # awk patterns of the text of the scripts
for s in "$pre" "$dev"; do
	awk '/^if \[ -L "\$macfuse" \]/ { on = 1 } on { print } on && /is too old/ { last = 1 } last && /^fi$/ { exit }' "$s" >"$tmp/mfcheck.${s##*/}"
done
if [ -s "$tmp/mfcheck.preinstall" ] && cmp -s "$tmp/mfcheck.preinstall" "$tmp/mfcheck.dev-install.sh"; then
	pass "dev-install.sh has the macFUSE check of preinstall"
else
	bad "the macFUSE check differs between preinstall and dev-install.sh (or is missing)"
	diff "$tmp/mfcheck.preinstall" "$tmp/mfcheck.dev-install.sh" | sed 's/^/  /'
fi

# ---- e. conflict classification ----
sed -n '/^conflict() {$/,/^}$/p' "$pre" >"$tmp/conflict.sh"
# shellcheck disable=SC1091
. "$tmp/conflict.sh"
for t in "ufsd_NTFS.fs=Paragon NTFS" "UFSD_ntfs.FS=Paragon NTFS" "tuxera_ntfs.fs=Tuxera NTFS" "ntfs.fs=" "NTFS.fs=" \
	"ntfsmac-x.fs=" "ntfsmac.fs=" "macfuse.fs=" "fuse-t.fs=" "exfat.fs=" "ntfs-3g.fs=another NTFS driver" \
	"Acme-NTFS.fs=another NTFS driver" "myntfs.fs=another NTFS driver" "ntfs-tool=" "=" ; do
	n=${t%%=*}
	w=${t#*=}
	g=$(conflict "$n")
	[ "$g" = "$w" ] || bad "preinstall conflict '$n': '$g', expected '$w'"
done
for n in ufsd_NTFS.fs tuxera_ntfs.fs ntfs.fs ntfsmac; do
	grep -q "\"$n\"" "$root/src/daemon/conflict.c" || bad "conflict.c no longer names $n; check preinstall against it"
done
pass "preinstall classifies bundle names as conflict.c does (15 names)"
sed -n '/^conflict() {$/,/^}$/p' "$dev" >"$tmp/conflict.dev"
if [ -s "$tmp/conflict.sh" ] && cmp -s "$tmp/conflict.sh" "$tmp/conflict.dev"; then
	pass "dev-install.sh has the function conflict of preinstall"
else
	bad "conflict differs between preinstall and dev-install.sh (or is missing)"
	diff "$tmp/conflict.sh" "$tmp/conflict.dev" | sed 's/^/  /'
fi

# ---- f. the right ----
sed -n "/^cat >\"\$stage\/right.plist\" <<'EOF'\$/,/^EOF\$/p" "$root/packaging/dev-install.sh" | sed '1d;$d' >"$tmp/right.dev"
sed -n "/^right_def='/,/'\$/p" "$post" | sed -e "s/^right_def='//" -e "s/'\$//" >"$tmp/right.post"
if [ -s "$tmp/right.dev" ] && cmp -s "$tmp/right.dev" "$tmp/right.post"; then
	pass "postinstall installs the right with the definition of dev-install.sh"
else
	bad "the right of postinstall differs from dev-install.sh"
	diff "$tmp/right.dev" "$tmp/right.post" | sed 's/^/  /'
fi

# ---- g. rules of the root-run scripts ----
for s in "$pre" "$post"; do
	n=${s##*/}
	# code lines only: comments and the quoted path and right blocks are dropped
	sed -e '/^[[:space:]]*#/d' -e "/^paths='/,/'\$/d" -e "/^right_def='/,/'\$/d" "$s" >"$tmp/code"
	[ "$(sed -n '2,$p' "$s" | grep -m1 -v '^#')" = "set -eu" ] || bad "$n: the first command is not set -eu"
	grep -qx 'PATH=/usr/bin:/bin:/usr/sbin:/sbin' "$s" || bad "$n: PATH is not set to the system directories"
	grep -qx 'umask 022' "$s" || bad "$n: no umask 022"
	if grep -n -E '\$\{?(HOME|TMPDIR|USER|LOGNAME|SUDO_[A-Z]+|INSTALLER_[A-Z_]+|PACKAGE_PATH|DSTROOT|DSTVOLUME|SCRIPT_NAME|PWD|IFS|SHELL|ENV)\b' "$tmp/code"; then
		bad "$n reads an environment variable"
	fi
	# outside the functions (whose $1 and $* are their own arguments) and the quoted awk programs
	sed -e '/^[a-z_]*() {.*}$/d' -e '/^[a-z_]*() {/,/^}$/d' -e "s/'[^']*'//g" "$tmp/code" >"$tmp/top"
	if grep -n -E '\$\{?[0-9@*#]' "$tmp/top" | grep -v -E '\$\{3:-\}|\$\{#hash\}'; then
		bad "$n uses an argument other than \$3"
	fi
	if grep -n -E '(^|[;&|[:space:]])(eval|source|exec)[[:space:]]|(^|[;&|[:space:]])\.[[:space:]]' "$tmp/code"; then
		bad "$n has eval, source, exec or ."
	fi
	tools='launchctl|security|plutil|codesign|pkgutil|stat|sw_vers|uname|mkdir|rm|rmdir|mv|cp|chown|chmod|sed|awk|tr|mktemp|sleep|tail|cat|grep|printf|pwd|install|ditto|kill|killall|logger|id|find|xargs|ln|touch|head|dirname|basename|env|sudo|sh|bash|zsh|ps|mount|umount|ls|readlink'
	if sed -e 's/"[^"]*"//g' -e "s/'[^']*'//g" "$tmp/code" | grep -n -E "(^|[;&|(\`[:space:]]|\\\$\\()($tools)([[:space:]]|\$)"; then
		bad "$n runs a program without its absolute path (lines above)"
	fi
	[ "$fail" -ne 0 ] || pass "$n: set -eu, fixed PATH, umask, no environment, only \$3, absolute programs"
done

# ---- h. package identifiers ----
want_id=org.ntfs-macos.pkg.v2
old_id=org.ntfs-macos.pkg
id_bad=0
for f in packaging/build-pkg.sh packaging/scripts/preinstall packaging/uninstall.sh; do
	[ "$(sed -n 's/^pkg_id=//p' "$root/$f")" = "$want_id" ] || { bad "$f: pkg_id is not $want_id"; id_bad=1; }
done
for f in packaging/scripts/preinstall packaging/uninstall.sh; do
	[ "$(sed -n 's/^old_pkg_id=//p' "$root/$f")" = "$old_id" ] || { bad "$f: old_pkg_id is not $old_id"; id_bad=1; }
done
for f in tests/integration/packaging/pkg_release_vm_guest.sh tests/integration/packaging/pkg_preflight_vm_guest.sh; do
	[ "$(sed -n 's/^PKGID=//p' "$root/$f")" = "$want_id" ] || { bad "$f: PKGID is not $want_id"; id_bad=1; }
done
if grep -n 'org\.ntfs-macos\.pkg\([^.]\|$\)' "$root/scripts/release-local.sh"; then bad "release-local.sh names the receipt of the earlier layout"; id_bad=1; fi
grep -q "pkgutil --pkg-info $want_id" "$root/scripts/release-local.sh" || { bad "release-local.sh does not check the receipt $want_id"; id_bad=1; }
[ "$id_bad" -eq 1 ] || pass "the package identifier is $want_id everywhere, and preinstall and uninstall.sh know the earlier $old_id"

# ---- i. no downgrade ----
dg=0
[ "$(grep -c "^new_version='@VERSION@'\$" "$pre")" = 1 ] || { bad "preinstall has no single new_version='@VERSION@' line"; dg=1; }
grep -q "^sed \"s/^new_version='@VERSION@'" "$root/packaging/build-pkg.sh" || { bad "build-pkg.sh does not write the version into preinstall"; dg=1; }
# the substitution of build-pkg.sh, as it runs there
pv=$(sed -n 's/^project(ntfs-macos VERSION \([0-9][0-9.]*\).*/\1/p' "$root/CMakeLists.txt")
sed "s/^new_version='@VERSION@'\$/new_version='$pv'/" "$pre" >"$tmp/pre.sub"
if grep -qx "new_version='$pv'" "$tmp/pre.sub" && ! grep -q '@VERSION@' "$tmp/pre.sub" && sh -n "$tmp/pre.sub"; then :; else
	bad "the version $pv is not written into preinstall as build-pkg.sh does it"; dg=1
fi
sed -n '/^ver_older() {$/,/^}$/p' "$pre" >"$tmp/ver.sh"
# shellcheck disable=SC1091
. "$tmp/ver.sh"
for t in "0.1.0 0.2.0 0" "0.2.0 0.1.0 1" "0.1.0 0.1.0 1" "0.1 0.1.0 1" "0.1.0 0.1 1" "0.9 0.10 0" "0.10 0.9 1" \
	"1.0.0 0.99.99.99 1" "0.99.99.99 1.0.0 0" "1.2.3.4 1.2.3.5 0" "x 0.1 2" "0.1 x 2" "0.1.0- 0.1.0 2" "0.1.0-dev 0.1.0 2" \
	"1.2.3.4.5 1 2" "1234567890 1 2" ".1 1 2" "1. 1 2" "1..2 1 2"; do
	# shellcheck disable=SC2086 # the three words of the case
	set -- $t
	ver_older "$1" "$2"
	g=$?
	[ "$g" = "$3" ] || { bad "ver_older $1 $2: $g, expected $3"; dg=1; }
done
ver_older "" 0.1
[ $? = 2 ] || { bad "ver_older of an empty version is not 2"; dg=1; }
ln_dg=$(grep -n '^# ---- 6. no downgrade' "$pre" | cut -d: -f1)
ln_stop=$(grep -n 'launchctl bootout' "$pre" | head -n 1 | cut -d: -f1)
ln_pass=$(grep -n '^say "preflight passed' "$pre" | cut -d: -f1)
if [ -n "$ln_dg" ] && [ -n "$ln_stop" ] && [ -n "$ln_pass" ] && [ "$ln_dg" -lt "$ln_pass" ] && [ "$ln_pass" -lt "$ln_stop" ]; then :; else
	bad "the downgrade check is not before 'preflight passed' and the stop of the daemon"; dg=1
fi
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -q 'refuse "this package is ntfs-macos $new_version, older than the installed $inst_ver' "$pre" || { bad "preinstall has no downgrade refusal text"; dg=1; }
[ "$dg" -eq 1 ] || pass "preinstall refuses a downgrade: version $pv written by build-pkg.sh, ver_older (20 cases), before the daemon is stopped"

# ---- j. the fault-layer check (T-M7-44) ----
fj=0
fc=$root/packaging/faultio-check.sh
# the stand-in engine files are object files (nm refuses anything else): one without the markers and
# the mutant, which holds the string NTFSMAC_FAULT_PLAN
fj_cc=${CC:-cc}
printf 'const char *engine_name(void) { return "a stand-in engine"; }\n' >"$tmp/engine.c"
printf 'const char *engine_name(void) { return "NTFSMAC_FAULT_PLAN"; }\n' >"$tmp/engine_mutant.c"
if "$fj_cc" -c -o "$tmp/engine.o" "$tmp/engine.c" >"$tmp/fc.out" 2>&1 &&
	"$fj_cc" -c -o "$tmp/engine.mutant.o" "$tmp/engine_mutant.c" >>"$tmp/fc.out" 2>&1; then
	sh "$fc" "$tmp/engine.o" >"$tmp/fc.out" 2>&1 || { bad "faultio-check.sh refuses a file without the markers: $(cat "$tmp/fc.out")"; fj=1; }
	sh "$fc" "$tmp/engine.o" "$tmp/engine.mutant.o" >"$tmp/fc.out" 2>&1
	fj_rc=$?
	if [ "$fj_rc" -ne 1 ] || ! grep -q 'engine\.mutant\.o has the fault layer' "$tmp/fc.out"; then
		bad "faultio-check.sh did not refuse the mutant with NTFSMAC_FAULT_PLAN (exit $fj_rc): $(cat "$tmp/fc.out")"; fj=1
	fi
else
	bad "cannot compile the stand-in engine files with $fj_cc: $(cat "$tmp/fc.out")"; fj=1
fi
sh "$fc" "$tmp/no-such-file" >"$tmp/fc.out" 2>&1
fj_rc=$?
[ "$fj_rc" -eq 2 ] || { bad "faultio-check.sh of a missing file exits $fj_rc, not 2"; fj=1; }
# a file that nm cannot read is an error (exit 2), never a pass
printf 'not an object file\n' >"$tmp/engine.txt"
sh "$fc" "$tmp/engine.txt" >"$tmp/fc.out" 2>&1
fj_rc=$?
[ "$fj_rc" -eq 2 ] || { bad "faultio-check.sh of a file that nm cannot read exits $fj_rc, not 2: $(cat "$tmp/fc.out")"; fj=1; }
# shellcheck disable=SC2016 # the text of the scripts, not an expansion
fj_call='sh "$here/faultio-check.sh" "$@"'
fj_first() { grep -n -E "$2" "$1" | head -n 1 | cut -d: -f1; }
fj_b=$(grep -n "^$fj_call || die " "$root/packaging/build-pkg.sh" | head -n 1 | cut -d: -f1)
fj_bp=$(fj_first "$root/packaging/build-pkg.sh" '^pkgbuild ')
if [ -z "$fj_b" ] || [ -z "$fj_bp" ] || [ "$fj_b" -ge "$fj_bp" ]; then
	bad "build-pkg.sh does not call faultio-check.sh before pkgbuild (call line ${fj_b:-none}, pkgbuild line ${fj_bp:-none})"; fj=1
fi
fj_d=$(grep -n "^$fj_call || die " "$root/packaging/dev-install.sh" | head -n 1 | cut -d: -f1)
fj_dc=$(fj_first "$root/packaging/dev-install.sh" '^[[:space:]]*(release_volumes &&|priv (launchctl|install|rm|security|ln) )')
if [ -z "$fj_d" ] || [ -z "$fj_dc" ] || [ "$fj_d" -ge "$fj_dc" ]; then
	bad "dev-install.sh does not call faultio-check.sh, outside any if, before its first change (call line ${fj_d:-none}, first change line ${fj_dc:-none})"; fj=1
fi
[ "$fj" -eq 1 ] || pass "faultio-check.sh accepts a clean file, refuses the NTFSMAC_FAULT_PLAN mutant, a missing file and a file nm cannot read; build-pkg.sh calls it before pkgbuild (line $fj_b < $fj_bp), dev-install.sh before its first change (line $fj_d < $fj_dc)"

# ---- k. volumes in use (U-PKG-12, T-M7-26) ----
vk=0
: >"$tmp/vblock.first"
un=$root/packaging/uninstall.sh
dev=$root/packaging/dev-install.sh
vblock() { awk '/^# >>> volumes in use/ { on = 1 } on { print } /^# <<< volumes in use/ { on = 0 }' "$1"; }
# the first line of FILE, outside the block, that matches the ERE (0 when none)
vline() { awk -v re="$2" '/^# >>> volumes in use/ { on = 1 } !on && $0 ~ re { print NR; exit } /^# <<< volumes in use/ { on = 0 }' "$1" | grep . || echo 0; }
for s in "$pre" "$un" "$dev"; do
	n=${s#"$root"/}
	if [ "$(grep -c '^# >>> volumes in use' "$s")" != 1 ] || [ "$(grep -c '^# <<< volumes in use$' "$s")" != 1 ]; then
		bad "$n: the block markers of the volumes in use are not there exactly once"; vk=1; continue
	fi
	vblock "$s" >"$tmp/vblock.cur"
	if [ ! -s "$tmp/vblock.first" ]; then cp "$tmp/vblock.cur" "$tmp/vblock.first"; elif ! cmp -s "$tmp/vblock.first" "$tmp/vblock.cur"; then
		bad "$n: the block of the volumes in use differs from the one in preinstall"; diff "$tmp/vblock.first" "$tmp/vblock.cur" | sed 's/^/  /'; vk=1
	fi
	if awk '{ n = split($0, w, /[^A-Za-z0-9_]+/); for (i = 1; i <= n; i++) if (w[i] == "umount" || w[i] == "priv") { print "  " NR ": " $0; f = 1 } } END { exit !f }' "$tmp/vblock.cur"; then
		bad "$n: the block runs umount or priv itself (only vol_umount may)"; vk=1
	fi
	# shellcheck disable=SC2016 # the text of the script, not an expansion
	case $s in "$dev") want='vol_umount() { priv /sbin/umount "$1"; }' ;; *) want='vol_umount() { /sbin/umount "$1"; }' ;; esac
	d_all=$(grep -c '^[[:space:]]*vol_umount()' "$s")
	d_at=$(vline "$s" '^vol_umount[(][)] ')
	d_ok=$(grep -n -x -F -- "$want" "$s" | cut -d: -f1)
	c_at=$(vline "$s" '^[^#]*release_volumes( |$)')
	b_at=$(vline "$s" '^[^#]*launchctl bootout')
	if [ "$d_all" = 1 ] && [ "$d_at" -gt 0 ] && [ "$d_at" = "$d_ok" ] && [ "$c_at" -gt "$d_at" ] && [ "$b_at" -gt "$c_at" ]; then :; else
		bad "$n: vol_umount defined $d_all time(s), at $d_at (the expected text at '$d_ok'); release_volumes called at $c_at; first launchctl bootout at $b_at"; vk=1
	fi
	# shellcheck disable=SC2016 # the text of the script, not an expansion
	case $s in "$dev") want='vol_run() { priv "$@"; }' ;; *) want='vol_run() { "$@"; }' ;; esac
	r_all=$(grep -c '^[[:space:]]*vol_run()' "$s")
	r_at=$(vline "$s" '^vol_run[(][)] ')
	r_ok=$(grep -n -x -F -- "$want" "$s" | cut -d: -f1)
	if [ "$r_all" = 1 ] && [ "$r_at" -gt 0 ] && [ "$r_at" = "$r_ok" ] && [ "$c_at" -gt "$r_at" ]; then :; else
		bad "$n: vol_run defined $r_all time(s), at $r_at (the expected text at '$r_ok'); release_volumes called at $c_at"; vk=1
	fi
	if [ "$s" = "$pre" ]; then
		p_at=$(grep -n '^say "preflight passed' "$pre" | cut -d: -f1)
		[ -n "$p_at" ] && [ "$c_at" -gt "$p_at" ] || { bad "preinstall: release_volumes ($c_at) is not after 'preflight passed' ($p_at)"; vk=1; }
	fi
done
# the block with stand-ins (it is plain functions; ro_show comes from the root-only block)
sed -e 's|/bin/ps |fake_ps |g' -e 's|/sbin/mount)|fake_mount)|g' -e 's|/bin/sleep |fake_sleep |g' -e 's|/bin/launchctl |fake_launchctl |g' "$tmp/vblock.first" >"$tmp/vblock.sh"
if grep -v '^[[:space:]]*#' "$tmp/vblock.sh" | grep -n -e '/bin/ps' -e '/sbin/mount' -e '/bin/sleep' -e '/bin/launchctl'; then bad "the block calls ps, mount, sleep or launchctl in a form the stand-ins do not replace"; vk=1; fi
awk '/^# >>> root-only check/ { on = 1 } on { print } /^# <<< root-only check/ { on = 0 }' "$pre" >"$tmp/ro.sh"
# the stand-ins, called from the block. The daemon of the stand-in launchctl has pid 200.
# shellcheck disable=SC2329
fake_launchctl() { [ ! -f "$tmp/launchctl.fail" ] || return 1; printf '%s = {\n\tactive count = 1\n\tpid = 200\n}\n' "system/$2"; }
# fake_ps: as /bin/ps prints it: the bytes of a non-ASCII name as they are only with
# LC_ALL=en_US.UTF-8; in any other locale (the C locale of a package script) in vis(3) form, as
# /Volumes/CafM-CM-) for /Volumes/Café (T-M7-63); with ps.vis in every locale (a code point that
# the C library does not count as printable)
# shellcheck disable=SC2329
fake_ps() {
	[ ! -f "$tmp/ps.fail" ] || return 1
	if [ "${LC_ALL:-}" = en_US.UTF-8 ] && [ ! -f "$tmp/ps.vis" ]; then cat "$tmp/ps.table"; else LC_ALL=C sed "s/$eacute/M-CM-)/g" "$tmp/ps.table"; fi
}
# shellcheck disable=SC2329
fake_mount() { [ ! -f "$tmp/mount.fail" ] || return 1; cat "$tmp/mount.table"; }
# fake_sleep: logs; a worker in the slow file exits at the second wait of 1 s
# shellcheck disable=SC2329
fake_sleep() {
	echo "$*" >>"$tmp/sleep.log"
	if [ -s "$tmp/slow" ] && [ "$(grep -c -x 1 "$tmp/sleep.log")" -ge 2 ]; then drop_worker "$(cat "$tmp/slow")"; fi
	if [ -s "$tmp/slowj" ] && [ "$(grep -c -x 1 "$tmp/sleep.log")" -ge 2 ]; then mv "$tmp/journal/$(cat "$tmp/slowj")" "$tmp/journal/cleared/"; : >"$tmp/slowj"; fi
}
# shellcheck disable=SC2329
# vol_run: the reading commands of the journal; with run.fail every command fails (sudo refused),
# with find.fail only the listing fails, with teste2 `test -e` exits 2 (cannot tell)
# shellcheck disable=SC2329
vol_run() {
	[ ! -f "$tmp/run.fail" ] || return 1
	if [ -f "$tmp/find.fail" ] && [ "$1" = /usr/bin/find ]; then return 1; fi
	if [ -f "$tmp/teste2" ] && [ "$1" = /bin/test ] && [ "$2" = -e ]; then return 2; fi
	"$@"
}
# shellcheck disable=SC2329
drop_worker() { grep -v -F " $1 -o " "$tmp/ps.table" >"$tmp/ps.new"; mv "$tmp/ps.new" "$tmp/ps.table"; }
# shellcheck disable=SC2329
drop_mount() { grep -v -F " on $1 (" "$tmp/mount.table" >"$tmp/mount.new"; mv "$tmp/mount.new" "$tmp/mount.table"; }
# vol_umount: logs each call; per mount point a mode in umount.mode: fail (always, with the error
# of umount), once (fails once, then unmounts), gone (fails, but the mount leaves the table and the
# worker exits), stay (unmounts, the worker never exits), slow (unmounts, the worker exits at the
# second wait); else it unmounts and the worker exits
# shellcheck disable=SC2329
vol_umount() {
	printf '%s|%s\n' "$#" "$*" >>"$tmp/umount.log"
	case $1 in -*) echo FORCED >>"$tmp/umount.log" ;; esac
	vu_m=$(awk -F'\t' -v p="$1" '$1 == p { print $2 }' "$tmp/umount.mode")
	vu_n=$(grep -c -x -F "1|$1" "$tmp/umount.log")
	case $vu_m in
	fail) echo "umount: unmount($1): Resource busy -- try 'diskutil unmount'" >&2; return 1 ;;
	once) [ "$vu_n" -ge 2 ] || return 1 ;;
	gone) drop_mount "$1"; drop_worker "$1"; return 1 ;;
	stay) drop_mount "$1"; return 0 ;;
	slow) drop_mount "$1"; printf '%s' "$1" >"$tmp/slow"; return 0 ;;
	esac
	drop_mount "$1"
	drop_worker "$1"
	return 0
}
# shellcheck disable=SC1091
. "$tmp/ro.sh"
# set by the block
vm_busy=
vm_freed=
vm_late=
vm_unknown=
vm_notes=
vm_nl=
vm_ents=
# shellcheck disable=SC1091
. "$tmp/vblock.sh"
# shellcheck disable=SC2034 # read by the block
vm_jdir=$tmp/journal
ev=$root/tests/results/evidence/pkg-release/2026-11-27-811c186/i-pkg-03-04.txt
evline=$(sed -n 's/^  worker: \(\/usr\/local\/libexec\/ntfs-macos\/ntfsmac-worker .*\)$/\1/p' "$ev" 2>/dev/null | head -n 1)
[ -n "$evline" ] || { bad "no worker line in $ev (the ps line of an installed worker, I-PKG-03)"; vk=1; }
W=/usr/local/libexec/ntfs-macos/ntfsmac-worker
O='-o backend=fskit,local,norecover,noatime,uid=501,gid=20'
# the UTF-8 bytes of e with acute accent, and a mount point with it (T-M7-63)
eacute=$(printf '\303\251')
cafe=/Volumes/Caf$eacute
# the ps table as `ps -o pid=,ppid=,args=` prints it: PID PPID ARGS, the numbers right-aligned
vk_ps() { awk -F'|' '{ printf "%5d %5d %s\n", $1, $2, $3 }'; }
vk_tables() {
	vk_ps >"$tmp/ps.table" <<VK_EOF
1|0|/sbin/launchd
200|1|/usr/local/libexec/ntfs-macos/ntfsmacd
301|200|$evline
302|200|$W /dev/fd/4 /Volumes/second $O
250|200|/bin/launchctl asuser 501 /usr/local/libexec/ntfs-macos/ntfsmacd --exec-as 501 20 /usr/bin/sandbox-exec -p x $W /dev/fd/12 /Volumes/My Disk $O,volname=My Disk
251|250|/usr/bin/sandbox-exec -p x $W /dev/fd/12 /Volumes/My Disk $O,volname=My Disk
303|251|$W /dev/fd/12 /Volumes/My Disk $O,volname=My Disk
304|200|$W /dev/fd/13 /Volumes/x -o y $O,volname=x -o y
800|1|/bin/zsh -l
900|800|$W /dev/fd/3 /Volumes/notme $O
901|1|$W /dev/fd/3 /Volumes/notme $O
910|909|$W /dev/fd/3 /Volumes/notme $O
305|200|/usr/bin/grep -F $W /dev/fd/5 /Volumes/clean64m4k $O
306|200|sudo $W /dev/fd/5 /Volumes/notme $O
307|200|/tmp/build/$W /dev/fd/5 /Volumes/notme $O
308|200|$W /dev/fd/x /Volumes/notme $O
309|200|$W /dev/fd/6 /Volumes/notmounted $O
310|200|$W /dev/fd/7 /Volumes/.. $O
311|200|$W /dev/fd/8 /Volumes/a..b $O
312|200|$W /dev/fd/9 /Volumes/../notme $O
313|200|$W /dev/fd/10 /Volumes/sub/notme $O
314|200|$W /dev/fd/11 /Volumes/usb $O
315|200|$W /dev/fd/14 /private/tmp/notme $O
316|200|$W /dev/fd/15 /Volumes/notme
317|200|$W /dev/fd/16 /Volumes/notme -o a b
318|200|$W /dev/fd/17 $cafe $O,volname=Caf$eacute
VK_EOF
	cat >"$tmp/mount.table" <<'VK_EOF'
/dev/disk3s1s1 on / (apfs, sealed, local, read-only, journaled)
/dev/disk7s1 on /Volumes/clean64m4k (macfuse, local, nodev, nosuid, noowners, noatime, fskit, mounted by admin)
/dev/disk8s1 on /Volumes/second (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk9s1 on /Volumes/My Disk (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk10s1 on /Volumes/x -o y (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk11s1 on /Volumes/notme (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk12s1 on /Volumes/.. (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk13s1 on /Volumes/a..b (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk14s1 on /Volumes/sub/notme (macfuse, local, nodev, nosuid, mounted by admin)
/dev/disk15s1 on /Volumes/usb (msdos, local, nodev, nosuid, noowners)
/dev/disk16s1 on /private/tmp/notme (macfuse, local, nodev, nosuid, mounted by admin)
user@host:/ on /Volumes/remote (macfuse, nodev, nosuid, synchronous, mounted by admin)
/dev/disk18s1 on /Volumes/sshfs-home (macfuse, nodev, nosuid, synchronous, mounted by admin)
VK_EOF
	printf '/dev/disk17s1 on %s (macfuse, local, nodev, nosuid, mounted by admin)\n' "$cafe" >>"$tmp/mount.table"
	[ ! -f "$tmp/umount.log" ] || cat "$tmp/umount.log" >>"$tmp/umount.all"
	: >"$tmp/umount.log"
	: >"$tmp/umount.mode"
	: >"$tmp/sleep.log"
	rm -f "$tmp/ps.vis" "$tmp/ps.fail" "$tmp/mount.fail" "$tmp/launchctl.fail" "$tmp/slow" "$tmp/slowj" "$tmp/run.fail" "$tmp/find.fail" "$tmp/teste2"
	rm -rf "$tmp/journal" "$tmp/outside"
	mkdir -p "$tmp/journal/cleared" "$tmp/outside"
}
# vk_entry CREATED DEVICE: a journal entry (format 2) of a session on DEVICE, made at CREATED
vk_entry() {
	printf 'ntfsmac-journal 2\nserial 0123456789ABCDEF\nlabel 636c65616e\ntotal_sectors 131072\nsession_id 7\ncreated %s\nupdated 1\nlogfile_lsn_at_start 0\nmarker set\nstate open\nmount 501 0000000D00000013 %s\nend\n' "$1" "$(printf '%s' "$2" | od -An -v -tx1 | tr -d ' \n')"
}
# keep_only PATTERN...: only the daemon and the workers whose line holds one of the fixed strings.
# The mount table stays whole: the mounts that no kept worker serves are mounts without a worker of
# the daemon (as an sshfs or another macFUSE file system is), which do not count (T-M7-63).
keep_only() {
	: >"$tmp/ps.new"
	grep -F '/ntfsmacd' "$tmp/ps.table" | grep -v -F -e "$W" >>"$tmp/ps.new"
	for ko in "$@"; do grep -F -e "$ko" "$tmp/ps.table" | grep -v -F -e "$W /dev/fd/12" >>"$tmp/ps.new"; done
	mv "$tmp/ps.new" "$tmp/ps.table"
}
# T-M7-164: the worker line of this version (volname, which may hold a space) and of an older one
for vl in DATA 'My Disk' 'DATA 2' 'x -o y' "Caf$eacute 2"; do
	for vl_o in "$O" "$O,volname=$vl"; do
		vl_got=$(printf '%s\n' "$W /dev/fd/5 /Volumes/$vl $vl_o" | vm_leaf)
		if [ "$vl_got" = "/Volumes/$vl" ]; then pass "vm_leaf: '$vl' from '${vl_o##*gid=20}'"; else bad "vm_leaf: '$vl' with '${vl_o##*gid=20}' gives '$vl_got'"; vk=1; fi
	done
done
vk_tables
printf '%s\n' /Volumes/clean64m4k /Volumes/second "/Volumes/My Disk" "/Volumes/x -o y" /Volumes/a..b "$cafe" >"$tmp/sm.want"
(unset LC_ALL LC_CTYPE LANG; served_mounts) >"$tmp/sm.got"
if cmp -s "$tmp/sm.want" "$tmp/sm.got"; then
	pass "served_mounts: the recorded worker line, a second worker, a worker below launchctl and sandbox-exec processes, a space, ' -o ', '..' inside the leaf (a..b) and a non-ASCII name (ps under LC_ALL=en_US.UTF-8, whatever the caller's locale) in the mount point; not a look-alike that does not descend from the daemon, another program, another path, a mount point outside /Volumes, the leaf '..' or a further /, not mounted or not a macfuse mount"
else
	bad "served_mounts prints other mount points"; diff "$tmp/sm.want" "$tmp/sm.got" | sed 's/^/  /'; vk=1
fi
# the look-alike of another user alone (the real workers gone): not listed
vk_tables
grep -v -F -e "$evline" -e '/Volumes/second' -e '/Volumes/My Disk' -e '/Volumes/x -o y' -e '/Volumes/a..b' -e "$cafe" "$tmp/ps.table" >"$tmp/ps.new" && mv "$tmp/ps.new" "$tmp/ps.table"
if [ -z "$(served_mounts)" ]; then pass "served_mounts: a process that only looks like a worker (not below the daemon) is not listed"; else bad "served_mounts lists a look-alike worker: $(served_mounts | tr '\n' ' ')"; vk=1; fi
# no daemon: nothing
vk_tables
: >"$tmp/launchctl.fail"
if [ -z "$(served_mounts)" ]; then pass "served_mounts: nothing without a running daemon"; else bad "served_mounts lists volumes without a daemon"; vk=1; fi
calls() { grep -c -x -F "1|$1" "$tmp/umount.log"; }
# one of two volumes always fails
vk_tables
printf '%s\t%s\n' /Volumes/second fail >"$tmp/umount.mode"
keep_only "$evline" '/Volumes/second'
release_volumes
r=$?
if [ "$r" = 1 ] && [ "$vm_busy" = "/Volumes/second$vm_nl" ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ -z "$vm_late" ] &&
	[ "$(calls /Volumes/second)" = 3 ] && [ "$(calls /Volumes/clean64m4k)" = 1 ] && [ "$(wc -l <"$tmp/sleep.log" | tr -d ' ')" = 2 ] &&
	[ "$(sort -u "$tmp/sleep.log")" = 2 ]; then
	pass "release_volumes: a volume that stays busy is named alone after 3 calls (2 waits of 2 s), the other is unmounted, return 1"
else
	bad "release_volumes with a busy volume: return $r, busy '$vm_busy', freed '$vm_freed', late '$vm_late', calls $(calls /Volumes/second)/$(calls /Volumes/clean64m4k), waits $(tr '\n' ' ' <"$tmp/sleep.log")"; vk=1
fi
[ "$(vm_show "$vm_busy")" = '"/Volumes/second"' ] || { bad "vm_show: '$(vm_show "$vm_busy")'"; vk=1; }
if [ "$(printf '%s' "$vm_notes" | grep -c .)" = 3 ] && printf '%s' "$vm_notes" | grep -q -F 'unmount of "/Volumes/second" failed (call 3 of 3): "umount: unmount?/Volumes/second?: Resource busy -- try ?diskutil unmount?"'; then
	pass "release_volumes keeps the error of each failed umount call for the log, through ro_show"
else
	bad "vm_notes: '$vm_notes'"; vk=1
fi
case $(vm_why) in
'an NTFS volume is in use and cannot be unmounted: "/Volumes/second".'*'The volumes "/Volumes/clean64m4k" were unmounted cleanly;'*) pass "vm_why names the busy volume and the one unmounted" ;;
*) bad "vm_why: '$(vm_why)'"; vk=1 ;;
esac
# EBUSY once, then the unmount succeeds
vk_tables
keep_only "$evline"
printf '%s\t%s\n' /Volumes/clean64m4k once >"$tmp/umount.mode"
release_volumes
r=$?
if [ "$r" = 0 ] && [ -z "$vm_busy" ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(calls /Volumes/clean64m4k)" = 2 ] &&
	! grep -qF ' on /Volumes/clean64m4k (' "$tmp/mount.table"; then
	pass "release_volumes: a volume that is busy once is unmounted by the second call, return 0"
else
	bad "release_volumes with one EBUSY: return $r, busy '$vm_busy', freed '$vm_freed', calls $(calls /Volumes/clean64m4k)"; vk=1
fi
# a failed call after which the mount is gone counts as unmounted
vk_tables
keep_only "$evline"
printf '%s\t%s\n' /Volumes/clean64m4k gone >"$tmp/umount.mode"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(calls /Volumes/clean64m4k)" = 1 ] && [ ! -s "$tmp/sleep.log" ]; then
	pass "release_volumes: a failed call after which the mount left the table counts as unmounted (no retry)"
else
	bad "release_volumes with a mount gone after a failed call: return $r, freed '$vm_freed', calls $(calls /Volumes/clean64m4k)"; vk=1
fi
# the worker exits only at the second wait of 1 s: released
vk_tables
keep_only "$evline"
printf '%s\t%s\n' /Volumes/clean64m4k slow >"$tmp/umount.mode"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ -z "$vm_late" ] && [ "$(tr '\n' ' ' <"$tmp/sleep.log")" = "1 1 " ]; then
	pass "release_volumes: after the unmount it waits until the worker has exited (2 waits of 1 s), return 0"
else
	bad "release_volumes with a worker that exits late: return $r, freed '$vm_freed', late '$vm_late', waits $(tr '\n' ' ' <"$tmp/sleep.log")"; vk=1
fi
# the worker never exits: late, bounded
vk_tables
keep_only "$evline" '/Volumes/second'
printf '%s\t%s\n' /Volumes/clean64m4k stay >"$tmp/umount.mode"
release_volumes
r=$?
if [ "$r" = 1 ] && [ "$vm_late" = "/Volumes/clean64m4k$vm_nl" ] && [ "$vm_freed" = "/Volumes/second$vm_nl" ] && [ -z "$vm_busy" ] &&
	[ "$(grep -c -x 1 "$tmp/sleep.log")" = 15 ] && [ "$(wc -l <"$tmp/sleep.log" | tr -d ' ')" = 15 ]; then
	pass "release_volumes: a worker that does not exit after the unmount is late after 15 waits of 1 s, return 1"
else
	bad "release_volumes with a worker that never exits: return $r, late '$vm_late', freed '$vm_freed', waits $(wc -l <"$tmp/sleep.log" | tr -d ' ')"; vk=1
fi
case $(vm_why) in
'an NTFS volume was unmounted, but the daemon did not end its session within 15 s (its worker or its journal entry is still there): "/Volumes/clean64m4k".'*) pass "vm_why names the volume whose session did not end" ;;
*) bad "vm_why for a late volume: '$(vm_why)'"; vk=1 ;;
esac
# the session journal: the hex of a device path, the entries of one device
[ "$(vm_hex /dev/disk7s1)" = 2f6465762f6469736b377331 ] || { bad "vm_hex /dev/disk7s1: '$(vm_hex /dev/disk7s1)'"; vk=1; }
vk_tables
[ "$(vm_dev_of /Volumes/clean64m4k "$(cat "$tmp/mount.table")")" = /dev/disk7s1 ] && [ "$(vm_dev_of "/Volumes/My Disk" "$(cat "$tmp/mount.table")")" = /dev/disk9s1 ] &&
	[ -z "$(vm_dev_of /Volumes/usb "$(cat "$tmp/mount.table")")" ] && [ -z "$(vm_dev_of /Volumes/bad "/dev/disk7s1x on /Volumes/bad (macfuse, local)")" ] ||
	{ bad "vm_dev_of: the device of a macfuse mount point"; vk=1; }
vk_journal() {
	vk_entry 1764547200 /dev/disk7s1 >"$tmp/journal/0123456789ABCDEF-0000000000020000"
	vk_entry 1764547200 /dev/disk8s1 >"$tmp/journal/1111111111111111"
	vk_entry 1764547200 /dev/disk7s1 >"$tmp/outside/AAAAAAAAAAAAAAAA"
	ln -s "$tmp/outside/AAAAAAAAAAAAAAAA" "$tmp/journal/AAAAAAAAAAAAAAAA"
	vk_entry 1764547200 /dev/disk7s1 >"$tmp/journal/.0123456789ABCDEF-0000000000020000.tmp"
	vk_entry 1764547200 /dev/disk7s1 >"$tmp/journal/cleared/0123456789ABCDEF-20261201T000000Z"
	vk_entry 1764547200 /dev/disk7s10 >"$tmp/journal/2222222222222222"
	vk_entry 1764547200 /dev/disk7s1 >"$tmp/journal/0123456789abcdef"
}
vk_journal
vm_sessions /dev/disk7s1
r=$?
if [ "$r" = 0 ] && [ "$vm_ents" = "$tmp/journal/0123456789ABCDEF-0000000000020000$vm_nl" ]; then
	pass "vm_sessions: the entry of the device; not one of another device (disk8s1, disk7s10), a symbolic link, a temporary file, a tombstone or a name that is not an entry"
else
	bad "vm_sessions /dev/disk7s1: return $r, '$vm_ents'"; vk=1
fi
# the entry is removed at the second wait: released
vk_tables
vk_journal
keep_only "$evline"
printf '%s' 0123456789ABCDEF-0000000000020000 >"$tmp/slowj"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(tr '\n' ' ' <"$tmp/sleep.log")" = "1 1 " ] && [ -z "$vm_notes" ]; then
	pass "release_volumes: after the unmount it waits until the journal entry of the device is gone (2 waits of 1 s), return 0"
else
	bad "release_volumes with an entry removed late: return $r, freed '$vm_freed', late '$vm_late', waits $(tr '\n' ' ' <"$tmp/sleep.log"), notes '$vm_notes'"; vk=1
fi
# the entry stays: late after 15 waits
vk_tables
vk_journal
keep_only "$evline"
release_volumes
r=$?
if [ "$r" = 1 ] && [ "$vm_late" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(grep -c -x 1 "$tmp/sleep.log")" = 15 ] && [ "$(wc -l <"$tmp/sleep.log" | tr -d ' ')" = 15 ]; then
	pass "release_volumes: a journal entry that stays after the unmount makes the volume late after 15 waits of 1 s, return 1"
else
	bad "release_volumes with an entry that stays: return $r, late '$vm_late', waits $(wc -l <"$tmp/sleep.log" | tr -d ' ')"; vk=1
fi
# only entries of other devices, a link and a temporary file: no wait
vk_tables
vk_journal
rm -f "$tmp/journal/0123456789ABCDEF-0000000000020000"
keep_only "$evline"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ ! -s "$tmp/sleep.log" ]; then
	pass "release_volumes: an entry of another device, a symbolic link or a temporary file is not waited for"
else
	bad "release_volumes with only foreign entries: return $r, waits $(wc -l <"$tmp/sleep.log" | tr -d ' ')"; vk=1
fi
# the journal cannot be read (vol_run fails: sudo refused; or the listing fails): a note, and
# only the worker is waited for
for what in run find; do
	vk_tables
	vk_journal
	keep_only "$evline"
	: >"$tmp/$what.fail"
	release_volumes
	r=$?
	if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ ! -s "$tmp/sleep.log" ] &&
		printf '%s' "$vm_notes" | grep -q -F 'cannot read the session journal'; then
		pass "release_volumes: a journal that cannot be read ($what fails) is named in a note, and only the worker is waited for"
	else
		bad "release_volumes with an unreadable journal ($what fails): return $r, notes '$vm_notes'"; vk=1
	fi
done
# a read-only mount with an entry of its device (an old unclean session): no journal wait
vk_tables
vk_journal
keep_only "$evline"
sed 's|^\(/dev/disk7s1 on /Volumes/clean64m4k (macfuse, local,\)|\1 read-only,|' "$tmp/mount.table" >"$tmp/mount.new" && mv "$tmp/mount.new" "$tmp/mount.table"
vm_ro_of /Volumes/clean64m4k "$(cat "$tmp/mount.table")" || { bad "vm_ro_of does not see the read-only mount"; vk=1; }
! vm_ro_of /Volumes/second "$(cat "$tmp/mount.table")" || { bad "vm_ro_of calls a read/write mount read-only"; vk=1; }
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ ! -s "$tmp/sleep.log" ]; then
	pass "release_volumes: a read-only mount waits for no journal entry, even when one of its device is left"
else
	bad "release_volumes with a read-only mount and an old entry: return $r, late '$vm_late', waits $(wc -l <"$tmp/sleep.log" | tr -d ' ')"; vk=1
fi
# two entries of the device: only the newest is waited for, the older one stays
vk_tables
vk_journal
keep_only "$evline"
vk_entry 1700000000 /dev/disk7s1 >"$tmp/journal/3333333333333333-0000000000040000"
vk_entry 99x /dev/disk7s1 >"$tmp/journal/4444444444444444"
vk_entry 1234567890123456789 /dev/disk7s1 >"$tmp/journal/5555555555555555"
vm_sessions /dev/disk7s1
[ "$vm_ents" = "$tmp/journal/0123456789ABCDEF-0000000000020000$vm_nl" ] || { bad "vm_sessions with two entries of the device: '$vm_ents'"; vk=1; }
printf '%s' 0123456789ABCDEF-0000000000020000 >"$tmp/slowj"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(tr '\n' ' ' <"$tmp/sleep.log")" = "1 1 " ] &&
	[ -f "$tmp/journal/3333333333333333-0000000000040000" ]; then
	pass "release_volumes: of two entries of the device only the newest (largest created) is waited for; an older one, one with a bad created and one with too many digits are not"
else
	bad "release_volumes with an older entry of the device: return $r, late '$vm_late', waits $(tr '\n' ' ' <"$tmp/sleep.log")"; vk=1
fi
# test -e cannot tell (exit 2): the entry does not count as gone; late after 15 waits
vk_tables
vk_journal
keep_only "$evline"
printf '%s' 0123456789ABCDEF-0000000000020000 >"$tmp/slowj"
: >"$tmp/teste2"
release_volumes
r=$?
if [ "$r" = 1 ] && [ "$vm_late" = "/Volumes/clean64m4k$vm_nl" ] && [ "$(wc -l <"$tmp/sleep.log" | tr -d ' ')" = 15 ]; then
	pass "release_volumes: test -e that exits 2 does not count as a gone entry (late after 15 waits)"
else
	bad "release_volumes with test -e exiting 2: return $r, late '$vm_late', waits $(wc -l <"$tmp/sleep.log" | tr -d ' ')"; vk=1
fi
# all six served volumes, all idle; the workers of the daemon with another form or an unmounted or
# non-macfuse volume gone (each of those refuses, below); the mounts of the look-alikes, the
# remote mount and the FSKit-style foreign mounts /Volumes/notme and /Volumes/sshfs-home stay
vk_tables
awk '$1 !~ /^(308|309|310|312|313|314|315|316|317)$/' "$tmp/ps.table" >"$tmp/ps.new" && mv "$tmp/ps.new" "$tmp/ps.table"
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$(printf '%s' "$vm_freed" | grep -c .)" = 6 ] && [ "$(grep -c '^1|' "$tmp/umount.log")" = 6 ] && [ ! -s "$tmp/sleep.log" ]; then
	pass "release_volumes: six idle volumes, one call each"
else
	bad "release_volumes with six idle volumes: return $r, freed '$vm_freed', unknown '$vm_unknown'"; vk=1
fi
# T-M7-63: a volume whose leaf holds '..' and one with a non-ASCII name, both idle and the
# caller with no locale: both are unmounted (the old block left them out and booted out the
# daemon under them)
vk_tables
keep_only /Volumes/a..b "$cafe"
(
	unset LC_ALL LC_CTYPE LANG
	release_volumes
	echo "$?|$vm_freed|$vm_unknown" >"$tmp/rv.out"
)
if [ "$(cat "$tmp/rv.out")" = "0|/Volumes/a..b$vm_nl$cafe$vm_nl|" ] && [ "$(calls /Volumes/a..b)" = 1 ] && [ "$(calls "$cafe")" = 1 ]; then
	pass "release_volumes: /Volumes/a..b and a non-ASCII name (ps in vis(3) form under the C locale) are unmounted, one call each"
else
	bad "release_volumes with '..' in the leaf and a non-ASCII name: '$(cat "$tmp/rv.out")', calls $(calls /Volumes/a..b)/$(calls "$cafe")"; vk=1
fi
# T-M7-63, fail closed, by worker: a worker of the daemon whose volume the mount table does not
# list as a macfuse mount is taken as in use: return 1, nothing unmounted, the mount point or the
# worker's pid named. A macfuse mount with no worker of the daemon (the FSKit form of a foreign
# libfuse mount, /dev/diskN on /Volumes/LEAF, as /Volumes/Orphan, /Volumes/notme and
# /Volumes/sshfs-home; the kext form user@host:/ of /Volumes/remote) never refuses.
vk_tables
keep_only "$evline"
printf '/dev/disk20s1 on /Volumes/Orphan (macfuse, local, nodev, nosuid, mounted by admin)\n' >>"$tmp/mount.table"
printf '%5d %5d %s\n' 920 1 '(ntfsmac-worker)' >>"$tmp/ps.table"
[ -z "$(unmatched_workers)" ] || { bad "unmatched_workers with foreign macfuse mounts only: '$(unmatched_workers | tr '\n' ' ')'"; vk=1; }
release_volumes
r=$?
if [ "$r" = 0 ] && [ "$vm_freed" = "/Volumes/clean64m4k$vm_nl" ] && [ -z "$vm_unknown" ] && [ "$(calls /Volumes/clean64m4k)" = 1 ] && [ "$(wc -l <"$tmp/umount.log" | tr -d ' ')" = 1 ]; then
	pass "release_volumes: macfuse mounts with no worker of the daemon (FSKit /dev/diskN form, kext form) and a '(ntfsmac-worker)' that does not descend from the daemon do not refuse, and are not unmounted"
else
	bad "release_volumes with foreign macfuse mounts: return $r, unknown '$vm_unknown', freed '$vm_freed', calls $(tr '\n' ' ' <"$tmp/umount.log")"; vk=1
fi
# vk_unknown TAG WANT: release_volumes returns 1 with vm_unknown WANT (one line) and unmounts nothing
vk_unknown() {
	release_volumes
	r=$?
	if [ "$r" = 1 ] && [ "$vm_unknown" = "$2$vm_nl" ] && [ -z "$vm_freed$vm_busy$vm_late" ] && [ ! -s "$tmp/umount.log" ]; then
		pass "release_volumes: $1 refuses with nothing unmounted, return 1"
	else
		bad "release_volumes with $1: return $r, unknown '$vm_unknown' (want '$2'), freed '$vm_freed', calls $(wc -l <"$tmp/umount.log" | tr -d ' ')"; vk=1
	fi
}
# a worker of another user: ps shows only its name
vk_tables
keep_only "$evline"
printf '%5d %5d %s\n' 319 200 '(ntfsmac-worker)' >>"$tmp/ps.table"
vk_unknown "a worker of the daemon whose arguments ps cannot read" "worker pid 319"
case $(vm_why) in
'a worker of the running daemon serves an NTFS volume that cannot be matched to the mount table, so it is taken as in use and nothing was unmounted: "worker pid 319".'*) pass "vm_why names the unmatched worker" ;;
*) bad "vm_why for an unmatched worker: '$(vm_why)'"; vk=1 ;;
esac
# a name that ps escapes even under en_US.UTF-8
vk_tables
keep_only "$cafe"
: >"$tmp/ps.vis"
vk_unknown "a non-ASCII name that ps prints in vis(3) form under every locale" "/Volumes/CafM-CM-)"
# a worker whose volume is not mounted (yet), one whose volume is not a macfuse mount, and one
# with another form of arguments
vk_tables
keep_only "$evline" /Volumes/notmounted
vk_unknown "a worker whose volume is not in the mount table" /Volumes/notmounted
vk_tables
keep_only "$evline" /Volumes/usb
vk_unknown "a worker whose volume is not a macfuse mount" /Volumes/usb
vk_tables
keep_only "$evline" /dev/fd/x
vk_unknown "a worker with another form of arguments" "worker pid 308"
vk_tables
keep_only "$evline" "/Volumes/notme -o a b"
vk_unknown "a worker whose option string has a space" "worker pid 317"
vk_tables
printf '%5d %5d %s\n' 319 200 '(ntfsmac-worker)' >>"$tmp/ps.table"
: >"$tmp/launchctl.fail"
if [ -z "$(unmatched_workers)" ]; then pass "unmatched_workers: nothing without a running daemon"; else bad "unmatched_workers lists workers without a daemon"; vk=1; fi
# ps fails, mount fails: 2, and nothing is unmounted
for what in ps mount; do
	vk_tables
	: >"$tmp/$what.fail"
	release_volumes
	r=$?
	[ "$r" = 2 ] && [ ! -s "$tmp/umount.log" ] || { bad "release_volumes when $what fails: return $r (want 2), calls $(wc -l <"$tmp/umount.log")"; vk=1; }
	served_mounts >/dev/null
	r=$?
	[ "$r" = 2 ] || { bad "served_mounts when $what fails: return $r (want 2)"; vk=1; }
	unmatched_workers >/dev/null
	r=$?
	[ "$r" = 2 ] || { bad "unmatched_workers when $what fails: return $r (want 2)"; vk=1; }
done
cat "$tmp/umount.log" >>"$tmp/umount.all"
if grep -v '^1|/' "$tmp/umount.all"; then bad "vol_umount was called with -f or more than one argument (lines above)"; vk=1; fi
[ "$vk" -eq 1 ] || pass "U-PKG-12: one block of the volumes in use in preinstall, uninstall.sh and dev-install.sh, called before the daemon is stopped, only real workers, a wait for the session end, never a forced unmount"

# ---- l. the read-only automount setting of an installed plist (U-PKG-13, T-M7-22) ----
am=0
sed -n '/^plist_arg_kind() {$/,/^}$/p' "$pre" >"$tmp/argkind.sh"
if [ -s "$tmp/argkind.sh" ]; then
	# shellcheck disable=SC1091
	. "$tmp/argkind.sh"
else
	bad "preinstall has no function plist_arg_kind"; am=1
	plist_arg_kind() { printf none; }
fi
# kind_is WANT ARG: plist_arg_kind ARG prints exactly WANT
kind_is() {
	k_got=$(plist_arg_kind "$2"; printf x)
	k_got=${k_got%x}
	[ "$k_got" = "$1" ] || { bad "plist_arg_kind $(printf '%s' "$2" | od -An -c | tr -s ' ' | tr '\n' ' '): '$k_got', expected '$1'"; am=1; }
}
kind_is ro --automount-mode=ro
kind_is auto --automount-mode=auto
n_other=0
for a in --automount-mode=rw '--automount-mode=ro ' ' --automount-mode=ro' --automount-mode= --automount-mode \
	--automount-mode=RO --automount-mode=ro,auto '--automount-mode=ro --automount-mode=auto' --automount-mode=auto2 \
	-automount-mode=ro --automount_mode=ro '--automount-mode=*' '--automount-mode=r?' --socket --no-marker \
	'' ro auto "--automount-mode='ro'" '--automount-mode="ro"' "$(printf 'a"b\nc')" \
	"$(printf -- '--automount-mode=ro\nx')" "$(printf -- '--automount-mode=ro\nX')" "$(printf 'x\n--automount-mode=ro')"; do
	kind_is other "$a"
	n_other=$((n_other + 1))
done
# a final newline is part of the entry too: "--automount-mode=ro<newline>" is other
kind_is other "--automount-mode=ro
"
# the place and the writes of the migration: keep_automount is called with the state directory the
# daemon reads, after "preflight passed" and before the first launchctl bootout
want_file=$(sed -n 's/^#define NTFSMAC_CFG_AUTOMOUNT_FILE "\(.*\)"$/\1/p' "$root/src/daemon/internal.h")
ln_am=$(grep -n '^# ---- upgrade: keep the read-only automount setting' "$pre" | cut -d: -f1)
# shellcheck disable=SC2016 # the text of the script, not an expansion
ln_call=$(grep -n -x -F "		keep_automount \"\$am_plist\" ${want_file%/*} ''" "$pre" | cut -d: -f1)
ln_pass=$(grep -n '^say "preflight passed' "$pre" | cut -d: -f1)
ln_stop=$(grep -n '^[^#]*launchctl bootout' "$pre" | head -n 1 | cut -d: -f1)
if [ -n "$want_file" ] && [ -n "$ln_am" ] && [ -n "$ln_call" ] && [ -n "$ln_pass" ] && [ -n "$ln_stop" ] &&
	[ "$ln_pass" -lt "$ln_am" ] && [ "$ln_am" -lt "$ln_call" ] && [ "$ln_call" -lt "$ln_stop" ]; then :; else
	bad "keep_automount is not called for '${want_file%/*}' between 'preflight passed' ($ln_pass) and the first launchctl bootout ($ln_stop): section $ln_am, call $ln_call"; am=1
fi
# the only thing written into the new file is the fixed text: one redirection, of printf 'ro\n',
# into a file made by mktemp at the real path of the state directory (var_real, /private/var)
# shellcheck disable=SC2016 # the text of the script, not an expansion
if [ "$(grep -c '>"$ka_tmp"' "$pre")" != 1 ] || ! grep -q "/usr/bin/printf 'ro\\\\n' >\"\$ka_tmp\" && /bin/chmod 0644 \"\$ka_tmp\" && /bin/mv -f -h \"\$ka_tmp\" \"\$ka_dir/automount-mode\"" "$pre"; then
	bad "preinstall does not write exactly the fixed text ro, mode 0644, renamed into place"; am=1
fi
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -q 'ka_tmp=$(/usr/bin/mktemp "$ka_dir/.automount-mode.XXXXXX")' "$pre" || { bad "the new file is not made by mktemp in its own directory"; am=1; }
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -qx '	ka_dir=$(var_real "$2" "$3")' "$pre" || { bad "keep_automount does not check and write the state directory at its real path (var_real)"; am=1; }
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -q '/usr/bin/readlink "$2/var"' "$pre" || { bad "var_real does not read the link of /var with /usr/bin/readlink"; am=1; }
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -q 'say "kept the read-only automount setting of the earlier plist in $ka_file"' "$pre" || { bad "preinstall has no log line for the kept setting"; am=1; }

# the migration run on a temporary tree (macOS: plutil). The functions are taken from preinstall;
# the root-only check is its own text with the owner, mode and access-list tests removed (the tree
# belongs to the test user), so a symbolic link on the way still fails it as it does for root.
if [ -x /usr/bin/plutil ] && [ -x /usr/bin/readlink ]; then
	# shellcheck disable=SC2016 # the text of the script, not an expansion
	{
		awk '/^# >>> root-only check/ { on = 1 } on { print } /^# <<< root-only check/ { on = 0 }' "$pre" |
			sed -e 's/^\([[:space:]]*\)if \[ "\${ro_st% \*}" != root \] || .*; then$/\1if false; then/' \
				-e 's|ro_acl=$(/bin/ls -lde "$ro_p")|ro_acl=|'
		for f in var_real keep_automount; do sed -n "/^$f() {\$/,/^}\$/p" "$pre"; done
	} >"$tmp/keep.sh"
	if [ "$(grep -c '^if false; then\|^[[:space:]]*if false; then' "$tmp/keep.sh")" != 1 ] || ! grep -q '^keep_automount() {' "$tmp/keep.sh" || ! grep -q '^var_real() {' "$tmp/keep.sh"; then
		bad "preinstall has no var_real or keep_automount, or its root-only check cannot be taken for the run"; am=1
	else
		# shellcheck disable=SC1091
		. "$tmp/keep.sh"
		# shellcheck disable=SC2329 # called by keep_automount, sourced above
		say() { printf '%s\n' "$*" >>"$tmp/keep.log"; }
		kr=$(cd -P "$tmp" && pwd)/keeproot # a real path: the test directory may itself be below /var
		mkdir -p "$kr/private/var/db/ntfs-macos" "$kr/other/db/ntfs-macos"
		ln -s private/var "$kr/var"
		ln -s other "$kr/linked"
		sdir=$kr/var/db/ntfs-macos
		real=$kr/private/var/db/ntfs-macos/automount-mode
		ka_plist() { # ARG...: a plist like the shipped one with ARG... after the program path
			cp "$root/integration/launchd/org.ntfs-macos.ntfsmacd.plist" "$tmp/k.plist"
			kp_i=1
			for kp_a in "$@"; do
				case $kp_a in
				@dict) plutil -insert "ProgramArguments.$kp_i" -dictionary "$tmp/k.plist" ;;
				*) plutil -insert "ProgramArguments.$kp_i" -string "$kp_a" "$tmp/k.plist" ;;
				esac
				kp_i=$((kp_i + 1))
			done
		}
		# ka_case NAME WANT DIR ARG...: run keep_automount on a plist with ARG... and state dir DIR;
		# WANT is written (the file is made now, "ro\n", 0644) or none (no file); no temporary file left
		ka_case() {
			kc_n=$1 kc_w=$2 kc_d=$3
			shift 3
			rm -f "$real" "$kr/other/db/ntfs-macos/automount-mode" "$tmp/keep.log"
			ka_plist "$@"
			keep_automount "$tmp/k.plist" "$kc_d" "$kr"
			kc_rc=$?
			case $kc_w in
			written)
				if [ "$kc_rc" = 0 ] && [ -f "$real" ] && [ ! -L "$real" ] && [ "$(od -An -c "$real" | tr -d ' ')" = 'ro\n' ] &&
					[ "$(stat -f %Lp "$real")" = 644 ] && grep -qx "kept the read-only automount setting of the earlier plist in $kc_d/automount-mode" "$tmp/keep.log"; then :; else
					bad "keep_automount $kc_n: the file is not written with ro and mode 0644 at the real path $real (log: $(tr '\n' '|' <"$tmp/keep.log" 2>/dev/null))"; am=1
				fi
				;;
			*)
				if [ "$kc_rc" = 0 ] && [ ! -e "$real" ] && [ ! -e "$kr/other/db/ntfs-macos/automount-mode" ] && ! grep -q '^kept ' "$tmp/keep.log" 2>/dev/null; then :; else
					bad "keep_automount $kc_n: a file was written or the log says kept (log: $(tr '\n' '|' <"$tmp/keep.log" 2>/dev/null))"; am=1
				fi
				;;
			esac
			for kc_f in "$kr/private/var/db/ntfs-macos"/.automount-mode.* "$kr/other/db/ntfs-macos"/.automount-mode.*; do
				if [ -e "$kc_f" ]; then bad "keep_automount $kc_n: a temporary file is left: $kc_f"; am=1; fi
			done
		}
		# the state directory below a link like /var -> private/var: written at the real path
		ka_case "ro below var" written "$sdir" --automount-mode=ro
		ka_case "ro, other entries" written "$sdir" --socket @dict --automount-mode=ro "$(printf 'a"b\nc')"
		if grep -q '^the installed plist has the extra argument "--socket"; it is not kept$' "$tmp/keep.log" &&
			grep -q 'that is not a string' "$tmp/keep.log" && grep -q '"a?b?c"; it is not kept$' "$tmp/keep.log"; then :; else
			bad "keep_automount does not name the other entries: $(tr '\n' '|' <"$tmp/keep.log")"; am=1
		fi
		# the last automount entry counts, as in the daemon's ntfsmac_options_parse
		ka_case "auto then ro" written "$sdir" --automount-mode=auto --automount-mode=ro
		ka_case "ro then auto" none "$sdir" --automount-mode=ro --automount-mode=auto
		grep -q 'followed by --automount-mode=auto; the last one counts' "$tmp/keep.log" || { bad "keep_automount ro then auto: no log line"; am=1; }
		ka_case "auto" none "$sdir" --automount-mode=auto
		grep -q 'auto, the default; nothing to keep' "$tmp/keep.log" || { bad "keep_automount auto: no log line"; am=1; }
		ka_case "no extra entry" none "$sdir"
		[ ! -s "$tmp/keep.log" ] || { bad "keep_automount without an extra entry logs: $(tr '\n' '|' <"$tmp/keep.log")"; am=1; }
		ka_case "ro with a newline inside" none "$sdir" "$(printf -- '--automount-mode=ro\nX')"
		# a real final newline (the sentinel keeps it through the command substitution)
		ka_nl=$(printf -- '--automount-mode=ro\nx')
		ka_case "ro with a final newline" none "$sdir" "${ka_nl%x}"
		# a file that is there already is kept as it is
		ka_plist --automount-mode=ro
		rm -f "$real" "$tmp/keep.log"
		printf 'auto\n' >"$real"
		keep_automount "$tmp/k.plist" "$sdir" "$kr"
		if [ "$(cat "$real")" = auto ] && grep -q 'is there already and is kept as it is' "$tmp/keep.log"; then :; else
			bad "keep_automount replaced a file that was there"; am=1
		fi
		rm -f "$real"
		# a state directory below any other symbolic link is refused, nothing written there
		ka_case "below another link" none "$kr/linked/db/ntfs-macos" --automount-mode=ro
		grep -q 'is a symbolic link, so the setting is not kept' "$tmp/keep.log" || { bad "keep_automount below another link: $(tr '\n' '|' <"$tmp/keep.log")"; am=1; }
		# var_real on its own
		[ "$(var_real "$kr/var/db/ntfs-macos" "$kr")" = "$kr/private/var/db/ntfs-macos" ] &&
			[ "$(var_real "$kr/var" "$kr")" = "$kr/private/var" ] &&
			[ "$(var_real "$kr/varx/db" "$kr")" = "$kr/varx/db" ] &&
			[ "$(var_real "$kr/linked/db" "$kr")" = "$kr/linked/db" ] &&
			[ "$(var_real /usr/local/x '')" = /usr/local/x ] || { bad "var_real maps a path wrongly"; am=1; }
		if [ "$(readlink /var)" = private/var ]; then
			[ "$(var_real /var/db/ntfs-macos '')" = /private/var/db/ntfs-macos ] || { bad "var_real /var/db/ntfs-macos on this Mac is not /private/var/db/ntfs-macos"; am=1; }
		fi
		[ "$am" -eq 1 ] || pass "U-PKG-13: keep_automount on a temporary tree: written at the real path below a var -> private/var link (ro, 0644, renamed), the last automount entry counts, other entries named, an existing file kept, another link refused; var_real"
	fi
else
	echo "NOTE: no /usr/bin/plutil: the run of keep_automount is skipped (macOS only)"
fi
# the shipped plist: one ProgramArguments entry; the comment names the file and no argument to add
splist=$root/integration/launchd/org.ntfs-macos.ntfsmacd.plist
n_args=$(awk '/<key>ProgramArguments<\/key>/ { on = 1; next } on && /<\/array>/ { exit } on { n += gsub(/<string>/, "") } END { print n + 0 }' "$splist")
[ "$n_args" = 1 ] || { bad "the shipped plist has $n_args ProgramArguments entries (want 1)"; am=1; }
awk '/<!--/ { on = 1 } on { print } /-->/ { on = 0 }' "$splist" >"$tmp/plist.comment"
if grep -q -e '<string>--automount-mode' -e 'after the program path' "$tmp/plist.comment" || ! grep -q '/var/db/ntfs-macos/automount-mode' "$tmp/plist.comment"; then
	bad "the comment of the shipped plist still tells the reader to add an argument, or does not name /var/db/ntfs-macos/automount-mode"; am=1
fi
[ "$am" -eq 1 ] || pass "U-PKG-13: plist_arg_kind ($((n_other + 3)) strings), the migration before the daemon is stopped writes only ro into $want_file, the shipped plist has one argument and points to the file"

# ---- m. the installed version: receipt and BUILD-INFO (U-PKG-14, T-M7-48) ----
ip=0
sed -n '/^installed_pick() {$/,/^}$/p' "$pre" >"$tmp/pick.pre"
sed -n '/^installed_pick() {$/,/^}$/p' "$dev" >"$tmp/pick.dev"
sed -n '/^ver_older() {$/,/^}$/p' "$dev" >"$tmp/ver.dev"
if [ -s "$tmp/pick.pre" ]; then
	cat "$tmp/ver.sh" "$tmp/pick.pre" >"$tmp/pick.sh"
	pkg_id=$(sed -n 's/^pkg_id=//p' "$pre")
	# pick R B: inst_ver|inst_from|inst_note after installed_pick R B, run under set -eu
	# shellcheck disable=SC1091,SC2154 # the extracted functions, which set inst_ver, inst_from and inst_note
	pick() { (set -eu; . "$tmp/pick.sh"; installed_pick "$1" "$2"; printf '%s|%s|%s' "$inst_ver" "$inst_from" "$inst_note"); }
	n_pick=0
	# receipt|BUILD-INFO|inst_ver|inst_from|inst_note (- for any non-empty note)
	while IFS='|' read -r t_r t_b t_v t_f t_n; do
		got=$(pick "$t_r" "$t_b")
		g_v=${got%%|*}
		g_rest=${got#*|}
		g_f=${g_rest%%|*}
		g_n=${g_rest#*|}
		ok=1
		[ "$got" != "" ] || ok=0
		[ "$g_v" = "$t_v" ] && [ "$g_f" = "$t_f" ] || ok=0
		case $t_n in
		-) [ -n "$g_n" ] || ok=0 ;;
		*) [ "$g_n" = "$t_n" ] || ok=0 ;;
		esac
		[ "$ok" -eq 1 ] || { bad "installed_pick '$t_r' '$t_b': '$got', expected '$t_v|$t_f|$t_n'"; ip=1; }
		n_pick=$((n_pick + 1))
	done <<EOF
0.2.0||0.2.0|the receipt $pkg_id|
|0.2.0|0.2.0|the installed BUILD-INFO|
0.3.0|0.2.0|0.3.0|the receipt $pkg_id; the installed BUILD-INFO says 0.2.0|
0.2.0|0.3.0|0.3.0|the installed BUILD-INFO; the receipt $pkg_id says 0.2.0|
0.2.0|99.0.0|99.0.0|the installed BUILD-INFO; the receipt $pkg_id says 0.2.0|
0.2.0|0.2.0|0.2.0|the receipt $pkg_id; the installed BUILD-INFO says 0.2.0|
0.2|0.2.0|0.2|the receipt $pkg_id; the installed BUILD-INFO says 0.2.0|
0.9|0.10|0.10|the installed BUILD-INFO; the receipt $pkg_id says 0.9|
x|0.2.0|0.2.0|the installed BUILD-INFO|-
none|0.2.0|0.2.0|the installed BUILD-INFO|-
0.2.0|x|0.2.0|the receipt $pkg_id|-
0.2.0|0.2.0-dev|0.2.0|the receipt $pkg_id|-
x|y|x|the receipt $pkg_id and the installed BUILD-INFO|
x||x|the receipt $pkg_id|
|x|x|the installed BUILD-INFO|
||||
EOF
	# the notes name the unreadable source
	case $(pick x 0.2.0) in *"|the version in the receipt $pkg_id cannot be read"*) ;; *) bad "installed_pick: the note does not name the unreadable receipt"; ip=1 ;; esac
	case $(pick 0.2.0 x) in *"|the version in the installed BUILD-INFO cannot be read"*) ;; *) bad "installed_pick: the note does not name the unreadable BUILD-INFO"; ip=1 ;; esac
	# both unreadable: ver_older gives 2 for the picked value, so "cannot be read" is logged
	ver_older 0.2.0 "$(pick x y | cut -d'|' -f1)"
	[ $? = 2 ] || { bad "installed_pick of two unreadable values does not give a value that ver_older cannot read"; ip=1; }
else
	bad "preinstall has no function installed_pick"; ip=1; n_pick=0
fi
# the copies in dev-install.sh
if [ -s "$tmp/pick.pre" ] && cmp -s "$tmp/pick.pre" "$tmp/pick.dev"; then :; else
	bad "installed_pick differs between preinstall and dev-install.sh (or is missing)"; diff "$tmp/pick.pre" "$tmp/pick.dev" | sed 's/^/    /'; ip=1
fi
if [ -s "$tmp/ver.sh" ] && cmp -s "$tmp/ver.sh" "$tmp/ver.dev"; then :; else
	bad "ver_older differs between preinstall and dev-install.sh (or is missing)"; diff "$tmp/ver.sh" "$tmp/ver.dev" | sed 's/^/    /'; ip=1
fi
[ "$(sed -n 's/^pkg_id=//p' "$dev")" = "$want_id" ] || { bad "dev-install.sh: pkg_id is not $want_id"; ip=1; }
# shellcheck disable=SC2016 # the text of the scripts, not an expansion
call_re='^installed_pick "$r_ver" "$b_ver"$'
# shellcheck disable=SC2016 # the text of the scripts, not an expansion
for f in "$pre" "$dev"; do
	[ "$(grep -c "$call_re" "$f")" = 1 ] || { bad "${f##*/}: no single call installed_pick \"\$r_ver\" \"\$b_ver\""; ip=1; }
	grep -q '^if [a-z/]*pkgutil --pkg-info "$pkg_id" >/dev/null 2>&1; then$' "$f" || { bad "${f##*/}: does not read the receipt"; ip=1; }
	grep -q '^	b_ver=$([a-z/]*sed -n '"'"'s/^version\[\[:space:\]\]\[\[:space:\]\]\*//p'"'"' "$build_info"' "$f" || { bad "${f##*/}: does not read the installed BUILD-INFO"; ip=1; }
done
ln_call=$(grep -n "$call_re" "$pre" | head -n 1 | cut -d: -f1)
if [ -n "$ln_call" ] && [ -n "$ln_dg" ] && [ -n "$ln_pass" ] && [ "$ln_dg" -lt "$ln_call" ] && [ "$ln_call" -lt "$ln_pass" ]; then :; else
	bad "preinstall: the call of installed_pick is not in step 6 before 'preflight passed'"; ip=1
fi
d_call=$(grep -n "$call_re" "$dev" | head -n 1 | cut -d: -f1)
d_stop=$(grep -n 'launchctl bootout' "$dev" | grep -v ':[[:space:]]*#' | head -n 1 | cut -d: -f1)
d_build=$(grep -n '^# ---- 1. NTFS-3G' "$dev" | head -n 1 | cut -d: -f1)
d_rel=$(grep -n '^	release_volumes' "$dev" | head -n 1 | cut -d: -f1)
if [ -n "$d_call" ] && [ -n "$d_stop" ] && [ -n "$d_build" ] && [ -n "$d_rel" ] && [ "$d_call" -lt "$d_build" ] && [ "$d_call" -lt "$d_rel" ] && [ "$d_call" -lt "$d_stop" ]; then :; else
	bad "dev-install.sh: the downgrade check (line $d_call) is not before its build ($d_build), release_volumes ($d_rel) and first launchctl bootout ($d_stop)"; ip=1
fi
grep -q -- '--allow-downgrade) allow_downgrade=1 ;;' "$dev" || { bad "dev-install.sh has no option --allow-downgrade"; ip=1; }
# shellcheck disable=SC2016 # the text of the script, not an expansion
grep -q 'die "this checkout is ntfs-macos $version, older than the installed $inst_ver ($inst_from).*run again with --allow-downgrade to install it anyway' "$dev" ||
	{ bad "dev-install.sh does not refuse an older checkout with the way out --allow-downgrade"; ip=1; }
grep -q '^usage() .*\[--allow-downgrade\]' "$dev" || { bad "the usage text of dev-install.sh does not name --allow-downgrade"; ip=1; }
# T-M7-71: the downgrade check of dev-install.sh, from the version check to the end of the
# comparison, run under set -eu with stand-ins for pkgutil (the receipt), stat and root_only_dir and
# a BUILD-INFO in a temporary directory. The WARNING of --allow-downgrade says what decides
# afterwards: the receipt only when it gave the newer version; else the receipt when it is newer
# than the checkout, else the checkout's version, which the new BUILD-INFO records. A second run
# with the BUILD-INFO that the install writes shows that the WARNING is right.
# shellcheck disable=SC2016 # awk patterns of the text of the script
awk '/^ver_older "\$version" 0 && rc_v=0 \|\| rc_v=\$\?$/ { on = 1 } on { print } on && /^installed_pick "\$r_ver" "\$b_ver"$/ { seen = 1 } on && seen && /^fi$/ { exit }' "$dev" >"$tmp/dg.sh"
mkdir -p "$tmp/dg"
# dg_run VERSION RECEIPT BUILD-INFO ALLOW: the log of the check (DIE: for a refusal), each value
# empty when absent
# shellcheck disable=SC1091,SC2329,SC2034 # the extracted text calls the stand-ins and reads the values
dg_run() {
	rm -f "$tmp/dg/BUILD-INFO"
	[ -z "$3" ] || printf 'install      developer install (packaging/dev-install.sh)\nversion      %s\n' "$3" >"$tmp/dg/BUILD-INFO"
	(
		set -eu
		. "$tmp/ver.dev"
		. "$tmp/pick.dev"
		pkg_id=$want_id
		build_info=$tmp/dg/BUILD-INFO
		root=$tmp/dg
		version=$1
		dg_r=$2
		allow_downgrade=$4
		pkgutil() { [ -n "$dg_r" ] || return 1; printf 'package-id: %s\nversion: %s\n' "$pkg_id" "$dg_r"; }
		stat() { echo root; }
		root_only_dir() { return 0; }
		log() { printf '%s\n' "$*"; }
		die() { printf 'DIE: %s\n' "$*"; exit 1; }
		. "$tmp/dg.sh"
	) 2>&1
}
dg=0
# shellcheck disable=SC2016 # the text of the script, not an expansion
if ! grep -q '^installed_pick "\$r_ver" "\$b_ver"$' "$tmp/dg.sh" || [ "$(tail -n 1 "$tmp/dg.sh")" != 'fi' ]; then
	bad "dev-install.sh: the downgrade check cannot be taken from the text"; dg=1
fi
# no receipt, BUILD-INFO 0.4.0, checkout 0.3.0: 0.4.0 is no longer recorded; a later 0.3.5 is not refused
out=$(dg_run 0.3.0 '' 0.4.0 1)
case $out in
*'WARNING: --allow-downgrade: installing ntfs-macos 0.3.0 over the newer installed 0.4.0'*'so 0.4.0 is no longer recorded: afterwards only 0.3.0 is compared'*) ;;
*) bad "downgrade WARNING with BUILD-INFO 0.4.0 and no receipt: '$out'"; dg=1 ;;
esac
case $out in *'older than 0.4.0 is refused'*) bad "downgrade WARNING with no receipt promises that a package older than 0.4.0 is refused"; dg=1 ;; esac
case $(dg_run 0.3.5 '' 0.3.0 0) in *DIE:*) bad "after that install a checkout 0.3.5 is refused, which the WARNING did not say"; dg=1 ;; esac
# receipt 0.2.0 older than BUILD-INFO 0.4.0: the same
case $(dg_run 0.3.0 0.2.0 0.4.0 1) in
*'so 0.4.0 is no longer recorded: afterwards only 0.3.0 is compared'*) ;;
*) bad "downgrade WARNING with an older receipt 0.2.0: '$(dg_run 0.3.0 0.2.0 0.4.0 1)'"; dg=1 ;;
esac
# receipt 0.3.5 older than BUILD-INFO 0.4.0 but newer than the checkout: the receipt decides then
case $(dg_run 0.3.0 0.3.5 0.4.0 1) in
*'so 0.4.0 is no longer recorded: afterwards the receipt '"$want_id"' (0.3.5) decides'*) ;;
*) bad "downgrade WARNING with a receipt 0.3.5 between: '$(dg_run 0.3.0 0.3.5 0.4.0 1)'"; dg=1 ;;
esac
case $(dg_run 0.3.0 0.3.5 0.3.0 0) in *'DIE: this checkout is ntfs-macos 0.3.0, older than the installed 0.3.5'*) ;; *) bad "after that install the receipt 0.3.5 does not decide"; dg=1 ;; esac
# the receipt 0.4.0 gives the newer version: it keeps it, and a later run is refused
case $(dg_run 0.3.0 0.4.0 '' 1) in
*'The receipt keeps 0.4.0, so it still decides afterwards'*'a package older than 0.4.0 is refused'*) ;;
*) bad "downgrade WARNING with the receipt 0.4.0: '$(dg_run 0.3.0 0.4.0 '' 1)'"; dg=1 ;;
esac
case $(dg_run 0.3.0 0.4.0 0.3.0 0) in *'DIE: this checkout is ntfs-macos 0.3.0, older than the installed 0.4.0'*) ;; *) bad "after that install the receipt 0.4.0 does not decide"; dg=1 ;; esac
# without --allow-downgrade: refused, no WARNING
case $(dg_run 0.3.0 '' 0.4.0 0) in
'DIE: this checkout is ntfs-macos 0.3.0, older than the installed 0.4.0 (the installed BUILD-INFO).'*) ;;
*) bad "the downgrade check without --allow-downgrade: '$(dg_run 0.3.0 '' 0.4.0 0)'"; dg=1 ;;
esac
if [ "$dg" -eq 0 ]; then
	pass "U-PKG-14: the WARNING of --allow-downgrade in dev-install.sh says what decides afterwards: the receipt that gave the newer version keeps it; a newer version from BUILD-INFO is no longer recorded (no receipt, an older one, or one between) (T-M7-71)"
else
	ip=1
fi
[ "$ip" -eq 1 ] || pass "U-PKG-14: installed_pick ($n_pick rows): the newer readable of receipt and BUILD-INFO decides; the same ver_older and installed_pick in dev-install.sh, which compares before it builds or boots out the job and names --allow-downgrade"

[ "$fail" -eq 0 ] && echo "PASS: payload and package scripts agree with the manifest"
exit "$fail"
