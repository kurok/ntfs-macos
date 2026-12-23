# shellcheck shell=sh disable=SC2034,SC2154 # vm_slot is read and vm_slot_who is set by the script that reads this file
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The lock for the VM slots (sourced, POSIX sh; T-M7-125). At most two VMs may run at the same time on this Mac, so a script
# takes a slot before it starts one. Used by vm/macos/run-suite.sh, tests/integration/daemon/dmn_all.sh, scripts/ci-local.sh
# and scripts/repro-check.sh; scripts/test-all.sh takes the default directory from here.
#
#   vm_slot_who=NAME              set by the script: the start of the messages
#   vm_slot_default               print the default directory, absolute; 1 when neither HOME nor another variable gives one
#   vm_slot_wait DIR              wait until a slot of DIR is free and take it; its number goes to vm_slot. It asks again every
#                                 NTFSMAC_SLOT_WAIT seconds (30). A signal ends the wait when the trap of the script exits.
#                                 1, with an error and no wait, when DIR cannot be made or written
#   vm_slot_second DIR FIRST      take a slot of DIR other than slot-FIRST; its number goes to vm_slot. NEVER waits: two runs
#                                 that each hold one slot and wait for another would never finish. 1 when none is free
#   vm_slot_try DIR N             take slot-N of DIR; 1 when another run holds it
#   vm_slot_release DIR N         give slot-N back, but only when this shell holds it
#   vm_slot_release_all DIR [N]   the same for every slot of DIR but slot-N. For a clean-up: a signal can come after a slot was
#                                 taken and before its number was stored, and a subshell cannot tell its number to its parent
#
# The slots are those of NTFSMAC_VM_SLOTS ("1 2"). A slot is the directory DIR/slot-N with a file `pid`: the process that holds
# it, `$$`, which is the main shell of the script in its subshells too. Runs of other checkouts, also older ones, use the same
# files at the same time: do not change their names, their content or the rule of one minute.

# pid_gone PID: 0 when no process has that pid. kill -0 alone would call a live process of another user dead
# (EPERM), so ps -p is asked too: a process is gone only when both fail.
pid_gone() {
	case $1 in '' | *[!0-9]*) return 0 ;; esac
	kill -0 "$1" 2>/dev/null && return 1
	ps -p "$1" >/dev/null 2>&1 && return 1
	return 0
}

# one per user whatever TMPDIR is: a cron or launchd job must see the slots of a Terminal run (T-M7-56)
vm_slot_default() {
	[ -n "${NTFSMAC_VM_SLOT_DIR:-}${NTFSMAC_STATE:-}${HOME:-}" ] || return 1
	vs_dir=${NTFSMAC_VM_SLOT_DIR:-${NTFSMAC_STATE:-$HOME/.cache/ntfsmac-vm}/slots}
	case $vs_dir in /*) ;; *) vs_dir=$(pwd)/$vs_dir ;; esac
	printf '%s\n' "$vs_dir"
}

# vm_slot_claim SRC PID: take over a stale slot of dir vs_d by claiming its pid file SRC (the slot dir itself never
# moves, so the number of slots can never be exceeded): rename SRC to pid.$$ (atomic, one contender wins), check it
# still holds the stale PID, then create the pid file (noclobber: it must not exist). A file whose content is not the
# stale PID (a live run's pid) is never deleted: it is put back, or left where it is.
vm_slot_claim() {
	mv "$1" "$vs_d/pid.$$" 2>/dev/null || return 1
	vs_x=$(cat "$vs_d/pid.$$" 2>/dev/null || true)
	if [ "$vs_x" = "$2" ]; then
		if (set -C; echo $$ >"$vs_d/pid") 2>/dev/null; then
			rm -f "$vs_d/pid.$$"
			return 0
		fi
		rm -f "$vs_d/pid.$$" # the stale content only; somebody else has created the pid file
		return 1
	fi
	[ -e "$1" ] || mv "$vs_d/pid.$$" "$1" 2>/dev/null || true
	return 1
}

# Stale: the pid file names a dead process, or is empty and more than a minute old (a crash between its creation
# and its write); or there is no pid file and a pid.N claim file of a dead claimer N, or more than a minute old (a
# crash after the rename; N may be a reused pid) holding a dead pid; or an empty slot more than a minute old (a
# crash between mkdir and the pid file).
vm_slot_try() {
	vs_d=$1/slot-$2
	if mkdir "$vs_d" 2>/dev/null; then
		echo $$ >"$vs_d/pid"
		return 0
	fi
	if [ -e "$vs_d/pid" ]; then
		vs_p=$(cat "$vs_d/pid" 2>/dev/null || true)
		if [ -n "$vs_p" ]; then
			pid_gone "$vs_p" || return 1
		else
			[ -n "$(find "$vs_d/pid" -mmin +1 2>/dev/null)" ] || return 1
		fi
		vm_slot_claim "$vs_d/pid" "$vs_p" || return 1
		echo "$vm_slot_who: removed the stale slot-$2 (holder '$vs_p' is gone)" >&2
		return 0
	fi
	vs_k=
	for vs_c in "$vs_d"/pid.*; do
		[ -f "$vs_c" ] || continue
		vs_k=1
		# a claim in progress (its claimer is alive and the file is recent): leave the slot alone
		if ! pid_gone "${vs_c##*/pid.}" && [ -z "$(find "$vs_c" -mmin +1 2>/dev/null)" ]; then
			return 1
		fi
	done
	for vs_c in "$vs_d"/pid.*; do
		[ -f "$vs_c" ] || continue
		vs_p=$(cat "$vs_c" 2>/dev/null || true)
		if [ -n "$vs_p" ] && pid_gone "$vs_p"; then
			vm_slot_claim "$vs_c" "$vs_p" || return 1
			echo "$vm_slot_who: removed the stale slot-$2 (claim of a gone run, holder $vs_p is gone)" >&2
			return 0
		fi
		# the claimer died holding a live pid: give the pid file back
		[ -e "$vs_d/pid" ] || mv "$vs_c" "$vs_d/pid" 2>/dev/null || true
		return 1
	done
	[ -z "$vs_k" ] || return 1
	# an empty slot that is more than a minute old
	[ -n "$(find "$vs_d" -maxdepth 0 -mmin +1 2>/dev/null)" ] || return 1
	(set -C; echo $$ >"$vs_d/pid") 2>/dev/null || return 1
	echo "$vm_slot_who: took the abandoned slot-$2 (no pid file)" >&2
	return 0
}

vm_slot_wait() {
	mkdir -p "$1" || return 1
	# where no slot can be made, both would look taken for ever
	[ -w "$1" ] || { echo "$vm_slot_who: the slot directory $1 cannot be written" >&2; return 1; }
	until vm_slot_second "$1" ''; do
		sleep "${NTFSMAC_SLOT_WAIT:-30}"
	done
}

vm_slot_second() {
	mkdir -p "$1" 2>/dev/null || true
	vm_slot=
	for vs_s in ${NTFSMAC_VM_SLOTS:-1 2}; do
		[ "$vs_s" != "$2" ] || continue
		if vm_slot_try "$1" "$vs_s"; then
			vm_slot=$vs_s
			return 0
		fi
	done
	return 1
}

vm_slot_release() {
	[ "$(cat "$1/slot-$2/pid" 2>/dev/null || true)" = "$$" ] || return 0
	rm -f "$1/slot-$2/pid"
	rmdir "$1/slot-$2" 2>/dev/null || true
}

vm_slot_release_all() {
	for vs_c in "$1"/slot-*; do
		[ "${vs_c##*/slot-}" = "${2:-}" ] || vm_slot_release "$1" "${vs_c##*/slot-}"
	done
}
