#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Refuse an engine file that carries the test-only fault layer (patch 0004, --enable-faultio;
# T-M7-44). packaging/build-pkg.sh runs it on libntfs-3g.a and on every program it stages, and
# packaging/dev-install.sh on the same sources, before anything is packaged or installed: a prefix
# that a fault-layer build filled must never reach a package or an install. The test follows
# check_absent in tests/stress/crashsweep/build.sh: a symbol of `nm` that matches faultio (any
# case), or a string of `strings -a` that holds NTFSMAC_FAULT or ntfsmac-errfd-hook. Plain `nm`,
# not `nm -a`: on macOS -a adds the debug-map entries (N_SO, N_OSO), which hold the source and build
# paths, so a checkout path with "faultio" in it would be refused; the real symbols (faultio_*)
# are listed without -a. A file that nm or strings cannot read is an error, never a pass.
#
# Usage: packaging/faultio-check.sh FILE...
# Exit:  0 no file has a marker, 1 a file has one (each such file is named), 2 usage, a missing
#        file, or nm or strings failed.
set -eu

[ $# -gt 0 ] || { echo "usage: faultio-check.sh FILE..." >&2; exit 2; }
for t in nm strings grep mktemp; do
	command -v "$t" >/dev/null 2>&1 || { echo "faultio-check: missing tool: $t" >&2; exit 2; }
done
for f in "$@"; do
	[ -f "$f" ] || { echo "faultio-check: no such file: $f" >&2; exit 2; }
done
tmp=$(mktemp -d "${TMPDIR:-/tmp}/faultio-check.XXXXXX")
trap 'rm -rf "$tmp"' EXIT
rc=0
for f in "$@"; do
	nm "$f" >"$tmp/nm" 2>"$tmp/err" || { echo "faultio-check: nm failed on $f: $(head -n 1 "$tmp/err")" >&2; exit 2; }
	strings -a "$f" >"$tmp/strings" 2>"$tmp/err" || { echo "faultio-check: strings failed on $f: $(head -n 1 "$tmp/err")" >&2; exit 2; }
	n=$(grep -ic faultio "$tmp/nm" || true)
	s=$(grep -c -e 'NTFSMAC_FAULT' -e 'ntfsmac-errfd-hook' "$tmp/strings" || true)
	if [ "$n" != 0 ] || [ "$s" != 0 ]; then
		echo "faultio-check: $f has the fault layer (faultio symbols $n, NTFSMAC_FAULT or errfd hook strings $s)" >&2
		rc=1
	fi
done
exit "$rc"
