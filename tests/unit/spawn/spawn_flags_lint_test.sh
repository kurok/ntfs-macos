#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# U-SPN-46 (M7-F04): spawn_flags_lint.sh must catch what it claims to catch. The real sources pass;
# each mutated copy of src/daemon/helper.c (attributes NULL, as before M7-F04; the flag dropped
# from setflags; the result of setflags cast to void; the call split across lines) must fail with the message that names the fault.
#
# Usage: spawn_flags_lint_test.sh LINT DIR   (LINT is spawn_flags_lint.sh, DIR is src/daemon)
# Exit:  0 all mutants were caught, 1 one was not, 2 usage error.
set -u

lint=${1:-}
dir=${2:-}
[ -f "$lint" ] && [ -f "$dir/helper.c" ] || { echo "usage: spawn_flags_lint_test.sh LINT DIR" >&2; exit 2; }
tmp=$(mktemp -d "${TMPDIR:-/tmp}/spawnlint.XXXXXX") || exit 2
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
fails=0

sh "$lint" "$dir" >/dev/null 2>&1 || { echo "FAIL: the real sources do not pass" >&2; fails=$((fails + 1)); }

# mutant NAME SED-SCRIPT MESSAGE: helper.c changed by SED-SCRIPT must fail with MESSAGE
mutant() {
	rm -rf "$tmp/m"
	mkdir "$tmp/m"
	cp "$dir"/*.c "$tmp/m/"
	sed "$2" "$dir/helper.c" > "$tmp/m/helper.c"
	if cmp -s "$dir/helper.c" "$tmp/m/helper.c"; then
		printf 'FAIL mutant %s: the edit did not apply\n' "$1" >&2
		fails=$((fails + 1))
		return
	fi
	out=$(sh "$lint" "$tmp/m" 2>&1)
	rc=$?
	if [ "$rc" -ne 1 ] || ! printf '%s\n' "$out" | grep -q -- "$3"; then
		printf 'FAIL mutant %s: exit %s, wanted exit 1 and "%s"\n%s\n' "$1" "$rc" "$3" "$out" >&2
		fails=$((fails + 1))
	fi
}

mutant null-attributes 's/posix_spawn(&pid, argv\[0\], &fa, &at,/posix_spawn(\&pid, argv[0], \&fa, NULL,/' 'not &NAME'
mutant no-cloexec-flag 's/POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP/POSIX_SPAWN_SETPGROUP/' 'no posix_spawnattr_setflags(&at'
mutant unchecked-flag 's/posix_spawnattr_setflags(&at, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP) != 0 ||/(void)posix_spawnattr_setflags(\&at, POSIX_SPAWN_CLOEXEC_DEFAULT | POSIX_SPAWN_SETPGROUP) ||/' 'is not checked'
mutant split-call 's/posix_spawn(&pid, argv\[0\], &fa, &at, argv, envp)/posix_spawn(\&pid, argv[0],\
 \&fa, \&at, argv, envp)/' 'not on one line'

if [ "$fails" -ne 0 ]; then
	echo "spawn_flags_lint_test: $fails failure(s)" >&2
	exit 1
fi
echo "spawn_flags_lint_test: ok"
exit 0
