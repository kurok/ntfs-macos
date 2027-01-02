#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Guided setup of ntfs-macos (T-M7-182 and T-M7-184, steps 3a.2 to 3a.5 of the GUI roadmap; ADR-032). It is
# part of a release, next to the package, and is run from the folder that holds the files of the release:
#
#   sh ./setup.sh              install or update, and lead through the two permissions
#   sh ./setup.sh --check      say what is missing; change nothing
#   sh ./setup.sh --uninstall  remove ntfs-macos with the uninstall.sh of this release
#
# It can be started again at any time: each step is checked first and skipped when it is done.
#
# The state of the setup comes from `ntfsmac setup-check` (docs/REASONS.md, "Setup conditions"), run from
# the package itself, so it also works before the installation. Chip and macOS are looked at before, because
# that program does not run on every Mac. Of `ntfsmac list` only the exit status is used, and the sentences
# of `ntfsmac doctor` are shown to the person, not read.
#
# It runs as the user, never as root. Four things need an administrator, each one fixed text below
# (root_own, root_install, root_restart, root_uninstall), run by sudo in the foreground. sudo asks for the
# password, normally once; while the script waits for a person it keeps that permission of sudo alive, for at most 30
# minutes for each wait, and gives it up at the end (sudo -k). Whoever can write the folder of the release
# could exchange a file after the check. So SHA256SUMS is read once, and its signature is checked on what was
# read; and root copies each file to a folder of its own first and compares the checksum there.
#
# It downloads one thing: macFUSE, when it is missing and the person says yes (ADR-013). The version, the
# address and the checksums are fixed below. An older macFUSE is left alone.
# It never asks `doctor` on a timer (ADR-030, rule 6): it looks by itself only while no service runs, and
# otherwise when the person presses Return.
#
# Exit: 0 everything is ready (--uninstall: removed), 1 stopped, something is left to do (the last lines
#       say what), 2 wrong command line, 130 cancelled.
set -eu
umask 022
PATH=/usr/bin:/bin:/usr/sbin:/sbin
export PATH

job=org.ntfs-macos.ntfsmacd
libexec=/usr/local/libexec/ntfs-macos
app='/Library/Application Support/ntfs-macos/ntfs-macos.app'
installed_info='/Library/Application Support/ntfs-macos/doc/BUILD-INFO'
ext_dir=/Library/Filesystems/macfuse.fs/Contents/Resources/macfuse.app/Contents/Extensions
page_ext='x-apple.systempreferences:com.apple.LoginItems-Settings.extension'
page_disk='x-apple.systempreferences:com.apple.preference.security?Privacy_AllFiles'
steps=6

# macFUSE, for a Mac without it. All values are also in third_party/deps.lock, and a test compares them;
# macfuse_pkg_sum is the SHA-256 of "Install macFUSE.pkg" in the image.
macfuse_ver=5.5.0
macfuse_url=https://github.com/macfuse/macfuse/releases/download/macfuse-5.5.0/macfuse-5.5.0.dmg
macfuse_size=22946514
macfuse_dmg_sum=92c21ef2db4199bcf5bddc8e6efb57b23ecb9715f74ab38cba2c77ab226d3830
macfuse_pkg_sum=5acf9e30bab227707de8d15eb28472a0cc9ed45709846b3e067d283294dc7f9e
macfuse_signer='Developer ID Installer: Benjamin Fleischer (3T5GSNBU6W)'
macfuse_by_hand='To install macFUSE by hand, get it from https://macfuse.github.io/. Then start the setup again.'

# ---- what runs as root. No text from outside is put into these; arguments are $1, $2, ... ----

# Give macFUSE's two folders back to root (Homebrew gives them to the user), and let only root write to them.
# $@: the folders.
# shellcheck disable=SC2016 # expanded by the shell that sudo starts
root_own='set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
trap "" INT HUP TERM
[ ! -L /usr/local ] && [ "$(/usr/bin/stat -f %Su /usr/local)" = root ] || exit 1
m=$(/usr/bin/stat -f %Lp /usr/local)
[ $((0$m & 022)) -eq 0 ] || exit 1
for d in "$@"; do
	case $d in /usr/local/lib | /usr/local/include) ;; *) exit 1 ;; esac
	[ -d "$d" ] && [ ! -L "$d" ] || exit 1
	/usr/sbin/chown -h root:wheel "$d"
	/bin/chmod -h go-w "$d"
done'

# Install the package $1, whose SHA-256 must be $2. $3: its name here, macfuse or ntfs-macos. Exit 3: another
# file; 4: the installer failed, and the reasons that our package scripts wrote into the log are printed.
# shellcheck disable=SC2016
root_install='set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 022
trap "" INT HUP TERM
case $3 in macfuse | ntfs-macos) ;; *) exit 1 ;; esac
d=$(/usr/bin/mktemp -d /private/tmp/ntfs-macos-setup.XXXXXX)
trap "/bin/rm -rf $d" EXIT
/bin/cp "$1" "$d/$3.pkg"
h=$(/usr/bin/shasum -a 256 "$d/$3.pkg")
[ "${h%% *}" = "$2" ] || exit 3
log=/var/log/install.log
n=$(/usr/bin/wc -c <"$log") || n=0
n=$((n))
if /usr/sbin/installer -pkg "$d/$3.pkg" -target /; then exit 0; fi
m=$(/usr/bin/wc -c <"$log") || m=0
[ "$m" -ge "$n" ] || n=0
/usr/bin/tail -c "+$((n + 1))" "$log" | LC_ALL=C /usr/bin/tr -cd "\12\40-\176" |
	/usr/bin/sed -n -e "s/^.*ntfs-macos preinstall: REFUSED: /  /p" -e "s/^.*ntfs-macos postinstall: FAILED: /  /p" |
	/usr/bin/sort -u
exit 4'

# Start the service again, so that a new permission counts. Exit 5: it serves or checks a volume now.
# shellcheck disable=SC2016
root_restart='set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
trap "" INT HUP TERM
rc=0
/usr/bin/pgrep -x "ntfsmac-(worker|probe|volmark)" >/dev/null || rc=$?
case $rc in 1) ;; 0) exit 5 ;; *) exit 1 ;; esac
/bin/launchctl kickstart -k "system/$1" >/dev/null'

# Run the uninstall.sh of the release. $1, $2: uninstall.sh and its SHA-256; $3, $4: the same of manifest.txt.
# shellcheck disable=SC2016
root_uninstall='set -eu
PATH=/usr/bin:/bin:/usr/sbin:/sbin
umask 022
trap "" INT HUP TERM
d=$(/usr/bin/mktemp -d /private/tmp/ntfs-macos-setup.XXXXXX)
trap "/bin/rm -rf $d" EXIT
/bin/cp "$1" "$d/uninstall.sh"
/bin/cp "$3" "$d/manifest.txt"
h=$(/usr/bin/shasum -a 256 "$d/uninstall.sh")
[ "${h%% *}" = "$2" ] || exit 3
h=$(/usr/bin/shasum -a 256 "$d/manifest.txt")
[ "${h%% *}" = "$4" ] || exit 3
/bin/sh "$d/uninstall.sh"'

# ---- helpers ----

say() { printf '%s\n' "$*"; }
usage() { printf 'usage: sh %s [--check | --uninstall]\n' "$0" >&2; }
step() { printf ' %s/%s  %-28s %s\n' "$1" "$steps" "$2" "$3"; }

work=
image=
used_sudo=0
fresh=0 # how many looks by itself are left until macOS knows a macFUSE that was installed just now
# Detach the image of macFUSE, when it is open
close_image() {
	[ -n "$image" ] || return 0
	/usr/bin/hdiutil detach "$image" >/dev/null 2>&1 || /usr/bin/hdiutil detach -force "$image" >/dev/null 2>&1 || return 1
	image=
}
# shellcheck disable=SC2329 # run by a trap
finish() {
	close_image || :
	[ -z "$work" ] || /bin/rm -rf "$work" || :
	[ "$used_sudo" -eq 0 ] || /usr/bin/sudo -k || :
}
# shellcheck disable=SC2329 # run by a trap
cancelled() {
	trap '' INT TERM HUP
	printf '\nStopped. What was done stays. Start the setup again to go on.\n' >&2
	exit 130
}
# stop TEXT...: something is left to do; one line for each argument
stop() {
	printf '\n' >&2
	printf '%s\n' "$@" >&2
	exit 1
}

is_terminal() { [ -t 0 ] && [ -t 1 ]; }

as_root() { # TEXT ARGS...
	ar_text=$1
	shift
	if [ "$used_sudo" -eq 0 ]; then say '      macOS asks for your password if it needs it.'; fi
	used_sudo=1
	/usr/bin/sudo /bin/sh -c "$ar_text" ntfs-macos-setup "$@"
}

# Renew the permission of sudo, when it was given
keep_sudo() { [ "$used_sudo" -eq 0 ] || /usr/bin/sudo -n -v 2>/dev/null || :; }

# Wait until the person presses Return. Ends the script when the input has ended, and after 30 minutes.
wait_return() { # PROMPT
	printf '      %s ' "$1"
	wr_n=0
	while [ "$wr_n" -lt 30 ]; do
		wr_t=$(/bin/date +%s)
		# shellcheck disable=SC3045 # /bin/sh of macOS is bash
		if read -r -t 60 _; then return 0; fi
		# a time-out and the end of the input look the same; only the first takes time
		[ $(($(/bin/date +%s) - wr_t)) -ge 30 ] || stop 'The input has ended. Start the setup again in Terminal.'
		keep_sudo
		wr_n=$((wr_n + 1))
	done
	stop 'Nothing was pressed for 30 minutes. Start the setup again to go on.'
}

confirm() { # PROMPT: yes only for y or yes
	printf '%s [y/N] ' "$1"
	cf=
	read -r cf || stop 'The input has ended.'
	case $cf in y | Y | yes | YES | Yes) return 0 ;; esac
	return 1
}

# ---- the files of the release ----

# sum_of NAME: the SHA-256 in the one line of SHA256SUMS for NAME; fails without exactly one such line
sum_of() {
	printf '%s' "$sums" | /usr/bin/awk -v n="$1" '
		{ f = $0; if (!sub(/^[0-9a-f]+  /, "", f) || f != n || length($1) != 64) next; c++; h = $1 }
		END { if (c != 1) exit 1; print h }'
}
# checked NAME: 0 when the file NAME of the release has the checksum of SHA256SUMS, which is then in `sum`
checked() {
	sum=$(sum_of "$1") || stop "SHA256SUMS has no line for $1, or more than one. Download the release again."
	[ -f "$here/$1" ] || stop "$1 is missing. Download all files of the release into one folder."
	ck=$(/usr/bin/shasum -a 256 <"$here/$1")
	[ "${ck%% *}" = "$sum" ] || stop "$1 does not match SHA256SUMS. Delete the files and download the release again."
}

check_release() {
	[ -f "$here/SHA256SUMS" ] ||
		stop 'SHA256SUMS is missing. Download all files of the release into one folder and run setup.sh there.'
	# every byte, also the newlines at the end, which $( ) cuts off: the signature is about them too
	sums=$(/bin/cat "$here/SHA256SUMS" && printf x) || stop 'SHA256SUMS could not be read.'
	sums=${sums%x}
	if [ -f "$here/SHA256SUMS.sig" ] && [ -f "$here/release-signers" ]; then
		sg=$(printf '%s' "$sums" | /usr/bin/ssh-keygen -Y verify -f "$here/release-signers" -I ntfs-macos-release -n ntfs-macos-release \
			-s "$here/SHA256SUMS.sig" 2>&1) ||
			stop 'The signature of SHA256SUMS is not good. Delete the files and do not install them.'
		signature="good, key $(printf '%s\n' "$sg" | /usr/bin/sed -n 's/^Good .* key \(SHA256:[A-Za-z0-9+/=]*\).*$/\1/p')"
	else
		signature='NOT checked: see "Download and check" in docs/INSTALL.md'
	fi
}

# The package: its name, and its contents below $work/x
open_package() {
	pkg=$(printf '%s' "$sums" | /usr/bin/sed -n 's/^[0-9a-f]*  \(ntfs-macos-[A-Za-z0-9._+-]*\.pkg\)$/\1/p')
	case $pkg in
	'' | *"
"*) stop 'SHA256SUMS does not name exactly one package. Download the release again.' ;;
	esac
	label=${pkg#ntfs-macos-}
	label=${label%.pkg}
	rel=$(printf '%s' "$sums" | /usr/bin/sed -n 's/^# release //p')
	[ -z "$rel" ] || [ "$rel" = "$label" ] || stop "SHA256SUMS is not the one of $pkg. Download the release again."
	checked "$pkg"
	pkg_sum=$sum
	/bin/cp "$here/$pkg" "$work/p.pkg"
	ck=$(/usr/bin/shasum -a 256 <"$work/p.pkg")
	[ "${ck%% *}" = "$pkg_sum" ] || stop "$pkg changed while it was read. Start the setup again."
	/usr/sbin/pkgutil --expand-full "$work/p.pkg" "$work/x" >/dev/null || stop "$pkg could not be opened."
	tool=$work/x/component.pkg/Payload$libexec/ntfsmac
	new_info=$work/x/component.pkg/Payload$installed_info
	[ -x "$tool" ] && [ -f "$new_info" ] || stop "$pkg does not hold what this setup expects."
}

# ---- the conditions ----

# Ask for all conditions. Everything but fixed words is refused.
look() {
	lk=0
	conds=$("$tool" setup-check 2>/dev/null) || lk=$?
	case $lk in 0 | 1) ;; *) stop "The check did not run (exit status $lk)." ;; esac
	case $conds in
	'' | *[!a-z0-9_\ "
"]*) stop 'The check gave an answer that this setup cannot read.' ;;
	esac
}
# cond NAME: its answer in `ans`, its cause in `cause`. A missing one is not a good one.
cond() {
	ans=unknown
	cause=unknown
	while read -r cn ca cc; do
		[ "$cn" = "$1" ] || continue
		ans=$ca
		cause=$cc
	done <<-EOF
		$conds
	EOF
}
# the sentences for a person
explain() {
	say
	say 'What the check says:'
	"$tool" doctor 2>&1 | /usr/bin/sed 's/^/  /' || :
}

this_mac() {
	arm=$(/usr/sbin/sysctl -n hw.optional.arm64 2>/dev/null) || arm=0
	[ "$arm" = 1 ] || stop 'This Mac has no Apple chip. ntfs-macos does not support it.'
	os=$(/usr/bin/sw_vers -productVersion)
	case ${os%%.*} in
	'' | *[!0-9]*) stop 'The version of macOS could not be read.' ;;
	esac
	[ "${os%%.*}" -ge 27 ] || stop "This Mac has macOS $os. ntfs-macos needs macOS 27 or newer."
}

# The installed build is the one of the package: BUILD-INFO and every program. Two builds of one commit
# with other local changes can have the same BUILD-INFO.
same_build() {
	/usr/bin/cmp -s "$new_info" "$installed_info" || return 1
	for f in "${tool%/*}"/*; do
		/usr/bin/cmp -s "$f" "$libexec/${f##*/}" || return 1
	done
}

# Until the service answers, about 90 seconds; the last question can take 20 more. `list` is the request
# for a regular look (ADR-030, rule 6).
wait_service() {
	ws=$(/bin/date +%s)
	wn=0
	while [ "$wn" -lt 45 ] && [ $(($(/bin/date +%s) - ws)) -lt 90 ]; do
		if "$tool" list >/dev/null 2>&1; then return 0; fi
		[ "$wn" -ne 1 ] || say '      Waiting for the service to answer, up to two minutes.'
		/bin/sleep 2
		wn=$((wn + 1))
	done
	return 1
}

# ---- the steps ----

step_conflict() {
	cond conflict_none
	case $ans/$cause in
	yes/*) step 2 'Other NTFS drivers' none; return 0 ;;
	no/conflict_paragon) who='Paragon NTFS is' ;;
	no/conflict_tuxera) who='Tuxera NTFS is' ;;
	no/*) who='Another NTFS driver is' ;;
	*) step 2 'Other NTFS drivers' 'not known'; explain; stop 'The setup could not find out if another NTFS driver is installed.' ;;
	esac
	step 2 'Other NTFS drivers' found
	stop "$who installed. Two drivers could write to one disk." \
		'Remove it with its own uninstaller, then start the setup again.'
}

# Download macFUSE to $work/macfuse.pkg, and check it
get_macfuse() {
	say "      Downloading macFUSE $macfuse_ver."
	/usr/bin/curl -q -fL --progress-bar --proto =https --proto-redir =https --connect-timeout 30 --speed-limit 1000 \
		--speed-time 60 --max-filesize "$macfuse_size" -o "$work/macfuse.dmg" "$macfuse_url" ||
		stop 'macFUSE could not be downloaded. Start the setup again to try it once more.' "$macfuse_by_hand"
	ck=$(/usr/bin/shasum -a 256 <"$work/macfuse.dmg")
	[ "${ck%% *}" = "$macfuse_dmg_sum" ] ||
		stop 'The download is not the macFUSE that this release knows. It was not opened.' "$macfuse_by_hand"
	/bin/mkdir "$work/image"
	image=$work/image
	/usr/bin/hdiutil attach -quiet -readonly -nobrowse -noautoopen -mountpoint "$image" "$work/macfuse.dmg" </dev/null ||
		stop 'The image of macFUSE could not be opened.' "$macfuse_by_hand"
	/bin/cp "$image/Install macFUSE.pkg" "$work/macfuse.pkg" ||
		stop 'The image of macFUSE does not hold what this setup expects.' "$macfuse_by_hand"
	close_image || say '      (The image of macFUSE could not be closed. It is closed at the next restart.)'
	sg=$(/usr/sbin/pkgutil --check-signature "$work/macfuse.pkg" 2>&1) || sg=
	case $sg in
	*'Notarization: trusted by the Apple notary service'*"1. $macfuse_signer"*) ;;
	*) stop 'The signature of the macFUSE package is not good. It was not installed.' "$macfuse_by_hand" ;;
	esac
}

install_macfuse() {
	say
	say 'ntfs-macos needs macFUSE, a separate program by Benjamin Fleischer. Its licence:'
	say '  https://github.com/macfuse/macfuse/blob/release/macfuse/LICENSE.txt'
	say "The setup can download macFUSE $macfuse_ver (23 MB) and install it as an administrator, for all users of this Mac:"
	say "  $macfuse_url"
	confirm 'Download and install macFUSE?' || stop 'macFUSE was not installed.' "$macfuse_by_hand"
	say
	get_macfuse
	rc=0
	as_root "$root_install" "$work/macfuse.pkg" "$macfuse_pkg_sum" macfuse || rc=$?
	case $rc in
	0) ;;
	3) stop 'The macFUSE package is not the one that this release knows. Nothing was installed.' "$macfuse_by_hand" ;;
	4) stop 'The installer of macFUSE stopped. Its messages are in /var/log/install.log.' "$macfuse_by_hand" ;;
	*) stop 'macFUSE was not installed.' "$macfuse_by_hand" ;;
	esac
	/bin/rm -f "$work/macfuse.dmg" "$work/macfuse.pkg"
	fresh=5
	look
	cond macfuse_installed
	[ "$ans" = yes ] || { explain; stop 'macFUSE is still not found after its installation.' "$macfuse_by_hand"; }
}

# Sets own: the folders that have to go back to root, or nothing. Homebrew gives two folders to the user; only
# that case is repaired here. Returns 1 when the library is not protected for another reason.
find_own() {
	own=
	cond libfuse_root_only
	[ "$ans" = no ] || return 0
	if [ "$cause" = folder_not_protected ] && [ ! -L /usr/local ] && [ "$(/usr/bin/stat -f %Su /usr/local)" = root ] &&
		[ $((0$(/usr/bin/stat -f %Lp /usr/local) & 022)) -eq 0 ] &&
		[ ! -e /usr/local/Homebrew ] && [ ! -e /usr/local/bin/brew ]; then
		for d in /usr/local/lib /usr/local/include; do
			if [ -d "$d" ] && [ ! -L "$d" ] && [ "$(/usr/bin/stat -f %Su "$d")" != root ]; then own="$own $d"; fi
		done
	fi
	case " $own " in *' /usr/local/lib '*) return 0 ;; esac
	own=
	return 1
}
not_protected() {
	if [ "$cause" = no_file ]; then
		step 3 macFUSE 'its library is missing'
		stop 'macFUSE is not installed completely. Install it again.' "$macfuse_by_hand"
	fi
	step 3 macFUSE 'its library is not protected'
	explain
	stop 'Another user than root could replace the library of macFUSE.' \
		'See "If the installer refuses" in docs/INSTALL.md, then start the setup again.'
}

step_macfuse() {
	cond macfuse_installed
	case $ans in
	yes) ;;
	no) step 3 macFUSE missing
		# a folder that the setup cannot repair would stop it after the installation too
		find_own || not_protected
		install_macfuse ;;
	*) step 3 macFUSE 'not known'; explain; stop 'The setup could not find out if macFUSE is installed.' ;;
	esac
	cond macfuse_version
	case $ans/$cause in
	yes/*) ;;
	no/too_old) step 3 macFUSE 'too old'
		stop 'Install the newest macFUSE from https://macfuse.github.io/, then start the setup again.' \
			'The setup does not replace it, because other programs can be using it.' ;;
	*) step 3 macFUSE 'not known'; explain; stop 'The version of macFUSE could not be read. Install macFUSE again.' ;;
	esac
	find_own || not_protected
	# not known is not yes
	case $ans/$own in
	yes/) step 3 macFUSE ok ;;
	no/?*) step 3 macFUSE 'its folder has to go back to root' ;;
	*) not_protected ;;
	esac
}

ext_text() {
	say '      System Settings opens. Go to General > Login Items & Extensions, choose "By Category",'
	say '      click (i) next to "File System Extensions" and turn on macFUSE and macFUSE (local).'
}

ext_unknown() {
	step 4 'macFUSE extension' 'not known'
	stop 'The setup could not find out if the extension of macFUSE is on.' \
		'Run it in a Terminal window on the screen of this Mac, as the user who is logged in, not over ssh.'
}

# After an installation of macFUSE, macOS can need a moment. Look again, but never ask a running service (ADR-030,
# rule 6). Returns 1 when it did not look.
look_again() {
	[ "$fresh" -gt 0 ] || return 1
	cond service_running
	[ "$ans" = no ] || return 1
	fresh=$((fresh - 1))
	/bin/sleep 2
	look
}

step_extension() {
	registered=0
	shown=0
	tries=0
	while :; do
		cond macfuse_extension
		case $ans/$cause in
		yes/*) step 4 'macFUSE extension' on; return 0 ;;
		no/turned_off) fresh=0 ;;
		no/not_found)
			if [ "$registered" -eq 1 ]; then
				if look_again; then continue; fi
				stop 'macOS still does not list the extensions of macFUSE.' \
					'Restart the Mac, then start the setup again. If it stays so, install macFUSE again.'
			fi
			registered=1
			step 4 'macFUSE extension' 'not known to macOS'
			say '      Registering the two extensions of macFUSE for your user (pluginkit -a).'
			for e in macfuse macfuse-local; do
				/usr/bin/pluginkit -a "$ext_dir/io.macfuse.app.fsmodule.$e.appex" || :
			done
			/bin/sleep 2
			look
			continue
			;;
		unknown/not_determined)
			if look_again; then continue; fi
			# one look without an answer does not end the setup while the person turns it on, or when a
			# running service gave it right after the installation of macFUSE
			[ "$shown" -eq 1 ] || [ "$fresh" -gt 0 ] || ext_unknown
			fresh=0
			;;
		*) ext_unknown ;;
		esac
		if [ "$shown" -eq 0 ]; then
			shown=1
			step 4 'macFUSE extension' 'waiting for you'
			ext_text
			/usr/bin/open "$page_ext" || say '      (System Settings could not be opened. Open it yourself.)'
		fi
		# Without a service nobody else is asked, so the setup looks by itself. A running one is
		# asked only when the person says so (ADR-030, rule 6).
		cond service_running
		if [ "$ans" = no ]; then
			[ "$tries" -lt 200 ] || stop 'The extension was not turned on for some time. Start the setup again to go on.'
			tries=$((tries + 1))
			[ $((tries % 20)) -ne 0 ] || keep_sudo
			/bin/sleep 3
		else
			wait_return 'Press Return when both are on:'
		fi
		look
	done
}

plan_service() { # sets install=1 and why, when the package has to be installed
	install=0
	cond service_installed
	if [ "$ans" != yes ]; then
		install=1
		why="install ntfs-macos $label: the service, the command ntfsmac and its files"
	elif ! same_build; then
		install=1
		why="replace the installed ntfs-macos with $label; NTFS volumes that it has mounted are unmounted first"
	else
		cond service_running
		[ "$ans" != no ] || wait_service || { install=1; why="install ntfs-macos $label again, because its service does not run"; }
	fi
}

show_plan() {
	[ -n "$own" ] || [ "$install" -eq 1 ] || return 0
	say
	say 'These changes need an administrator:'
	for d in $own; do say "  - give the folder $d to root, so that only root can change it (now it belongs to $(/usr/bin/stat -f %Su "$d"))"; done
	[ "$install" -eq 0 ] || say "  - $why"
	say "Signature of the release: $signature"
	confirm 'Make these changes?' || stop 'These changes were not made. Start the setup again to go on.'
	say
}

do_own() {
	[ -n "$own" ] || return 0
	# shellcheck disable=SC2086 # one or two fixed paths without a space
	as_root "$root_own" $own || stop 'The folders could not be given to root.'
	look
	cond libfuse_root_only
	[ "$ans" = yes ] || { explain; stop 'The library of macFUSE is still not protected.' \
		'See "If the installer refuses" in docs/INSTALL.md.'; }
	step 3 macFUSE ok
}

do_install() {
	if [ "$install" -eq 1 ]; then
		step 5 'ntfs-macos service' 'installing'
		rc=0
		as_root "$root_install" "$here/$pkg" "$pkg_sum" ntfs-macos || rc=$?
		case $rc in
		0) ;;
		3) stop "$pkg changed after it was checked. ntfs-macos was not installed. Download the release again." ;;
		4) stop 'The installer stopped; its reason is above, if it gave one. All of it is in /var/log/install.log.' \
			'See "If the installer refuses" in docs/INSTALL.md.' ;;
		*) stop 'The package was not installed.' ;;
		esac
		wait_service || stop 'The service does not answer. Restart the Mac, then start the setup again.'
	fi
	look
	cond service_installed
	[ "$ans" = yes ] || { explain; stop 'The service is not installed completely.'; }
	cond service_running
	[ "$ans" = yes ] || { explain; stop 'The service does not answer. Wait a minute and start the setup again.' \
		'If it stays so, restart the Mac.'; }
	step 5 'ntfs-macos service' ok
}

disk_text() {
	say '      System Settings opens at Privacy & Security > Full Disk Access.'
	say '      1. If ntfsmacd is in the list, remove it with the minus button: an old entry does not count.'
	say '      2. Click +, press Cmd+Shift+G, and enter this path:'
	say "         $libexec/ntfsmacd"
	say '      3. Turn the new entry on.'
	say '      The service needs this to read an external disk. It can then read every file on this Mac.'
}

step_disk() {
	shown=0
	while :; do
		cond disk_access
		case $ans/$cause in
		yes/*) step 6 'Full Disk Access' ok; return 0 ;;
		unknown/not_determined) step 6 'Full Disk Access' 'not known'
			say '      The service could not find it out. If an external NTFS disk is mounted, all is well.'
			return 1 ;;
		no/*) ;;
		*) step 6 'Full Disk Access' 'not known'; explain; stop 'The service did not say if it has Full Disk Access. Start the setup again.' ;;
		esac
		if [ "$shown" -eq 0 ]; then
			shown=1
			step 6 'Full Disk Access' 'waiting for you'
			disk_text
			/usr/bin/open "$page_disk" || say '      (System Settings could not be opened. Open it yourself.)'
		else
			say '      The service still has no Full Disk Access.'
		fi
		while :; do
			wait_return 'Press Return when it is on. The service is then started again:'
			rc=0
			as_root "$root_restart" "$job" || rc=$?
			case $rc in
			0) break ;;
			5) say '      An NTFS volume is in use by the service. Eject it in Finder first.' ;;
			*) stop 'The service could not be started again. Restart the Mac, then start the setup again.' ;;
			esac
		done
		wait_service || stop 'The service does not answer. Restart the Mac, then start the setup again.'
		look
	done
}

# ---- the three commands ----

run_setup() {
	is_terminal || stop 'Run the setup in Terminal: it has questions. To look only, use --check.'
	say "ntfs-macos setup, release $label"
	say
	look
	step 1 'Mac and macOS' ok
	step_conflict
	step_macfuse
	step_extension
	plan_service
	show_plan
	do_own
	do_install
	rc=0
	step_disk || rc=1
	say
	if [ "$rc" -eq 0 ]; then say 'The setup is finished.'; else say 'The setup is finished, but one answer is not known (see above).'; fi
	say 'Plug in an NTFS disk. It appears in Finder. The app ntfs-macos shows the disks, what they do, and the settings.'
	/usr/bin/open "$app" 2>/dev/null || say "  (The app could not be opened. It is $app)"
	return "$rc"
}

run_check() {
	look
	good=$lk
	"$tool" doctor 2>&1 || :
	if same_build; then
		say "ok: The installed build is the one of this release, $label."
	else
		say "problem: The build of this release, $label, is not installed."
		good=1
	fi
	return "$good"
}

run_uninstall() {
	is_terminal || stop 'Run this in Terminal: it has a question.'
	checked uninstall.sh
	un_sum=$sum
	checked manifest.txt
	mf_sum=$sum
	say 'This removes ntfs-macos: its service, the command ntfsmac and its files.'
	say 'NTFS volumes that it has mounted are unmounted first. If one is in use, nothing is removed.'
	say 'The list of volumes that were not unmounted cleanly and the log stay: they protect your data if you'
	say 'install ntfs-macos again. "Uninstall" in docs/INSTALL.md says how to remove them too.'
	say "Signature of the release: $signature"
	confirm 'Remove ntfs-macos?' || stop 'Nothing was removed.'
	rc=0
	as_root "$root_uninstall" "$here/uninstall.sh" "$un_sum" "$here/manifest.txt" "$mf_sum" || rc=$?
	case $rc in
	0) ;;
	3) stop 'A file of the release changed after it was checked. Nothing was removed.' ;;
	*) stop 'ntfs-macos was not removed, or not completely; the reason is above.' ;;
	esac
	say
	say 'Two things are left that only you can remove:'
	say '  - the entry ntfsmacd in System Settings > Privacy & Security > Full Disk Access'
	say '  - macFUSE, with its own uninstaller, if no other program needs it'
}

main() {
	mode=setup
	[ $# -le 1 ] || { usage; exit 2; }
	case ${1-} in
	'') ;;
	--check) mode=check ;;
	--uninstall) mode=uninstall ;;
	-h | --help) usage; exit 0 ;;
	*) usage; exit 2 ;;
	esac
	[ "$(/usr/bin/id -u)" -ne 0 ] || stop 'Run the setup as your own user, without sudo. It asks for the password itself.'
	here=$(CDPATH='' cd -- "$(/usr/bin/dirname -- "$0")" && pwd)
	trap finish EXIT
	trap cancelled INT TERM HUP
	check_release
	if [ "$mode" = uninstall ]; then
		run_uninstall
		return 0
	fi
	this_mac
	work=$(/usr/bin/mktemp -d "${TMPDIR:-/tmp}/ntfs-macos-setup.XXXXXX")
	open_package
	if [ "$mode" = check ]; then run_check; else run_setup; fi
}

# The last line: the shell has read the whole file before anything runs.
main "$@"; exit
