#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Check build prerequisites. Prints what is missing with an install hint.
# Never installs anything.
#
# Usage: scripts/bootstrap.sh [--install]
#   (no option)  for developers and scripts/ci-local.sh, on macOS and Linux: CMake, Ninja (every CMake preset
#                uses it), pkgconf and a C compiler
#   --install    for a build from source that is installed (docs/INSTALL.md): macOS 27 or newer on arm64, macFUSE
#                with a library that only root can replace, the Xcode command line tools, CMake, pkgconf and a C compiler. Ninja is optional:
#                packaging/build-pkg.sh and packaging/dev-install.sh use make without it
# Exit: 0 if all present, 1 otherwise, 2 usage error.
set -eu

CMAKE_MIN="3.28"
MACOS_MIN=27
macfuse=/Library/Filesystems/macfuse.fs
libfuse=/usr/local/lib/libfuse.2.dylib
missing=0
install=0

usage() { printf 'usage: %s [--install]\n' "$0"; }
while [ $# -gt 0 ]; do
	case "$1" in
	--install) install=1 ;;
	-h | --help) usage; exit 0 ;;
	*) usage >&2; exit 2 ;;
	esac
	shift
done

case "$(uname -s)" in
Darwin) hint_kind=brew ;;
*) hint_kind=apt ;;
esac

hint() { # tool brew-package apt-package
	if [ "$hint_kind" = brew ]; then
		printf '  install: brew install %s\n' "$2"
	else
		printf '  install: sudo apt-get install %s\n' "$3"
	fi
}

# version_ge A B: true if A >= B (up to three numbers with dots; a missing one is 0, so 5.5 is 5.5.0).
version_ge() {
	printf '%s\n%s\n' "$1" "$2" | awk -F. '{ for (i = 1; i <= 3; i++) v[NR, i] = $i + 0 }
		END { for (i = 1; i <= 3; i++) if (v[1, i] != v[2, i]) exit (v[1, i] < v[2, i]) }'
}

# macFUSE MAJOR.MINOR.PATCH, the minimum of the daemon (the number is written there only)
macfuse_min() {
	awk '/^#define NTFSMAC_MACFUSE_MIN_(MAJOR|MINOR|PATCH)/ { printf "%s%s", sep, $3; sep = "." }' \
		"$(dirname -- "$0")/../src/daemon/internal.h"
}

# What an install needs from the Mac itself.
check_mac() {
	if [ "$(uname -s)" != Darwin ]; then
		printf 'WRONG    system %s (ntfs-macos installs on macOS only)\n' "$(uname -s)"
		missing=1
		return 0
	fi
	v=$(sw_vers -productVersion 2>/dev/null) || v=
	case $v in [0-9]*) ;; *) v=0 ;; esac
	if [ "${v%%.*}" -ge "$MACOS_MIN" ]; then
		printf 'ok       macOS %s\n' "$v"
	else
		printf 'TOO OLD  macOS %s (need >= %s)\n' "$v" "$MACOS_MIN"
		missing=1
	fi
	if [ "$(uname -m)" = arm64 ]; then
		printf 'ok       Apple silicon (arm64)\n'
	else
		printf 'WRONG    processor %s (need Apple silicon, arm64)\n' "$(uname -m)"
		missing=1
	fi
	if xcode-select -p >/dev/null 2>&1; then
		printf 'ok       Xcode command line tools\n'
	else
		printf 'MISSING  Xcode command line tools\n  install: xcode-select --install\n'
		missing=1
	fi
	min=$(macfuse_min)
	[ -n "$min" ] || { printf 'bootstrap: no minimum macFUSE version in src/daemon/internal.h\n' >&2; exit 1; }
	v=$(plutil -extract CFBundleShortVersionString raw -o - "$macfuse/Contents/Info.plist" 2>/dev/null) ||
		v=$(plutil -extract CFBundleVersion raw -o - "$macfuse/Contents/Info.plist" 2>/dev/null) || v=
	# "5.5.0", "5.5" or "5.5.1-beta" as the daemon reads it: the text after the digits is ignored
	num=$(printf '%s\n' "$v" | sed -n 's/^\([0-9][0-9]*\(\.[0-9][0-9]*\)\{0,2\}\).*/\1/p')
	if [ -L "$macfuse" ]; then
		printf 'WRONG    macFUSE: %s is a symbolic link\n' "$macfuse"
	elif [ -n "$num" ] && version_ge "$num" "$min"; then
		# the check of both installers, from the text of one of them: dev-install.sh cannot be sourced
		eval "$(sed -n -e '/^# >>> root-only check/,/^# <<< root-only check/p' -e '/^lib_root_only() {$/,/^}$/p' \
			"$(dirname -- "$0")/../packaging/dev-install.sh")"
		if [ ! -f "$libfuse" ]; then
			printf 'MISSING  library %s of macFUSE %s\n' "$libfuse" "$v"
		elif ! lib_root_only "$libfuse"; then
			printf 'WRONG    library %s of macFUSE: %s %s (only root may be able to replace it)\n' "$libfuse" "$(ro_show "$ro_bad")" "$ro_why"
		else
			printf 'ok       macFUSE %s\n' "$v"
			return 0
		fi
	elif [ -n "$num" ]; then
		printf 'TOO OLD  macFUSE %s (need >= %s)\n' "$v" "$min"
	elif [ -d "$macfuse" ]; then
		printf 'WRONG    macFUSE: cannot read its version (need >= %s)\n' "$min"
	else
		printf 'MISSING  macFUSE (need >= %s)\n' "$min"
	fi
	printf '  install: https://macfuse.github.io\n'
	missing=1
}

printf 'Checking prerequisites (nothing is installed by this script)\n'
[ "$install" -eq 0 ] || check_mac

if command -v cmake >/dev/null 2>&1; then
	v=$(cmake --version | sed -n '1s/^[^0-9]*\([0-9][0-9.]*\).*/\1/p')
	if version_ge "$v" "$CMAKE_MIN"; then
		printf 'ok       cmake %s\n' "$v"
	else
		printf 'TOO OLD  cmake %s (need >= %s)\n' "$v" "$CMAKE_MIN"
		hint cmake cmake cmake
		missing=1
	fi
else
	printf 'MISSING  cmake (need >= %s)\n' "$CMAKE_MIN"
	hint cmake cmake cmake
	missing=1
fi

if command -v ninja >/dev/null 2>&1; then
	printf 'ok       ninja %s\n' "$(ninja --version)"
elif [ "$install" -eq 1 ]; then
	printf 'optional ninja is not installed; the build uses make\n'
else
	printf 'MISSING  ninja\n'
	hint ninja ninja ninja-build
	missing=1
fi

pkgconf_bin=
for t in pkgconf pkg-config; do
	if command -v "$t" >/dev/null 2>&1; then pkgconf_bin=$t; break; fi
done
if [ -n "$pkgconf_bin" ]; then
	printf 'ok       %s %s\n' "$pkgconf_bin" "$("$pkgconf_bin" --version)"
else
	printf 'MISSING  pkgconf\n'
	hint pkgconf pkgconf pkgconf
	missing=1
fi

cc_bin=
for t in "${CC:-}" cc clang gcc; do
	if [ -n "$t" ] && command -v "$t" >/dev/null 2>&1; then cc_bin=$t; break; fi
done
if [ -n "$cc_bin" ]; then
	printf 'ok       C compiler %s (%s)\n' "$cc_bin" "$("$cc_bin" --version | head -n 1)"
else
	printf 'MISSING  C compiler\n'
	if [ "$hint_kind" = brew ]; then
		printf '  install: xcode-select --install\n'
	else
		printf '  install: sudo apt-get install gcc\n'
	fi
	missing=1
fi

if [ "$missing" -ne 0 ]; then
	printf '\nSome prerequisites are missing. Install them yourself, then re-run.\n'
	exit 1
fi
printf '\nAll prerequisites present.\n'
