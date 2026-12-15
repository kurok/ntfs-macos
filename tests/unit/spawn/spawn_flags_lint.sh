#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-SPN-46 (M7-F04, T-M7-64): every posix_spawn() of the daemon starts its child with
# POSIX_SPAWN_CLOEXEC_DEFAULT (ARCHITECTURE.md section 5, ADR-018 decision 4). Some descriptors of
# the daemon get FD_CLOEXEC only after the call that made them, so a spawn without the flag on
# another thread can copy them into the child. For each C file of DIR:
#
#   * a call of posix_spawn( or posix_spawnp( is on one line, and its fourth argument (the
#     attributes) is `&NAME`, never NULL or 0;
#   * the same file sets POSIX_SPAWN_CLOEXEC_DEFAULT on NAME:
#     `posix_spawnattr_setflags(&NAME, ...POSIX_SPAWN_CLOEXEC_DEFAULT...)` on one line, and the
#     result of that call is used (not cast to void, not a bare statement), so that a failure
#     can stop the spawn.
#
# Usage: spawn_flags_lint.sh DIR   (DIR is src/daemon)
# Exit:  0 every spawn has the flag, 1 one has not, 2 usage error.
set -u

dir=${1:-}
[ -d "$dir" ] || { echo "usage: spawn_flags_lint.sh DIR" >&2; exit 2; }
bad=0
calls=0
for f in "$dir"/*.c; do
	[ -f "$f" ] || continue
	out=$(awk '
		# Comments are not code: drop /* ... */ on one line and whole comment lines.
		{ line = $0; gsub(/\/\*.*\*\//, "", line) }
		line ~ /^[ \t]*\*/ { next }
		line ~ /posix_spawnattr_setflags\(&[A-Za-z_][A-Za-z_0-9]*,.*POSIX_SPAWN_CLOEXEC_DEFAULT/ {
			s = line; sub(/.*posix_spawnattr_setflags\(&/, "", s); sub(/,.*/, "", s)
			if (line ~ /\(void\)[ \t]*posix_spawnattr_setflags/ || line ~ /^[ \t]*posix_spawnattr_setflags\(.*\);[ \t]*$/)
				unchecked[s] = NR
			else
				flagged[s] = 1
		}
		line ~ /(^|[^A-Za-z_0-9])posix_spawnp?\(/ {
			s = line; sub(/.*posix_spawnp?\(/, "", s)
			if (s !~ /\)/) { printf "%d: the call is not on one line\n", NR; next }
			n = split(s, a, ",")
			if (n < 6) { printf "%d: the call does not have six arguments on its line\n", NR; next }
			attr = a[4]; gsub(/[ \t]/, "", attr)
			if (attr !~ /^&[A-Za-z_][A-Za-z_0-9]*$/) { printf "%d: attributes are \"%s\", not &NAME\n", NR, attr; next }
			use[NR] = substr(attr, 2)
		}
		END {
			for (l in use) {
				if (!(use[l] in flagged) && (use[l] in unchecked))
					printf "%d: the result of posix_spawnattr_setflags(&%s, ...) on line %d is not checked\n", l, use[l], unchecked[use[l]]
				else if (!(use[l] in flagged))
					printf "%d: no posix_spawnattr_setflags(&%s, ...POSIX_SPAWN_CLOEXEC_DEFAULT...) in this file\n", l, use[l]
				else
					printf "ok %d\n", l
			}
		}' "$f")
	[ -n "$out" ] || continue
	while IFS= read -r l; do
		case $l in
		"ok "*) calls=$((calls + 1)) ;;
		*) printf 'spawn_flags_lint: %s:%s\n' "$f" "$l" >&2; bad=1 ;;
		esac
	done <<EOT
$out
EOT
done
if [ "$bad" -ne 0 ]; then
	exit 1
fi
if [ "$calls" -eq 0 ]; then
	echo "spawn_flags_lint: no posix_spawn call found in $dir (wrong directory?)" >&2
	exit 1
fi
echo "spawn_flags_lint: $calls call(s), each with POSIX_SPAWN_CLOEXEC_DEFAULT"
exit 0
