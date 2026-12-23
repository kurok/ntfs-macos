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
# shellcheck disable=SC2154 # tart_sh is set by the script that reads this file
guest_delete() {
	_gd_rc=0
	if [ -n "${3:-}" ]; then
		"$tart_sh" delete --own "$2" >>"$3" 2>&1 || _gd_rc=$?
	else
		"$tart_sh" delete --own "$2" >&2 || _gd_rc=$?
	fi
	case $_gd_rc in
	0) ;;
	3) [ -z "${3:-}" ] || echo "$1: $2 was not made by this run: it is left alone" >&2 ;; # without LOG tart.sh said it
	*) echo "$1: WARNING: could not delete $2" >&2 ;;
	esac
}
