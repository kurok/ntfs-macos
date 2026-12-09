#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# ci.patches_exact (T-M7-46): the NTFS-3G patch series applies exactly, with fuzz 0 and no offset, so a hunk
# whose context moved in a new upstream release fails the build instead of landing on other lines.
#   1. Always: the patch lines of scripts/build-ntfs3g.sh and tests/stress/crashsweep/build.sh and the patch
#      argument list of tests/stress/leaks/classify.py pass -F0 and --verbose (Apple's patch reports an offset
#      only with --verbose).
#   2. With the pinned tarball in third_party/cache (or DEPS_CACHE_DIR) and its SHA-256 equal to the ntfs-3g
#      line of third_party/deps.lock: every NNNN-*.patch applies in order with
#      patch -p1 --batch --forward -F0 --verbose, exit 0 and no "Hunk #N ..." line with fuzz or offset. Then a
#      mutant: in a second copy, the two outer context lines of the hunk of patch 0010 in libntfs-3g/acls.c are
#      changed; the same command must fail (and the old command, default fuzz, places it with fuzz, which the
#      test of the build script sees in its output).
# Without the tarball, or with another digest, it prints SKIP: <reason> and exits 77 after part 1 passed. It
# never downloads anything. Works with Apple's patch (macOS host) and GNU patch (Linux container).
# Usage: tests/unit/ci/test_patches_exact.sh   (exit 0 = all pass, 1 = a failure, 77 = part 2 skipped)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/patches-exact-test.XXXXXX")
trap 'rm -rf "$work"' EXIT INT TERM

fails=0
check() { # description, condition-exit-code
	if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi
}
# the hunk report lines of patch that say fuzz or offset (the same test as in the three scripts); --verbose
# also echoes the patch header, whose text may contain the words, so only "Hunk #N ..." lines count
inexact() { grep -i -E '^Hunk #[0-9]+ .*(fuzz|offset)' "$1"; }

# ================================================================== 1. the options of the three apply sites
# non-comment lines that run patch -p1 (shell) or build its argument list (Python)
for f in scripts/build-ntfs3g.sh tests/stress/crashsweep/build.sh tests/stress/leaks/classify.py; do
	case $f in
	*.py) grep -n '\["patch", "-p1"' "$repo/$f" >"$work/lines" || true ;;
	*) grep -n 'patch -p1' "$repo/$f" | grep -v -E '^[0-9]+:[[:space:]]*#' >"$work/lines" || true ;;
	esac
	n=$(wc -l <"$work/lines" | tr -d ' ')
	[ "$n" -ge 1 ] && r=0 || r=1
	check "$f has a patch -p1 line ($n)" "$r"
	for opt in -F0 --verbose; do
		bad=$(grep -v -e "$opt" "$work/lines" || true)
		[ -z "$bad" ] && r=0 || r=1
		check "$f: every patch -p1 line passes $opt" "$r"
		[ -z "$bad" ] || printf '%s\n' "$bad" | sed 's/^/      /'
	done
done
if [ "$fails" -ne 0 ]; then
	echo "test_patches_exact: $fails check(s) failed"
	exit 1
fi

# ================================================================== 2. the series on the pinned tarball
if command -v sha256sum >/dev/null 2>&1; then
	sha256_file() { sha256sum <"$1" | cut -d' ' -f1; }
else
	sha256_file() { shasum -a 256 <"$1" | cut -d' ' -f1; }
fi
cache=${DEPS_CACHE_DIR:-$repo/third_party/cache}
url=$(awk '$1 == "ntfs-3g" { print $3 }' "$repo/third_party/deps.lock")
want=$(awk '$1 == "ntfs-3g" { print $4 }' "$repo/third_party/deps.lock")
[ -n "$url" ] && [ -n "$want" ] || { echo "FAIL  no ntfs-3g line in third_party/deps.lock"; exit 1; }
tarball=$cache/${url##*/}
if [ ! -f "$tarball" ]; then
	echo "SKIP: the pinned tarball ${url##*/} is not in $cache (scripts/fetch-deps.sh ntfs-3g)"
	exit 77
fi
got=$(sha256_file "$tarball")
if [ "$got" != "$want" ]; then
	echo "SKIP: $tarball has SHA-256 $got, deps.lock pins $want"
	exit 77
fi
patch_dir=$repo/third_party/patches/ntfs-3g
apply() { # TREE PATCH: the command of the build script; output in $work/out
	(cd "$1" && patch -p1 --batch --forward -F0 --verbose <"$2") >"$work/out" 2>&1
}

mkdir "$work/exact"
tar -xzf "$tarball" -C "$work/exact" --strip-components=1
count=0
for p in "$patch_dir"/[0-9][0-9][0-9][0-9]-*.patch; do
	[ -f "$p" ] || continue
	count=$((count + 1))
	rc=0
	apply "$work/exact" "$p" || rc=$?
	[ "$rc" -eq 0 ] && r=0 || r=1
	check "${p##*/} applies with -F0 (exit $rc)" "$r"
	[ "$r" -eq 0 ] || tail -20 "$work/out" | sed 's/^/      /'
	inexact "$work/out" >"$work/bad" && r=1 || r=0
	check "${p##*/}: no hunk with fuzz or offset" "$r"
	[ "$r" -eq 0 ] || sed 's/^/      /' "$work/bad"
done
[ "$count" -ge 1 ] && r=0 || r=1
check "the series has patches ($count)" "$r"

# mutant: the two outer context lines of the single hunk of 0010 changed in acls.c, the patches before it applied
m10=$(ls "$patch_dir"/0010-*.patch)
awk '
	/^@@ / { h++; split($2, a, ","); start = -a[1]; n = 0; next }
	h == 1 && /^[ -]/ { n++; if (n == 1) first = substr($0, 2); last = substr($0, 2); lastno = start + n - 1
		if (n == 1) firstkind = substr($0, 1, 1); lastkind = substr($0, 1, 1) }
	END { if (h != 1 || firstkind != " " || lastkind != " ") exit 1; printf "%d\n%d\n", start, lastno }
' "$m10" >"$work/ctx" && r=0 || r=1
check "patch 0010 has one hunk with context lines at both ends" "$r"
if [ "$r" -eq 0 ]; then
	l1=$(sed -n 1p "$work/ctx")
	l2=$(sed -n 2p "$work/ctx")
	mkdir "$work/mutant"
	tar -xzf "$tarball" -C "$work/mutant" --strip-components=1
	for p in "$patch_dir"/[0-9][0-9][0-9][0-9]-*.patch; do
		case ${p##*/} in 0010-*) break ;; esac
		apply "$work/mutant" "$p" || true
	done
	f=$work/mutant/libntfs-3g/acls.c
	# positive control of the offset test: one line added above the hunk, the same command places it at offset 1
	mkdir -p "$work/offset/libntfs-3g"
	{ echo "/* added by ci.patches_exact */"; cat "$f"; } >"$work/offset/libntfs-3g/acls.c"
	rc=0
	apply "$work/offset" "$m10" || rc=$?
	inexact "$work/out" >"$work/bad" && r=0 || r=1
	check "offset control: 0010 one line lower applies with -F0 (exit $rc) and the output test sees the offset" "$r"
	if [ "$r" -eq 0 ]; then sed 's/^/      /' "$work/bad"; else tail -20 "$work/out" | sed 's/^/      /'; fi
	awk -v a="$l1" -v b="$l2" '{ if (FNR == a || FNR == b) print "/* changed by ci.patches_exact */"; else print }' \
		"$f" >"$work/acls.c" && mv "$work/acls.c" "$f"
	rc=0
	apply "$work/mutant" "$m10" || rc=$?
	[ "$rc" -ne 0 ] && r=0 || r=1
	check "mutant: 0010 with its outer context lines $l1 and $l2 changed fails with -F0 (exit $rc)" "$r"
	[ "$r" -eq 0 ] || sed 's/^/      /' "$work/out"
	# positive control of the output test: the default fuzz factor places the same hunk with fuzz and says so
	rm -f "$f.rej" "$f.orig"
	rc=0
	(cd "$work/mutant" && patch -p1 --batch --forward --verbose <"$m10") >"$work/out" 2>&1 || rc=$?
	inexact "$work/out" >"$work/bad" && r=0 || r=1
	check "mutant: with the default fuzz factor it applies (exit $rc) and the output test sees it" "$r"
	if [ "$r" -eq 0 ]; then sed 's/^/      /' "$work/bad"; else tail -20 "$work/out" | sed 's/^/      /'; fi
fi

if [ "$fails" -ne 0 ]; then
	echo "test_patches_exact: $fails check(s) failed"
	exit 1
fi
echo "test_patches_exact: all checks passed ($count patches on ${tarball##*/})"
