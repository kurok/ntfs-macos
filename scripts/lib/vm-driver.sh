# shellcheck shell=sh disable=SC2034,SC2119,SC2120,SC2154 # root, tart_sh, name and vmd_who are set, and the rest is used, by the
# script that reads this file
# SPDX-License-Identifier: GPL-2.0-or-later
#
# The steps that the scripts on the Mac share which build NTFS-3G in a tart guest and run a test there (sourced, POSIX sh;
# T-M7-134). The script sets, before it calls a function:
#
#   vmd_who, root, tart_sh, name  its name for the messages, the repository, vm/macos/tart.sh, and the guest ("ntfsmac-...")
#   shared                        1: the guest runs already and other drivers use it too (dmn_all.sh); default 0: its own guest
#
#   vmd_tarball_name              vmd_tarball: the file name of the pinned NTFS-3G tarball in third_party/cache
#   vmd_need_tarball [DEPS_TAR]   the same, and the tarball must be there, unless DEPS_TAR is a file (nothing is built then)
#   vmd_guest                     clone the golden VM and start it; nothing with shared=1. The clean-up must be set before
#                                 (scripts/lib/guest.sh)
#   vmd_ntfs3g                    NTFS-3G with the patch series in ~/ntfsmac/deps of the guest
#   vmd_unpack DIR                unpack the tar on stdin into ~/ntfsmac/DIR of the guest, which is made new
#   vmd_run OUT CMD               run CMD in the guest; vmd_rc is its exit status. OUT, when not empty, is a file that gets the
#                                 whole output, which is then printed
#
# The parts of vmd_ntfs3g, for a script with time limits, a log or another build of its own:
#   vmd_ntfs3g_inputs [PATH...]   write a tar of what the build needs, and of PATH, to stdout
#   vmd_unpack_cmd DIR            print the guest command of vmd_unpack; the inputs go into `tree`
#   vmd_ntfs3g_cmd [SUFFIX [ARG...]]  print the guest command that builds from ~/ntfsmac/tree into ~/ntfsmac/deps; with SUFFIX
#                                 into ~/ntfsmac/depsSUFFIX, with ARG for build-ntfs3g.sh
#
# A setup error with a message here ends the script with 2. Every other step that fails ends it through `set -e`, with the
# status of the step: call vmd_guest, vmd_ntfs3g and vmd_run as plain commands, never with `||` or as a condition.
# The list of the sources of a driver and the commands of its test stay in the driver: tests/unit/ci/check_guest_sources.py and
# guest_build_plan.py read them there. All variables that are set here start with vmd_, because POSIX sh has no local ones.

# shellcheck source=deps.sh
. "$root/scripts/lib/deps.sh"

vmd_tarball_name() {
	vmd_tarball=$(deps_get "$root/third_party/deps.lock" ntfs-3g file)
	[ -n "$vmd_tarball" ] || { echo "$vmd_who: no ntfs-3g entry in third_party/deps.lock" >&2; exit 2; }
}
vmd_need_tarball() {
	vmd_tarball_name
	[ -f "$root/third_party/cache/$vmd_tarball" ] || { [ -n "${1:-}" ] && [ -f "$1" ]; } ||
		{ echo "$vmd_who: $root/third_party/cache/$vmd_tarball is missing; run scripts/fetch-deps.sh ntfs-3g" >&2; exit 2; }
}

vmd_guest() {
	[ "${shared:-0}" -eq 0 ] || return 0
	"$tart_sh" clone "$name" --from golden >&2
	"$tart_sh" run "$name" >&2
}

vmd_unpack_cmd() { echo "rm -rf ~/ntfsmac/$1 && mkdir -p ~/ntfsmac/$1 && tar -xf - -C ~/ntfsmac/$1"; }
vmd_unpack() { tart exec -i "$name" /bin/sh -c "$(vmd_unpack_cmd "$1")"; }

vmd_ntfs3g_inputs() {
	(cd "$root" && tar -cf - scripts/build-ntfs3g.sh scripts/fetch-deps.sh third_party/deps.lock \
		third_party/patches src/probe "third_party/cache/$vmd_tarball" "$@")
}
# CFLAGS and LDFLAGS are unset, because the deps key of scripts/run-inputs.sh is computed for a build without them
vmd_ntfs3g_cmd() {
	vmd_suffix=${1:-}
	[ $# -eq 0 ] || shift
	echo "cd ~/ntfsmac/tree && env -u CFLAGS -u LDFLAGS sh scripts/build-ntfs3g.sh --fuse external --jobs 4 --prefix ~/ntfsmac/deps$vmd_suffix --build-dir ~/ntfsmac/build$vmd_suffix${*:+ $*}"
}
# The first driver in a shared guest writes the guest's name into ~/ntfsmac/deps-built after the build, and the others use that
# build: the command, the sources and the patches are the same, and the drivers only read ~/ntfsmac/deps.
vmd_ntfs3g() {
	if [ "${shared:-0}" -eq 1 ] && "$tart_sh" exec "$name" -- "test \"\$(cat ~/ntfsmac/deps-built 2>/dev/null)\" = '$name'" 2>/dev/null; then
		echo "$vmd_who: NTFS-3G is already built in the shared guest $name" >&2
		return 0
	fi
	echo "$vmd_who: building NTFS-3G in the guest" >&2
	vmd_ntfs3g_inputs | vmd_unpack tree
	"$tart_sh" exec "$name" -- "$(vmd_ntfs3g_cmd) 2>&1" >&2 || { echo "$vmd_who: guest build failed" >&2; exit 2; }
	[ "${shared:-0}" -eq 0 ] || "$tart_sh" exec "$name" -- "echo '$name' >~/ntfsmac/deps-built" >&2
}

vmd_run() {
	vmd_rc=0
	if [ -n "$1" ]; then
		"$tart_sh" exec "$name" -- "$2" >"$1" 2>&1 || vmd_rc=$?
		cat "$1"
	else
		"$tart_sh" exec "$name" -- "$2" || vmd_rc=$?
	fi
}
