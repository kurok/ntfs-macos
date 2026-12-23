#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
# Tests the lock for the VM slots (scripts/lib/vm-slot.sh, the one copy that run-suite.sh, dmn_all.sh, ci-local.sh and
# repro-check.sh use) and the start retry of vm/macos/tart.sh run, with stubs only: no VM is started, nothing is built.
#   - no script has a copy of the slot functions;
#   - a stale slot taken over by several contenders at once: exactly one wins, the live slot is never removed; also when some
#     of them are runs of an older checkout (vm_slots_old.txt);
#   - many runs that take, hold and give back two slots, or end without giving back: no slot has two holders;
#   - INT, TERM, HUP while a run waits for a slot and while it holds one; the slot of a killed run is free;
#   - a slot directory that cannot be written is an error at once, not a wait for a slot that never comes;
#   - a holder that kill -0 cannot signal (EPERM, a live process of another user) counts as alive;
#   - the default slot directory (T-M7-56) is under HOME, the same for two TMPDIR values, and NTFSMAC_VM_SLOT_DIR wins;
#     without HOME it is a usage error;
#   - tart run fails once with VZErrorDomain Code=1, then starts: retried once; Code=6 and others: not retried;
#   - tart delete after a failed tart list: the list is asked again, then the delete is tried anyway (T-M7-53);
#     sweep_clones of run-suite.sh warns when the list never answers;
#   - tart exists: a list that failed is not the answer "no" (T-M7-128);
#   - tart exec with NTFSMAC_TRANSPORT=ssh calls ssh once, at the guest address, with its status (T-M7-57).
# Registered with CTest as ci.vm_slots (tests/unit/ci/CMakeLists.txt); exit 77 = skip (tart.sh needs macOS arm64).
# Usage: tests/unit/ci/test_vm_slots.sh   (exit 0 = all pass)
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
repo=$(CDPATH='' cd -- "$here/../../.." && pwd)
work=$(mktemp -d "${TMPDIR:-/tmp}/vm-slots-test.XXXXXX")
# sig SIGNAL PID: to a process that this test has started, never to a group or to every process
sig() {
	case $2 in '' | *[!0-9]* | 0 | 1) echo "sig: '$2' is no process of this test" >&2; return 1 ;; esac
	kill "-$1" "$2" 2>/dev/null
}
live=
cleanup() {
	for _f in "$work"/state/*.pid; do
		[ -f "$_f" ] || continue
		sig TERM "$(cat "$_f")" || true
	done
	[ -z "$live" ] || sig TERM "$live" || true
	rm -rf "$work"
}
trap cleanup EXIT
trap 'exit 130' INT TERM HUP
fails=0
check() { if [ "$2" -eq 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fails=$((fails + 1)); fi; }

lib=$repo/scripts/lib/vm-slot.sh
vm_slot_who='test'
# shellcheck source=../../../scripts/lib/vm-slot.sh
. "$lib"

# ---- one copy: no script has these functions itself, under their names or under the names of the copies of before ------
slot_users='vm/macos/run-suite.sh tests/integration/daemon/dmn_all.sh scripts/ci-local.sh scripts/repro-check.sh'
fns=$(sed -n 's/^\([a-z_]*\)() {$/\1/p' "$lib")
if [ "$(echo "$fns" | wc -l)" -eq 8 ]; then r=0; else r=1; echo "  functions of $lib: $fns" >&2; fi
for f in $slot_users scripts/test-all.sh; do
	for n in $fns grab_slot_claim grab_slot release_one slot_try_claim slot_try slot_rel; do
		if grep -q "^[[:space:]]*$n()" "$repo/$f"; then echo "  $f defines $n() itself" >&2; r=1; fi
	done
	grep -qE '^[^#]*\. "\$(root/scripts|here)/lib/vm-slot\.sh"' "$repo/$f" || { echo "  $f does not read scripts/lib/vm-slot.sh" >&2; r=1; }
done
check "the slot functions are in scripts/lib/vm-slot.sh only" $r
r=0
for f in $slot_users; do
	grep -qE '^[^#]*vm_slot_wait "' "$repo/$f" || { echo "  $f does not call vm_slot_wait" >&2; r=1; }
done
check "the four scripts wait with vm_slot_wait, so NTFSMAC_SLOT_WAIT works in all of them" $r

# a pid that is certainly dead
sh -c 'exit 0' & dead=$!
wait "$dead" || true

# the same calls for the present functions and for those of an older checkout: take N, give N
cat >"$work/new.sh" <<EOS
vm_slot_who=new
. "$lib"
take() { vm_slot_try "\$dir" "\$1"; }
give() { vm_slot_release "\$dir" "\$1"; }
EOS
cat >"$work/old.sh" <<EOS
. "$here/vm_slots_old.txt"
take() { slot_dir=\$dir; grab_slot "\$1"; }
give() { slot_dir=\$dir; release_one "\$1"; }
EOS

# ---- contenders: several processes, started together after a barrier, want one stale slot ------------------------------
# usage: contender.sh FUNCTIONS DIR ID RESDIR COUNT; wins -> res/won.ID; the winner stays alive until all COUNT are done
cat >"$work/contender.sh" <<'EOS'
dir=$2 id=$3 res=$4 count=$5
. "$1"
while [ ! -e "$res/go" ]; do :; done
if take 1; then : >"$res/won.$id"; else : >"$res/lost.$id"; fi
: >"$res/done.$id"
n=0
while :; do
	set -- "$res"/done.*
	[ "$#" -lt "$count" ] || break
	n=$((n + 1)); [ "$n" -lt 20000 ] || break
	sleep 0.01
done
EOS
race() { # race NAME ROUNDS FUNCTIONS...: one contender for each FUNCTIONS
	_name=$1; _rounds=$2; shift 2
	_round=0
	while [ "$_round" -lt "$_rounds" ]; do
		_round=$((_round + 1))
		_sd=$work/$_name.$_round/slots; _res=$work/$_name.$_round/res
		mkdir -p "$_sd/slot-1" "$_res"
		echo "$dead" >"$_sd/slot-1/pid"
		_i=0
		for _fn in "$@"; do
			_i=$((_i + 1))
			sh "$work/contender.sh" "$work/$_fn.sh" "$_sd" "$_i" "$_res" "$#" 2>/dev/null &
		done
		: >"$_res/go"
		wait
		_w=0; for _f in "$_res"/won.*; do [ ! -e "$_f" ] || _w=$((_w + 1)); done
		_h=$(cat "$_sd/slot-1/pid" 2>/dev/null || true)
		# exactly one winner, the slot exists and holds the pid of no other process than a contender
		if [ "$_w" -ne 1 ] || [ -z "$_h" ] || [ "$_h" = "$dead" ]; then echo "  round $_round: winners=$_w pid='$_h'" >&2; return 1; fi
		for _f in "$_sd"/* "$_sd"/slot-1/pid.*; do
			if [ "$_f" != "$_sd/slot-1" ] && [ -e "$_f" ]; then echo "  round $_round: leftover $_f" >&2; return 1; fi
		done
	done
}
if race two 40 new new; then r=0; else r=1; fi
check "a stale slot taken by two contenders at once: exactly one wins (40 rounds)" $r
if race six 40 new new new new new new; then r=0; else r=1; fi
check "a stale slot taken by six contenders at once: exactly one wins (40 rounds)" $r
if race mixed 40 old new old new; then r=0; else r=1; fi
check "a stale slot taken by two runs of an older checkout and two of this one: exactly one wins (40 rounds)" $r

# ---- many runs, two slots: each takes a slot, holds it and gives it back; every third ends without giving it back ------
# usage: run.sh FUNCTIONS DIR RESDIR LEAVE; a holder makes res/in-N: when that is there already, the slot has two holders
cat >"$work/run.sh" <<'EOS'
dir=$2 res=$3 leave=$4
. "$1"
i=0
while :; do
	for n in 1 2; do if take "$n"; then break 2; fi; done
	i=$((i + 1)); [ "$i" -lt 3000 ] || { echo "no slot" >>"$res/bad"; exit 1; }
	sleep 0.02
done
mkdir "$res/in-$n" || echo "slot-$n has two holders" >>"$res/bad"
sleep 0.02
rmdir "$res/in-$n"
echo "$n" >>"$res/taken"
[ "$leave" -eq 1 ] || give "$n"
EOS
churn() { # churn NAME FUNCTIONS...: one queue of 12 runs for each FUNCTIONS, all queues at the same time
	_name=$1; shift
	_sd=$work/$_name/slots; _res=$work/$_name/res
	mkdir -p "$_sd" "$_res"
	for _fn in "$@"; do
		(
			_i=0
			while [ "$_i" -lt 12 ]; do
				_i=$((_i + 1))
				sh "$work/run.sh" "$work/$_fn.sh" "$_sd" "$_res" $((_i % 3 == 0)) 2>/dev/null || true
			done
		) &
	done
	wait
	_n=$(grep -c . "$_res/taken" || true)
	if [ -e "$_res/bad" ] || [ "$_n" -ne $(($# * 12)) ]; then
		echo "  $_n of $(($# * 12)) runs had a slot" >&2; sort "$_res/bad" 2>/dev/null | uniq -c >&2; return 1
	fi
}
if churn all_new new new new new new; then r=0; else r=1; fi
check "60 runs in 5 queues, every third ends without giving its slot back: no slot has two holders" $r
if churn all_mixed old new old new new; then r=0; else r=1; fi
check "the same with 24 runs of an older checkout: no slot has two holders" $r

# ---- a slot of another run, and what a crash leaves ------------------------------------------------------------------
# try DIR: rc = the status of an attempt to take slot-1
try() { rc=0; vm_slot_try "$1" 1 2>/dev/null || rc=$?; }
d=$work/live; mkdir -p "$d/slot-1"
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
try "$d"
unset -f cat
left=0; for f in "$d"/slot-1/pid.*; do [ ! -e "$f" ] || left=$((left + 1)); done
if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ "$(ls -di "$d/slot-1")" = "$ino" ] && [ "$left" -eq 0 ]; then r=0; else r=1; fi
check "a live run that took the slot during the claim keeps it (same dir, same pid, no claim file left)" $r
# release removes only a slot of this shell
vm_slot_release "$d" 1
if [ -f "$d/slot-1/pid" ] && [ "$(command cat "$d/slot-1/pid")" = "$live" ]; then r=0; else r=1; fi
check "release does not remove a slot held by another pid" $r
echo $$ >"$d/slot-1/pid"; vm_slot_release "$d" 1
if [ ! -e "$d/slot-1" ]; then r=0; else r=1; fi
check "release removes the slot whose pid file holds its own pid" $r
sig TERM "$live" || true; wait "$live" 2>/dev/null || true; live=

# a crash after the claim rename: no pid file, pid.N of a dead N holding a dead pid -> taken over
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
try "$d"
if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ] && [ ! -e "$d/slot-1/pid.$dead" ]; then r=0; else r=1; fi
check "a claim file of a dead claimer (crash after the rename) is stale" $r
rm -rf "$d/slot-1"
# a claim in progress (claimer alive) is respected
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.1"
try "$d"
if [ "$rc" -eq 1 ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
check "a claim file of a live claimer is respected" $r
rm -rf "$d/slot-1"
# an empty pid file: left alone while fresh (a taker between its open and its write), stale when a minute old
mkdir -p "$d/slot-1"; : >"$d/slot-1/pid"
try "$d"
if [ "$rc" -eq 1 ] && [ ! -s "$d/slot-1/pid" ]; then r=0; else r=1; fi
check "a fresh empty pid file is not taken" $r
touch -t 200001010000 "$d/slot-1/pid"
try "$d"
if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ]; then r=0; else r=1; fi
check "an empty pid file older than a minute is stale" $r
rm -rf "$d/slot-1"
# a claim file older than a minute is stale although its claimer pid is alive (pid reuse; pid 1 here)
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.1"; touch -t 200001010000 "$d/slot-1/pid.1"
try "$d"
if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ] && [ ! -e "$d/slot-1/pid.1" ]; then r=0; else r=1; fi
check "a claim file older than a minute is stale even when its claimer pid is alive" $r
rm -rf "$d/slot-1"
# every claim file is checked before one is acted on: a dead claimer's file next to a live claimer's recent one
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"; echo "$dead" >"$d/slot-1/pid.1"
try "$d"
if [ "$rc" -eq 1 ] && [ -e "$d/slot-1/pid.$dead" ] && [ -e "$d/slot-1/pid.1" ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
check "a live claimer anywhere among the claim files stops the takeover" $r
rm -rf "$d/slot-1"
# a claim file taken over while its content changed: the live pid it now holds is put back, never deleted
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
sleep 30 & live=$!
cat() {
	command cat "$@"
	if [ "$#" -eq 1 ] && [ "$1" = "$d/slot-1/pid.$dead" ]; then echo "$live" >"$d/slot-1/pid.$dead"; fi
}
try "$d"
unset -f cat
# it goes back under its own name (the claimer's); the next try, seeing a dead claimer and a live pid, gives it back as the pid file
if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid.$dead" 2>/dev/null)" = "$live" ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
try "$d"
if [ "$r" -eq 0 ] && [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ ! -e "$d/slot-1/pid.$dead" ]; then r=0; else r=1; fi
check "a claim file that holds a live pid at the takeover is put back, then given back as the pid file" $r
rm -rf "$d/slot-1"
# a live run L takes the slot while M claims the crashed claimer's file: L's pid survives, M does not hold it
mkdir -p "$d/slot-1"; echo "$dead" >"$d/slot-1/pid.$dead"
cat() {
	command cat "$@"
	if [ "$#" -eq 1 ] && [ "$1" = "$d/slot-1/pid.$dead" ]; then echo "$live" >"$d/slot-1/pid"; fi
}
try "$d"
unset -f cat
left=0; for f in "$d"/slot-1/pid.*; do [ ! -e "$f" ] || left=$((left + 1)); done
if [ "$rc" -eq 1 ] && [ "$(command cat "$d/slot-1/pid" 2>/dev/null)" = "$live" ] && [ "$left" -eq 0 ]; then r=0; else r=1; fi
check "a live run's pid file survives a claim of the crashed claimer's file (one holder only)" $r
sig TERM "$live" || true; wait "$live" 2>/dev/null || true; live=
rm -rf "$d/slot-1"
# an empty slot: left alone while fresh (a taker between mkdir and echo), taken when a minute old
mkdir -p "$d/slot-1"
try "$d"
if [ "$rc" -eq 1 ] && [ ! -e "$d/slot-1/pid" ]; then r=0; else r=1; fi
check "a fresh empty slot is not taken" $r
touch -t 200001010000 "$d/slot-1"
try "$d"
if [ "$rc" -eq 0 ] && [ "$(command cat "$d/slot-1/pid")" = "$$" ]; then r=0; else r=1; fi
check "an empty slot older than a minute (crash between mkdir and the pid file) is taken" $r
rm -rf "$d/slot-1"

# release_all: the slots of this shell, except the one that is named; never one of another run
mkdir -p "$d/slot-1" "$d/slot-2" "$d/slot-3"
echo $$ >"$d/slot-1/pid"; echo $$ >"$d/slot-2/pid"
sleep 60 & live=$!
echo "$live" >"$d/slot-3/pid"
vm_slot_release_all "$d" 1
if [ -e "$d/slot-1/pid" ] && [ ! -e "$d/slot-2" ] && [ "$(cat "$d/slot-3/pid")" = "$live" ]; then r=0; else r=1; fi
vm_slot_release_all "$d"
if [ "$r" -eq 0 ] && [ ! -e "$d/slot-1" ] && [ "$(cat "$d/slot-3/pid")" = "$live" ]; then r=0; else r=1; fi
vm_slot_release_all "$work/no-such-directory" || r=1
check "release_all gives back every slot of this shell but the one that is named, and no other" $r
rm -rf "$d"
# the second slot: another one than the first, and 1 at once when none is free
mkdir -p "$d/slot-2"
echo "$live" >"$d/slot-2/pid"
r=0
if vm_slot_second "$d" 1 || [ -n "$vm_slot" ] || [ -e "$d/slot-1" ]; then r=1; fi
rm -rf "$d/slot-2"
if ! vm_slot_second "$d" 1 || [ "$vm_slot" != 2 ] || [ -e "$d/slot-1" ]; then r=1; fi
check "the second slot is never the first one, and nothing waits for it" $r
rm -rf "$d"

# ---- signals: while a run waits for a slot, and while it holds one ----------------------------------------------------
# a run with traps like those of run-suite.sh. perl gives INT its default back: a shell starts background jobs with INT ignored
cat >"$work/waiter.sh" <<'EOS'
dir=$2 res=$3
vm_slot_who=waiter
. "$1"
trap 'vm_slot_release_all "$dir"' EXIT
trap 'exit 130' INT TERM HUP
: >"$res/waiting"
vm_slot_wait "$dir" || exit 1
: >"$res/held"
while :; do sleep 0.1; done
EOS
waiter() { # waiter DIR RESDIR: started in the background; its pid is wt
	mkdir -p "$2"
	NTFSMAC_SLOT_WAIT=0.2 perl -e '$SIG{INT} = "DEFAULT"; exec @ARGV or exit 127' sh "$work/waiter.sh" "$lib" "$1" "$2" 2>/dev/null &
	wt=$!
}
appears() { # appears FILE...: one of the files is there within 30 s
	_i=0
	while [ "$_i" -lt 600 ]; do
		for _f in "$@"; do [ ! -e "$_f" ] || return 0; done
		_i=$((_i + 1))
		sleep 0.05
	done
	return 1
}
ends() { rc=0; wait "$1" 2>/dev/null || rc=$?; } # ends PID: rc = the exit status of that job
for s in INT TERM HUP; do
	d=$work/sig.$s; mkdir -p "$d/slot-1" "$d/slot-2"
	echo "$live" >"$d/slot-1/pid"; echo "$live" >"$d/slot-2/pid"
	r=0
	waiter "$d" "$work/$s.wait"
	appears "$work/$s.wait/waiting" || r=1
	sleep 0.3
	sig "$s" "$wt" || r=1
	ends "$wt"
	if [ "$rc" -ne 130 ] || [ -e "$work/$s.wait/held" ] || [ "$(cat "$d/slot-1/pid" "$d/slot-2/pid" | sort -u)" != "$live" ]; then r=1; fi
	check "$s while a run waits: it ends with 130, takes no slot and leaves those of the other run" $r
	r=0
	echo "$dead" >"$d/slot-1/pid"
	waiter "$d" "$work/$s.hold"
	appears "$work/$s.hold/held" || r=1
	[ "$(cat "$d/slot-1/pid" 2>/dev/null)" = "$wt" ] || r=1
	sig "$s" "$wt" || r=1
	ends "$wt"
	if [ "$rc" -ne 130 ] || [ -e "$d/slot-1" ] || [ "$(cat "$d/slot-2/pid")" != "$live" ]; then r=1; fi
	check "$s while a run holds a slot: it ends with 130, its slot is free, that of the other run is not" $r
done
# KILL runs no trap: the slot of that run counts as free, and exactly one of the runs that wait for it takes it
d=$work/sig.KILL; mkdir -p "$d/slot-2"
echo "$live" >"$d/slot-2/pid"
r=0
waiter "$d" "$work/kill.1"; w1=$wt
appears "$work/kill.1/held" || r=1
waiter "$d" "$work/kill.2"; w2=$wt
waiter "$d" "$work/kill.3"; w3=$wt
appears "$work/kill.2/waiting" && appears "$work/kill.3/waiting" || r=1
sleep 0.5
if [ -e "$work/kill.2/held" ] || [ -e "$work/kill.3/held" ]; then r=1; fi
sig KILL "$w1" || r=1
ends "$w1"
appears "$work/kill.2/held" "$work/kill.3/held" || r=1
sleep 0.5
if [ -e "$work/kill.2/held" ]; then winner=$w2; else winner=$w3; fi
if [ -e "$work/kill.2/held" ] && [ -e "$work/kill.3/held" ]; then r=1; fi
[ "$(cat "$d/slot-1/pid" 2>/dev/null)" = "$winner" ] || r=1
sig TERM "$w2" || r=1
sig TERM "$w3" || r=1
ends "$w2"
ends "$w3"
if [ -e "$d/slot-1" ] || [ "$(cat "$d/slot-2/pid")" != "$live" ]; then r=1; fi
check "the slot of a killed run is taken by exactly one of two runs that wait" $r
sig TERM "$live" || true; ends "$live"; live=

# ---- a directory in which no slot can be made: both slots look taken for ever, so the wait must not begin -------------
if [ "$(id -u)" -eq 0 ]; then
	echo "SKIP: unwritable slot directory (running as root: every directory can be written)"
else
	d=$work/ro; mkdir -p "$d" "$work/ro.res"; chmod 555 "$d"
	NTFSMAC_SLOT_WAIT=0.2 sh "$work/waiter.sh" "$lib" "$d" "$work/ro.res" 2>"$work/ro.err" & wt=$!
	_i=0
	while kill -0 "$wt" 2>/dev/null && [ "$_i" -lt 600 ]; do _i=$((_i + 1)); sleep 0.05; done
	if [ "$_i" -lt 600 ]; then r=0; else r=1; echo "  it still waits" >&2; sig TERM "$wt" || true; fi
	ends "$wt"
	chmod 755 "$d"
	if [ "$rc" -ne 1 ] || [ -e "$work/ro.res/held" ] || ! grep -q "^waiter: .*$d" "$work/ro.err"; then r=1; echo "  exit $rc: $(cat "$work/ro.err")" >&2; fi
	check "a slot directory that cannot be written: an error that names it, no wait" $r
fi

# ---- EPERM: kill -0 on a live process of another user fails with "Operation not permitted" -------------------
# pid 1 is such a process for a non-root user; ps -p still finds it. As root kill -0 succeeds, so the case is not tested
if [ "$(id -u)" -eq 0 ]; then
	echo "SKIP: EPERM check (running as root: kill -0 1 succeeds)"
else
	d=$work/eperm; mkdir -p "$d/slot-1"
	echo 1 >"$d/slot-1/pid"
	try "$d"
	if [ "$rc" -eq 1 ] && [ "$(cat "$d/slot-1/pid" 2>/dev/null)" = 1 ]; then r=0; else r=1; fi
	check "a holder that kill -0 reports as EPERM (pid 1) counts as alive" $r
fi
if pid_gone 1; then r=1; else r=0; fi; check "pid_gone 1 is false" $r
if pid_gone "$dead"; then r=0; else r=1; fi; check "pid_gone of an exited pid is true" $r

# ---- the default slot directory (T-M7-56): one per user, never under TMPDIR ---------------------------------------
# a cron or launchd job or a tool with its own TMPDIR must see the slots of a Terminal run of the same user
r=0
for f in scripts/test-all.sh vm/macos/run-suite.sh scripts/ci-local.sh scripts/repro-check.sh; do
	n=$(grep -c 'slot_dir=\$(.*vm_slot_default)' "$repo/$f" || true)
	[ "$n" -eq 1 ] || { echo "  $f: takes the default directory $n times from vm_slot_default, not once" >&2; r=1; }
	if grep 'slot_dir=' "$repo/$f" | grep -qE 'TMPDIR|HOME'; then echo "  $f: a line that sets slot_dir has a default of its own" >&2; r=1; fi
done
check "default slot dir: the four scripts take it from vm_slot_default" $r
# slot_default TMPDIR [VAR=VALUE]: the default with HOME=$work/home and nothing else (never the real HOME)
slot_default() (
	unset NTFSMAC_VM_SLOT_DIR NTFSMAC_STATE
	HOME=$work/home TMPDIR=$1
	[ -z "${2:-}" ] || export "${2?}"
	cd "$work" && vm_slot_default
)
a=$(slot_default "$work/t1"); b=$(slot_default "$work/t2")
if [ "$a" = "$work/home/.cache/ntfsmac-vm/slots" ] && [ "$a" = "$b" ]; then r=0; else r=1; fi
check "default slot dir: under HOME, the same for two TMPDIR values" $r
if [ "$(slot_default "$work/t1" "NTFSMAC_VM_SLOT_DIR=$work/explicit")" = "$work/explicit" ] &&
	[ "$(slot_default "$work/t1" "NTFSMAC_STATE=$work/st")" = "$work/st/slots" ]; then r=0; else r=1; fi
check "default slot dir: NTFSMAC_VM_SLOT_DIR wins, then NTFSMAC_STATE" $r
b=$(cd "$work" && pwd)
if [ "$(slot_default "$work/t1" NTFSMAC_VM_SLOT_DIR=rel/slots)" = "$b/rel/slots" ] &&
	[ "$(slot_default "$work/t1" NTFSMAC_STATE=rel)" = "$b/rel/slots" ]; then r=0; else r=1; fi
check "default slot dir: a relative one is made absolute" $r
# no HOME, NTFSMAC_STATE or NTFSMAC_VM_SLOT_DIR: a usage error that names --slot-dir, before anything runs
r=0
for c in "scripts/test-all.sh --env B --dry-run" "vm/macos/run-suite.sh --dry-run" "scripts/ci-local.sh --dry-run" scripts/repro-check.sh; do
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

# ---- tart.sh exists: yes, no, or not known, never "no" for a list that failed (T-M7-128) ------------------------------
tart_exists() { # tart_exists VAR=VALUE...: tart.sh exists t1 with the stub settings given, and a state directory that is not there
	rm -f "$work/tart.log" "$work/lists"
	: >"$work/tart.log"
	rc=0
	env "$@" STUB_DIR="$work" NTFSMAC_STATE="$work/nostate" bash "$work/vm/tart.sh" exists t1 >"$work/tout" 2>"$work/terr" || rc=$?
	lists=$(grep -c '^list' "$work/tart.log" || true)
}
tart_exists STUB_LIST=ntfsmac-t1
if [ "$rc" -eq 0 ] && [ "$lists" -eq 1 ] && [ ! -s "$work/tout" ] && [ ! -s "$work/terr" ]; then r=0; else r=1; fi
check "tart exists: a VM of the list: exit 0" $r
tart_exists STUB_LIST=ntfsmac-t11
if [ "$rc" -eq 3 ] && [ "$lists" -eq 1 ]; then r=0; else r=1; fi
check "tart exists: a list without the VM: exit 3, one list call" $r
tart_exists STUB_LIST_FAILS=1 STUB_LIST=ntfsmac-t1
if [ "$rc" -eq 0 ] && [ "$lists" -eq 2 ]; then r=0; else r=1; fi
check "tart exists: a list that fails once and then has the VM: exit 0" $r
tart_exists STUB_LIST_FAILS=1 STUB_LIST=ntfsmac-other
if [ "$rc" -eq 3 ] && [ "$lists" -eq 2 ]; then r=0; else r=1; fi
check "tart exists: a list that fails once and then does not have the VM: exit 3" $r
tart_exists STUB_LIST_FAILS=all
if [ "$rc" -eq 1 ] && [ "$lists" -eq 5 ] && grep -q 'tart list failed: stub: list failed' "$work/terr"; then r=0; else r=1; fi
check "tart exists: a list that always fails: exit 1 with the error text, asked 5 times" $r
if [ ! -e "$work/nostate" ] && ! grep -qv '^list' "$work/tart.log"; then r=0; else r=1; fi
check "tart exists: it only reads: no state directory, no other call of tart" $r

# the stage package of ci-local.sh asks with it: a list that failed is reported as such, and nothing is built
sed -n '/^	package_stage() {$/,/^	}$/p' "$repo/scripts/ci-local.sh" >"$work/package.sh"
package() { # package VAR=VALUE...: package_stage with the stub settings given; what follows its checks fails the test
	rm -f "$work/lists" "$work/slot-taken"
	rc=0
	# shellcheck disable=SC2016 # expanded by the sh that runs it
	env "$@" STUB_DIR="$work" sh -eu -c 'root=$1 here=$1/scripts tart_sh=$2/vm/tart.sh allow_dirty=0
		. "$root/scripts/lib/preflight.sh"; [ ! -e "$root/scripts/lib/deps.sh" ] || . "$root/scripts/lib/deps.sh"; . "$2/package.sh"
		take_slot() { : >"$STUB_DIR/slot-taken"; return 1; }
		package_stage' sh "$repo" "$work" >"$work/tout" 2>&1 || rc=$?
}
package STUB_LIST_FAILS=all
if [ "$rc" -eq 1 ] && grep -q '^package: cannot tell if the VM ntfsmac-golden exists: .*tart list failed' "$work/tout" &&
	! grep -q 'does not exist' "$work/tout" && [ ! -e "$work/slot-taken" ]; then r=0; else r=1; cat "$work/tout" >&2; fi
check "the stage package: a list that always fails is reported as a list that failed" $r
package STUB_LIST=ntfsmac-other
if [ "$rc" -eq 1 ] && grep -qx 'package: the VM ntfsmac-golden does not exist' "$work/tout"; then r=0; else r=1; cat "$work/tout" >&2; fi
check "the stage package: a list without the golden VM" $r
package STUB_LIST_FAILS=1 STUB_LIST=ntfsmac-golden
if [ "$rc" -eq 1 ] && ! grep -q 'golden' "$work/tout"; then r=0; else r=1; cat "$work/tout" >&2; fi
check "the stage package: one list that failed does not end it" $r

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
