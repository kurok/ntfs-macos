#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tests scripts/bootstrap.sh with stand-ins for every tool on a PATH that has nothing else (T-M7-130): without an
# option Ninja is required, with --install it is optional and macOS, the processor, the Xcode command line tools and
# macFUSE with its library are checked, and a CMake that is too old fails both. Nothing is installed or built.
# Registered with CTest as ci.bootstrap (tests/unit/ci/CMakeLists.txt).
# Usage: tests/unit/ci/test_bootstrap.sh   (exit 0 = all pass)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/bootstrap-test.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
fails=0

# the minimum of the daemon, read as rule d of tests/unit/packaging/payload_lint.sh reads it
min=$(awk '/^#define NTFSMAC_MACFUSE_MIN_(MAJOR|MINOR|PATCH)/ { printf "%s%s", sep, $3; sep = "." }' "$repo/src/daemon/internal.h")
[ -n "$min" ] || { echo "FAIL  no minimum macFUSE version in src/daemon/internal.h"; exit 1; }

# a copy with other paths for macFUSE. The check of the library is that of packaging/dev-install.sh, which is for macOS: on
# another system its two commands get the options that this system has
mkdir -p "$work/tree/scripts" "$work/tree/src/daemon" "$work/tree/packaging"
cp "$repo/src/daemon/internal.h" "$work/tree/src/daemon/"
# shellcheck disable=SC2016 # read by the copy
sed -e 's|^libfuse=/.*|libfuse=$TEST_LIBFUSE|' -e 's|^macfuse=/.*|macfuse=$TEST_MACFUSE|' "$repo/scripts/bootstrap.sh" >"$work/tree/scripts/bootstrap.sh"
if [ "$(uname -s)" = Darwin ]; then cp "$repo/packaging/dev-install.sh" "$work/tree/packaging/"; else
	sed -e "s|/usr/bin/stat -f '%Su %Lp'|/usr/bin/stat -c '%U %a'|" -e 's|/bin/ls -lde|/bin/ls -ld|' "$repo/packaging/dev-install.sh" >"$work/tree/packaging/dev-install.sh"
fi
mkdir "$work/macfuse.fs"
echo x >"$work/lib"
ln -s "$work/lib" "$work/lib.link"
ln -s "$work/macfuse.fs" "$work/macfuse.link"

mkdir "$work/bin"
for t in sed awk head dirname; do ln -s "$(command -v $t)" "$work/bin/$t"; done
stub() { printf '#!/bin/sh\n%s\n' "$2" >"$work/bin/$1"; chmod +x "$work/bin/$1"; }
# a Mac that has everything; each case changes one thing and calls this again
good() {
	# shellcheck disable=SC2016 # $1 belongs to the stand-in
	stub uname 'case $1 in -s) echo Darwin ;; -m) echo arm64 ;; esac'
	stub sw_vers 'echo 27.2.1'
	stub xcode-select 'echo /Library/Developer/CommandLineTools'
	stub plutil "echo $min"
	stub cmake 'echo "cmake version 3.28.0"'
	stub ninja 'echo 1.13.2'
	stub pkgconf 'echo 2.5.1'
	stub cc 'echo "a C compiler"'
	export TEST_MACFUSE="$work/macfuse.fs" TEST_LIBFUSE=/usr/bin/env # a file that only root can replace, on macOS and Linux
}
# expect STATUS TEXT NAME [OPTION]: the exit status, and a line of the output that starts with TEXT
expect() {
	rc=0
	PATH=$work/bin CC='' /bin/sh "$work/tree/scripts/bootstrap.sh" ${4+"$4"} >"$work/out" 2>&1 || rc=$?
	if [ "$rc" -eq "$1" ] && grep -q "^$2" "$work/out"; then
		echo "PASS  $3"
	else
		echo "FAIL  $3 (exit $rc, expected $1 and '$2')"
		sed 's/^/    | /' "$work/out"
		fails=$((fails + 1))
	fi
}

good
expect 0 'All prerequisites present' "everything is there"
expect 0 'ok       macFUSE' "everything is there, --install" --install
expect 2 'usage:' "an unknown option is a usage error" --instal

rm "$work/bin/ninja"
expect 1 'MISSING  ninja' "no Ninja"
expect 0 'optional ninja' "no Ninja, --install" --install

good
stub cmake 'echo "cmake version 3.27.9"'
expect 1 'TOO OLD  cmake 3.27.9' "an old CMake"
expect 1 'TOO OLD  cmake 3.27.9' "an old CMake, --install" --install

good
stub plutil 'echo 5.4.9'
expect 1 "TOO OLD  macFUSE 5.4.9 (need >= $min)" "an old macFUSE, --install" --install
expect 0 'All prerequisites present' "an old macFUSE does not matter without --install"
stub plutil "echo ${min%.0}"
expect 0 "ok       macFUSE ${min%.0}" "a macFUSE version without a last .0 is the same version" --install
stub plutil 'exit 1'
expect 1 '[A-Z]*  *macFUSE' "no macFUSE, --install" --install

good
TEST_LIBFUSE=$work/none
expect 1 "MISSING  library $work/none of macFUSE $min" "macFUSE without its library, --install" --install
expect 0 'All prerequisites present' "the library does not matter without --install"
TEST_LIBFUSE=$work/lib
expect 1 "WRONG    library $work/lib " "a library that a user can replace, --install" --install
TEST_LIBFUSE=$work/lib.link
expect 1 "WRONG    library $work/lib.link " "a link to such a library, --install" --install
good
TEST_MACFUSE=$work/macfuse.link
expect 1 'WRONG    macFUSE: .* is a symbolic link' "a link in the place of macFUSE, --install" --install

good
stub sw_vers 'echo 26.4'
expect 1 'TOO OLD  macOS 26.4' "an old macOS, --install" --install
good
# shellcheck disable=SC2016 # $1 belongs to the stand-in
stub uname 'case $1 in -s) echo Darwin ;; -m) echo x86_64 ;; esac'
expect 1 'WRONG    processor x86_64' "an Intel Mac, --install" --install
good
stub xcode-select 'exit 2'
expect 1 'MISSING  Xcode command line tools' "no Xcode command line tools, --install" --install
good
stub uname 'echo Linux'
expect 0 'All prerequisites present' "Linux"
expect 1 'WRONG    system Linux' "Linux, --install" --install

if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
echo "ALL PASSED"
