#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# build-ntfs3g.sh - build static libntfs-3g (and ntfsprogs) from the pinned tarball.
#
# Takes the tarball that scripts/fetch-deps.sh verified (third_party/deps.lock, cache in
# third_party/cache/), unpacks it into a build directory, applies the patch series in
# third_party/patches/ntfs-3g/ in order (ADR-002; an empty series is fine), configures,
# builds and installs.
#
# FUSE: Linux uses the internal FUSE (--with-fuse=internal). macOS uses --with-fuse=external
# against the macFUSE libfuse, which must be installed (headers and fuse.pc under
# MACFUSE_PREFIX, default /usr/local). This script never installs macFUSE. The real macOS
# build runs in the VM (T-M2-03).
#
# Project files compiled into NTFS-3G: patch 0017 (names with a supplementary code point, issue #72)
# includes the probe's NFC normaliser into libntfs-3g/unistr.c. The files of $ntfsmac_files are copied
# from the repository into libntfs-3g/ntfsmac/ of the unpacked tree before the series is applied (not
# with --no-patches), so no autotools run is needed. Their names and contents are part of the series
# hash, so a change to one of them rebuilds, and changes --print-key. A script that copies this script
# to another machine to build there must copy these files too (tests/unit/ci/check_ntfs3g_inputs.py).
#
# Idempotent: a stamp keyed on tarball sha256, patch series hash and the configure line
# (with CFLAGS, LDFLAGS) makes a second run with nothing changed do no build work. The stamp is
# written twice after `make install`, as .build-ntfs3g.stamp in the build directory and in the
# prefix, and a run is "up to date" only when both equal the key and the library is there: a build
# from another build directory into the same prefix replaces the prefix stamp, so the next run of
# the first one builds again (T-M7-44). A prefix built before the prefix stamp existed has none, so
# it is built again once. The keys use the tarball digest of deps.lock, so the "up to date" test
# comes before the tarball is read or fetched: an up-to-date run needs no tarball and no network.
#
# --exec-prefix equals --prefix so nothing lands in /bin or /lib (upstream default).
#
# Usage: scripts/build-ntfs3g.sh [--prefix DIR] [--build-dir DIR] [--fuse internal|external]
#                                [--jobs N] [--force] [--print-configure] [--print-key]
#                                [--print-stamp-key] [--print-state]
#                                [--no-patches] [--configure-arg ARG]...
# --print-key prints the inputs key and exits: the SHA-256 of the pinned tarball digest (deps.lock), the
# patch series hash, the fuse mode and the configure flags without the paths. It is computed as for unset
# CFLAGS and LDFLAGS whatever the environment holds (the VM builds run with them unset), does not depend on
# --prefix or --build-dir, needs no tarball, no macFUSE and no build tools, so the host and the guest get the
# same value. It does not cover the SDK or macFUSE headers of the machine that builds. scripts/run-inputs.sh
# stores it in a deps tar and refuses a tar whose key differs (audit M5-F07).
# --print-stamp-key prints the stamp key of this run, and --print-state prints "up to date" or
# "stale" by the test above; both exit 0. Like --print-key they need no tarball, no macFUSE and no
# build tools and write nothing, but they depend on --prefix and --build-dir and keep the guards
# below (--print-key ignores the paths, so the guards do not apply to it).
# --configure-arg appends ARG to the configure line. The only value accepted is --enable-faultio,
# the test-only fault layer (patch 0004, tests/stress/crashsweep); anything else is refused.
# --no-patches builds pristine upstream (no patch series), e.g. to re-check that U1 needs no patch
# (M2 audit F-06).
# Both are never for a product build, and both are guarded (exit 2): --prefix and --build-dir must
# be given, and their resolved paths must differ from the resolved defaults. A path is resolved by
# `cd -P` and `pwd -P` of its nearest existing directory with the rest appended (a dangling link is
# followed), and a . or .. component in that rest is refused, so build/deps/, build/./deps and a
# link to build/deps are refused like build/deps. The resolved paths are compared in lower case on
# every system (the macOS file systems ignore case, so BUILD/DEPS is refused too). A prefix that
# holds a .build-ntfs3g.stamp of another key is refused as well ("remove it"): that covers
# build/pkg/deps and any other product prefix once it has been built. A normal build into such a
# prefix is not refused; it builds again (see above).
# Defaults: --prefix build/deps, --build-dir build/ntfs-3g-<fuse>.
# Env:   MACFUSE_PREFIX (default /usr/local), CFLAGS, LDFLAGS, DEPS_CACHE_DIR
# Exit:  0 built or up to date (or a --print-* option), 1 error, 2 usage error.
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(dirname "$here")
lock=$repo/third_party/deps.lock
cache=${DEPS_CACHE_DIR:-$repo/third_party/cache}
patch_dir=$repo/third_party/patches/ntfs-3g
# Copied into libntfs-3g/ntfsmac/ for patch 0017 (see above); paths relative to the repository.
ntfsmac_files="src/probe/nfc.c src/probe/nfc.h src/probe/nfc_data.h src/probe/nfc_utf8.c src/probe/nfc_utf8.h src/probe/posix.h"

die() { echo "build-ntfs3g: error: $*" >&2; exit 1; }
usage_err() { echo "build-ntfs3g: $*" >&2; echo "usage: build-ntfs3g.sh [--prefix DIR] [--build-dir DIR] [--fuse internal|external] [--jobs N] [--force] [--print-configure] [--print-key] [--print-stamp-key] [--print-state] [--no-patches] [--configure-arg ARG] (--no-patches and --configure-arg need an explicit --prefix and --build-dir, not the defaults)" >&2; exit 2; }
log() { printf 'build-ntfs3g: %s\n' "$*"; }

prefix=
build_dir=
fuse=
jobs=
force=0
no_patches=0
print_only=0
# print_key=1: a read-only run (--print-key, --print-stamp-key, --print-state): no tarball, no
# macFUSE, no build tools, nothing written; show says what it prints
print_key=0
show=
extra_args=
prefix_given=0
build_given=0

while [ $# -gt 0 ]; do
	case $1 in
	--prefix) [ $# -ge 2 ] || usage_err "--prefix needs a value"; prefix=$2; prefix_given=1; shift 2 ;;
	--build-dir) [ $# -ge 2 ] || usage_err "--build-dir needs a value"; build_dir=$2; build_given=1; shift 2 ;;
	--fuse) [ $# -ge 2 ] || usage_err "--fuse needs a value"; fuse=$2; shift 2 ;;
	--jobs) [ $# -ge 2 ] || usage_err "--jobs needs a value"; jobs=$2; shift 2 ;;
	--force) force=1; shift ;;
	--print-configure) print_only=1; shift ;;
	--print-key) print_key=1; show=key; shift ;;
	--print-stamp-key) print_key=1; show='stamp-key'; shift ;;
	--print-state) print_key=1; show=state; shift ;;
	--no-patches) no_patches=1; shift ;;
	--configure-arg)
		[ $# -ge 2 ] || usage_err "--configure-arg needs a value"
		case $2 in
		--enable-faultio) extra_args=" --enable-faultio" ;;
		*) usage_err "--configure-arg accepts only --enable-faultio, got: $2" ;;
		esac
		shift 2 ;;
	-h | --help) awk 'NR < 2 { next } /^#/ { print; next } { exit }' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) usage_err "unknown option: $1" ;;
	esac
done

if [ -z "$fuse" ]; then
	case $(uname -s) in
	Linux) fuse=internal ;;
	*) fuse=external ;;
	esac
fi
case $fuse in internal | external) ;; *) usage_err "--fuse must be internal or external" ;; esac
case ${jobs:-1} in '' | *[!0-9]* | 0) usage_err "--jobs must be a positive integer" ;; esac

abspath() { # DIR -> absolute path (need not exist)
	case $1 in /*) printf '%s\n' "$1" ;; *) printf '%s/%s\n' "$(pwd)" "$1" ;; esac
}
[ -n "$prefix" ] || prefix=$repo/build/deps
[ -n "$build_dir" ] || build_dir=$repo/build/ntfs-3g-$fuse
prefix=$(abspath "$prefix")
build_dir=$(abspath "$build_dir")
case $prefix$build_dir in *[[:space:]]*) die "paths with whitespace are not supported" ;; esac
# resolve PATH: the absolute path with its nearest existing directory resolved by cd -P and pwd -P
# and the rest appended; a dangling symbolic link on the way is followed. Fails on a . or ..
# component in the rest (it cannot be resolved without the directory).
resolve() {
	_p=$(abspath "$1")
	_rest=
	_n=0
	while :; do
		while :; do case $_p in ?*/) _p=${_p%/} ;; *) break ;; esac; done
		[ ! -d "$_p" ] || break
		_n=$((_n + 1))
		[ "$_n" -le 64 ] || return 1
		if [ -L "$_p" ]; then
			_t=$(readlink "$_p") || return 1
			case $_t in /*) _p=$_t ;; *) _p=${_p%/*}/$_t ;; esac
			continue
		fi
		_c=${_p##*/}
		_p=${_p%/*}
		[ -n "$_p" ] || _p=/
		case $_c in . | ..) return 1 ;; esac
		_rest=$_c${_rest:+/$_rest}
	done
	_p=$(CDPATH='' cd -P -- "$_p" && pwd -P) || return 1
	if [ -z "$_rest" ]; then printf '%s\n' "$_p"; else printf '%s/%s\n' "${_p%/}" "$_rest"; fi
}
# The test-only builds (T-M7-44): never into the default prefix or build directory, by resolved path
guarded=
[ -z "$extra_args" ] || guarded=--enable-faultio
[ "$no_patches" = 0 ] || guarded=${guarded:+$guarded and }--no-patches
[ "$show" != key ] || guarded=
if [ -n "$guarded" ]; then
	[ "$prefix_given" = 1 ] && [ "$build_given" = 1 ] \
		|| usage_err "$guarded needs explicit --prefix and --build-dir"
	r_prefix=$(resolve "$prefix") || usage_err "$guarded: --prefix has a . or .. component below its nearest existing directory: $prefix"
	r_build=$(resolve "$build_dir") || usage_err "$guarded: --build-dir has a . or .. component below its nearest existing directory: $build_dir"
	d_prefix=$(resolve "$repo/build/deps") || die "cannot resolve $repo/build/deps"
	d_build=$(resolve "$repo/build/ntfs-3g-$fuse") || die "cannot resolve $repo/build/ntfs-3g-$fuse"
	# compared in lower case on every system: the macOS file systems are case-insensitive and pwd -P
	# keeps the typed case, so BUILD/DEPS is build/deps there (a refusal only, so no harm elsewhere)
	lc() { printf '%s\n' "$1" | tr '[:upper:]' '[:lower:]'; }
	[ "$(lc "$r_prefix")" != "$(lc "$d_prefix")" ] && [ "$(lc "$r_build")" != "$(lc "$d_build")" ] \
		|| usage_err "$guarded must not use the default prefix or build directory (resolved: $r_prefix, $r_build)"
fi

if [ -z "$jobs" ]; then
	jobs=$(nproc 2>/dev/null || sysctl -n hw.ncpu 2>/dev/null || echo 1)
fi

# The configure line. Same flags as vm/linux/Dockerfile, plus a static library.
macfuse_prefix=${MACFUSE_PREFIX:-/usr/local}
src=$build_dir/src
configure_args="--prefix=$prefix --exec-prefix=$prefix --with-fuse=$fuse --enable-static --disable-shared --enable-ntfsprogs --disable-ldconfig --disable-mount-helper --disable-plugins$extra_args"
configure_env=
if [ "$fuse" = external ]; then
	configure_env="PKG_CONFIG_PATH=$macfuse_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}"
fi
configure_line="${configure_env:+$configure_env }$src/configure $configure_args"

stamp=$build_dir/.build-ntfs3g.stamp
pstamp=$prefix/.build-ntfs3g.stamp
if [ "$print_only" = 1 ]; then
	if [ -z "$guarded" ] || [ ! -f "$pstamp" ]; then
		printf '%s\n' "$configure_line"
		exit 0
	fi
	# a guarded run into a prefix with a stamp: the stamp is compared with the key below first
	print_key=1
	show=configure
fi

if command -v sha256sum >/dev/null 2>&1; then
	sha256_stdin() { sha256sum | cut -d' ' -f1; }
elif command -v shasum >/dev/null 2>&1; then
	sha256_stdin() { shasum -a 256 | cut -d' ' -f1; }
else
	die "need sha256sum or shasum"
fi

# --- preflight: external FUSE needs macFUSE (never installed by this script) ---
if [ "$fuse" = external ] && [ "$print_key" = 0 ]; then
	pc_path=$macfuse_prefix/lib/pkgconfig${PKG_CONFIG_PATH:+:$PKG_CONFIG_PATH}
	if ! command -v pkg-config >/dev/null 2>&1 \
		|| ! PKG_CONFIG_PATH=$pc_path pkg-config --exists fuse; then
		cat >&2 <<MSG
build-ntfs3g: error: macFUSE headers are required for --with-fuse=external and were not found.
  Looked for the 'fuse' pkg-config module under: $macfuse_prefix/lib/pkgconfig
  This script never installs macFUSE. The real macOS build runs inside the VM (T-M2-03).
  If macFUSE lives elsewhere, set MACFUSE_PREFIX. Configure line it would use:
  $configure_line
MSG
		exit 1
	fi
fi

if [ "$print_key" = 0 ]; then
	for t in tar patch make awk; do
		command -v "$t" >/dev/null 2>&1 || die "missing tool: $t"
	done
fi

# --- tarball from deps.lock, verified by fetch-deps.sh ---
[ -r "$lock" ] || die "lock file not readable: $lock"
url=$(awk '$1 == "ntfs-3g" { print $3 }' "$lock")
want=$(awk '$1 == "ntfs-3g" { print $4 }' "$lock")
[ -n "$url" ] && [ -n "$want" ] || die "no ntfs-3g entry in $lock"
tarball=$cache/${url##*/}
# the tarball itself is read only when there is something to build (below the "up to date" test):
# the keys use the digest of deps.lock, so an up-to-date run needs no tarball and no network

# --- patch series: NNNN-*.patch in order; hash covers names and contents ---
series=
if [ "$no_patches" = 1 ]; then
	[ "$print_key" = 1 ] || log "--no-patches: building pristine upstream without the patch series"
elif [ -d "$patch_dir" ]; then
	for p in "$patch_dir"/[0-9][0-9][0-9][0-9]-*.patch; do
		[ -f "$p" ] || continue
		case ${p##*/} in 0002-*) die "patch 0002 is withdrawn and its number is not reused: $p" ;; esac
		series="$series $p"
	done
fi
copied=
if [ -n "$series" ]; then
	for f in $ntfsmac_files; do
		[ -f "$repo/$f" ] || die "missing $f (copied into the NTFS-3G tree for patch 0017)"
	done
	copied=$ntfsmac_files
fi
series_hash=$(
	{
		for p in $series; do
			printf '%s %s\n' "${p##*/}" "$(sha256_stdin <"$p")"
		done
		for f in $copied; do
			printf '%s %s\n' "$f" "$(sha256_stdin <"$repo/$f")"
		done
	} | sha256_stdin
)

# Reproducible archive and link dates (T-M6-04, criterion 6.2): with ZERO_AR_DATE=1 the Apple ar,
# ranlib and libtool write 0 as the member dates of libntfs-3g.a, and ld writes 0 as the timestamp of
# the debug-map entries (N_OSO) of ntfs-3g and the ntfsprogs (NTFS-3G builds with -g). Otherwise the
# build time ends up in the binaries and changes their LC_UUID and cdhash from build to build. GNU ar
# ignores the variable (it is deterministic by default). It is part of the stamp, so a tree built
# before this line is built again once; it is not part of --print-key (the code is the same).
ZERO_AR_DATE=1
export ZERO_AR_DATE
stamp_key=$(printf 'tarball=%s\nseries=%s\nconfigure=%s\nCFLAGS=%s\nLDFLAGS=%s\nZERO_AR_DATE=%s\n' \
	"$want" "$series_hash" "$configure_line" "${CFLAGS:-}" "${LDFLAGS:-}" "$ZERO_AR_DATE")
if [ -n "$guarded" ] && [ -f "$pstamp" ] && [ "$(cat "$pstamp")" != "$stamp_key" ]; then
	usage_err "$guarded must not build into $prefix: it holds a build of another key (its .build-ntfs3g.stamp differs; a product prefix?). Remove $prefix or choose an empty prefix"
fi
if [ "$show" = key ]; then
	key_flags=
	for _a in $configure_args; do
		case $_a in --prefix=* | --exec-prefix=*) ;; *) key_flags="$key_flags $_a" ;; esac
	done
	printf 'tarball=%s\nseries=%s\nfuse=%s\nflags=%s\nCFLAGS=%s\nLDFLAGS=%s\n' \
		"$want" "$series_hash" "$fuse" "$key_flags" "" "" | sha256_stdin
	exit 0
fi

lib=$prefix/lib/libntfs-3g.a
state=stale
if [ "$force" = 0 ] && [ -f "$stamp" ] && [ -f "$pstamp" ] && [ -f "$lib" ] \
	&& [ "$(cat "$stamp")" = "$stamp_key" ] && [ "$(cat "$pstamp")" = "$stamp_key" ]; then
	state='up to date'
fi
case $show in
stamp-key) printf '%s\n' "$stamp_key"; exit 0 ;;
state) printf '%s\n' "$state"; exit 0 ;;
configure) printf '%s\n' "$configure_line"; exit 0 ;;
esac

if [ "$state" = 'up to date' ]; then
	log "up to date (tarball $want, series ${series_hash%"${series_hash#????????}"}, fuse=$fuse); nothing to do"
	exit 0
fi

got=
[ ! -f "$tarball" ] || got=$(sha256_stdin <"$tarball")
if [ "$got" != "$want" ]; then
	# Missing or wrong digest: let fetch-deps.sh download and verify (needs curl, network).
	DEPS_CACHE_DIR=$cache sh "$here/fetch-deps.sh" ntfs-3g >/dev/null || die "fetch-deps.sh failed for ntfs-3g"
	[ -f "$tarball" ] || die "missing $tarball after fetch"
	got=$(sha256_stdin <"$tarball")
fi
[ "$got" = "$want" ] || die "tarball sha256 mismatch: $tarball"

# --- unpack fresh, patch, configure, build, install ---
log "unpacking ${tarball##*/} into $src"
rm -f "$stamp" "$pstamp"
rm -rf "$src"
mkdir -p "$src" "$prefix"
tar -xzf "$tarball" -C "$src" --strip-components=1

if [ -n "$copied" ]; then
	mkdir -p "$src/libntfs-3g/ntfsmac"
	for f in $copied; do
		cp "$repo/$f" "$src/libntfs-3g/ntfsmac/" || die "could not copy $f"
	done
	log "copied for patch 0017: $copied"
fi
if [ -n "$series" ]; then
	# Exact apply (T-M7-46): -F0 (no fuzz), and no offset either, so a hunk never lands on other lines
	# than the patch names; a re-base is an edit of the patch file. --verbose: Apple's patch reports an
	# offset only with it. Only the "Hunk #N ..." report lines are tested: --verbose also echoes the
	# patch header, whose text may contain the words.
	for p in $series; do
		log "applying ${p##*/}"
		patch_out=$(cd "$src" && patch -p1 --batch --forward -F0 --verbose <"$p" 2>&1) \
			|| { printf '%s\n' "$patch_out"; die "patch failed: ${p##*/}"; }
		printf '%s\n' "$patch_out"
		if printf '%s\n' "$patch_out" | grep -i -E '^Hunk #[0-9]+ .*(fuzz|offset)' >/dev/null; then
			die "patch ${p##*/} does not apply exactly (fuzz or offset); re-base the patch file"
		fi
	done
else
	log "patch series is empty"
fi

log "configure: $configure_line"
(
	cd "$src"
	set -f
	[ -z "$configure_env" ] || export "${configure_env?}"
	# shellcheck disable=SC2086
	./configure $configure_args
) || die "configure failed (see $src/config.log)"

log "make -j$jobs"
(cd "$src" && make -j"$jobs") || die "make failed"
log "make install"
(cd "$src" && make install) || die "make install failed"

[ -f "$lib" ] || die "expected static library missing: $lib"
printf '%s' "$stamp_key" >"$stamp"
printf '%s' "$stamp_key" >"$pstamp"
log "done: $lib"
