#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tests the VM slot protocol (slot_try of scripts/ci-local.sh, grab_slot of vm/macos/run-suite.sh) and the start
# retry of vm/macos/tart.sh run, with stubs only: no VM is started, nothing is built.
#   - a stale slot taken over by two contenders at once: exactly one wins, the live slot is never removed;
#   - a holder that kill -0 cannot signal (EPERM, a live process of another user) counts as alive;
#   - the default slot directory (T-M7-56) is one expression in the four scripts, under HOME, the same for two
#     TMPDIR values, and NTFSMAC_VM_SLOT_DIR wins; without HOME it is a usage error;
#   - tart run fails once with VZErrorDomain Code=1, then starts: retried once; Code=6 and others: not retried;
#   - tart delete after a failed tart list: the list is asked again, then the delete is tried anyway (T-M7-53);
#     sweep_clones of run-suite.sh warns when the list never answers;
#   - tart exec with NTFSMAC_TRANSPORT=ssh calls ssh once, at the guest address, with its status (T-M7-57).
# Registered with CTest as ci.vm_slots (tests/unit/ci/CMakeLists.txt); exit 77 = skip (tart.sh needs macOS arm64).
# Usage: tests/unit/ci/test_vm_slots.sh   (exit 0 = all pass)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/vm-slots-test.XXXXXX")
cleanup() {
	for _f in "$work"/state/*.pid; do
		[ -f "$_f" ] || continue
		kill "$(cat "$_f")" 2>/dev/null || true
	done
	rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
fails=0
check() { if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }

# the functions, cut out of the scripts. libs: NAME:GRAB:RELEASE:DIRVAR
sed -n '/^pid_gone() {$/,/^# take_slot: wait/p' "$repo/vm/macos/run-suite.sh" | sed '$d' >"$work/rs.sh"
sed -n '/^\tpid_gone() {$/,/^\ttake_slot() {$/p' "$repo/scripts/ci-local.sh" | sed '$d' >"$work/cl.sh"
sed -n '/^pid_gone() {$/,/^take_slot() {$/p' "$repo/tests/integration/daemon/dmn_all.sh" | sed '$d' >"$work/dm.sh"
libs='rs:grab_slot:release_one:slot_dir cl:slot_try:slot_rel:slot_dir dm:grab_slot:release_one:slotdir'
for _l in $libs; do
	_n=${_l%%:*}; _g=${_l#*:}; _g=${_g%%:*}
	[ -s "$work/$_n.sh" ] && grep -q "^[[:space:]]*$_g() {" "$work/$_n.sh" || { echo "FAIL  $_n: slot functions not found"; exit 1; }
done

# a pid that is certainly dead
sh -c 'exit 0' & dead=$!
wait "$dead" || true

# ---- contenders: one script per role, started together after a barrier -----------------------------------------
# usage: contender.sh LIB FUNC DIRVAR DIR ID RESDIR; wins -> res/won.ID; the winner stays alive until all are done
cat >"$work/contender.sh" <<'EOS'
lib=$1 fn=$2 dv=$3 dir=$4 id=$5 res=$6
. "$lib"
eval "$dv=\$dir"
while [ ! -e "$res/go" ]; do :; done
if $fn 1; then : >"$res/won.$id"; else : >"$res/lost.$id"; fi
: >"$res/done.$id"
n=0
while [ ! -e "$res/done.a" ] || [ ! -e "$res/done.b" ]; do
	n=$((n + 1)); [ "$n" -lt 20000 ] || break
	sleep 0.01
done
EOS

race() { # race LIB FUNC DIRVAR NAME
	_ok=0
	_round=0
	while [ "$_round" -lt 40 ]; do
		_round=$((_round + 1))
		_sd=$work/$4.$_round/slots; _res=$work/$4.$_round/res
		mkdir -p "$_sd/slot-1" "$_res"
		echo "$dead" >"$_sd/slot-1/pid"
		sh "$work/contender.sh" "$1" "$2" "$3" "$_sd" a "$_res" 2>/dev/null & _pa=$!
		sh "$work/contender.sh" "$1" "$2" "$3" "$_sd" b "$_res" 2>/dev/null & _pb=$!
		: >"$_res/go"
		wait "$_pa" "$_pb" 2>/dev/null || true
		_w=0; for _f in "$_res"/won.*; do [ ! -e "$_f" ] || _w=$((_w + 1)); done
		_h=$(cat "$_sd/slot-1/pid" 2>/dev/null || true)
		# exactly one winner, the slot exists and holds the pid of no other process than a contender
		if [ "$_w" -ne 1 ] || [ -z "$_h" ] || [ "$_h" = "$dead" ]; then _ok=1; echo "round $_round: winners=$_w pid='$_h'" >&2; break; fi
		_left=0; for _f in "$_sd"/* "$_sd"/slot-1/pid.*; do [ "$_f" = "$_sd/slot-1" ] || [ ! -e "$_f" ] || _left=$((_left + 1)); done
		[ "$_left" -eq 0 ] || { _ok=1; echo "round $_round: leftovers in $_sd" >&2; break; }
	done
	return "$_ok"
}
# dir_var for the sourced functions is set per lib: slot_dir or slotdir
for lib in $libs; do
	IFS=: read -r l fn rel dv <<EOT
$lib
EOT
	eval "$dv=\$work/unused"
	if race "$work/$l.sh" "$fn" "$dv" "$l"; then r=0; else r=1; fi
	check "$l: a stale slot taken by two contenders at once: exactly one wins (40 rounds)" $r
done

for lib in $libs; do
	IFS=: read -r l fn rel dv <<EOT
$lib
EOT
	# shellcheck disable=SC1090
	. "$work/$l.sh"
	d=$work/live.$l; mkdir -p "$d/slot-1"; eval "$dv=\$d"
	sleep 30 & live=$!
	echo "$dead" >"$d/slot-1/pid"
	ino=$(ls -di "$d/slot-1")
	# the third-contender window: between the read of the stale pid and the claim a live run takes the slot over
	# (simulated by a cat that, after reading the slot's pid file, swaps the pid file for the pid of a live process).
	# The slot must stay where it is, keep the live pid, and no second holder may appear.
	cat() {
		command cat "$@"
		if [ "$#" -eq 1 ] && [ "$1" = "$d/slot-1/pid" ]; then echo "$live" >"$d/slot-1/pid"; fi
	}
	rc=0; $fn 1 2>/dev/null || rc=$?
	unset -f cat
	left=0; for f in "$d"/slot-1/pid.*; do [ ! -e "$f" ] || left=$((left + 1)); done
	if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ "$(ls -di "$d/slot-1")" = "$ino" ] && [ "$left" -eq 0 ]; then r=0; else r=1; fi
	check "$l: a live run that took the slot during the claim keeps it (same dir, same pid, no claim file left)" $r
	# release removes only a slot of this shell
	$rel 1
	if [ -f "$d/slot-1/pid" ] && [ "$(command cat "$d/slot-1/pid")" = "$live" ]; then r=0; else r=1; fi
	check "$l: release does not remove a slot held by another pid" $r
	echo $$ >"$d/slot-1/pid"; $rel 1
	if [ ! -e "$d/slot-1" ]; then r=0; else r=1; fi
	check "$l: release removes the slot whose pid file holds its own pid" $r
	kill "$live" 2>/dev/null || true; wait "$live" 2>/dev/null || true

	# a crash after the claim rename: no pid file, pid.N of a dead N holding a dead pid -> taken over
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ] && [ ! -e "$d/slot-1/pid.$dead" ]; then r=0; else r=1; fi
	check "$l: a claim file of a dead claimer (crash after the rename) is stale" $r
	rm -rf "$d/slot-1"
	# a claim in progress (claimer alive) is respected
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.1"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 1 ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
	check "$l: a claim file of a live claimer is respected" $r
	rm -rf "$d/slot-1"
	# an empty pid file: left alone while fresh (a taker between its open and its write), stale when a minute old
	mkdir -p "$d/slot-1"; : >"$d/slot-1/pid"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 1 ] && [ ! -s "$d/slot-1/pid" ]; then r=0; else r=1; fi
	check "$l: a fresh empty pid file is not taken" $r
	touch -t 200001010000 "$d/slot-1/pid"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ]; then r=0; else r=1; fi
	check "$l: an empty pid file older than a minute is stale" $r
	rm -rf "$d/slot-1"
	# a claim file older than a minute is stale although its claimer pid is alive (pid reuse; pid 1 here)
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.1"; touch -t 200001010000 "$d/slot-1/pid.1"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ] && [ ! -e "$d/slot-1/pid.1" ]; then r=0; else r=1; fi
	check "$l: a claim file older than a minute is stale even when its claimer pid is alive" $r
	rm -rf "$d/slot-1"
	# every claim file is checked before one is acted on: a dead claimer's file next to a live claimer's recent one
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"; echo "$dead" >"$d/slot-1/pid.1"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 1 ] && [ -e "$d/slot-1/pid.$dead" ] && [ -e "$d/slot-1/pid.1" ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
	check "$l: a live claimer anywhere among the claim files stops the takeover" $r
	rm -rf "$d/slot-1"
	# a claim file taken over while its content changed: the live pid it now holds is put back, never deleted
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
	sleep 30 & live=$!
	cat() {
		command cat "$@"
		if [ "$#" -eq 1 ] && [ "$1" = "$d/slot-1/pid.$dead" ]; then echo "$live" >"$d/slot-1/pid.$dead"; fi
	}
	rc=0; $fn 1 2>/dev/null || rc=$?
	unset -f cat
	# it goes back under its own name (the claimer's); the next try, seeing a dead claimer and a live pid, gives it back as the pid file
	if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid.$dead" 2>/dev/null)" = "$live" ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$r" -eq 0 ] && [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ ! -e "$d/slot-1/pid.$dead" ]; then r=0; else r=1; fi
	check "$l: a claim file that holds a live pid at the takeover is put back, then given back as the pid file" $r
	rm -rf "$d/slot-1"
	# a live run L takes the slot while M claims the crashed claimer's file: L's pid survives, M does not hold it
	mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
	cat() {
		command cat "$@"
		if [ "$#" -eq 1 ] && [ "$1" = "$d/slot-1/pid.$dead" ]; then echo "$live" >"$d/slot-1/pid"; fi
	}
	rc=0; $fn 1 2>/dev/null || rc=$?
	unset -f cat
	left=0; for f in "$d"/slot-1/pid.*; do [ ! -e "$f" ] || left=$((left + 1)); done
	if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ "$left" -eq 0 ]; then r=0; else r=1; fi
	check "$l: a live run's pid file survives a claim of the crashed claimer's file (one holder only)" $r
	kill "$live" 2>/dev/null || true; wait "$live" 2>/dev/null || true
	rm -rf "$d/slot-1"
	# an empty slot: left alone while fresh (a taker between mkdir and echo), taken when a minute old
	mkdir -p "$d/slot-1"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 1 ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
	check "$l: a fresh empty slot is not taken" $r
	touch -t 200001010000 "$d/slot-1"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ]; then r=0; else r=1; fi
	check "$l: an empty slot older than a minute (crash between mkdir and the pid file) is taken" $r
	rm -rf "$d/slot-1"
done

# ---- EPERM: kill -0 on a live process of another user fails with "Operation not permitted" -------------------
# pid 1 is such a process for a non-root user; ps -p still finds it. As root kill -0 succeeds, so the case is not tested
if [ "$(id -u)" -eq 0 ]; then
	echo "SKIP: EPERM check (running as root: kill -0 1 succeeds)"
else
	for lib in $libs; do
		IFS=: read -r l fn rel dv <<EOT
$lib
EOT
		# shellcheck disable=SC1090
		. "$work/$l.sh"
		d=$work/eperm.$l; mkdir -p "$d/slot-1"; eval "$dv=\$d"
		echo 1 >"$d/slot-1/pid"
		rc=0; $fn 1 2>/dev/null || rc=$?
		if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = 1 ]; then r=0; else r=1; fi
		check "$l: a holder that kill -0 reports as EPERM (pid 1) counts as alive" $r
	done
fi
if pid_gone 1; then r=1; else r=0; fi; check "pid_gone 1 is false" $r
if pid_gone "$dead"; then r=0; else r=1; fi; check "pid_gone of an exited pid is true" $r

# ---- the default slot directory (T-M7-56): one per user, never under TMPDIR ---------------------------------------
# a cron or launchd job or a tool with its own TMPDIR must see the slots of a Terminal run of the same user
slot_expr='${NTFSMAC_VM_SLOT_DIR:-${NTFSMAC_STATE:-$HOME/.cache/ntfsmac-vm}/slots}'
slot_scripts='scripts/test-all.sh vm/macos/run-suite.sh scripts/ci-local.sh scripts/repro-check.sh'
r=0
for f in $slot_scripts; do
	n=$(grep -cF -- "$slot_expr" "$repo/$f" || true)
	[ "$n" -eq 1 ] || { echo "  $f: the default expression is there $n times, not once" >&2; r=1; }
	if grep 'slot_dir=' "$repo/$f" | grep -q TMPDIR; then echo "  $f: a line that sets slot_dir holds TMPDIR" >&2; r=1; fi
done
check "default slot dir: the four scripts use the same expression and no TMPDIR" $r
# slot_default FILE TMPDIR [NTFSMAC_VM_SLOT_DIR]: the default assignment of FILE, cut out and evaluated with
# HOME=$work/home, NTFSMAC_STATE unset and that TMPDIR (never the real HOME)
slot_default() {
	_e=$(sed -n 's/^.*slot_dir=\(\${NTFSMAC_VM_SLOT_DIR:-.*\)$/\1/p' "$repo/$1" | head -n 1)
	[ -n "$_e" ] || { echo "  $1: no default assignment of slot_dir found" >&2; return 1; }
	(
		unset NTFSMAC_VM_SLOT_DIR NTFSMAC_STATE
		HOME=$work/home TMPDIR=$2
		# shellcheck disable=SC2034 # read by the eval below
		[ -z "${3:-}" ] || NTFSMAC_VM_SLOT_DIR=$3
		_v=
		eval "_v=$_e"
		printf '%s\n' "$_v"
	)
}
r=0
for f in $slot_scripts; do
	a=$(slot_default "$f" "$work/t1") || { r=1; continue; }
	b=$(slot_default "$f" "$work/t2") || { r=1; continue; }
	case $a in "$work/home"/*) ;; *) echo "  $f: '$a' is not under HOME" >&2; r=1 ;; esac
	[ "$a" = "$b" ] || { echo "  $f: TMPDIR=t1 gives '$a', TMPDIR=t2 gives '$b'" >&2; r=1; }
done
check "default slot dir: two TMPDIR values give one directory" $r
# a live run holds slot-1 in the directory of TMPDIR=t1; a second run with TMPDIR=t2 (its take_slot makes the
# directory first) must find the slot taken
r=0
for lib in rs:grab_slot:vm/macos/run-suite.sh cl:slot_try:scripts/ci-local.sh; do
	IFS=: read -r l fn f <<EOT
$lib
EOT
	d1=$(slot_default "$f" "$work/t1") && d2=$(slot_default "$f" "$work/t2") || { r=1; continue; }
	sleep 30 & live=$!
	mkdir -p "$d1/slot-1"; echo "$live" >"$d1/slot-1/pid"
	# shellcheck disable=SC1090
	. "$work/$l.sh"
	slot_dir=$d2
	mkdir -p "$slot_dir"
	rc=0; $fn 1 2>/dev/null || rc=$?
	if [ "$rc" -ne 1 ] || [ "$(command cat "$d1/slot-1/pid" 2>/dev/null)" != "$live" ]; then
		echo "  $l: the second contender (slot dir $d2) got rc=$rc next to the holder in $d1" >&2; r=1
	fi
	kill "$live" 2>/dev/null || true; wait "$live" 2>/dev/null || true
	rm -rf "${work:?}/home" "${work:?}/t1" "${work:?}/t2"
done
check "default slot dir: the second contender finds the slot taken" $r
r=0
for f in $slot_scripts; do
	a=$(slot_default "$f" "$work/t1" "$work/explicit") || { r=1; continue; }
	[ "$a" = "$work/explicit" ] || { echo "  $f: NTFSMAC_VM_SLOT_DIR gives '$a'" >&2; r=1; }
done
check "default slot dir: NTFSMAC_VM_SLOT_DIR wins" $r
# a relative NTFSMAC_VM_SLOT_DIR or NTFSMAC_STATE is made absolute: the $(pwd) line comes after the default
r=0
for f in $slot_scripts; do
	ld=$(grep -nF -- "$slot_expr" "$repo/$f" | head -n 1 | cut -d: -f1)
	la=$(grep -nF -- 'slot_dir=$(pwd)/$slot_dir' "$repo/$f" | tail -n 1 | cut -d: -f1)
	if [ -z "$ld" ] || [ -z "$la" ] || [ "$la" -le "$ld" ]; then
		echo "  $f: default at line '$ld', made absolute at line '$la'" >&2; r=1
	fi
done
check "default slot dir: a relative default is made absolute after it is set" $r
# no HOME, NTFSMAC_STATE or NTFSMAC_VM_SLOT_DIR: a usage error that names --slot-dir, before anything runs
r=0
for c in "scripts/test-all.sh --env B --dry-run" "vm/macos/run-suite.sh --dry-run"; do
	rc=0
	# shellcheck disable=SC2086
	env -u HOME -u NTFSMAC_STATE -u NTFSMAC_VM_SLOT_DIR sh "$repo/"$c >"$work/nohome.out" 2>&1 || rc=$?
	if [ "$rc" -ne 2 ] || ! grep -q -- 'needs HOME.*--slot-dir' "$work/nohome.out"; then
		echo "  $c without HOME: rc=$rc" >&2; sed 's/^/    | /' "$work/nohome.out" | tail -n 3 >&2; r=1
	fi
done
check "default slot dir: no HOME and no NTFSMAC_STATE is a usage error naming --slot-dir" $r

# ---- tart.sh run: the VZErrorDomain Code=1 retry -------------------------------------------------------------------
if [ "$(uname -s)" != Darwin ] || [ "$(uname -m)" != arm64 ]; then
	echo "SKIP: tart.sh needs an Apple silicon Mac"
	if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
	echo "PASSED (tart part skipped)"; exit 77
fi
mkdir -p "$work/bin" "$work/state" "$work/vm"
cp "$repo/vm/macos/tart.sh" "$repo/vm/macos/versions.env" "$work/vm/"
# the stub tart: every call is appended to $STUB_DIR/tart.log. STUB_LIST_FAILS=N: the first N list calls exit 1
# (all: every call); STUB_LIST: the list output; STUB_DELETE_RC: the exit status of delete; STUB_IP_RC: the exit status
# of ip (not 0: no address printed). The stub ssh appends its arguments to $STUB_DIR/ssh.log and exits STUB_SSH_RC
cat >"$work/bin/tart" <<'EOS'
#!/bin/sh
# stub (a started VM is 'ready' for tart exec): STUB_ERR = the text the first STUB_FAILS runs print before they exit 1
echo "$*" >>"$STUB_DIR/tart.log"
case $1 in
list)
	n=$(cat "$STUB_DIR/lists" 2>/dev/null || echo 0); n=$((n + 1)); echo "$n" >"$STUB_DIR/lists"
	case ${STUB_LIST_FAILS:-0} in
	all) echo "stub: list failed" >&2; exit 1 ;;
	*) if [ "$n" -le "${STUB_LIST_FAILS:-0}" ]; then echo "stub: list failed" >&2; exit 1; fi ;;
	esac
	printf '%s\n' "${STUB_LIST-ntfsmac-t1}" ;;
ip) [ "${STUB_IP_RC:-0}" -eq 0 ] || exit "$STUB_IP_RC"; echo 192.0.2.7 ;;
exec) [ -e "$STUB_DIR/ready" ] ;;
run)
	n=$(cat "$STUB_DIR/runs" 2>/dev/null || echo 0); n=$((n + 1)); echo "$n" >"$STUB_DIR/runs"
	if [ "$n" -le "${STUB_FAILS:-0}" ]; then echo "$STUB_ERR" >&2; exit 1; fi
	: >"$STUB_DIR/ready"; exec sleep 30 ;;
delete) exit "${STUB_DELETE_RC:-0}" ;;
*) exit 0 ;;
esac
EOS
chmod +x "$work/bin/tart"
cat >"$work/bin/ssh" <<'EOS'
#!/bin/sh
echo "$*" >>"$STUB_DIR/ssh.log"
exit "${STUB_SSH_RC:-0}"
EOS
chmod +x "$work/bin/ssh"
# every run below finds the stub first; fail closed if it does not (the real tart must never be called here)
PATH=$work/bin:$PATH
export PATH
if [ "$(command -v tart)" != "$work/bin/tart" ]; then echo "FAIL  the stub tart is not first on PATH: $(command -v tart)"; exit 1; fi
if [ "$(command -v ssh)" != "$work/bin/ssh" ]; then echo "FAIL  the stub ssh is not first on PATH: $(command -v ssh)"; exit 1; fi
tart_run() { # tart_run FAILS ERRTEXT
	rm -f "$work/runs" "$work/ready" "$work/state/"*
	rc=0
	PATH=$work/bin:$PATH STUB_DIR=$work STUB_FAILS=$1 STUB_ERR=$2 NTFSMAC_STATE=$work/state NTFSMAC_START_RETRY_WAIT=1 \
		NTFSMAC_SSH_WAIT=20 NTFSMAC_TRANSPORT=exec bash "$work/vm/tart.sh" run t1 >"$work/tout" 2>"$work/terr" || rc=$?
	if [ -f "$work/state/ntfsmac-t1.pid" ]; then kill "$(cat "$work/state/ntfsmac-t1.pid")" 2>/dev/null || true; fi
	runs=$(cat "$work/runs" 2>/dev/null || echo 0)
}
# the text tart writes to $STATE/$vm.log (seen in a real failure), which tart.sh prints with tail -5
tart_run 1 'Error Domain=VZErrorDomain Code=1 "The virtual machine failed to start." UserInfo={NSLocalizedFailure=Internal Virtualization error., NSLocalizedFailureReason=The virtual machine failed to start.}'
if [ "$rc" -eq 0 ] && [ "$runs" -eq 2 ] && grep -q 'retrying once' "$work/terr"; then r=0; else r=1; fi; check "tart run: Code=1 once, then success: started twice, the retry is logged" $r
tart_run 5 'Error Domain=VZErrorDomain Code=1 "The virtual machine failed to start."'
if [ "$rc" -ne 0 ] && [ "$runs" -eq 2 ] && grep -q 'tart run exited early' "$work/terr"; then r=0; else r=1; fi; check "tart run: Code=1 twice: retried once only, then fails" $r
tart_run 5 'Error Domain=VZErrorDomain Code=6 "The virtual machine limit has been reached."'
if [ "$rc" -ne 0 ] && [ "$runs" -eq 1 ] && ! grep -q 'retrying' "$work/terr" && grep -q 'tart run exited early' "$work/terr"; then r=0; else r=1; fi; check "tart run: Code=6 is not retried" $r
tart_run 5 'Error Domain=VZErrorDomain Code=12 "other"'
if [ "$rc" -ne 0 ] && [ "$runs" -eq 1 ]; then r=0; else r=1; fi; check "tart run: Code=12 (Code=1 prefix only) and other errors are not retried" $r
tart_run 5 'something else failed'
if [ "$rc" -ne 0 ] && [ "$runs" -eq 1 ]; then r=0; else r=1; fi; check "tart run: an unrelated error is not retried" $r

# ---- tart.sh delete: a failed tart list is no answer (T-M7-53) ------------------------------------------------------
tart_delete() { # tart_delete VAR=VALUE...: tart.sh delete t1 with the stub settings given
	rm -f "$work/tart.log" "$work/lists" "$work/ready" "$work/state/"*
	: >"$work/tart.log"
	# the state files of a guest that has exited (a pid that is certainly dead, so cmd_stop signals nothing)
	sh -c 'exit 0' & _dp=$!
	wait "$_dp" || true
	echo "$_dp" >"$work/state/ntfsmac-t1.pid"; echo log >"$work/state/ntfsmac-t1.log"
	rc=0
	env "$@" STUB_DIR="$work" NTFSMAC_STATE="$work/state" NTFSMAC_TRANSPORT=exec \
		bash "$work/vm/tart.sh" delete t1 >"$work/tout" 2>"$work/terr" || rc=$?
	lists=$(grep -c '^list' "$work/tart.log" || true)
}
tart_delete STUB_LIST_FAILS=all STUB_DELETE_RC=1
if [ "$rc" -ne 0 ] && grep -qx 'delete ntfsmac-t1' "$work/tart.log" && grep -q 'could not confirm' "$work/terr"; then r=0; else r=1; fi
check "tart delete: a list that always fails and a delete that fails: exit non-zero, a delete was tried" $r
if [ -f "$work/state/ntfsmac-t1.pid" ] && [ -f "$work/state/ntfsmac-t1.log" ]; then r=0; else r=1; fi
check "tart delete: an unconfirmed delete keeps the pid and log files" $r
tart_delete STUB_LIST_FAILS=all STUB_DELETE_RC=0
if [ "$rc" -eq 0 ] && grep -qx 'delete ntfsmac-t1' "$work/tart.log" && [ ! -e "$work/state/ntfsmac-t1.pid" ] && [ ! -e "$work/state/ntfsmac-t1.log" ]; then r=0; else r=1; fi
check "tart delete: a list that always fails and a delete that works: exit 0" $r
tart_delete STUB_LIST_FAILS=1 STUB_LIST=ntfsmac-t1
if [ "$rc" -eq 0 ] && grep -qx 'stop ntfsmac-t1' "$work/tart.log" && grep -qx 'delete ntfsmac-t1' "$work/tart.log"; then r=0; else r=1; fi
check "tart delete: a list that fails once, then lists the VM: stopped and deleted" $r
tart_delete STUB_LIST=ntfsmac-other
if [ "$rc" -eq 0 ] && [ "$lists" -eq 1 ] && ! grep -q '^delete' "$work/tart.log" && grep -q 'not present' "$work/terr"; then r=0; else r=1; fi
check "tart delete: a list without the VM: exit 0, one list call, no delete" $r

# ---- sweep_clones of run-suite.sh: a list that never answers is reported ------------------------------------------
for f in list_guests pids_of kinds_of left sweep_clones; do
	sed -n "/^$f() {\$/,/^}\$/p" "$repo/vm/macos/run-suite.sh"
done >"$work/sweep.sh"
if [ "$(grep -c '^[a-z_]*() {$' "$work/sweep.sh")" -eq 5 ]; then
	rm -f "$work/tart.log" "$work/lists"
	rc=0
	(
		# shellcheck disable=SC1091
		. "$work/sweep.sh"
		here=$work/vm STUB_DIR=$work STUB_LIST_FAILS=all NTFSMAC_STATE=$work/state
		export STUB_DIR STUB_LIST_FAILS NTFSMAC_STATE
		mkdir -p "$work/guests" "$work/left"
		echo ntfsmac-golden >"$work/guests/daemon"
		sweep_clones daemon 4242@start 4343@start
	) >"$work/tout" 2>"$work/terr" || rc=$?
	if [ "$rc" -eq 0 ] && grep -q 'WARNING: a guest may be left: tart list failed (PID.*4242' "$work/terr" && grep -q 'tart list failed' "$work/left/daemon" && ! grep -q '^delete' "$work/tart.log"; then r=0; else r=1; fi
else
	echo "sweep_clones not found in run-suite.sh" >&2; r=1
fi
check "sweep_clones: a failed list prints a warning that names the PID" $r

# ---- tart.sh exec with the ssh transport: guest runs ssh, not itself (T-M7-57) -------------------------------------
tart_ssh() { # tart_ssh VAR=VALUE...: tart.sh exec t1 -- true over ssh under a 10 s alarm (ends on a self-call too)
	rm -f "$work/tart.log" "$work/ssh.log" "$work/lists" "$work/state/"*
	: >"$work/tart.log"; : >"$work/ssh.log"
	rc=0
	env "$@" STUB_DIR="$work" NTFSMAC_STATE="$work/state" NTFSMAC_TRANSPORT=ssh \
		perl -e 'alarm shift; exec @ARGV or exit 127' 10 bash "$work/vm/tart.sh" exec t1 -- true >"$work/tout" 2>"$work/terr" || rc=$?
	ips=$(grep -c '^ip' "$work/tart.log" || true)
	sshs=$(wc -l <"$work/ssh.log" | tr -d ' ')
}
tart_ssh STUB_SSH_RC=0
if [ "$ips" -eq 1 ] && [ "$sshs" -eq 1 ] && grep -q 'admin@192\.0\.2\.7 .*-- true$' "$work/ssh.log"; then r=0; else r=1; fi
check "tart exec (ssh): one tart ip call and one ssh call to the guest address" $r
_left=$(find "$work/state" -name 'askpass.?*' ! -name askpass.sh | wc -l | tr -d ' ')
if [ "$(stat -f %Lp "$work/state/askpass.sh" 2>/dev/null)" = 700 ] && [ "$_left" -eq 0 ]; then r=0; else r=1; fi
check "tart exec (ssh): askpass.sh is mode 700 and no temp file is left" $r
rc0=$rc
tart_ssh STUB_SSH_RC=7
if [ "$rc" -eq 7 ] && [ "$rc0" -eq 0 ]; then r=0; else r=1; fi
check "tart exec (ssh): the exit status is that of ssh" $r
tart_ssh STUB_IP_RC=1
if [ "$rc" -eq 255 ] && [ "$sshs" -eq 0 ]; then r=0; else r=1; fi
check "tart exec (ssh): no address gives 255 and no ssh call" $r

if [ "$fails" -ne 0 ]; then echo "$fails FAILED"; exit 1; fi
echo "ALL PASSED"
