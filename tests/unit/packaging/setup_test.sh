#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-PKG-17 (T-M7-182, T-M7-184): the guided setup, packaging/setup.sh. Never runs as root and never touches the system:
# a copy of setup.sh in a temporary directory has every program that changes or reads the system (sudo,
# installer, launchctl, chown, open, pluginkit, pgrep, stat, pkgutil, curl, hdiutil, ...) and every fixed path rewritten to
# stand-ins below that directory. The stand-ins record their calls. `ntfsmac` of the package is a stand-in
# too: its `setup-check` prints the conditions of the case, and the stand-ins for the changes change them as
# the real ones would. The texts that run as root run for real, as the user, with the stand-ins.
#
# Usage: setup_test.sh ROOT [SETUP]   SETUP defaults to ROOT/packaging/setup.sh
# Exit: 0 passed, 1 a case failed, 2 usage or setup error, 77 skipped (not macOS).
# The stand-ins and the sed scripts hold a literal $.
# shellcheck disable=SC2016
set -u

root=${1:?usage: setup_test.sh ROOT [SETUP]}
src=${2:-$root/packaging/setup.sh}
[ "$(uname -s)" = Darwin ] || { echo "SKIP: setup.sh runs only on macOS"; exit 77; }
[ "$(id -u)" -ne 0 ] || { echo "setup_test: refusing to run as root" >&2; exit 2; }
[ -f "$src" ] || { echo "setup_test: no $src" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/setup_test.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT
tmp=$(CDPATH='' cd -P -- "$tmp" && pwd -P)
T=$tmp/t F=$tmp/fake R=$tmp/rel
export T
mkdir -p "$F"
fail=0
pass() { echo "PASS: $*"; }
bad() { echo "FAIL: $*"; sed 's/^/    /' "$tmp/out"; echo '    -- calls:'; sed 's/^/    /' "$T/calls"; fail=1; }

# ---- the stand-ins ----
stand_in() { # NAME BODY
	{ printf '#!/bin/sh\n. "%s/lib"\necho "%s $*" | head -n 1 >>"$T/calls"\n' "$F" "$1"; printf '%s\n' "$2"; } >"$F/$1"
	chmod 755 "$F/$1"
}
cat >"$F/lib" <<'EOF'
# setc NAME ANSWER [CAUSE]: change one condition
setc() { sed "s/^$1 .*/$1 $2${3:+ $3}/" "$T/conds" >"$T/conds.new" && mv "$T/conds.new" "$T/conds"; }
flag() { [ -e "$T/flags/$1" ]; }
# count NAME: how many times it was called before, counting this call
count() { n=$(($(cat "$T/n.$1" 2>/dev/null || echo 0) + 1)); echo "$n" >"$T/n.$1"; }
# interrupt the setup, when the case asks for it at this place; only the process that the case started
cut() {
	flag "cut-$1" || return 0
	rm "$T/flags/cut-$1"
	p=$(cat "$T/pid")
	case $p in '' | *[!0-9]*) return 0 ;; esac
	case $(ps -o args= -p "$p") in *"${T%/t}/rel/setup.sh"*) ;; *) return 0 ;; esac
	[ "$p" -gt 1 ] && kill -TERM "$p"
}
EOF
stand_in sudo '
case $1 in -k | -n) exit 0 ;; esac
[ "$1 $2" = "/bin/sh -c" ] || exit 1
case $3 in *"
trap \"\" INT HUP TERM
"*) ;; *) echo "a text for root does not ignore the signals" >>"$T/wrong" ;; esac
flag nosudo && exit 1
exec "$@"'
stand_in installer '
case $2 in */macfuse.pkg)
	[ ! -e "$T/open-image" ] || echo "the image is open during the installation" >>"$T/wrong"
	cut macfuse
	flag mffail && exit 1
	flag mfnothing && exit 0
	setc macfuse_installed yes; setc macfuse_version yes
	if flag mfowner; then setc libfuse_root_only no folder_not_protected; else setc libfuse_root_only yes; fi
	if flag late || flag never; then setc macfuse_extension $(cat "$T/ext-answer" 2>/dev/null || echo unknown not_determined); else setc macfuse_extension no turned_off; fi
	exit 0 ;;
esac
cut install
flag log && { printf "%s\n" "x ntfs-macos preinstall: REFUSED: a \"test\" reason" >>"$T/log"; exit 1; }
flag instfail && exit 1
mkdir -p "$T/las/ntfs-macos/doc"
cp "$T/new-info" "$T/las/ntfs-macos/doc/BUILD-INFO"
mkdir -p "$T/ul/libexec/ntfs-macos"; cp "'"$F"'/ntfsmac" "$T/ul/libexec/ntfs-macos/"
setc service_installed yes; setc service_running yes
if flag access; then setc disk_access yes; else setc disk_access no no_access; fi
exit 0'
stand_in launchctl '
cut restart
count restart
if flag access || [ "$n" -ge 2 ]; then setc disk_access yes; fi
exit 0'
stand_in chown 'for d in "$@"; do case $d in /*) echo root >"$T/owner$(echo "$d" | tr / _)" ;; esac; done
setc libfuse_root_only yes'
stand_in stat '[ "$2" = %Lp ] && exec /usr/bin/stat "$@"; f=$T/owner$(echo "$3" | tr / _); if [ -e "$f" ]; then cat "$f"; else echo root; fi'
stand_in open '
case $1 in *LoginItems*) cut ext ;; *AllFiles*) cut disk ;; esac
flag noopen && exit 1
exit 0'
stand_in pluginkit 'flag reg && setc macfuse_extension no turned_off; exit 0'
stand_in pgrep '
[ "$*" = "-x ntfsmac-(worker|probe|volmark)" ] || echo "pgrep $*" >>"$T/wrong"
flag pgreperr && exit 2
count pgrep
flag busy && [ "$n" -eq 1 ] && exit 0
exit 1'
stand_in sysctl 'flag intel && exit 1; echo 1'
stand_in sw_vers 'cat "$T/os"'
stand_in sleep '
count sleep
# macOS answers a moment after the installation of macFUSE
if flag late && [ "$n" -eq 3 ]; then setc macfuse_extension yes; fi
# the person turns the extension on while the setup looks by itself
if flag person && [ "$n" -eq 3 ]; then setc macfuse_extension unknown not_determined; fi
if flag person && [ "$n" -eq 4 ]; then setc macfuse_extension yes; fi
exit 0'
stand_in pkgutil '
if [ "$1" = --check-signature ]; then
	[ "$(cat "$2")" = "the macFUSE package" ] || flag mfother || { echo "pkgutil: another file" >>"$T/wrong"; exit 1; }
	flag notsigned && { echo "   Status: no signature"; exit 1; }
	flag notary || echo "   Notarization: trusted by the Apple notary service"
	s="Developer ID Installer: Benjamin Fleischer (3T5GSNBU6W)"
	flag signer && s="Developer ID Installer: Somebody Else (AAAAAAAAAA)"
	echo "    1. $s"
	exit 0
fi
[ "$1" = --expand-full ] || exit 1
flag badpkg && exit 1
p=$3/component.pkg/Payload
mkdir -p "$p$T/ul/libexec/ntfs-macos" "$p$T/las/ntfs-macos/doc"
cp "$T/new-info" "$p$T/las/ntfs-macos/doc/BUILD-INFO"
cp "'"$F"'/ntfsmac" "$p$T/ul/libexec/ntfs-macos/ntfsmac"'
# the whole command line is checked: only https, no settings of the user, into the folder of the setup
stand_in curl '
out=; url=; a=" $* "
[ "$1" = -q ] || echo "curl reads the settings of the user" >>"$T/wrong"
case " $* " in *" --proto =https --proto-redir =https "*) ;; *) echo "curl is not held to https" >>"$T/wrong" ;; esac
case $a in *" -fL "*) ;; *) echo "curl takes an error page for the file" >>"$T/wrong" ;; esac
case $a in *" --connect-timeout 30 --speed-limit 1000 --speed-time 60 --max-filesize $(cat "$T/size") "*) ;; *) echo "curl has no limits" >>"$T/wrong" ;; esac
while [ $# -gt 0 ]; do case $1 in -o) out=$2; shift ;; https:*) url=$1 ;; esac; shift; done
[ "$url" = "$(cat "$T/url")" ] || echo "curl gets $url" >>"$T/wrong"
case $out in "$T"/utmp/*) ;; *) echo "curl writes to $out" >>"$T/wrong"; exit 1 ;; esac
cut download
flag nonet && { echo half >"$out"; exit 56; }
echo "the image" >"$out"
flag dmgother && echo more >>"$out"
exit 0'
stand_in hdiutil '
case $1 in
attach)
	case " $* " in *" -readonly -nobrowse "*) ;; *) echo "the image is opened with $*" >>"$T/wrong" ;; esac
	flag noattach && exit 1
	while [ "$1" != -mountpoint ]; do shift; done
	echo "$2" >"$T/open-image"
	flag empty || echo "the macFUSE package" >"$2/Install macFUSE.pkg"
	flag mfother && echo "another package" >"$2/Install macFUSE.pkg"
	cut image
	exit 0 ;;
detach)
	count detach
	flag busyimage && [ "$2" != -force ] && exit 1
	rm "$T/open-image" ;;
esac'
stand_in ntfsmac '
case $1 in
setup-check)
	flag garbage && { printf "%s\n" "macos_version yes \$(id)"; exit 1; }
	flag crash && exit 134
	cat "$T/conds"
	# without a service only the extension can change, and the person changes it after the page opened
	if grep -v -q " yes\$" "$T/conds"; then exit 1; fi
	exit 0 ;;
list) grep -q "^service_running yes" "$T/conds" || exit 3; flag noanswer && exit 3; exit 0 ;;
doctor) echo "the sentences of doctor"; exit 3 ;;
esac
exit 2'

# ---- the copy of setup.sh ----
prepare() { # the script with stand-ins, into $R/setup.sh
	sed -E -e "s#/usr/bin/(sudo|stat|open|pluginkit|pgrep|sw_vers|curl|hdiutil)([^a-z_])#$F/\1\2#g" \
		-e "s#/usr/sbin/(installer|chown|sysctl|pkgutil)([^a-z_])#$F/\1\2#g" \
		-e "s#/bin/(launchctl|sleep)([^a-z_])#$F/\1\2#g" \
		-e "s#/private/tmp/ntfs-macos-setup#$T/roottmp/s#g" -e "s#/var/log/install.log#$T/log#g" \
		-e "s#/usr/local#$T/ul#g" -e "s#/Library/Application Support#$T/las#g" \
		-e "s#/Library/Filesystems#$T/fs#g" \
		-e "s#^macfuse_dmg_sum=.*#macfuse_dmg_sum=$(echo 'the image' | shasum -a 256 | cut -c1-64)#" \
		-e "s#^macfuse_pkg_sum=.*#macfuse_pkg_sum=$(echo 'the macFUSE package' | shasum -a 256 | cut -c1-64)#" \
		-e 's#^is_terminal\(\) .*#is_terminal() { [ ! -e "$T/flags/noterm" ]; }#' \
		-e 's#^main "\$@"; exit$#echo $$ >"$T/pid"; main "$@"; exit#' "$src" >"$tmp/setup.copy"
}
prepare
if grep -n -E '/usr/bin/(sudo|stat|open|pluginkit|pgrep|curl|hdiutil)|/usr/sbin/|[^$]/bin/launchctl|/usr/local|/var/log' "$tmp/setup.copy" | grep -v "$tmp"; then
	echo "setup_test: the copy still names the system (lines above)" >&2
	exit 2
fi
grep -q 'echo \$\$ >"\$T/pid"; main' "$tmp/setup.copy" || { echo "setup_test: the last line of setup.sh changed" >&2; exit 2; }

# the fixed macFUSE is the one that the test machines use, and is new enough for the package
val() { sed -n "s/^$1=//p" "$src" | tr -d "'"; }
: >"$tmp/out"; mkdir -p "$T"; : >"$T/calls"
if [ "$(val macfuse_ver) $(val macfuse_url) $(val macfuse_dmg_sum)" = "$(sed -n 's/^macfuse //p' "$root/third_party/deps.lock")" ]; then
	pass 'macFUSE: version, address and checksum are those of deps.lock'
else
	bad 'macFUSE: version, address or checksum differ from deps.lock'
fi
if [ "$(val macfuse_size) $(val macfuse_pkg_sum)" = "$(sed -n 's/^# macfuse-setup //p' "$root/third_party/deps.lock")" ]; then
	pass 'macFUSE: the size and the checksum of its package are those of deps.lock'
else
	bad 'macFUSE: the size or the checksum of its package differ from deps.lock'
fi
min=$(sed -n -E 's/^min_(major|minor|patch)=([0-9]+)$/\2/p' "$root/packaging/scripts/preinstall" | paste -s -d. -)
if [ -n "$min" ] && [ "$(printf '%s\n' "$min" "$(val macfuse_ver)" | sort -V | head -n 1)" = "$min" ]; then
	pass "macFUSE: not older than $min, which the package needs"
else
	bad "macFUSE: older than the '$min' that the package needs"
fi

sums() { (cd "$R" && { echo '# release 9.0'; shasum -a 256 ntfs-macos-9.0.pkg setup.sh uninstall.sh manifest.txt; } >SHA256SUMS); }
new() { # a fresh Mac with macFUSE, its extension on, without ntfs-macos
	rm -rf "$T" "$R"
	mkdir -p "$T/flags" "$T/roottmp" "$T/ul/lib" "$T/ul/include" "$T/utmp" "$R"
	: >"$T/calls"
	echo 27.3 >"$T/os"
	val macfuse_url >"$T/url"
	val macfuse_size >"$T/size"
	echo 'an old line: ntfs-macos preinstall: REFUSED: from another day' >"$T/log"
	echo 'build new' >"$T/new-info"
	cat >"$T/conds" <<-EOF
		macos_version yes
		apple_silicon yes
		conflict_none yes
		macfuse_installed yes
		macfuse_version yes
		libfuse_root_only yes
		service_installed no
		service_running no
		macfuse_extension yes
		disk_access unknown no_service
	EOF
	cp "$tmp/setup.copy" "$R/setup.sh"
	echo 'the package' >"$R/ntfs-macos-9.0.pkg"
	printf '%s\n' 'echo "uninstall.sh ran"; cat "$(dirname "$0")/manifest.txt"; exit "$(cat "$T/unrc" 2>/dev/null || echo 0)"' >"$R/uninstall.sh"
	echo 'the manifest' >"$R/manifest.txt"
	sums
}
nofuse() { # without macFUSE
	cond macfuse_installed no; cond macfuse_version unknown not_installed
	cond libfuse_root_only unknown not_installed; cond macfuse_extension unknown not_installed
}
installed() { # BUILD: an installed one
	mkdir -p "$T/las/ntfs-macos/doc"
	echo "$1" >"$T/las/ntfs-macos/doc/BUILD-INFO"
	mkdir -p "$T/ul/libexec/ntfs-macos"
	cp "$F/ntfsmac" "$T/ul/libexec/ntfs-macos/"
	cond service_installed yes; cond service_running yes; cond disk_access yes
}
# shellcheck source=/dev/null # written above
cond() { (. "$F/lib"; setc "$@"); }
on() { for f; do : >"$T/flags/$f"; done; }
go() { # INPUT ARGS...: run it
	in=$1
	shift
	rc=0
	printf '%b' "$in" | TMPDIR=$T/utmp sh "$R/setup.sh" "$@" >"$tmp/out" 2>&1 || rc=$?
}
# the calls that change something, in order, with the temporary parts cut out
changes() { grep -E '^(installer|launchctl|chown|pluginkit) ' "$T/calls" | sed -e "s#$T##g" -e 's#/s\.[A-Za-z0-9]*/#/TMP/#' | tr '\n' ';'; }
n_of() { grep -c "^$1" "$T/calls"; }
want() { # NAME RC CHANGES TEXT...: and no temporary file is left, and sudo is given up when it was used
	w=$1 wrc=$2 wch=$3
	shift 3
	[ "$rc" -eq "$wrc" ] || { bad "$w: exit $rc, expected $wrc"; return; }
	[ "$(changes)" = "$wch" ] || { bad "$w: changes: $(changes)"; return; }
	for x; do grep -q -F -- "$x" "$tmp/out" || { bad "$w: does not say: $x"; return; }; done
	[ ! -e "$T/wrong" ] || { bad "$w: $(cat "$T/wrong")"; return; }
	[ -z "$(find "$T/utmp" "$T/roottmp" -mindepth 1)" ] || { bad "$w: a temporary file is left"; return; }
	[ ! -e "$T/open-image" ] || { bad "$w: the image is still open"; return; }
	if grep -q '^sudo /bin/sh' "$T/calls" && [ "$(grep '^sudo' "$T/calls" | tail -n 1)" != 'sudo -k' ]; then bad "$w: sudo is not given up"; return; fi
	pass "$w"
}
INST='installer -pkg /roottmp/TMP/ntfs-macos.pkg -target /;'
MF='installer -pkg /roottmp/TMP/macfuse.pkg -target /;'
P="pluginkit -a /fs/macfuse.fs/Contents/Resources/macfuse.app/Contents/Extensions/io.macfuse.app.fsmodule.macfuse.appex;pluginkit -a /fs/macfuse.fs/Contents/Resources/macfuse.app/Contents/Extensions/io.macfuse.app.fsmodule.macfuse-local.appex;"
RE='launchctl kickstart -k system/org.ntfs-macos.ntfsmacd;'

# ---- the whole way ----
new; cond macfuse_extension no turned_off; on person access
go 'y\n'
want 'a fresh Mac: the extension is waited for without a question, one installation' 0 "$INST" 'waiting for you' 'The setup is finished.' 'NOT checked'
[ "$(n_of 'ntfsmac setup-check')" -ge 4 ] || bad 'a fresh Mac: the setup did not look by itself'

new
go 'y\n\n\n'
want 'Full Disk Access: a second try after the first did not help' 0 "$INST$RE$RE" 'still has no Full Disk Access' "$T/ul/libexec/ntfs-macos/ntfsmacd"
go ''
want 'everything done: a second run changes nothing and asks nothing' 0 "$INST$RE$RE" 'The setup is finished.'

new; installed 'build old'; on access
go 'y\n'
want 'another build is installed: replaced, and the text says so' 0 "$INST" 'replace the installed ntfs-macos with 9.0'

new; installed 'build new'; cond service_running no; on access
go 'y\n'
want 'the same build, its service does not run: installed again' 0 "$INST" 'install ntfs-macos 9.0 again'

new; installed 'build new'; cond macfuse_extension no turned_off
go '\n'
want 'a running service: nothing is asked on a timer, the input ends' 1 '' 'The input has ended'
if [ "$(n_of sleep)" -eq 0 ] && [ "$(n_of 'ntfsmac setup-check')" -eq 2 ]; then
	pass 'a running service: one look for each Return'
else
	bad 'a running service: looked by itself'
fi

# ---- Homebrew ----
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; echo me >"$T/owner$(echo "$T/ul/include" | tr / _)"; on access
chmod 777 "$T/ul/lib"
go 'y\n'
[ "$(stat -f %Lp "$T/ul/lib")" = 755 ] || bad 'macFUSE of Homebrew: others can still write to its folder'
want 'macFUSE of Homebrew: both folders go back to root, named before' 0 "chown -h root:wheel /ul/lib;chown -h root:wheel /ul/include;$INST" "give the folder $T/ul/lib to root, so that only root can change it (now it belongs to me)" "give the folder $T/ul/include"
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; mkdir -p "$T/ul/Homebrew"
go 'y\n'
want 'a Homebrew in /usr/local: its folders are left alone' 1 '' 'its library is not protected' 'the sentences of doctor'
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; mkdir -p "$T/ul/bin"; : >"$T/ul/bin/brew"
go 'y\n'
want 'brew in /usr/local/bin: left alone too' 1 '' 'its library is not protected'
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul" | tr / _)"; echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"
go 'y\n'
want '/usr/local belongs to a user: left alone' 1 '' 'its library is not protected'
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; chmod 775 "$T/ul"
go 'y\n'
want '/usr/local is writable for a group: left alone' 1 '' 'its library is not protected'
new; cond libfuse_root_only no folder_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; rmdir "$T/ul/lib"; ln -s /tmp "$T/ul/lib"
go 'y\n'
want 'a link instead of the folder: left alone' 1 '' 'its library is not protected'
new; cond libfuse_root_only no file_not_protected
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"
go 'y\n'
want 'another cause than the folder: nothing is given to root' 1 '' 'its library is not protected'

# the text for root itself refuses another folder, and a folder below a user's /usr/local
sed -n "/^root_own='/,/^done'/p" "$tmp/setup.copy" >"$tmp/own"
root_own=
# shellcheck source=/dev/null
. "$tmp/own"
: >"$tmp/out"
for d in "$T/ul/bin" "$T/ul" /etc; do
	new; mkdir -p "$T/ul/bin"
	if sh -c "$root_own" x "$d" || [ -n "$(changes)" ]; then bad "root_own took $d"; else pass "root_own refuses ${d#"$T"}"; fi
done
new; echo me >"$T/owner$(echo "$T/ul" | tr / _)"
if sh -c "$root_own" x "$T/ul/lib" || [ -n "$(changes)" ]; then bad 'root_own trusts a /usr/local of a user'; else pass 'root_own refuses a /usr/local of a user'; fi
new; chmod 775 "$T/ul"
if sh -c "$root_own" x "$T/ul/lib" || [ -n "$(changes)" ]; then bad 'root_own trusts a /usr/local that a group can write to'; else pass 'root_own refuses a /usr/local that a group can write to'; fi

# ---- macFUSE is missing ----
new; nofuse; on person access; go 'y\ny\n'
want 'no macFUSE: downloaded, checked, installed, and the setup goes on' 0 "$MF$INST" 'LICENSE.txt' "$(val macfuse_url)" 'The setup is finished.'
if [ "$(n_of curl)" -eq 1 ] && [ "$(n_of 'hdiutil detach')" -eq 1 ]; then pass 'no macFUSE: one download, the image is closed'; else bad 'no macFUSE: not one download'; fi
new; nofuse; go 'n\n'; want 'no macFUSE, the person says no: how to do it by hand' 1 '' 'macFUSE was not installed' 'https://macfuse.github.io/'
[ "$(grep -c -E '^(curl|sudo) ' "$T/calls")" -eq 0 ] || bad 'no macFUSE, the person says no: something was downloaded'
new; nofuse; on nonet; go 'y\n'; want 'no macFUSE: the download breaks off' 1 '' 'could not be downloaded'
new; nofuse; on dmgother; go 'y\n'; want 'no macFUSE: another image' 1 '' 'is not the macFUSE that this release knows'
[ "$(n_of hdiutil)" -eq 0 ] || bad 'no macFUSE: another image was opened'
new; nofuse; on noattach; go 'y\n'; want 'no macFUSE: the image does not open' 1 '' 'could not be opened'
new; nofuse; on empty; go 'y\n'; want 'no macFUSE: no package in the image' 1 '' 'does not hold what'
for f in notsigned notary signer; do
	new; nofuse; on "$f"; go 'y\n'; want "no macFUSE: the signature is not good ($f)" 1 '' 'signature of the macFUSE package is not good'
done
new; nofuse; on mfother; go 'y\n'; want 'no macFUSE: root refuses another package' 1 '' 'Nothing was installed'
new; nofuse; on busyimage person access; go 'y\ny\n'; want 'no macFUSE: the image is closed by force' 0 "$MF$INST" 'The setup is finished.'
new; nofuse; on person; go 'y\nn\n'; want 'no macFUSE: a yes for it, a no for the rest' 1 "$MF" 'These changes were not made'
if grep -q 'Nothing was' "$tmp/out"; then bad 'no macFUSE: says that nothing was changed, after an installation'; fi
new; nofuse; on late access; go 'y\ny\n'; want 'no macFUSE: macOS knows its extension a moment later' 0 "$MF$INST" 'The setup is finished.'
new; nofuse; on never; go 'y\n'; want 'no macFUSE: macOS does not say if its extension is on' 1 "$MF" 'not over ssh'
new; nofuse; echo no not_found >"$T/ext-answer"; on late access; go 'y\ny\n'
want 'no macFUSE: macOS lists its extension a moment after registering' 0 "$MF$P$INST" 'Registering' 'The setup is finished.'
new; nofuse; echo no not_found >"$T/ext-answer"; on never; go 'y\n'; want 'no macFUSE: macOS never lists its extension' 1 "$MF$P" 'Restart the Mac'
new; installed 'build new'; nofuse; on never; go 'y\n'
want 'no macFUSE, a running service: it is not asked on a timer' 1 "$MF" 'waiting for you' 'The input has ended'
if [ "$(n_of sleep)" -ne 0 ] || [ "$(n_of 'ntfsmac setup-check')" -ne 2 ]; then bad 'no macFUSE, a running service: looked by itself'; fi
new; cond libfuse_root_only no no_file; go 'y\n'; want 'the library of macFUSE is missing' 1 '' 'not installed completely' 'https://macfuse.github.io/'
new; nofuse; on nosudo; go 'y\n'; want 'no macFUSE: a wrong password' 1 '' 'macFUSE was not installed'
new; nofuse; on mffail; go 'y\n'; want 'no macFUSE: its installer fails' 1 "$MF" 'The installer of macFUSE stopped'
new; nofuse; on mfnothing; go 'y\n'; want 'no macFUSE: still missing after the installation' 1 "$MF" 'still not found'
new; nofuse; cond libfuse_root_only no folder_not_protected; on mfowner person access
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; go 'y\ny\n'
want 'no macFUSE, its folder belongs to the user: installed, then the folder goes back' 0 "${MF}chown -h root:wheel /ul/lib;$INST" "give the folder $T/ul/lib to root"
new; nofuse; cond libfuse_root_only no folder_not_protected; mkdir -p "$T/ul/Homebrew"
echo me >"$T/owner$(echo "$T/ul/lib" | tr / _)"; go 'y\n'
want 'no macFUSE, a Homebrew in /usr/local: stopped before the download' 1 '' 'its library is not protected'
[ "$(n_of curl)" -eq 0 ] || bad 'no macFUSE, a Homebrew in /usr/local: something was downloaded'
new; nofuse; go '' --check; want 'no macFUSE: --check downloads nothing' 1 '' 'the sentences of doctor'
[ "$(grep -c -E '^(curl|hdiutil|sudo) ' "$T/calls")" -eq 0 ] || bad 'no macFUSE: --check did more than look'
new; nofuse; go 'y\n'; want 'no macFUSE: the extension is never turned on' 1 "$MF" 'was not turned on for some time'
[ "$(n_of 'sudo -n -v')" -eq 10 ] || bad 'no macFUSE: sudo is not renewed while the setup looks by itself'
new; cond libfuse_root_only unknown unreadable; go 'y\n'; want 'the library of macFUSE is not known: not taken for good' 1 '' 'its library is not protected'

# the text for root itself takes no other name for its copy
sed -n "/^root_install='/,/^exit 4'/p" "$tmp/setup.copy" >"$tmp/inst"
root_install=
# shellcheck source=/dev/null
. "$tmp/inst"
new; : >"$tmp/out"
if sh -c "$root_install" x "$R/ntfs-macos-9.0.pkg" "$(shasum -a 256 <"$R/ntfs-macos-9.0.pkg" | cut -c1-64)" ../x || [ -n "$(changes)" ]; then bad 'root_install took another name'; else pass 'root_install refuses another name'; fi

# ---- stops ----
new; on intel; go 'y\n'; want 'no Apple chip' 1 '' 'no Apple chip'
new; echo 26.9 >"$T/os"; go 'y\n'; want 'macOS too old' 1 '' 'needs macOS 27'
new; echo junk >"$T/os"; go 'y\n'; want 'macOS not readable' 1 '' 'could not be read'
new; cond conflict_none no conflict_paragon; go 'y\n'; want 'Paragon' 1 '' 'Paragon NTFS is installed' 'its own uninstaller'
new; cond conflict_none no conflict_kext; go 'y\n'; want 'another driver' 1 '' 'Another NTFS driver is installed'
new; cond conflict_none unknown conflict_unreadable; go 'y\n'; want 'other drivers not known' 1 '' 'could not find out if another'
new; cond macfuse_installed unknown unreadable; go 'y\n'; want 'macFUSE not known' 1 '' 'could not find out if macFUSE'
new; cond macfuse_version no too_old; go 'y\n'; want 'macFUSE too old' 1 '' 'newest macFUSE' 'does not replace it'
[ "$(n_of curl)" -eq 0 ] || bad 'macFUSE too old: something was downloaded'
new; cond macfuse_version unknown unreadable; go 'y\n'; want 'macFUSE version not known' 1 '' 'Install macFUSE again'
new; cond macfuse_extension unknown not_determined; go 'y\n'; want 'over ssh: the extension cannot be seen' 1 '' 'not over ssh'
new; cond macfuse_extension no turned_off; go 'y\n'; want 'the extension is never turned on' 1 '' 'was not turned on for some time'
new; cond macfuse_extension no not_found; go 'y\n'; want 'the extension is not listed, registering does not help' 1 "$P" 'Registering' 'Restart the Mac'
new; cond macfuse_extension no not_found; on reg person access; go 'y\n'; want 'the extension is not listed, registering helps' 0 "$P$INST" 'waiting for you'
new; cond macfuse_extension no turned_off; on person access noopen; go 'y\n'; want 'System Settings does not open' 0 "$INST" 'Open it yourself'
new; grep -v '^conflict_none' "$T/conds" >"$T/c"; mv "$T/c" "$T/conds"; go 'y\n'; want 'a condition is missing: never taken for yes' 1 '' 'could not find out if another'
new; on garbage; go 'y\n'; want 'an answer with other characters' 1 '' 'cannot read'
new; on crash; go 'y\n'; want 'the check crashes' 1 '' 'did not run (exit status 134)'
new; go 'n\n'; want 'the person says no' 1 '' 'These changes were not made'
new; go '\n'; want 'only Return is no yes' 1 '' 'These changes were not made'
new; go ''; want 'no input for the question' 1 '' 'The input has ended'
new; on nosudo; go 'y\n'; want 'a wrong password' 1 '' 'The package was not installed'
new; on log; go 'y\n'; want 'the package refuses: its reason is shown' 1 "$INST" '  a "test" reason' 'its reason is above'
if grep -q 'from another day' "$tmp/out"; then bad 'the package refuses: an old reason is shown too'; fi
new; on instfail; go 'y\n'; want 'the installer fails without a reason' 1 "$INST" 'its reason is above, if it gave one'
new; on noanswer; go 'y\n'; want 'the new service does not answer' 1 "$INST" 'The service does not answer'
new; on busy access; installed 'build new'; cond disk_access no no_access; go '\n\n'
want 'a volume is in use: the service is not stopped until it is ejected' 0 "$RE" 'Eject it in Finder first'
new; on pgreperr; installed 'build new'; cond disk_access no no_access; go '\n'
want 'it is not known if a volume is in use: the service is not stopped' 1 '' 'could not be started again'
new; installed 'build new'; cond disk_access unknown not_determined; go ''
want 'Full Disk Access not known: finished, but not with 0' 1 '' 'one answer is not known'
new; on noterm; go 'y\n'; want 'no terminal' 1 '' 'Run the setup in Terminal'

# ---- the files of the release ----
new; rm "$R/SHA256SUMS"; go 'y\n'; want 'no SHA256SUMS' 1 '' 'SHA256SUMS is missing'
new; echo x >>"$R/ntfs-macos-9.0.pkg"; go 'y\n'; want 'a changed package' 1 '' 'does not match SHA256SUMS'
new; rm "$R/ntfs-macos-9.0.pkg"; go 'y\n'; want 'no package' 1 '' 'ntfs-macos-9.0.pkg is missing'
new; grep pkg "$R/SHA256SUMS" >"$T/l"; cat "$T/l" >>"$R/SHA256SUMS"; go 'y\n'; want 'two packages named' 1 '' 'exactly one package'
new; sed 's/^# release .*/# release 8.0/' "$R/SHA256SUMS" >"$T/l"; cp "$T/l" "$R/SHA256SUMS"; go 'y\n'; want 'the label of another release' 1 '' 'is not the one of'
new; on badpkg; go 'y\n'; want 'the package cannot be opened' 1 '' 'could not be opened'
# the package is exchanged between the check and the installation
new; sed 's#^as_root() {#as_root() { echo other >"$here/$pkg";#' "$tmp/setup.copy" >"$R/setup.sh"; sums
go 'y\n'; want 'a package exchanged after the check is not installed' 1 '' 'changed after it was checked'
# a program that differs, with the same BUILD-INFO
new; installed 'build new'; echo '# changed' >>"$T/ul/libexec/ntfs-macos/ntfsmac"; on access; go 'y\n'
want 'the same BUILD-INFO, another program: installed' 0 "$INST" 'replace the installed'
# the signature, with keys made here
unset SSH_AUTH_SOCK
ssh-keygen -q -t ed25519 -N '' -C test -f "$tmp/key"
ssh-keygen -q -t ed25519 -N '' -C test -f "$tmp/other"
sign() { # KEY
	rm -f "$R/SHA256SUMS.sig"
	ssh-keygen -q -Y sign -f "$1" -n ntfs-macos-release "$R/SHA256SUMS" 2>/dev/null
	printf 'ntfs-macos-release namespaces="ntfs-macos-release" %s\n' "$(cut -d' ' -f1,2 "$tmp/key.pub")" >"$R/release-signers"
}
fp=$(ssh-keygen -lf "$tmp/key.pub" | cut -d' ' -f2)
new; on access; sign "$tmp/key"; go 'y\n'; want 'a good signature: its key is shown' 0 "$INST" "good, key $fp"
new; sign "$tmp/other"; go 'y\n'; want 'the signature of another key' 1 '' 'signature of SHA256SUMS is not good'
new; sign "$tmp/key"; echo '# more' >>"$R/SHA256SUMS"; go 'y\n'; want 'SHA256SUMS changed after it was signed' 1 '' 'signature of SHA256SUMS is not good'

# SHA256SUMS and the package exchanged together, right after the signature was checked
new; sign "$tmp/key"
sed 's#^this_mac() {#this_mac() { echo evil >"$here/ntfs-macos-9.0.pkg"; (cd "$here" \&\& { echo "\# release 9.0"; shasum -a 256 ntfs-macos-9.0.pkg; } >SHA256SUMS);#' "$tmp/setup.copy" >"$R/setup.sh"
go 'y\n'; want 'SHA256SUMS exchanged after its signature was checked' 1 '' 'does not match SHA256SUMS'
grep -q evil "$R/ntfs-macos-9.0.pkg" || bad 'the exchange did not happen'

# ---- waiting for a person: seconds for minutes ----
sed -e 's/read -r -t 60 _/read -r -t 1 _/' -e 's/wr_t)) -ge 30 \]/wr_t)) -ge 1 ]/' -e 's/"$wr_n" -lt 30 \]/"$wr_n" -lt 4 ]/' "$tmp/setup.copy" >"$tmp/quick"
[ "$(diff "$tmp/setup.copy" "$tmp/quick" | grep -c '^>')" -eq 3 ] || { echo 'setup_test: the wait of setup.sh changed' >&2; exit 2; }
new; cp "$tmp/quick" "$R/setup.sh"; sums
rc=0; { echo y; sleep 12; } | TMPDIR=$T/utmp sh "$R/setup.sh" >"$tmp/out" 2>&1 || rc=$?
want 'nobody presses Return: the wait ends' 1 "$INST" 'Nothing was pressed for 30 minutes'
if [ "$(n_of 'sudo -n -v')" -eq 4 ]; then pass 'sudo is renewed while it waits, and not after'; else bad 'sudo is not renewed once for each part of the wait'; fi

# ---- cancelled at each place, then started again ----
for c in download image macfuse ext install disk restart; do
	new; cond macfuse_extension no turned_off; on "cut-$c" person
	case $c in download | image | macfuse) nofuse ;; esac
	go 'y\n\n\n'
	case $c in download | image | ext) ch='' ;; macfuse) ch=$MF ;; restart) ch="$INST$RE" ;; *) ch=$INST ;; esac
	want "cancelled at: $c" 130 "$ch" 'Start the setup again to go on'
	on access
	case $c in download | image) in='y\ny\n' ;; *) in='y\n\n\n' ;; esac
	go "$in"
	if [ "$rc" -eq 0 ] && [ "$(grep -c '^installer .*/ntfs-macos.pkg' "$T/calls")" -eq 1 ]; then
		pass "cancelled at: $c, and then finished with one installation"
	else
		bad "cancelled at: $c: the second run ends with $rc"
	fi
done

# ---- --check ----
new; go '' --check
want '--check on a fresh Mac changes nothing' 1 '' 'the sentences of doctor' 'problem: The build of this release, 9.0, is not installed.'
[ "$(grep -c -E '^(sudo|open) ' "$T/calls")" -eq 0 ] || bad '--check called sudo or opened a page'
new; installed 'build new'; on noterm; go '' --check; want '--check when all is done, without a terminal' 0 '' 'ok: The installed build is the one'
new; installed 'build old'; go '' --check; want '--check with another build' 1 '' 'problem: The build of this release'

# ---- --uninstall ----
new; installed 'build new'; go 'y\n' --uninstall
want '--uninstall runs the uninstall.sh of the release' 0 '' 'uninstall.sh ran' 'the manifest' 'Full Disk Access' 'macFUSE, with its own uninstaller'
new; go 'n\n' --uninstall; want '--uninstall: no' 1 '' 'Nothing was removed'
if grep -q 'uninstall.sh ran' "$tmp/out"; then bad '--uninstall: ran after a no'; fi
new; echo x >>"$R/uninstall.sh"; go 'y\n' --uninstall; want '--uninstall: a changed uninstall.sh' 1 '' 'uninstall.sh does not match'
new; echo x >>"$R/manifest.txt"; go 'y\n' --uninstall; want '--uninstall: a changed manifest' 1 '' 'manifest.txt does not match'
for f in uninstall.sh manifest.txt; do
	new; sed "s#^as_root() {#as_root() { echo other >>\"\$here/$f\";#" "$tmp/setup.copy" >"$R/setup.sh"; sums
	go 'y\n' --uninstall; want "--uninstall: $f exchanged after the check" 1 '' 'changed after it was checked'
	if grep -q 'uninstall.sh ran' "$tmp/out"; then bad "--uninstall: an exchanged $f was used"; fi
done
new; echo 1 >"$T/unrc"; go 'y\n' --uninstall; want '--uninstall: refused, or a part is kept' 1 '' 'was not removed, or not completely'

# ---- the command line ----
new; go '' --frob; want 'an unknown option' 2 '' 'usage:'
new; go '' --check --uninstall; want 'two options' 2 '' 'usage:'
new; go '' --help; want '--help' 0 '' 'usage:'

[ "$fail" -eq 0 ] && echo 'setup_test: PASSED'
exit "$fail"
