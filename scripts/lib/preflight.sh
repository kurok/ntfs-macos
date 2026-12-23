# SPDX-License-Identifier: GPL-2.0-or-later
# shellcheck shell=sh
#
# Checks before a run, for the scripts that need a tart guest (T-M7-128). They only read: nothing is downloaded, built or
# started. The script sets $tart_sh (vm/macos/tart.sh) before it calls vm_ready.

# vm_ready NAME: 0 when the VM NAME exists; else 1 and the reason on stdout. A list of VMs that failed is no answer: it is
# not reported as a VM that does not exist.
# shellcheck disable=SC2154 # tart_sh is set by the script that reads this file
vm_ready() {
	_vr_rc=0
	_vr_out=$(bash "$tart_sh" exists "$1" 2>&1) || _vr_rc=$?
	case $_vr_rc in
	0) return 0 ;;
	3) echo "the VM $1 does not exist" ;;
	*) echo "cannot tell if the VM $1 exists: $(echo "$_vr_out" | tr '\n' ' ')" ;; # one line: the note of a stage is a line
	esac
	return 1
}
