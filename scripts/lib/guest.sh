# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=sh
#
# Sourced by every script on the Mac that makes a tart guest and deletes it at its end (T-M7-137). The script sets
# $tart_sh (vm/macos/tart.sh) before it calls guest_delete.
#
# NTFSMAC_GUEST_RUN says which run makes a guest: `tart.sh clone` writes it down, and `tart.sh delete --own` deletes only a
# guest with the same value. A script sets its clean-up before the clone, so that an interrupted clone is deleted too; without
# this, a clone that was refused because the guest exists already deleted that guest.
# A script that another one started keeps the value of the outer one: both may delete the guest.
NTFSMAC_GUEST_RUN=${NTFSMAC_GUEST_RUN:-$$-$(date +%s)}
export NTFSMAC_GUEST_RUN

# guest_delete WHO NAME [LOG]: delete the guest NAME if this run made it. The output of tart.sh goes to the file LOG, or to
# stderr; a guest that is left goes to stderr in every case, in the name of the script WHO. Always 0: it is for a clean-up.
# guest_traps ignores signals in the clean-up, so only KILL could end a delete that hangs: it gets NTFSMAC_DELETE_LIMIT
# seconds (240; a slow shutdown of the guest takes up to 140).
# shellcheck disable=SC2154 # tart_sh is set by the script that reads this file
guest_delete() {
	_gd_rc=0
	if [ -n "${3:-}" ]; then
		perl -e 'alarm shift; exec @ARGV or exit 127' "${NTFSMAC_DELETE_LIMIT:-240}" "$tart_sh" delete --own "$2" >>"$3" 2>&1 || _gd_rc=$?
	else
		perl -e 'alarm shift; exec @ARGV or exit 127' "${NTFSMAC_DELETE_LIMIT:-240}" "$tart_sh" delete --own "$2" >&2 || _gd_rc=$?
	fi
	case $_gd_rc in
	0) ;;
	3) [ -z "${3:-}" ] || echo "$1: $2 was not made by this run: it is left alone" >&2 ;; # without LOG tart.sh said it
	*) echo "$1: WARNING: could not delete $2" >&2 ;;
	esac
}

# guest_traps CLEANUP: run the function CLEANUP when the script ends, also after INT, TERM or HUP (exit 130). To be called
# before the clone. CLEANUP must bear a second run: a command substitution that starts when a TERM comes runs it too. A step of
# it that fails neither ends it nor changes the exit status. Signals are ignored while CLEANUP runs, because a second Ctrl-C would leave the guest behind
# (T-M7-139). The signal trap runs CLEANUP itself: a signal between the start of the EXIT trap and its first command would end
# the shell without it.
guest_traps() {
	# shellcheck disable=SC2064 # the name of the function is to be put in now
	trap "trap '' INT TERM HUP; $1 || :" EXIT
	# shellcheck disable=SC2064
	trap "trap '' INT TERM HUP; $1 || :; trap - EXIT; exit 130" INT TERM HUP
}
