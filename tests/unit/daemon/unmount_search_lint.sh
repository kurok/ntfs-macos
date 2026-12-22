#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-DMN-UM-11 (T-M7-80): main.c asks for a holder of the volume only where somebody reads the answer. No test
# links main.c, so this reads its text. The last argument of unmount_checked() is the place for the pid of a
# holder; with one, every refused call makes a search, on the queue of the volume. So for each call:
#
#   * the last argument is NULL, or
#   * the call is that of `ntfsmac unmount --force`, whose answer names the holder: the second argument is
#     "cli", and the third (force) is `true`, or is F with `F ? &PLACE : NULL` as the last one.
#
# After a refused plain `ntfsmac unmount`, ntfsmac_umwait_start() makes the one search (ADR-028).
#
# Usage: unmount_search_lint.sh FILE   (FILE is src/daemon/main.c)
# Exit:  0 every call keeps the rule, 1 one does not (or no call was found), 2 usage error.
set -u

file=${1:-}
[ -f "$file" ] || { echo "usage: unmount_search_lint.sh FILE" >&2; exit 2; }
awk '
	function trim(t) { gsub(/^[ \t]+|[ \t]+$/, "", t); return t }
	function judge(text, line,    i, c, depth, n, arg, a, last, force) {
		depth = 1; n = 1; arg = ""
		for (i = 1; i <= length(text) && depth > 0; i++) {
			c = substr(text, i, 1)
			if (c == "(") depth++
			if (c == ")") depth--
			if (depth == 0) break
			if (c == "," && depth == 1) { a[n++] = trim(arg); arg = "" } else arg = arg c
		}
		if (depth > 0) return 0 # the call goes on in the next line
		a[n] = trim(arg)
		calls++
		last = a[n]; force = a[3]
		if (n != 6) { printf "%d: %d arguments, not 6\n", line, n; bad = 1 }
		else if (last != "NULL" && !(a[2] == "\"cli\"" && (force == "true" ||
			 (index(last, force " ? &") == 1 && last ~ /^[^?]* \? &[^ ]+ : NULL$/)))) {
			printf "%d: %s asks for a holder (\"%s\") that nobody reads\n", line, a[2], last; bad = 1
		}
		return 1
	}
	{ code = $0; gsub(/\/\*.*\*\//, "", code) }
	code ~ /^[ \t]*\*/ || code ~ /^[ \t]*\/\*/ { next }
	code ~ /^static .*unmount_checked\(/ { next } # the definition
	open { text = text " " code; if (judge(text, start)) open = 0; next }
	code ~ /(^|[^A-Za-z_0-9])unmount_checked\(/ {
		text = code; sub(/.*unmount_checked\(/, "", text); start = NR; open = 1
		if (judge(text, start)) open = 0
	}
	END {
		if (open) { printf "%d: the end of the call was not found\n", start; bad = 1 }
		if (calls == 0) { print "no call of unmount_checked() found (wrong file?)"; bad = 1 }
		if (bad) exit 1
		printf "unmount_search_lint: %d calls, none asks for a holder that nobody reads\n", calls
	}' "$file" && exit 0
echo "unmount_search_lint: $file: see the lines above (rule: at the top of this script)" >&2
exit 1
