#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The Environment B side of scripts/test-all.sh (T-M5-01): every suite that needs the macOS VM,
# in order. Each guest is a disposable clone of the golden VM, made, used and deleted by the
# script that owns it (tests/harness/run-env-b.sh, tests/integration/daemon/dmn_all.sh, a stress
# entry point), so this script reuses them and duplicates none of their VM handling. The golden
# VMs (ntfsmac-golden, ntfsmac-golden-finder) are only cloned, never started or changed. Nothing
# is mounted on the host; every NTFS mount is inside a guest or the Linux container.
#
# Stages (all recorded in WORK/stages.tsv, the format tests/harness/report.py aggregate reads):
#   guest-build  vm/macos/guest-build.sh: ONE clone that builds NTFS-3G and compiles every cc line of the VM
#                scripts (tests/integration/daemon/*_vm.sh) in the guest, so a missing header or a link
#                error fails in minutes; a failure skips every later stage. Full runs only (not --quick, --cases).
#   integration  tests/harness/run-env-b.sh: the harness cases of env B, run in the guest
#   compat       tests/harness/run-env-b.sh --orchestrate: the cases of env host that drive the guest
#                and the Linux container (C-REF-*, I-BIG-COMP-01, I-NAME-U22, I-XATTR-09)
#   daemon       tests/integration/daemon/dmn_all.sh: the I-DMN-* drivers, attach and Finder suites (it is given
#                --lane-slot-dir, or --lanes 1 with --lanes 1 here; NTFSMAC_DMN_SHARE=0 gives its old one-guest-each order)
#   stress-NAME  tests/stress/NAME/run.sh for every entry point registered for B
#                (scripts/test-all.sh --list-stress B)
#
# Lanes (default 2, --lanes 1 gives the old strictly sequential order): after guest-build the stages run in two
# lanes, each lane one guest at a time, so at most TWO guests exist (each lane holds one VM slot):
#     phase 1  guest-build                             (alone)
#     phase 2  integration, compat   ||   daemon       (2104 s || 2779 s on 2026-12-16 at fc2d047)
#     phase 3  stress-soak           ||   stress-kill, stress-leaks
#     phase 4  stress-parallel       ||   stress-disconnect
#     phase 5  any other registered stress entry, alone
# Soak and parallel are the heavy suites and never run together; each shares the host with a lighter one, and
# kill and disconnect (deadline driven) are never together either. Each stage has its own guest (name with the
# PID of its own script), its own log and artifacts directory; stages.tsv is written in plan order, not in
# completion order. A failing stage never stops the other lane; guest-build failing skips both. When the
# second VM slot is not free (another run holds it) the phase runs its lanes one after the other, never waiting
# for the slot (two runs waiting for each other's slot could never finish). INT/TERM stop every stage of
# both lanes and delete every guest.
#
# Time limits: a stage that does not end in its limit is stopped as on a signal (TERM to its whole process tree, so that
# its own traps delete its guest; KILL after NTFSMAC_TERM_WAIT seconds, default 300; then a guest or a slot that is left
# is removed) and recorded as failed with the note "time limit of N s"; the other lane and the later stages go on. Only a
# guest that is named after a process of the stage, is of a kind that the stage makes and was not there when the stage
# started is deleted, and none whose number a process of somebody else has got since. The defaults are
# about three times the longest measured time and at least 900 s (docs/TEST_STRATEGY.md section 9), and above the limit
# that a stress suite has itself, so that its own message and clean-up come first. To change some of them (the note of
# such a stage says so):
#   NTFSMAC_STAGE_LIMITS="daemon=10000,stress-soak=6000"   (stage=seconds, comma-separated)
#
# Usage: vm/macos/run-suite.sh --work DIR [--quick] [--cases GLOB] [--fixtures DIR] [--lanes 1|2]
#                              [--no-guest-build] [--slot-dir DIR] [--dry-run]
#   --work DIR      work directory: stages.tsv, logs/, results/ (harness result files and evidence),
#                   artifacts/<stage>/, and suite.rc (this script's exit status)
#   --quick         only the harness cases of env B (default I-INT-*); no compat, daemon or stress
#   --cases GLOB    comma-separated case ids or fnmatch patterns for the two harness stages; daemon
#                   and stress stages are then skipped
#   --fixtures DIR  the image files for the daemon suites (tests/fixtures/gen/*.sh --export DIR);
#                   without it the daemon stage is skipped
#   --slot-dir DIR  directory of the VM slot locks: slot-N is taken with mkdir for the whole run
#                   (a `pid` file names the holder; a lock whose holder is gone is removed). The
#                   slots are those of NTFSMAC_VM_SLOTS (default "1 2"). Default directory:
#                   $NTFSMAC_VM_SLOT_DIR, else $NTFSMAC_STATE/slots, else ~/.cache/ntfsmac-vm/slots (one per
#                   user whatever TMPDIR is; two users on one machine do not see each other's slots).
#   --lanes N       1: every stage one after the other in plan order (debugging, timing comparisons);
#                   2 (default, or NTFSMAC_LANES): two lanes as above; only full runs use the second lane
#   --no-guest-build  do not run the guest-build stage
#   --dry-run       print the stage plan and exit
# A failed read-only check (tart, ntfsmac-golden, docker) records the stage vm-preflight as failed and
# every other stage as skipped. A harness case selection that cannot be resolved (run.py --list fails)
# fails its stage; it is never turned into a skip.
# Exit: 0 every stage passed or was skipped, 1 a stage failed, 2 setup error.
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$here/../.." && pwd)
py=${PYTHON:-python3}

die() {
	printf 'run-suite: %s\n' "$1" >&2
	exit 2
}

work=
quick=0
cases=
fixtures=
guest_build=1
slot_dir=
dry=0
lanes=${NTFSMAC_LANES:-2}
while [ $# -gt 0 ]; do
	case $1 in
	--work) [ $# -ge 2 ] || die "--work needs a directory"; work=$2; shift ;;
	--quick) quick=1 ;;
	--cases) [ $# -ge 2 ] || die "--cases needs a pattern"; cases=$2; shift ;;
	--fixtures) [ $# -ge 2 ] || die "--fixtures needs a directory"; fixtures=$2; shift ;;
	--slot-dir) [ $# -ge 2 ] || die "--slot-dir needs a directory"; slot_dir=$2; shift ;;
	--lanes) [ $# -ge 2 ] || die "--lanes needs 1 or 2"; lanes=$2; shift ;;
	--no-guest-build) guest_build=0 ;;
	--dry-run) dry=1 ;;
	-h | --help) sed -n '4,/^set -eu$/p' "$0" | sed '$d' | sed 's/^# \{0,1\}//'; exit 0 ;;
	*) die "unknown option: $1" ;;
	esac
	shift
done
case $lanes in 1 | 2) ;; *) die "--lanes (or NTFSMAC_LANES) must be 1 or 2, not $lanes" ;; esac
[ "$dry" -eq 1 ] || [ -n "$work" ] || die "--work is required"
case $work in '' | /*) ;; *) work=$(pwd)/$work ;; esac
case $fixtures in '' | /*) ;; *) fixtures=$(pwd)/$fixtures ;; esac
if [ -z "$slot_dir" ]; then
	[ -n "${NTFSMAC_VM_SLOT_DIR:-}${NTFSMAC_STATE:-}${HOME:-}" ] || die "the default VM slot directory needs HOME (or NTFSMAC_STATE): set it, or pass --slot-dir DIR"
	slot_dir=${NTFSMAC_VM_SLOT_DIR:-${NTFSMAC_STATE:-$HOME/.cache/ntfsmac-vm}/slots}
fi
case $slot_dir in /*) ;; *) slot_dir=$(pwd)/$slot_dir ;; esac

n_stage=0
failed=0
slot=
slot2=
blocked=
stg_wd=   # the PID of the time limit of the stage that this shell waits for
ph_conc=0 # 1 while the lanes of a phase run at the same time: their console output is only start and end lines
lane_tag=
terminating=0 # a signal was handled
waiting=0     # 1 while this shell waits for a stage or for the lanes: the stage or phase then records and exits itself

# ---- slot locks (same protocol as dmn_all.sh and scripts/ci-local.sh) ----------------------------------
# pid_gone PID: 0 when no process has that pid. kill -0 alone would call a live process of another user dead
# (EPERM), so ps -p is asked too: a process is gone only when both fail.
pid_gone() {
	case $1 in '' | *[!0-9]*) return 0 ;; esac
	kill -0 "$1" 2>/dev/null && return 1
	ps -p "$1" >/dev/null 2>&1 && return 1
	return 0
}
# grab_slot_claim SRC PID: take over a stale slot of dir gs_d by claiming its pid file SRC (the slot dir itself never
# moves, so the number of slots can never be exceeded): rename SRC to pid.$$ (atomic, one contender wins), check it
# still holds the stale PID, then create the pid file (noclobber: it must not exist). A file whose content is not the
# stale PID (a live run's pid) is never deleted: it is put back, or left where it is.
grab_slot_claim() {
	mv "$1" "$gs_d/pid.$$" 2>/dev/null || return 1
	gs_x=$(cat "$gs_d/pid.$$" 2>/dev/null || true)
	if [ "$gs_x" = "$2" ]; then
		if (set -C; echo $$ >"$gs_d/pid") 2>/dev/null; then
			rm -f "$gs_d/pid.$$"
			return 0
		fi
		rm -f "$gs_d/pid.$$" # the stale content only; somebody else has created the pid file
		return 1
	fi
	[ -e "$1" ] || mv "$gs_d/pid.$$" "$1" 2>/dev/null || true
	return 1
}
# grab_slot N: take slot-N when it is free or its holder is gone; 0 on success, 1 when someone else holds it.
# Stale: the pid file names a dead process, or is empty and more than a minute old (a crash between its creation
# and its write); or there is no pid file and a pid.N claim file of a dead claimer N, or more than a minute old (a
# crash after the rename; N may be a reused pid) holding a dead pid; or an empty slot more than a minute old (a
# crash between mkdir and the pid file).
grab_slot() {
	gs_d=$slot_dir/slot-$1
	if mkdir "$gs_d" 2>/dev/null; then
		echo $$ >"$gs_d/pid"
		return 0
	fi
	if [ -e "$gs_d/pid" ]; then
		gs_p=$(cat "$gs_d/pid" 2>/dev/null || true)
		if [ -n "$gs_p" ]; then
			pid_gone "$gs_p" || return 1
		else
			[ -n "$(find "$gs_d/pid" -mmin +1 2>/dev/null)" ] || return 1
		fi
		grab_slot_claim "$gs_d/pid" "$gs_p" || return 1
		echo "run-suite: removed the stale slot-$1 (holder '$gs_p' is gone)" >&2
		return 0
	fi
	gs_k=
	for gs_c in "$gs_d"/pid.*; do
		[ -f "$gs_c" ] || continue
		gs_k=1
		# a claim in progress (its claimer is alive and the file is recent): leave the slot alone
		if ! pid_gone "${gs_c##*/pid.}" && [ -z "$(find "$gs_c" -mmin +1 2>/dev/null)" ]; then
			return 1
		fi
	done
	for gs_c in "$gs_d"/pid.*; do
		[ -f "$gs_c" ] || continue
		gs_p=$(cat "$gs_c" 2>/dev/null || true)
		if [ -n "$gs_p" ] && pid_gone "$gs_p"; then
			grab_slot_claim "$gs_c" "$gs_p" || return 1
			echo "run-suite: removed the stale slot-$1 (claim of a gone run, holder $gs_p is gone)" >&2
			return 0
		fi
		# the claimer died holding a live pid: give the pid file back
		[ ! -e "$gs_d/pid" ] && mv "$gs_c" "$gs_d/pid" 2>/dev/null || true
		return 1
	done
	[ -z "$gs_k" ] || return 1
	# an empty slot that is more than a minute old
	[ -n "$(find "$gs_d" -maxdepth 0 -mmin +1 2>/dev/null)" ] || return 1
	(set -C; echo $$ >"$gs_d/pid") 2>/dev/null || return 1
	echo "run-suite: took the abandoned slot-$1 (no pid file)" >&2
	return 0
}
# release_one N: give slot-N back, but only when its pid file holds this shell's pid
release_one() {
	[ "$(cat "$slot_dir/slot-$1/pid" 2>/dev/null || true)" = "$$" ] || return 0
	rm -f "$slot_dir/slot-$1/pid"
	rmdir "$slot_dir/slot-$1" 2>/dev/null || true
}
# take_slot: wait for a first slot (the run holds it from the preflight to the end)
take_slot() {
	mkdir -p "$slot_dir"
	while [ -z "$slot" ]; do
		for ts_s in ${NTFSMAC_VM_SLOTS:-1 2}; do
			if grab_slot "$ts_s"; then
				slot=$ts_s
				break
			fi
		done
		[ -n "$slot" ] || sleep "${NTFSMAC_SLOT_WAIT:-30}"
		[ "$terminating" -eq 0 ] || exit 130
	done
	echo "run-suite: holding slot-$slot in $slot_dir" >&2
}
# try_second_slot: the slot of the second lane. NEVER waits: two runs that each hold one slot and wait for another
# would never finish. 0 when this run holds a second slot now, 1 when it does not (the lanes then run one after the other)
try_second_slot() {
	[ -z "$slot2" ] || return 0
	for t2_s in ${NTFSMAC_VM_SLOTS:-1 2}; do
		[ "$t2_s" != "$slot" ] || continue
		if grab_slot "$t2_s"; then
			slot2=$t2_s
			echo "run-suite: holding slot-$slot2 as well (second lane) in $slot_dir" >&2
			return 0
		fi
	done
	return 1
}
release_second_slot() {
	[ -z "$slot2" ] || release_one "$slot2"
	slot2=
}
release_slot() {
	release_second_slot
	[ -z "$slot" ] || release_one "$slot"
	slot=
}

# ---- records: one file per stage, merged into stages.tsv in plan order --------------------------------
# Lanes run in subshells, so a stage cannot append to the shared stages.tsv in completion order (and its
# variables are lost): record() writes rec/NAME.tsv and flush_records() appends the files in the order of
# plan_names (then any other name), sets failed when a stage failed, and removes them.
plan_names=
flush_records() {
	[ -d "$work/rec" ] || return 0
	for fl_n in $plan_names; do
		fl_f=$work/rec/$fl_n.tsv
		[ -f "$fl_f" ] || continue
		cat "$fl_f" >>"$work/stages.tsv"
		rm -f "$fl_f"
	done
	for fl_f in "$work"/rec/*.tsv; do
		[ -f "$fl_f" ] || continue
		cat "$fl_f" >>"$work/stages.tsv"
		rm -f "$fl_f"
	done
	if awk -F '\t' '$2 == "fail" { f = 1 } END { exit !f }' "$work/stages.tsv"; then failed=1; fi
}

record() { # NAME STATUS SECONDS NOTE [LOG]
	rc_note=$(printf '%s' "$4" | tr '\t\n' '  ')
	printf '%s\t%s\t%s\t%s\t%s\n' "$1" "$2" "$3" "$rc_note" "${5:-}" >>"$work/rec/$1.tsv"
}

# ---- stopping stages (a signal: every stage; a time limit: one stage) -----------------------------------------
# A process is named by its ID here, PID@START-TIME: a stage gets up to NTFSMAC_TERM_WAIT seconds to stop, and under load the
# PIDs of this Mac come round again in less than two minutes. A PID alone could then be a process of somebody else.
# procs: pr_table = one line "ID PARENT-PID" for every process, all of one moment. A process whose start time cannot be read
# has no line, so it is never stopped. 1 when there is no list at all.
procs() {
	if command -v ps >/dev/null 2>&1; then
		pr_table=$(LC_ALL=C TZ=UTC0 ps -axo pid=,ppid=,lstart= 2>/dev/null | awk 'NF == 7 { print $1 "@" $4 $5 "_" $6 "_" $7, $2 }')
	else # Linux without ps: the container that runs the unit tests of this script
		pr_table=$(cat /proc/[0-9]*/stat 2>/dev/null | sed 's/^\([0-9]*\) (.*) /\1 /' | awk 'NF > 20 { print $1 "@" $21, $3 }')
	fi
	[ -n "$pr_table" ]
}
# procs_try: procs, asked up to 5 times one second apart
procs_try() {
	pt_i=1
	until procs; do
		[ "$pt_i" -lt 5 ] || return 1
		sleep 1
		pt_i=$((pt_i + 1))
	done
}
# id_of PID: id_out = the ID of the process that has this PID in pr_table, empty when there is none
id_of() { id_out=$(printf '%s\n' "$pr_table" | awk -v p="$1@" 'index($1, p) == 1 { print $1; exit }'); }
# pids_of ID...: pi_out = their PIDs
pids_of() {
	pi_out=
	for pi_i in "$@"; do pi_out="$pi_out ${pi_i%%@*}"; done
}
# living ID...: lv_out = those of the processes that are in pr_table: the same process, not one that has got its PID
living() {
	lv_out=$(printf '%s\n' "$pr_table" | awk -v want="$*" '
		BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) own[w[i]] = 1 }
		$1 in own { printf "%s ", $1 }')
}
# tree_of ID...: tree_all = those of the processes that are in pr_table, and all their descendants there
tree_of() {
	tree_all=$(printf '%s\n' "$pr_table" | awk -v want="$*" '
		BEGIN { n = split(want, w, " "); for (i = 1; i <= n; i++) own[w[i]] = 1 }
		{ id[NR] = $1; parent[NR] = $2; pid[NR] = $1; sub(/@.*/, "", pid[NR]); if ($1 in own) tree[pid[NR]] = 1 }
		END {
			do {
				more = 0
				for (i = 1; i <= NR; i++) if (!(pid[i] in tree) && (parent[i] in tree)) { tree[pid[i]] = 1; more = 1 }
			} while (more)
			for (i = 1; i <= NR; i++) if (pid[i] in tree) printf "%s ", id[i]
		}')
}
# gone_wait SECONDS ID...: 0 when none of the processes is alive any more, 1 after SECONDS
gone_wait() {
	gw_max=$1
	shift
	pids_of "$@"
	gw_i=0
	while [ "$gw_i" -lt "$gw_max" ]; do
		gw_any=0
		for gw_p in $pi_out; do
			if kill -0 "$gw_p" 2>/dev/null; then
				gw_any=1
				break
			fi
		done
		[ "$gw_any" -eq 1 ] || return 0
		# there is a process with one of the PIDs: is it still the same one?
		if procs; then
			living "$@"
			[ -n "$lv_out" ] || return 0
		fi
		sleep 1
		gw_i=$((gw_i + 1))
	done
	return 1
}
# list_guests: lg_out = the names of all VMs. A failed list is asked again, up to 5 times one second apart; 1 when it never
# answers. It runs outside the time limit of a stage, so it has one of its own.
list_guests() {
	lg_i=1
	until lg_out=$(perl -e 'alarm shift; exec @ARGV or exit 127' 30 tart list --quiet 2>/dev/null); do
		[ "$lg_i" -lt 5 ] || return 1
		sleep 1
		lg_i=$((lg_i + 1))
	done
}
# kinds_of NAME: ki_out = the kinds of guest that the scripts of a stage make, as in ntfsmac-KIND-PID (a pattern of grep -E).
# The test ci.time_limits compares this list with the scripts.
kinds_of() {
	case $1 in
	guest-build) ki_out=gbuild ;;
	integration | compat) ki_out=harness ;;
	daemon) ki_out='dmn|spawn|sandbox|errwatch|journal|xpc|m408|m416|share[0-9]+' ;;
	stress-disconnect) ki_out=disc ;;
	stress-kill) ki_out='kill' ;;
	stress-leaks) ki_out=leaks ;;
	stress-parallel) ki_out=par ;;
	stress-soak) ki_out=soak ;;
	*) ki_out='[a-z0-9-]+' ;; # a stage that is not in this list yet
	esac
}
# left NAME TEXT: a guest or a process of the stage may be left: for the console and for the note of the stage
left() {
	echo "run-suite: WARNING: $2" >&2
	echo "$2" >>"$work/left/$1"
}
# sweep_clones NAME ID...: delete the guests that these processes of the stage made (every script names its guest after its
# own PID) and left: a last resort when a script was killed before its own cleanup ran. Golden VMs never match. PIDs are used
# again, so a guest with one of the numbers can be somebody else's. It is not deleted
# - when it was there before the stage started (guests/NAME; without that list nothing is deleted), or
# - when the number belongs to another process now: the guest can be the one that this process works with.
# What this cannot see: a guest of the same kind that a script of somebody else made after the stage had started and kept
# (--keep), when that script has ended and had the PID of a process of the stage.
sweep_clones() {
	command -v tart >/dev/null 2>&1 || return 0
	sw_name=$1
	shift
	[ $# -gt 0 ] || return 0
	kinds_of "$sw_name"
	pids_of "$@"
	if [ ! -f "$work/guests/$sw_name" ]; then
		left "$sw_name" "a guest may be left: the guests at the start of the stage are not known (PID$pi_out)"
		return 0
	fi
	if ! list_guests; then
		left "$sw_name" "a guest may be left: tart list failed (PID$pi_out)"
		return 0
	fi
	for sw_i in "$@"; do
		sw_p=${sw_i%%@*}
		for sw_v in $(printf '%s\n' "$lg_out" | grep -E "^ntfsmac-[a-z0-9-]+-$sw_p\$" | grep -v golden || true); do
			if grep -qxF -- "$sw_v" "$work/guests/$sw_name"; then
				echo "run-suite: the guest $sw_v was there before this stage: it is left alone" >&2
				continue
			fi
			if ! printf '%s\n' "$sw_v" | grep -qE "^ntfsmac-($ki_out)-$sw_p\$"; then
				left "$sw_name" "the guest $sw_v is left alone: this stage makes no guest of that kind"
				continue
			fi
			# asked again for each guest: deleting one takes up to some minutes
			if ! procs_try; then
				left "$sw_name" "the guest $sw_v may be left: the list of processes cannot be read"
				continue
			fi
			id_of "$sw_p"
			# a process that has the PID but no line in the table (its start time cannot be read) can be somebody else's too
			if [ "$id_out" != "$sw_i" ] && { [ -n "$id_out" ] || ! pid_gone "$sw_p"; }; then
				left "$sw_name" "the guest $sw_v is left alone: its number is that of a process that is not of this stage"
				continue
			fi
			echo "run-suite: deleting the guest $sw_v that its script left behind" >&2
			perl -e 'alarm shift; exec @ARGV or exit 127' 240 bash "$here/tart.sh" delete "$sw_v" >&2 ||
				left "$sw_name" "the guest $sw_v may be left: it could not be deleted"
		done
	done
}
# drop_slots PID...: give back the slots that those processes held and could not release (dmn_all.sh takes one of its own). A
# PID that somebody else has got since counts as alive, as everywhere in the slot protocol: that slot is free when it ends.
drop_slots() {
	for ds_s in ${NTFSMAC_VM_SLOTS:-1 2}; do
		ds_h=$(cat "$slot_dir/slot-$ds_s/pid" 2>/dev/null || true)
		for ds_p in "$@"; do
			# taken over as any stale slot, which is atomic, then released
			if [ "$ds_h" = "$ds_p" ] && pid_gone "$ds_p" && grab_slot "$ds_s"; then release_one "$ds_s"; fi
		done
	done
}
# claim_end NAME: 0 for the first that asks. A stage is ended once: by its own end, its time limit or a signal. A second TERM
# would break off the clean-up that the first one began, and a stage that has ended must not be stopped.
claim_end() { mkdir "$work/end/$1" 2>/dev/null; }
# term_stage NAME: TERM to the command of the stage and all its descendants (their own traps delete their guests); their IDs
# go to tree/NAME. 1 when the stage has no command yet, is not ours to end, or the list of processes cannot be read.
term_stage() {
	[ -s "$work/pid/$1" ] && [ ! -d "$work/end/$1" ] || return 1
	procs_try || { echo "run-suite: WARNING: the list of processes cannot be read: stage $1 is not stopped" >&2; return 1; }
	claim_end "$1" || return 1
	tree_all=
	# a command that has ended (its status is there) has no processes
	[ -e "$work/rc/$1" ] || tree_of "$(cat "$work/pid/$1")"
	echo "$tree_all" >"$work/tree/$1"
	# shellcheck disable=SC2086
	pids_of $tree_all
	# shellcheck disable=SC2086
	kill -TERM $pi_out 2>/dev/null || true
}
# finish_stages NAME...: wait for the processes of these stages (after term_stage) to be gone, KILL those that are not, then
# remove the guests and the slots that they left
finish_stages() {
	fs_all=
	for fs_n in "$@"; do fs_all="$fs_all $(cat "$work/tree/$fs_n")"; done
	# shellcheck disable=SC2086
	if ! gone_wait "${NTFSMAC_TERM_WAIT:-300}" $fs_all; then
		echo "run-suite: a stage did not stop in ${NTFSMAC_TERM_WAIT:-300} s: killing it" >&2
		fs_all=
		for fs_n in "$@"; do
			fs_old=$(cat "$work/tree/$fs_n")
			if procs_try; then
				# with what they started since the TERM: a clean-up that hangs must not go on next to the one below
				# shellcheck disable=SC2086
				tree_of $fs_old
				# shellcheck disable=SC2086
				pids_of $tree_all
				# shellcheck disable=SC2086
				kill -KILL $pi_out 2>/dev/null || true
				echo "$fs_old $tree_all" | tr -s ' ' '\n' | sort -u >"$work/tree/$fs_n"
			else
				left "$fs_n" "processes may be left: the list of processes cannot be read, nothing was killed"
			fi
			fs_all="$fs_all $(cat "$work/tree/$fs_n")"
		done
		# shellcheck disable=SC2086
		gone_wait 10 $fs_all || true
	fi
	for fs_n in "$@"; do
		# shellcheck disable=SC2046
		sweep_clones "$fs_n" $(cat "$work/tree/$fs_n")
	done
	# shellcheck disable=SC2086
	pids_of $fs_all
	# shellcheck disable=SC2086
	drop_slots $pi_out
}
# stop_stages: end every running stage, and only then return; the lane subshells see the stop file and start nothing more
stop_stages() {
	: >"$work/stop"
	ss_names=
	for ss_round in 1 2; do
		for ss_f in "$work"/pid/*; do
			[ -f "$ss_f" ] || continue
			if term_stage "${ss_f##*/}"; then ss_names="$ss_names ${ss_f##*/}"; fi
		done
		# a stage that was starting while the first round looked is found by the second
		[ "$ss_round" -eq 2 ] || sleep 1
	done
	# shellcheck disable=SC2086
	finish_stages $ss_names
	# the time limit of a stage of this shell ends too (it ignores this while it stops the stage: then it is waited for)
	[ -z "$stg_wd" ] || kill -TERM "$stg_wd" 2>/dev/null || true
	wait || true
	stg_wd=
}
# stage_limit NAME SECONDS PID: the time limit of a stage; runs in the background of stage(), which ends it with TERM. PID is
# the background job of the stage. Short sleeps, because the one that runs outlives this shell when it is ended; and the
# claim is looked at after each, because a TERM that comes before this subshell has reset the traps would be lost.
stage_limit() {
	sl_job=
	if procs_try; then
		id_of "$3"
		sl_job=$id_out
	fi
	sl_i=0
	while [ "$sl_i" -lt "$2" ] || [ ! -s "$work/pid/$1" ]; do
		[ ! -d "$work/end/$1" ] || return 0
		sl_n=$(($2 - sl_i))
		[ "$sl_n" -le 5 ] || sl_n=5
		[ "$sl_n" -ge 1 ] || sl_n=1
		sleep "$sl_n" >/dev/null 2>&1 || true
		sl_i=$((sl_i + sl_n))
	done
	trap '' INT TERM HUP
	until term_stage "$1"; do
		[ ! -d "$work/end/$1" ] || return 0
		# after a signal nobody claims the end of a stage that could not be stopped, and the signal handler waits for this
		# subshell: it ends when the command has ended
		if [ -e "$work/stop" ] && [ -e "$work/rc/$1" ]; then return 0; fi
		sleep 5
	done
	echo "time limit of $2 s" >"$work/limit/$1"
	echo "run-suite: stage $1 did not end in its time limit of $2 s: stopping it" >&2
	finish_stages "$1"
	# a process that left the tree before (its parent ended) can still hold the output of the stage: then its filter never ends
	if [ -n "$sl_job" ] && ! gone_wait 5 "$sl_job" && procs_try; then
		tree_of "$sl_job"
		# shellcheck disable=SC2086
		pids_of $tree_all
		# shellcheck disable=SC2086
		kill -KILL $pi_out 2>/dev/null || true
	fi
}

on_exit() {
	oe_rc=$?
	trap '' INT TERM HUP
	[ "$dry" -eq 1 ] || flush_records
	release_slot
	[ "$dry" -eq 1 ] || echo "$oe_rc" >"$work/suite.rc"
}
# The signal is handled at once (stages run in the background, see stage()): every stage is stopped and gone before
# this returns. A stage or phase that was waiting then records its failure and exits 130 itself; anywhere else exit now.
on_signal() {
	trap '' INT TERM HUP
	terminating=1
	echo "run-suite: stopping every stage of both lanes and deleting their guests" >&2
	if [ "$dry" -eq 0 ]; then stop_stages; fi
	[ "$waiting" -eq 1 ] || exit 130
}
trap on_exit EXIT
trap on_signal INT TERM HUP

# ---- stage machinery (same stages.tsv format as scripts/test-all.sh) -----------------------------
skip() { # NAME DESCRIPTION NOTE
	n_stage=$((n_stage + 1))
	if [ "$dry" -eq 1 ]; then
		printf '%2d  %-22s %s  [%s]\n' "$n_stage" "$1" "$2" "$3"
		return 0
	fi
	printf '\n== stage %s: skipped (%s) ==\n' "$1" "$3" >&2
	record "$1" skip 0 "$3" ""
}

fail_stage() { # NAME NOTE: a stage that could not even start
	n_stage=$((n_stage + 1))
	printf '\n== stage %s: FAILED (%s) ==\n' "$1" "$2" >&2
	record "$1" fail 0 "$2" ""
	failed=1
}

# stage_block CMD...: runs in the background of the stage: the command's ID (see procs) and exit status go to files (the ID
# is how a signal finds the command, see stop_stages)
stage_block() {
	"$@" 2>&1 </dev/null &
	sb_pid=$!
	# it is not reaped before the wait below, so it is in the list even when it has ended
	id_out=
	if procs_try; then id_of "$sb_pid"; fi
	echo "${id_out:-$sb_pid@}" >"$stg_pidf"
	# a signal that came before the pid file existed has not seen this command: stop it here
	if [ -e "$work/stop" ]; then kill -TERM "$sb_pid" 2>/dev/null || true; fi
	sb_rc=0
	wait "$sb_pid" || sb_rc=$?
	echo "$sb_rc" >"$stg_rcf"
}

# limit_of NAME: lo_s = the time limit of a stage in seconds (the measured times and the reasons: docs/TEST_STRATEGY.md section
# 9); lo_note = a text for the note of the stage when NTFSMAC_STAGE_LIMITS has changed it, so that such a run can be recognised
limit_of() {
	lo_set=$(printf '%s\n' "${NTFSMAC_STAGE_LIMITS:-}" | tr ',' '\n' | sed -n "s/^$1=//p" | tail -n 1)
	lo_note=
	case $1 in
	integration) lo_s=5700 ;; # longest 1873 s; above the limit of the harness run in it (tests/harness/run.py)
	daemon) lo_s=8400 ;;      # longest 2779 s
	guest-build | compat | stress-leaks) lo_s=900 ;; # longest 74 s, 231 s and 77 s
	# the suites with a deadline of their own: that deadline with the options of this script, and 1500 s for the guest's
	# setup, which is outside it, and the clean-up
	stress-disconnect) lo_s=5400 ;; # 3660 s + 180 s
	stress-soak) lo_s=4200 ;;       # 2400 s + 300 s
	stress-parallel) lo_s=4600 ;;   # 2800 s + 300 s
	stress-kill) # its deadline (the setup of the guest is in it) grows with its variables; 900 s above it
		lo_r=${KILL_REPS:-2}
		lo_t=${KILL_STEP:-90}
		case ,$lo_r,$lo_t, in *[!0-9,]* | *,0* | *,,*) lo_r=2 lo_t=90 ;; esac # the suite itself refuses them
		# shellcheck disable=SC2086
		set -- ${KILL_TARGETS:-worker daemon module detach}
		lo_s=$((2100 + lo_r * $# * (120 + 2 * lo_t) + 900))
		;;
	*) lo_s=8400 ;; # a stress suite that is not measured yet
	esac
	[ -n "$lo_set" ] || return 0
	lo_note="stage limit set to $lo_set s (default $lo_s s)"
	lo_s=$lo_set
}

stage() { # NAME DESCRIPTION CMD...   (NOTE_FILE, when set, names a file whose content becomes the note)
	stg_name=$1
	stg_desc=$2
	shift 2
	if [ -n "$blocked" ]; then
		skip "$stg_name" "$stg_desc" "$blocked"
		return 0
	fi
	n_stage=$((n_stage + 1))
	if [ "$dry" -eq 1 ]; then
		printf '%2d  %-22s %s\n' "$n_stage" "$stg_name" "$stg_desc"
		return 0
	fi
	printf '\n== [%s] stage %s: start%s: %s ==\n' "$(date +%H:%M:%S)" "$stg_name" "$lane_tag" "$stg_desc" >&2
	stg_log=$work/logs/$stg_name.log
	stg_rcf=$work/rc/$stg_name
	stg_pidf=$work/pid/$stg_name
	rm -rf "$stg_rcf" "$stg_pidf" "$work/end/$stg_name" "$work/limit/$stg_name" "$work/guests/$stg_name" "$work/left/$stg_name"
	limit_of "$stg_name"
	if list_guests; then printf '%s\n' "$lg_out" >"$work/guests/$stg_name"; fi
	stg_t0=$(date +%s)
	if [ -e "$work/stop" ]; then # a signal arrived while this stage was being prepared: it is not started
		failed=1
		record "$stg_name" fail 0 "stopped by a signal before it started" ""
		return 0
	fi
	# The stage runs in the background and this shell waits for it, so that a signal is handled at once (a shell runs its trap
	# only after a foreground command ends). Concurrent lanes write their log file only; a lone stage also shows its output.
	if [ "$ph_conc" -eq 1 ]; then
		stage_block "$@" >"$stg_log" 2>&1 &
	else
		{ stage_block "$@" 2>&1 | tee "$stg_log" >&2; } &
	fi
	stg_bg=$!
	stage_limit "$stg_name" "$lo_s" "$stg_bg" &
	stg_wd=$!
	waiting=1
	wait "$stg_bg" || true
	# The stage has ended. Its time limit ends as well, or, when it is stopping the stage, is waited for: the guest must be
	# gone before the next stage makes one.
	claim_end "$stg_name" || true
	if [ -n "$stg_wd" ]; then
		kill -TERM "$stg_wd" 2>/dev/null || true
		wait "$stg_wd" 2>/dev/null || true
	fi
	stg_wd=
	waiting=0
	rm -f "$stg_pidf"
	stg_rc=$(cat "$stg_rcf" 2>/dev/null) || stg_rc=
	case $stg_rc in '' | *[!0-9]*) stg_rc=255 ;; esac
	stg_t1=$(date +%s)
	stg_note=
	if [ -n "${NOTE_FILE:-}" ] && [ -f "$NOTE_FILE" ]; then stg_note=$(tr '\n' ';' <"$NOTE_FILE" | sed 's/;$//; s/;/; /g'); fi
	NOTE_FILE=
	stg_lim=$(cat "$work/limit/$stg_name" 2>/dev/null || true)
	# what else the note says: a changed limit, and what could not be cleaned up
	stg_more=$({ echo "$lo_note"; cat "$work/left/$stg_name" 2>/dev/null; } | grep . | tr '\n' ';' | sed 's/;$//; s/;/; /g' || true)
	if [ "$stg_rc" -eq 0 ] && [ -z "$stg_lim" ]; then
		stg_note=$stg_note${stg_note:+${stg_more:+; }}$stg_more
		record "$stg_name" pass "$((stg_t1 - stg_t0))" "$stg_note" "logs/$stg_name.log"
		printf '== [%s] stage %s: pass in %s s ==\n' "$(date +%H:%M:%S)" "$stg_name" "$((stg_t1 - stg_t0))" >&2
	else
		failed=1
		stg_note=$(grep . "$stg_log" | tail -n 1 | cut -c1-300 || true)
		record "$stg_name" fail "$((stg_t1 - stg_t0))" "${stg_lim:+$stg_lim; }exit $stg_rc${stg_more:+; $stg_more}${stg_note:+; $stg_note}" "logs/$stg_name.log"
		if [ "$ph_conc" -eq 1 ]; then
			printf -- '-- last lines of logs/%s.log:\n' "$stg_name" >&2
			tail -n 15 "$stg_log" >&2 || true
		fi
		printf '== [%s] stage %s: FAILED (%sexit %s) in %s s ==\n' "$(date +%H:%M:%S)" "$stg_name" "${stg_lim:+$stg_lim; }" "$stg_rc" "$((stg_t1 - stg_t0))" >&2
	fi
	[ "$terminating" -eq 0 ] || exit 130
	return 0
}

# harness_count ENV PATTERNS: sets hm_count to the number of cases of that env the patterns select.
# Returns 1 with hm_err set when run.py --list itself fails (unknown pattern, import error, ...):
# that is a failure of the stage, never a reason to skip it.
hm_count=0
hm_err=
harness_count() {
	hm_err=
	hm_count=0
	hm_errf=$work/list.$hs_name.err
	hm_out=$("$py" -B "$root/tests/harness/run.py" --env "$1" --list --cases "$2" 2>"$hm_errf") || {
		hm_err="case discovery failed (run.py --env $1 --list --cases $2): $(tail -n 1 "$hm_errf")"
		return 1
	}
	hm_count=$(printf '%s\n' "$hm_out" | grep -c . || true)
	return 0
}

# harness_stage NAME ENV PATTERNS DESCRIPTION CMD...: run a harness stage unless discovery fails or selects nothing
harness_stage() {
	hs_name=$1
	hs_env=$2
	hs_pat=$3
	hs_desc=$4
	shift 4
	if [ -n "$blocked" ]; then
		skip "$hs_name" "$hs_desc" "$blocked"
	elif [ "$dry" -eq 0 ] && [ -n "$hs_pat" ] && ! harness_count "$hs_env" "$hs_pat"; then
		fail_stage "$hs_name" "$hm_err"
	elif [ "$dry" -eq 0 ] && [ -n "$hs_pat" ] && [ "$hm_count" -eq 0 ]; then
		skip "$hs_name" "$hs_desc" "no case of env $hs_env matches $hs_pat"
	else
		stage "$hs_name" "$hs_desc" "$@"
	fi
}

NOTE_FILE=

# ---- the stages of the plan --------------------------------------------------------------------
# guest-build: one clone builds NTFS-3G and compiles every cc line of the VM scripts (a failure skips the rest, which
# would run for an hour before the same error showed). Full runs only: --quick and --cases select harness cases.
st_guest_build() {
	if [ "$guest_build" -eq 0 ]; then
		skip guest-build "vm/macos/guest-build.sh" "skipped by --no-guest-build"
	elif [ -n "$blocked" ]; then
		skip guest-build "vm/macos/guest-build.sh" "$blocked"
	elif [ "$quick" -eq 1 ] || [ -n "$cases" ]; then
		skip guest-build "vm/macos/guest-build.sh" "not run with --quick or --cases"
	else
		stage guest-build "vm/macos/guest-build.sh (one clone: build NTFS-3G, compile every cc line of the VM scripts)" \
			sh "$here/guest-build.sh" --out-dir "$work/artifacts/guest-build"
		if [ "$dry" -eq 0 ]; then
			flush_records
			if [ "$(awk -F '\t' '$1 == "guest-build" { s = $2 } END { print s }' "$work/stages.tsv")" != pass ]; then
				blocked="guest-build failed"
			fi
		fi
	fi
}

# integration (harness cases of env B)
st_integration() {
	if [ -n "$cases" ]; then si_cases=$cases; elif [ "$quick" -eq 1 ]; then si_cases='I-INT-*'; else si_cases=; fi
	if [ -n "$si_cases" ]; then
		harness_stage integration B "$si_cases" \
			"tests/harness/run-env-b.sh --cases $si_cases (clone, build NTFS-3G in the guest, run, delete)" \
			sh "$root/tests/harness/run-env-b.sh" --out "$work/results" --cases "$si_cases"
	else
		harness_stage integration B "" \
			"tests/harness/run-env-b.sh (clone, build NTFS-3G in the guest, run, delete)" \
			sh "$root/tests/harness/run-env-b.sh" --out "$work/results"
	fi
}

# compat (cases of env host that drive guest and container)
st_compat() {
	if [ -n "$blocked" ]; then
		skip compat "host-side reference comparison" "$blocked"
	elif [ "$quick" -eq 1 ] && [ -z "$cases" ]; then
		skip compat "host-side reference comparison" "skipped by --quick"
	elif [ -n "$cases" ]; then
		harness_stage compat host "$cases" \
			"tests/harness/run-env-b.sh --orchestrate --cases $cases (C-REF-*: guest vs Linux container)" \
			sh "$root/tests/harness/run-env-b.sh" --orchestrate --out "$work/results" --cases "$cases"
	else
		harness_stage compat host "" \
			"tests/harness/run-env-b.sh --orchestrate (C-REF-*: guest vs Linux container)" \
			sh "$root/tests/harness/run-env-b.sh" --orchestrate --out "$work/results"
	fi
}

# daemon suites
st_daemon() {
	if [ -n "$blocked" ]; then
		skip daemon "tests/integration/daemon/dmn_all.sh" "$blocked"
	elif [ -n "$cases" ]; then
		skip daemon "tests/integration/daemon/dmn_all.sh" "not selected by --cases"
	elif [ "$quick" -eq 1 ]; then
		skip daemon "tests/integration/daemon/dmn_all.sh" "skipped by --quick"
	elif [ -z "$fixtures" ]; then
		skip daemon "tests/integration/daemon/dmn_all.sh" "no --fixtures directory"
	elif [ "$dry" -eq 0 ] && [ ! -f "$root/build/release/src/daemon/ntfsmacd" ]; then
		fail_stage daemon "build/release/src/daemon/ntfsmacd is missing: cmake --build --preset release"
	else
		NOTE_FILE=$work/artifacts/daemon/summary.txt
		# this run holds the first slot; dmn_all.sh runs a second guest only when another slot of slot_dir is free: with two
		# lanes that is when lane 1 of phase 2 has ended (run_phase; NTFSMAC_DMN_SHARE=0: the old order)
		set -- --fixtures "$fixtures" --out-dir "$work/artifacts/daemon"
		if [ "$lanes" -ge 2 ]; then set -- "$@" --lane-slot-dir "$slot_dir"; else set -- "$@" --lanes 1; fi
		stage daemon "tests/integration/daemon/dmn_all.sh --fixtures DIR (every I-DMN driver; module-level drivers share a guest)" \
			sh "$root/tests/integration/daemon/dmn_all.sh" "$@"
	fi
}

# stress entry E (tests/stress/E/run.sh), registered for B
st_stress() {
	if [ -n "$blocked" ]; then
		skip "stress-$1" "tests/stress/$1/run.sh" "$blocked"
	elif [ -n "$cases" ]; then
		skip "stress-$1" "tests/stress/$1/run.sh" "not selected by --cases"
	elif [ "$quick" -eq 1 ]; then
		skip "stress-$1" "tests/stress/$1/run.sh" "skipped by --quick"
	else
		stage "stress-$1" "tests/stress/$1/run.sh --out DIR" \
			sh "$root/tests/stress/$1/run.sh" --out "$work/artifacts/stress-$1"
	fi
}

# run_one NAME: the stage of the plan with that name (it runs, is skipped or fails; it records itself)
run_one() {
	case $1 in
	guest-build) st_guest_build ;;
	integration) st_integration ;;
	compat) st_compat ;;
	daemon) st_daemon ;;
	stress) skip stress "tests/stress/*/run.sh entry points for B" "${blocked:-none registered}" ;;
	stress-*) st_stress "${1#stress-}" ;;
	*) die "unknown stage $1" ;;
	esac
}

# ---- the plan and its lanes -----------------------------------------------------------------------
entries=$(sh "$root/scripts/test-all.sh" --list-stress B)
entries=$(echo $entries) # one line, single spaces
plan_names="guest-build integration compat daemon"
if [ -z "$entries" ]; then
	plan_names="$plan_names stress"
else
	for e in $entries; do plan_names="$plan_names stress-$e"; done
fi

# a wrong name or number in NTFSMAC_STAGE_LIMITS would leave the default in place without a word
[ "$dry" -eq 1 ] || mkdir -p "$work" # on_exit writes the status there
for lv in $(echo "${NTFSMAC_STAGE_LIMITS:-}" | tr ',' ' '); do
	case " $plan_names " in *" ${lv%%=*} "*) ;; *) die "NTFSMAC_STAGE_LIMITS: no stage ${lv%%=*} (stages: $plan_names)" ;; esac
	case $lv in *=*) ;; *) die "NTFSMAC_STAGE_LIMITS: $lv is not STAGE=SECONDS" ;; esac
	case ${lv#*=} in '' | 0* | *[!0-9]* | ????????*) die "NTFSMAC_STAGE_LIMITS: $lv: the seconds must be a positive number of at most 7 digits" ;; esac
done

# run_lane LANE NAME...: the stages of one lane, one after the other, until a signal stops the run
run_lane() {
	rl_lane=$1
	shift
	lane_tag=
	[ "$ph_conc" -eq 0 ] || lane_tag=" (lane $rl_lane)"
	for rl_name in "$@"; do
		[ ! -e "$work/stop" ] || break
		run_one "$rl_name"
	done
}

# guest_of NAME: go_out = why a guest that the stage NAME made may still exist, empty when there is none. A script that cannot
# delete its guest only warns (guest_delete), so the list of the VMs is asked: a guest of the kind of this stage that was not
# there when the stage started counts, also one of somebody else (it cannot be told from ours).
guest_of() {
	go_out=
	if [ -s "$work/left/$1" ]; then
		go_out="stage $1 may have left a guest"
	elif ! list_guests; then
		go_out="tart list failed"
	else
		kinds_of "$1"
		for go_v in $(printf '%s\n' "$lg_out" | grep -E "^ntfsmac-($ki_out)-[0-9]+\$" || true); do
			grep -qxF -- "$go_v" "$work/guests/$1" 2>/dev/null || go_out="the guest $go_v was not there before stage $1"
		done
	fi
}
# early_release NAME...: lane 1 with these stages has ended, and a stage of lane 2 can use its slot (the daemon stage, for a
# second guest). Not when the lane ended with an error or by a signal, or a guest of it may still exist: then the slot is
# kept to the end of the phase, because that guest still counts.
early_release() {
	[ "$rp_s1" -eq 0 ] && [ "$terminating" -eq 0 ] || return 0
	for er_n in "$@"; do
		guest_of "$er_n"
		[ -z "$go_out" ] || { echo "run-suite: lane 1 has ended, but slot-$slot2 is kept: $go_out" >&2; return 0; }
	done
	[ "$terminating" -eq 0 ] || return 0 # a signal that came during the look
	echo "run-suite: lane 1 has ended: slot-$slot2 is free for the second guest of lane 2" >&2
	release_second_slot
}
# run_phase "NAMES of lane 1" "NAMES of lane 2" [early]: both lanes at the same time when this run can hold a second slot (a
# lane is a subshell: it cannot change variables here, so failures are read back from the records), else one after the
# other. early: the second slot is given back as soon as lane 1 has ended. Only for phase 2: no stage of the later phases
# can use the slot, and another run could take it, so that the next phase would have one lane.
run_phase() {
	rp_one=$1
	rp_two=$2
	[ -n "$rp_one$rp_two" ] || return 0
	if [ -n "$rp_one" ] && [ -n "$rp_two" ] && try_second_slot; then
		ph_conc=1
		printf '\n== lanes: [%s] || [%s] ==\n' "$rp_one" "$rp_two" >&2
		# shellcheck disable=SC2086
		(run_lane 1 $rp_one) &
		rp_p1=$!
		# shellcheck disable=SC2086
		(run_lane 2 $rp_two) &
		rp_p2=$!
		waiting=1
		rp_s1=0
		rp_s2=0
		wait "$rp_p1" || rp_s1=$?
		# shellcheck disable=SC2086
		[ "${3:-}" != early ] || early_release $rp_one
		wait "$rp_p2" || rp_s2=$?
		waiting=0
		[ "$terminating" -eq 0 ] || exit 130
		ph_conc=0
		lane_tag=
		release_second_slot # taken again by the next concurrent phase, if it is free then
		# a lane that crashed (a failing command under set -e) left its remaining stages unrecorded: that is a failure
		[ "$rp_s1" -eq 0 ] || { fail_stage lane-1 "lane 1 ended with status $rp_s1"; }
		[ "$rp_s2" -eq 0 ] || { fail_stage lane-2 "lane 2 ended with status $rp_s2"; }
		for rp_n in $rp_one $rp_two; do
			[ -f "$work/rec/$rp_n.tsv" ] || fail_stage "$rp_n" "not run (a lane ended before it)"
		done
	else
		if [ -n "$rp_one" ] && [ -n "$rp_two" ]; then
			echo "run-suite: no second VM slot is free: the lanes of this phase run one after the other" >&2
		fi
		# shellcheck disable=SC2086
		run_lane 1 $rp_one $rp_two
	fi
}

# stress_pick ENTRY...: sp_out = the stages of those of the ENTRYs that are registered for B
stress_pick() {
	sp_out=
	for sp_e in "$@"; do
		case " $entries " in *" $sp_e "*) sp_out="$sp_out stress-$sp_e" ;; esac
	done
	sp_out=$(echo $sp_out)
}

if [ "$dry" -eq 1 ]; then
	for pn in $plan_names; do run_one "$pn"; done
	exit 0
fi

mkdir -p "$work/logs" "$work/results" "$work/artifacts" "$work/rec" "$work/rc" "$work/pid" \
	"$work/end" "$work/tree" "$work/limit" "$work/guests" "$work/left"
[ -f "$work/stages.tsv" ] || : >"$work/stages.tsv"
rm -f "$work/suite.rc" "$work/stop"
echo $$ >"$work/suite.pid"
# Read-only checks first: no VM is started and no slot taken when something is missing.
pre=
command -v tart >/dev/null 2>&1 || pre="tart is not installed"
if [ -z "$pre" ] && ! tart list --quiet 2>/dev/null | grep -qx ntfsmac-golden; then pre="the VM ntfsmac-golden does not exist"; fi
if [ -z "$pre" ] && [ "$quick" -eq 0 ] && ! docker info >/dev/null 2>&1; then
	pre="docker is not reachable (the compat stage and the fixtures need it)"
fi
if [ -n "$pre" ]; then
	fail_stage vm-preflight "$pre"
	blocked="vm-preflight failed"
	flush_records
else
	take_slot
fi

# phase 1: guest-build, alone (a failure blocks every later stage of both lanes)
run_one guest-build
flush_records

if [ "$lanes" -ge 2 ] && [ "$quick" -eq 0 ] && [ -z "$cases" ] && [ -z "$blocked" ]; then
	# phase 2: the long functional suites, 2104 s (1873 + 231) || 2779 s on 2026-12-16 at fc2d047
	run_phase "integration compat" "daemon" early
	flush_records
	if [ -z "$entries" ]; then
		run_one stress
	else
		# phases 3 and 4: the heavy suites (soak, parallel) never run together; each one shares the host with lighter ones, and
		# the deadline driven kill and disconnect are never together. Entries this list does not know run alone afterwards.
		stress_pick soak
		s3a=$sp_out
		stress_pick kill leaks
		s3b=$sp_out
		stress_pick parallel
		s4a=$sp_out
		stress_pick disconnect
		s4b=$sp_out
		s5=
		for e in $entries; do
			case $e in soak | kill | leaks | parallel | disconnect) ;; *) s5="$s5 stress-$e" ;; esac
		done
		# kill, disconnect and soak/parallel each run `cmake --build` of the release tree first: do it once here, so that two
		# of them never build at the same time
		if [ -f "$root/build/release/CMakeCache.txt" ]; then
			cmake --build "$root/build/release" >"$work/logs/stress-prebuild.log" 2>&1 ||
				echo "run-suite: cmake --build build/release failed (logs/stress-prebuild.log): the stress suites will report it" >&2
		fi
		run_phase "$s3a" "$s3b"
		run_phase "$s4a" "$s4b"
		run_phase "$(echo $s5)" ""
	fi
	flush_records
else
	# one lane: every stage in plan order
	for pn in $plan_names; do
		[ "$pn" != guest-build ] || continue
		run_one "$pn"
	done
	flush_records
fi

[ "$failed" -eq 0 ] || exit 1
exit 0
