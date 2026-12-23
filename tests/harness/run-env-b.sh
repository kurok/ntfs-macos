#!/bin/sh
# SPDX-License-Identifier: GPL-2.0-or-later
#
# Run the harness in Environment B: clone a disposable tart VM from the golden VM
# (macOS 27.2 + macFUSE 5.5.0 with the FSKit extension approved, docs/VM_SETUP.md),
# boot it, build NTFS-3G in the guest against macFUSE's libfuse2
# (scripts/build-ntfs3g.sh --fuse external, about 15 s, into ~/ntfsmac/deps),
# build ntfsmac-probe against it (into ~/ntfsmac/deps/bin, for I-NAME-09 and I-NAME-10),
# run the cases in the guest through the tart guest agent, copy the result back,
# and always delete the VM (also on failure or interrupt).
#
# Usage: tests/harness/run-env-b.sh [--orchestrate] [--out DIR] [run.py options, e.g. --cases I-INT-01]
#   --orchestrate  run.py runs on the host with --env host (cases that drive the guest and the Linux
#                  container themselves, e.g. C-REF-01); the VM name is passed in NTFSMAC_B_VM.
# Env:   NTFSMAC_B_BUILD_LOG=FILE  also write the guest build log to FILE
#        NTFSMAC_B_DISK_GB=N        guest disk size in GB (default 64)
# Exit:  run.py's exit code (0 ok, 1 case failed or errored, 2 setup error).
set -eu

here=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
root=$(CDPATH='' cd -- "$here/../.." && pwd)
tart_sh=$root/vm/macos/tart.sh
# shellcheck source=../../scripts/lib/guest.sh
. "$root/scripts/lib/guest.sh"
# shellcheck source=../../scripts/lib/deps.sh
. "$root/scripts/lib/deps.sh"
name=ntfsmac-harness-$$

cleanup() {
	guest_delete run-env-b "$name"
}
guest_traps cleanup

# The pinned NTFS-3G tarball, verified by fetch-deps.sh (only a download if it is missing).
tarball=$(deps_get "$root/third_party/deps.lock" ntfs-3g file)
[ -n "$tarball" ] || { echo "run-env-b: no ntfs-3g entry in third_party/deps.lock" >&2; exit 2; }
[ -f "$root/third_party/cache/$tarball" ] || sh "$root/scripts/fetch-deps.sh" ntfs-3g >&2

"$tart_sh" clone "$name" --from golden >&2
# The golden disk has about 7 GiB free; the 4 GiB + 1 and 5 GiB cases (I-BIG-02, I-BIG-03) need more.
# The clone's disk image is sparse, and APFS in the guest grows into the new space at boot.
tart set "$name" --disk-size "${NTFSMAC_B_DISK_GB:-64}" >&2
"$tart_sh" run "$name" >&2

# Build NTFS-3G in the guest from the same script and patch series the host uses.
echo "run-env-b: building NTFS-3G in the guest" >&2
(cd "$root" && tar -cf - scripts/build-ntfs3g.sh scripts/fetch-deps.sh third_party/deps.lock \
	third_party/patches src/probe "third_party/cache/$tarball") |
	tart exec -i "$name" /bin/sh -c 'rm -rf ~/ntfsmac/tree && mkdir -p ~/ntfsmac/tree && tar -xf - -C ~/ntfsmac/tree'
build_cmd='cd ~/ntfsmac/tree && sh scripts/build-ntfs3g.sh --fuse external --jobs 4 --prefix ~/ntfsmac/deps --build-dir ~/ntfsmac/build 2>&1'
if [ -n "${NTFSMAC_B_BUILD_LOG:-}" ]; then
	"$tart_sh" exec "$name" -- "$build_cmd" >"$NTFSMAC_B_BUILD_LOG" || {
		tail -20 "$NTFSMAC_B_BUILD_LOG" >&2
		echo "run-env-b: guest build failed (log: $NTFSMAC_B_BUILD_LOG)" >&2
		exit 2
	}
else
	"$tart_sh" exec "$name" -- "$build_cmd" >&2 || { echo "run-env-b: guest build failed" >&2; exit 2; }
fi

# The probe, for the cases that run it on an image (I-NAME-09, I-NAME-10): built in the guest against that
# NTFS-3G with the cc line of tests/integration/daemon/journal_vm.sh, into ~/ntfsmac/deps/bin, where
# harness/volume.py guest_tool() finds it.
echo "run-env-b: building ntfsmac-probe in the guest" >&2
(cd "$root" && tar -cf - include src/probe src/common) |
	tart exec -i "$name" /bin/sh -c 'rm -rf ~/ntfsmac/probe && mkdir -p ~/ntfsmac/probe && tar -xf - -C ~/ntfsmac/probe'
# shellcheck disable=SC2016 # expanded by the guest's shell
guest_probe='set -eu
d=$HOME/ntfsmac/probe
export PKG_CONFIG_PATH=$HOME/ntfsmac/deps/lib/pkgconfig
cd "$d"
ntfs="$(pkg-config --cflags libntfs-3g)"
nlibs="$(pkg-config --libs --static libntfs-3g)"
cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs -o "$HOME/ntfsmac/deps/bin/ntfsmac-probe" \
	src/probe/main.c src/probe/cli.c src/probe/probe.c src/probe/devio.c src/probe/names.c src/probe/nfc.c \
	src/probe/state.c src/probe/text.c src/probe/json.c src/common/mftmirr.c src/common/state_rank.c \
	$nlibs -framework CoreFoundation
"$HOME/ntfsmac/deps/bin/ntfsmac-probe" --version'
"$tart_sh" exec "$name" -- "$guest_probe" >&2 || { echo "run-env-b: probe build failed" >&2; exit 2; }

if [ "${1:-}" = "--orchestrate" ]; then
	shift
	NTFSMAC_B_VM=$name python3 "$here/run.py" --env host --local --vm "$name" "$@"
else
	python3 "$here/run.py" --env B --vm "$name" "$@"
fi
