#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# ctest ci.build_ntfs3g_guard (T-M7-44): the guards of scripts/build-ntfs3g.sh that keep the test-only
# builds (--configure-arg --enable-faultio, --no-patches) out of the default prefix and build
# directory by resolved path, and out of a prefix that another build filled (its prefix stamp), and
# the "up to date" test, which needs the stamp in the build directory and the one in the prefix.
# Builds nothing: only --print-configure, --print-stamp-key and --print-state, always with
# --fuse internal (no macFUSE needed). Never creates <repo>/build/deps; temporary files in mktemp -d.
# Usage: tests/unit/ci/test_build_ntfs3g_guard.sh   (exit 0 = all pass)
#   BUILD_NTFS3G=FILE tests the script at FILE instead (a copy placed in scripts/ of a tree with
#   third_party/deps.lock and the patch series), for a check against an older version.
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
bs=${BUILD_NTFS3G:-$repo/scripts/build-ntfs3g.sh}
# the repository of the script under test: its default prefix is <that>/build/deps
srepo=$(CDPATH='' cd -- "$(dirname -- "$bs")/.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/build-ntfs3g-guard.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM
unset CFLAGS LDFLAGS

deps_existed=0
[ ! -e "$srepo/build/deps" ] || deps_existed=1

fails=0
check() { # description, condition-exit-code
	if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi
}
B() { sh "$bs" --fuse internal "$@"; }
rc_of() { # command...: prints the exit status; the output goes to $work/out
	_rc=0
	"$@" >"$work/out" 2>&1 || _rc=$?
	echo "$_rc"
}
expect() { # description, wanted exit status, command...
	_d=$1 _w=$2
	shift 2
	_g=$(rc_of "$@")
	if [ "$_g" = "$_w" ]; then check "$_d" 0; else check "$_d (exit $_g, want $_w)" 1; sed 's/^/      /' "$work/out"; fi
}

ln -s "$srepo/build/deps" "$work/link"
# BUILD/DEPS: the resolved paths are compared in lower case (macOS file systems ignore case)
bad_prefixes="$srepo/build/deps $srepo/build/deps/ $srepo/build/./deps $work/link $srepo/BUILD/DEPS"

# ---- --enable-faultio: refused for the default prefix in every spelling, accepted elsewhere ----
fio="--print-configure --configure-arg --enable-faultio --build-dir $work/b"
for p in $bad_prefixes; do
	# shellcheck disable=SC2086 # the words of $fio
	expect "--enable-faultio is refused for the prefix $p" 2 B $fio --prefix "$p"
done
# shellcheck disable=SC2086
expect "--enable-faultio is accepted for a prefix in a temporary directory" 0 B $fio --prefix "$work/p"
grep -q -- '--enable-faultio$' "$work/out" && r=0 || r=1
check "the configure line of that run ends in --enable-faultio" "$r"
# shellcheck disable=SC2086
expect "--enable-faultio is refused for the default build directory" 2 \
	B --print-configure --configure-arg --enable-faultio --prefix "$work/p" --build-dir "$srepo/build/ntfs-3g-internal/"
expect "--enable-faultio is refused for the default build directory in upper case" 2 \
	B --print-configure --configure-arg --enable-faultio --prefix "$work/p" --build-dir "$srepo/BUILD/NTFS-3G-INTERNAL"
expect "--no-patches is refused for the default build directory in upper case" 2 \
	B --print-configure --no-patches --prefix "$work/p" --build-dir "$srepo/BUILD/NTFS-3G-INTERNAL"

# ---- --no-patches: the same guard ----
expect "--no-patches without --prefix is refused" 2 B --print-configure --no-patches --build-dir "$work/b"
expect "--no-patches without --build-dir is refused" 2 B --print-configure --no-patches --prefix "$work/p"
for p in $bad_prefixes; do
	expect "--no-patches is refused for the prefix $p" 2 B --print-configure --no-patches --build-dir "$work/b" --prefix "$p"
done
expect "--no-patches is accepted for a prefix in a temporary directory" 0 \
	B --print-configure --no-patches --build-dir "$work/b" --prefix "$work/p"

# ---- the stamps: both must equal the key ----
P=$work/stamp/prefix
D=$work/stamp/build
mkdir -p "$P/lib" "$D"
: >"$P/lib/libntfs-3g.a"
st() { B --prefix "$P" --build-dir "$D" "$@"; }
key=$(st --print-stamp-key) && r=0 || r=1
[ -n "$key" ] || r=1
check "--print-stamp-key prints a key" "$r"
printf '%s\n' "$key" >"$P/.build-ntfs3g.stamp"
printf '%s\n' "$key" >"$D/.build-ntfs3g.stamp"
state() { # description, wanted state
	_s=$(st --print-state 2>&1) || _s="exit $?: $_s"
	if [ "$_s" = "$2" ]; then check "$1: $2" 0; else check "$1: got '$_s', want '$2'" 1; fi
}
state "both stamps equal the key" 'up to date'
printf 'other\n' >"$P/.build-ntfs3g.stamp"
state "the prefix stamp changed" stale
rm -f "$P/.build-ntfs3g.stamp"
state "no prefix stamp" stale
printf '%s\n' "$key" >"$P/.build-ntfs3g.stamp"
printf 'other\n' >"$D/.build-ntfs3g.stamp"
state "the prefix stamp restored, the build-directory stamp changed" stale
printf '%s\n' "$key" >"$D/.build-ntfs3g.stamp"
state "both restored" 'up to date'
# an up-to-date run reads no tarball and fetches nothing: an empty cache and a curl that fails
mkdir -p "$work/nocache" "$work/bin"
printf '#!/bin/sh\necho "curl called" >&2\nexit 1\n' >"$work/bin/curl"
chmod +x "$work/bin/curl"
expect "an up-to-date run needs no tarball and no network" 0 \
	env DEPS_CACHE_DIR="$work/nocache" PATH="$work/bin:$PATH" sh "$bs" --fuse internal --prefix "$P" --build-dir "$D"
grep -q 'nothing to do' "$work/out" && ! grep -q 'curl called' "$work/out" && r=0 || r=1
check "and it says nothing to do" "$r"
# shellcheck disable=SC2016 # expanded by the inner sh
expect "--print-state writes nothing" 0 sh -c '[ "$(find "$1" -newer "$2/.build-ntfs3g.stamp" ! -type d | wc -l)" -eq 0 ]' sh "$work/stamp" "$D"

# ---- a prefix that another build filled ----
O=$work/other
mkdir -p "$O"
# the key of a fault-layer build into $O, taken while $O has no stamp
fkey=$(B --print-stamp-key --configure-arg --enable-faultio --prefix "$O" --build-dir "$work/b2" 2>/dev/null || true)
printf 'tarball=x\nseries=y\n' >"$O/.build-ntfs3g.stamp"
expect "--no-patches into a prefix with a stamp of another key is refused" 2 \
	B --print-configure --no-patches --prefix "$O" --build-dir "$work/b2"
expect "--enable-faultio into a prefix with a stamp of another key is refused" 2 \
	B --print-configure --configure-arg --enable-faultio --prefix "$O" --build-dir "$work/b2"
expect "a normal build into that prefix is not refused" 0 B --print-state --prefix "$O" --build-dir "$work/b2"
grep -qx stale "$work/out" && r=0 || r=1
check "and it is stale (it would build again)" "$r"
printf '%s\n' "$fkey" >"$O/.build-ntfs3g.stamp"
expect "--enable-faultio into a prefix with its own stamp is accepted" 0 \
	B --print-configure --configure-arg --enable-faultio --prefix "$O" --build-dir "$work/b2"

# ---- nothing created in the repository ----
if [ "$deps_existed" -eq 0 ]; then
	[ ! -e "$srepo/build/deps" ] && r=0 || r=1
	check "the test did not create $srepo/build/deps" "$r"
fi

echo
if [ "$fails" -eq 0 ]; then echo "ci.build_ntfs3g_guard: all passed"; else echo "ci.build_ntfs3g_guard: $fails failed"; fi
[ "$fails" -eq 0 ]
