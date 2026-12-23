#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tests the small shared functions of the CI and VM scripts in scripts/lib (T-M7-128), with stand-ins only: no VM, no
# container, nothing is built. The question whether a VM exists is tested in test_vm_slots.sh.
#   - deps.sh: the fields and the file name of an entry of deps.lock; no other script has the expression for the file name.
# Registered with CTest as ci.libs (tests/unit/ci/CMakeLists.txt).
# Usage: tests/unit/ci/test_libs.sh   (exit 0 = all pass)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/libs-test.XXXXXX")
trap 'rm -rf "$work"' EXIT
trap 'exit 130' INT TERM HUP
fails=0
check() { if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }
is() { # is WHAT GOT WANT
	if [ "$2" = "$3" ]; then check "$1" 0; else check "$1" 1; printf '  got:  %s\n  want: %s\n' "$2" "$3"; fi
}
# the scripts of the repository, without the tests in tests/unit and the recorded results
all_scripts() { find "$repo/scripts" "$repo/vm" "$repo/packaging" "$repo/tests" -name '*.sh' ! -path "$repo/tests/unit/*" ! -path "$repo/tests/results/*"; }

# ---- deps.sh ---------------------------------------------------------------------------------------------------------
# shellcheck source=../../../scripts/lib/deps.sh
. "$repo/scripts/lib/deps.sh"
cat >"$work/deps.lock" <<'EOS'
# ntfs-3g 0 https://example.invalid/comment.tgz 00
ntfs-3g-old 1.0 https://example.invalid/old.tgz 11

ntfs-3g 2.0 https://example.invalid/a/b/ntfs-3g_ntfsprogs-2.0.tgz 22
macfuse 3.0 https://example.invalid/macfuse-3.0.dmg 33
EOS
is "deps_get: the file name is the last part of the url" "$(deps_get "$work/deps.lock" ntfs-3g file)" ntfs-3g_ntfsprogs-2.0.tgz
is "deps_get: version, url and sha256" "$(for f in version url sha256; do deps_get "$work/deps.lock" ntfs-3g "$f"; done | tr '\n' ' ')" \
	"2.0 https://example.invalid/a/b/ntfs-3g_ntfsprogs-2.0.tgz 22 "
is "deps_get: another entry" "$(deps_get "$work/deps.lock" macfuse file)" macfuse-3.0.dmg
is "deps_get: no entry, no output" "$(deps_get "$work/deps.lock" ntfs file)" ""
rc=0
deps_get "$work/deps.lock" ntfs-3g name >"$work/out" 2>&1 || rc=$?
if [ "$rc" -ne 0 ] && [ -s "$work/out" ]; then r=0; else r=1; fi
check "deps_get: an unknown field is an error" $r
rc=0
deps_get "$work/none" ntfs-3g file >/dev/null 2>&1 || rc=$?
if [ "$rc" -ne 0 ]; then r=0; else r=1; fi
check "deps_get: no lock file is an error" $r
tb=$(deps_get "$repo/third_party/deps.lock" ntfs-3g file)
case $tb in ntfs-3g*.tgz) r=0 ;; *) r=1 ;; esac
check "deps_get: the tarball of the repository ($tb)" $r

all_scripts | while IFS= read -r f; do
	[ "$f" = "$repo/scripts/lib/deps.sh" ] || ! grep -HnE 'split\(\$3, [a-z]+, "/"\)' "$f" || :
done >"$work/copies"
if [ ! -s "$work/copies" ]; then r=0; else r=1; cat "$work/copies"; fi
check "the expression for the file name is in scripts/lib/deps.sh only" $r
: >"$work/users"
all_scripts | while IFS= read -r f; do
	if grep -qE '^[^#]*\$\(deps_get ' "$f"; then
		grep -qE '^[^#]*\. "\$(here|root/scripts)/lib/deps\.sh"$' "$f" || echo "$f"
		echo x >>"$work/users"
	fi
done >"$work/unread"
if [ ! -s "$work/unread" ] && [ "$(wc -l <"$work/users")" -ge 17 ]; then r=0; else r=1; cat "$work/unread"; fi
check "every script that calls deps_get reads scripts/lib/deps.sh" $r

if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
echo "ALL PASSED"
