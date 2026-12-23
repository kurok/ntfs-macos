#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tests the small shared functions of the CI and VM scripts in scripts/lib (T-M7-128), with stand-ins only: no VM, no
# container, nothing is built. The question whether a VM exists (preflight.sh too) is tested in test_vm_slots.sh.
#   - deps.sh: the fields and the file name of an entry of deps.lock; no other script has the expression for the file name.
#   - proctree.sh: the processes below a process, with and without the output filters, never from 0 or 1; the stop functions
#     use it.
#   - preflight.sh: Docker and the image of environment A, with a stand-in for docker; the check only reads.
#   - vm-driver.sh: the steps of the guest drivers, with stand-ins for tart.sh and tart: what reaches the guest, and that a
#     step that fails ends the driver (T-M7-134).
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
if [ ! -s "$work/unread" ] && [ "$(wc -l <"$work/users")" -ge 6 ]; then r=0; else r=1; cat "$work/unread"; fi
check "every script that calls deps_get reads scripts/lib/deps.sh" $r

# ---- proctree.sh: on a table that is given, so nothing is signalled and no process is looked at ----------------------
# shellcheck source=../../../scripts/lib/proctree.sh
. "$repo/scripts/lib/proctree.sh"
table() {
	cat <<'EOS'
    1     0 /sbin/launchd
   30    12 sleep
   10     1 sh
   11    10 /usr/bin/tee
   12    10 /bin/bash
   13    12 /usr/bin/awk
   14    13 /opt/some where/tool
   15    12 grep
   20     1 tee
   21    20 sh
   40     1 /Applications/My tee
    0     0 kernel_task
EOS
}
tree() { table | proc_tree "$@" | tr '\n' ' '; } # tree WHICH ID...: the output in one line
is "proc_tree all: the process and all below it, the top first" "$(tree all 10)" "10 11 12 30 13 15 14 "
is "proc_tree stop: no output filter, but what a filter started" "$(tree stop 10)" "10 12 30 14 "
is "proc_tree stop: a filter that is named itself" "$(tree stop 20)" "21 "
is "proc_tree: two processes, one below the other: each once" "$(tree all 12 10)" "12 10 30 13 15 11 14 "
is "proc_tree: a process that is not there" "$(tree all 99)" ""
# 0 and 1 are above every process of the user, so a tree that starts there is no answer but an error, and so is a start that is
# no number; a wrong start among good ones spoils the whole call. No ID at all is an empty tree (run-suite.sh: a stage that has
# ended).
r=0
for w in all stop; do
	for i in 0 1 '' ' ' 00 01 -1 -10 +10 abc 10x '10 1' 1@Jan1 @Jan1 '*'; do
		for more in no yes; do
			set -- "$i"
			[ "$more" = no ] || set -- 10 "$i"
			rc=0
			table | proc_tree "$w" "$@" >"$work/out" 2>"$work/err" || rc=$?
			if [ "$rc" -eq 0 ] || [ -s "$work/out" ] || [ ! -s "$work/err" ]; then
				r=1
				echo "  proc_tree $w with '$i' (after a good one: $more): exit $rc, $(wc -l <"$work/out") lines, error: $(cat "$work/err")"
			fi
		done
	done
done
check "proc_tree: 0, 1, an empty start and one that is no number are refused with an error and an empty list" $r
rc=0
table | proc_tree stop >"$work/out" 2>&1 || rc=$?
if [ "$rc" -eq 0 ] && [ ! -s "$work/out" ]; then r=0; else r=1; cat "$work/out"; fi
check "proc_tree: no ID, an empty tree" $r
is "proc_tree: 0 and 1 are not in a tree, whatever the list says" \
	"$(printf '%s\n' '50 1 sh' '1 50 launchd' '0 50 kernel' '51 50 sleep' '60 1 other' '61 0 other' | proc_tree all 50 | tr '\n' ' ')" "50 51 "
r=0
for f in tee sed awk cat tail head grep tr cut sort; do
	[ -z "$(printf '5 1 /usr/bin/%s\n' "$f" | proc_tree stop 5)" ] || { echo "  $f is stopped"; r=1; }
done
check "proc_tree stop: every filter of the list" $r
ids() { printf '%s\n' '50@Jan1_10:00:00_2026 1 sh' '51@Jan1_10:00:01_2026 50 tee' '52@Jan1_10:00:02_2026 50 sleep' | proc_tree "$@" | tr '\n' ' '; }
is "proc_tree: ids with a start time" "$(ids stop 50@Jan1_10:00:00_2026)" "50@Jan1_10:00:00_2026 52@Jan1_10:00:02_2026 "
is "proc_tree: another process with the same number" "$(ids all 50@Jan1_09:00:00_2026)" ""

# the real list of processes: this shell and a child of it
if command -v ps >/dev/null 2>&1; then
	sleep 30 & child=$!
	t=$(proc_list | proc_tree stop $$ | tr '\n' ' ')
	case $child in '' | *[!0-9]* | 0 | 1) ;; *) kill -TERM "$child" 2>/dev/null || true ;; esac
	wait "$child" 2>/dev/null || true
	r=0
	for p in $$ "$child"; do case " $t" in *" $p "*) ;; *) r=1; echo "  no $p in: $t" ;; esac; done
	check "proc_list: a child of this shell is in its tree" $r
fi

# ---- preflight.sh: Docker and the image ------------------------------------------------------------------------------
mkdir "$work/bin"
cat >"$work/bin/docker" <<'EOS'
#!/bin/sh
echo "$*" >>"$STUB_DIR/docker.log"
case "$1 $2" in
"info ") exit "${STUB_INFO_RC:-0}" ;;
"image inspect") [ "$3" = ntfs-macos-linux:release ] || exit 9; exit "${STUB_IMAGE_RC:-0}" ;;
esac
exit 9
EOS
chmod +x "$work/bin/docker"
ready() { # ready VAR=VALUE...: image_ready with the stub settings given: its output, then its exit status
	# shellcheck disable=SC2016 # expanded by the sh that runs it
	env "$@" STUB_DIR="$work" PATH="$work/bin:$PATH" sh -c '. "$1"; rc=0; image_ready some-script || rc=$?; echo "$rc"' sh "$repo/scripts/lib/preflight.sh" 2>&1
}
is "image_ready: Docker and the image are there" "$(ready STUB_INFO_RC=0)" 0
is "image_ready: Docker does not answer" "$(ready STUB_INFO_RC=1)" "docker is not reachable (Environment A needs it)
1"
is "image_ready: no image: the command that the person must run" "$(ready STUB_IMAGE_RC=1)" \
	"image ntfs-macos-linux:release is missing: run 'vm/linux/run.sh build' yourself (some-script never builds or downloads it)
1"
is "image_ready: nothing but the two questions" "$(sort -u "$work/docker.log" | tr '\n' ';')" "image inspect ntfs-macos-linux:release;info;"
r=0
for f in scripts/ci-local.sh scripts/test-all.sh; do
	grep -qE '^[^#]*image_ready ' "$repo/$f" || { echo "  $f does not call image_ready"; r=1; }
	if grep -nE '^[^#]*docker image inspect' "$repo/$f"; then r=1; fi
done
check "ci-local.sh and test-all.sh ask with image_ready" $r

# ---- vm-driver.sh: a small repository and stand-ins that write down their calls ---------------------------------------
mkdir -p "$work/r/scripts/lib" "$work/r/third_party/cache" "$work/r/third_party/patches" "$work/r/src/probe" "$work/vbin"
cp "$repo/scripts/lib/deps.sh" "$repo/scripts/lib/vm-driver.sh" "$work/r/scripts/lib/"
cp "$work/deps.lock" "$work/r/third_party/deps.lock"
for f in scripts/build-ntfs3g.sh scripts/fetch-deps.sh third_party/patches/series src/probe/x.c third_party/cache/ntfs-3g_ntfsprogs-2.0.tgz extra; do
	echo "$f" >"$work/r/$f"
done
# STUB_FAIL is a part of a call; that call fails with STUB_RC. A tar on stdin is listed.
cat >"$work/vbin/tart" <<'EOS'
#!/bin/sh
echo "${0##*/} $*" >>"$STUB_DIR/vmd.log"
[ "$1 $2" != "exec -i" ] || tar -tf - | grep -v '/$' | sed 's/^/  /' >>"$STUB_DIR/vmd.log"
case "$*" in
*"echo 'g' >"*) echo g >"$STUB_DIR/mark" ;;
*"cat ~/ntfsmac/deps-built"*) [ -f "$STUB_DIR/mark" ]; exit $? ;;
esac
case "$*" in *"${STUB_FAIL:-no such call}"*) exit "${STUB_RC:-1}" ;; esac
case "$*" in *SUITE*) echo "PASS: one"; echo "to stderr" >&2 ;; esac
exit 0
EOS
chmod +x "$work/vbin/tart"
cp "$work/vbin/tart" "$work/vbin/tart.sh"
vmd() { # vmd CODE [VAR=VALUE...]: run CODE in a driver with the library; output in out and err, exit status in vrc, calls in vmd.log
	vcode=$1
	shift
	: >"$work/vmd.log"
	vrc=0
	# shellcheck disable=SC2016 # expanded by the sh that runs it
	env "$@" STUB_DIR="$work" PATH="$work/vbin:$PATH" sh -c 'set -eu
root=$1; tart_sh=$2; name=g; vmd_who=drv; out=$3
. "$root/scripts/lib/vm-driver.sh"
'"$vcode" sh "$work/r" "$work/vbin/tart.sh" "$work/suite.txt" >"$work/out" 2>"$work/err" || vrc=$?
}
build='cd ~/ntfsmac/tree && env -u CFLAGS -u LDFLAGS sh scripts/build-ntfs3g.sh --fuse external --jobs 4 --prefix ~/ntfsmac/deps --build-dir ~/ntfsmac/build'
unpack='tart exec -i g /bin/sh -c rm -rf ~/ntfsmac/tree && mkdir -p ~/ntfsmac/tree && tar -xf - -C ~/ntfsmac/tree
  scripts/build-ntfs3g.sh
  scripts/fetch-deps.sh
  third_party/deps.lock
  third_party/patches/series
  src/probe/x.c
  third_party/cache/ntfs-3g_ntfsprogs-2.0.tgz'
mark="tart.sh exec g -- test \"\$(cat ~/ntfsmac/deps-built 2>/dev/null)\" = 'g'"
vmd 'vmd_need_tarball; vmd_guest; vmd_ntfs3g'
is "vm-driver.sh: a guest of its own: clone, start, copy, build" "$vrc $(cat "$work/vmd.log")" "0 tart.sh clone g --from golden
tart.sh run g
$unpack
tart.sh exec g -- $build 2>&1"
vmd 'shared=1; vmd_need_tarball; vmd_guest; vmd_ntfs3g' STUB_FAIL=build-ntfs3g.sh
if [ "$vrc" -eq 2 ] && [ ! -e "$work/mark" ] && grep -qx 'drv: guest build failed' "$work/err"; then r=0; else r=1; cat "$work/err"; fi
check "vm-driver.sh: a failed build ends the driver with 2, and the shared guest gets no mark" $r
vmd 'shared=1; vmd_need_tarball; vmd_guest; vmd_ntfs3g'
is "vm-driver.sh: the first driver in a shared guest: no clone, the build and the mark" "$vrc $(cat "$work/vmd.log")" "0 $mark
$unpack
tart.sh exec g -- $build 2>&1
tart.sh exec g -- echo 'g' >~/ntfsmac/deps-built"
vmd 'shared=1; vmd_need_tarball; vmd_guest; vmd_ntfs3g'
is "vm-driver.sh: the next driver uses that build" "$vrc $(cat "$work/vmd.log") $(cat "$work/err")" "0 $mark drv: NTFS-3G is already built in the shared guest g"
r=0
for c in 'clone' 'run g' 'exec -i'; do
	vmd 'vmd_need_tarball; vmd_guest; vmd_ntfs3g; echo rest' STUB_FAIL="$c" STUB_RC=7
	{ [ "$vrc" -eq 7 ] && [ ! -s "$work/out" ]; } || { r=1; echo "  '$c' failed: exit $vrc, $(cat "$work/out")"; }
done
check "vm-driver.sh: a clone, a start and a copy that fail end the driver with their status" $r
vmd 'vmd_ntfs3g_cmd; vmd_ntfs3g_cmd -fio --configure-arg --enable-faultio; vmd_tarball_name; vmd_ntfs3g_inputs extra | tar -tf - | tail -1'
is "vm-driver.sh: the parts: the build command, one with another name and arguments, the inputs with a file more" "$(cat "$work/out")" "$build
cd ~/ntfsmac/tree && env -u CFLAGS -u LDFLAGS sh scripts/build-ntfs3g.sh --fuse external --jobs 4 --prefix ~/ntfsmac/deps-fio --build-dir ~/ntfsmac/build-fio --configure-arg --enable-faultio
extra"
r=0
for s in 0 1 3 142; do
	for o in '' "\$out"; do
		rm -f "$work/suite.txt"
		vmd "vmd_run \"$o\" 'SUITE'; exit \"\$vmd_rc\"" STUB_FAIL="$([ "$s" -eq 0 ] || echo SUITE)" STUB_RC="$s"
		[ "$vrc" -eq "$s" ] || { r=1; echo "  the test ended with $s, the driver with $vrc (output file: '$o')"; }
	done
done
check "vm-driver.sh: vmd_run keeps the exit status of the test, with and without an output file" $r
vmd 'vmd_run "$out" SUITE; exit "$vmd_rc"'
is "vm-driver.sh: vmd_run: the output file has everything, and it is printed" "$vrc $(cat "$work/suite.txt") $(cat "$work/out")$(cat "$work/err")" \
	"0 PASS: one
to stderr PASS: one
to stderr"
vmd 'vmd_run "$out/none/x" SUITE; exit "$vmd_rc"'
if [ "$vrc" -ne 0 ] && ! grep -q SUITE "$work/vmd.log"; then r=0; else r=1; fi
check "vm-driver.sh: vmd_run: an output file that cannot be written is a failure" $r
rm "$work/r/third_party/cache/"*.tgz
vmd 'vmd_need_tarball; echo rest'
is "vm-driver.sh: no tarball: the command that the person must run" "$vrc $(cat "$work/out" "$work/err")" \
	"2 drv: $work/r/third_party/cache/ntfs-3g_ntfsprogs-2.0.tgz is missing; run scripts/fetch-deps.sh ntfs-3g"
vmd 'vmd_need_tarball "$out"; echo rest'
is "vm-driver.sh: no tarball, but a saved build" "$vrc $(cat "$work/out" "$work/err")" "0 rest"
vmd 'vmd_need_tarball "$out.none"; echo rest'
is "vm-driver.sh: no tarball, and the saved build is not there yet" "$vrc $(cat "$work/out")" "2 "
grep -v '^ntfs-3g ' "$work/deps.lock" >"$work/r/third_party/deps.lock"
vmd 'vmd_need_tarball "$out"; echo rest'
is "vm-driver.sh: no entry in deps.lock" "$vrc $(cat "$work/out" "$work/err")" "2 drv: no ntfs-3g entry in third_party/deps.lock"

: >"$work/users"
all_scripts | while IFS= read -r f; do
	if [ "$f" != "$repo/scripts/lib/vm-driver.sh" ] && grep -qE '^[^#]*vmd_[a-z]' "$f"; then
		grep -qE '^[^#]*\. "\$root/scripts/lib/vm-driver\.sh"$' "$f" || echo "$f"
		echo x >>"$work/users"
	fi
done >"$work/unread"
if [ ! -s "$work/unread" ] && [ "$(wc -l <"$work/users")" -ge 12 ]; then r=0; else r=1; cat "$work/unread"; fi
check "every script that uses a function of vm-driver.sh reads it" $r
# a step that fails ends a driver only when it is a plain command: with || or in a condition `set -e` does not work in it. And a
# driver that does not end with the status of its test passes with a failed test.
misuse() { # misuse FILE: the lines that break this rule
	{ grep -nE '^[^#]*vmd_(guest|ntfs3g|run)([^a-z0-9_]|$)' "$1" || :; } | grep -vE '^[0-9]+:[[:space:]]*vmd_[a-z0-9]+([^|&]|2>&1)*$' || :
	if grep -qE '^[[:space:]]*vmd_run ' "$1" && [ "$(grep -vE '^[[:space:]]*(#|$)' "$1" | tail -n 1)" != 'exit "$vmd_rc"' ]; then echo 'the end is not: exit "$vmd_rc"'; fi
}
all_scripts | while IFS= read -r f; do
	[ "$f" = "$repo/scripts/lib/vm-driver.sh" ] || misuse "$f" | sed "s|^|$f: |"
done >"$work/misuse"
if [ ! -s "$work/misuse" ]; then r=0; else r=1; cat "$work/misuse"; fi
check "the drivers call vmd_guest, vmd_ntfs3g and vmd_run as plain commands and end with the status of the test" $r
printf '%s\n' 'vmd_guest || exit 2' 'if vmd_ntfs3g; then :; fi' '[ -n "$x" ] && vmd_guest' '# vmd_guest || :' 'x=$(vmd_ntfs3g_cmd) || :' \
	"vmd_run \"\$out\" 'sh x 2>&1'" 'exit 0' >"$work/driver.sh"
is "that check finds each of these" "$(misuse "$work/driver.sh" | cut -d: -f1 | tr '\n' ' ')" "1 2 3 the end is not "
# a second copy of these lines is how twelve scripts came to differ in the flags of the build (T-M7-134)
all_scripts | while IFS= read -r f; do
	[ "$f" = "$repo/scripts/lib/vm-driver.sh" ] ||
		! grep -HnE '^[^#]*(build-ntfs3g\.sh .*--prefix ~/ntfsmac/deps|tar -cf - scripts/build-ntfs3g\.sh)' "$f" || :
done >"$work/copies"
if [ ! -s "$work/copies" ]; then r=0; else r=1; cut -c1-200 "$work/copies"; fi
check "the NTFS-3G build in a guest and the list of its inputs are in scripts/lib/vm-driver.sh only" $r

# no script but these has a walk over the parents of the processes, and every signal of a stop function goes to `stop`
r=0
for f in scripts/ci-local.sh vm/macos/run-suite.sh tests/integration/daemon/dmn_all.sh; do
	grep -qE '^[^#]*\. "\$(here|root/scripts)/lib/proctree\.sh"$' "$repo/$f" || { echo "  $f does not read scripts/lib/proctree.sh"; r=1; }
	grep -qE '^[^#]*proc_tree stop ' "$repo/$f" || { echo "  $f does not call proc_tree stop"; r=1; }
done
check "the three stop functions use proc_tree" $r

if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
echo "ALL PASSED"
