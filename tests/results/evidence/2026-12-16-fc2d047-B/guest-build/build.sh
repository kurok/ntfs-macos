#!/bin/sh
# written by tests/unit/ci/guest_build_plan.py: every cc line of the VM scripts, built in the guest
set -u
root=$(cd "$(dirname "$0")" && pwd)
export PKG_CONFIG_PATH=$HOME/ntfsmac/deps/lib/pkgconfig
ntfs="$(pkg-config --cflags libntfs-3g)" || { echo "guest-build: pkg-config cannot find libntfs-3g (is ~/ntfsmac/deps there?)"; exit 2; }
nlibs="$(pkg-config --libs --static libntfs-3g)" || { echo "guest-build: pkg-config --libs libntfs-3g failed"; exit 2; }
rc=0
built=0
cd "$root/spawn_vm" && mkdir -p .out || exit 2
echo "== spawn_vm: cc line 1 (tests/integration/daemon/spawn_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize tests/integration/daemon/spawn_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/common/log.c src/policy/policy.c -o .out/o0 || { echo "FAIL: spawn_vm: cc line 1"; rc=1; }
built=$((built + 1))
echo "== spawn_vm: cc line 2 (tests/unit/spawn/spawn_stub.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 tests/unit/spawn/spawn_stub.c -o .out/o1 || { echo "FAIL: spawn_vm: cc line 2"; rc=1; }
built=$((built + 1))
cd "$root/sandbox_vm" && mkdir -p .out || exit 2
echo "== sandbox_vm: cc line 1 (tests/integration/daemon/spawn_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize -I tests/integration/daemon tests/integration/daemon/spawn_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/common/log.c src/policy/policy.c -o .out/o0 || { echo "FAIL: sandbox_vm: cc line 1"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 2 (tests/integration/daemon/sandbox_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize -I tests/integration/daemon tests/integration/daemon/sandbox_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/common/log.c src/policy/policy.c src/probe/state.c src/common/state_rank.c src/daemon/mountwatch.c src/daemon/unmount.c src/daemon/reconcile.c src/journal/journal.c -o .out/o1 || { echo "FAIL: sandbox_vm: cc line 2"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 3 (tests/integration/daemon/sandbox_stub.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize -I tests/integration/daemon tests/integration/daemon/sandbox_stub.c -o .out/o2 || { echo "FAIL: sandbox_vm: cc line 3"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 4 (tests/integration/daemon/sandbox_fuse.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 $(pkg-config --cflags fuse) tests/integration/daemon/sandbox_fuse.c -o .out/o3 $(pkg-config --libs fuse) || { echo "FAIL: sandbox_vm: cc line 4"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 5 (tests/unit/spawn/spawn_stub.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 tests/unit/spawn/spawn_stub.c -o .out/o4 || { echo "FAIL: sandbox_vm: cc line 5"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 6 (src/probe/main.c)"
cc -std=c17 -O2 -I include -I src/probe -I src/common $(pkg-config --cflags libntfs-3g) src/probe/main.c src/probe/cli.c src/probe/probe.c src/probe/devio.c src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c src/common/mftmirr.c src/common/state_rank.c -framework CoreFoundation -o .out/o5 $(pkg-config --libs --static libntfs-3g) || { echo "FAIL: sandbox_vm: cc line 6"; rc=1; }
built=$((built + 1))
echo "== sandbox_vm: cc line 7 (src/volmark/main.c)"
cc -std=c17 -O2 -I include -I src/volmark -I src/common $(pkg-config --cflags libntfs-3g) src/volmark/main.c src/volmark/cli.c src/volmark/volmark.c src/volmark/syncmirror.c src/volmark/vdev.c src/volmark/args.c src/common/mftmirr.c -framework CoreFoundation -o .out/o6 $(pkg-config --libs --static libntfs-3g) || { echo "FAIL: sandbox_vm: cc line 7"; rc=1; }
built=$((built + 1))
cd "$root/errwatch_vm" && mkdir -p .out || exit 2
echo "== errwatch_vm: cc line 1 (tests/integration/daemon/errwatch_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize tests/integration/daemon/errwatch_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/common/log.c src/policy/policy.c -o .out/o0 || { echo "FAIL: errwatch_vm: cc line 1"; rc=1; }
built=$((built + 1))
cd "$root/journal_vm" && mkdir -p .out || exit 2
echo "== journal_vm: cc line 1 (tests/integration/daemon/journal_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize -I src/journal -I src/probe tests/integration/daemon/journal_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/daemon/session.c src/daemon/ctl_journal.c src/daemon/ctl_repair_mirror.c src/daemon/ctl_parse.c src/daemon/da.c src/daemon/da_filter.c src/probe/nfc.c src/probe/nfc_utf8.c src/journal/journal.c src/common/log.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/policy/policy.c src/probe/state.c src/common/state_rank.c -framework DiskArbitration -framework CoreFoundation -o .out/o0 || { echo "FAIL: journal_vm: cc line 1"; rc=1; }
built=$((built + 1))
echo "== journal_vm: cc line 2 (tests/integration/daemon/journal_stub.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 tests/integration/daemon/journal_stub.c -o .out/o1 || { echo "FAIL: journal_vm: cc line 2"; rc=1; }
built=$((built + 1))
echo "== journal_vm: cc line 3 (src/probe/main.c)"
cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs src/probe/main.c src/probe/cli.c src/probe/probe.c src/probe/devio.c src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c src/common/mftmirr.c src/common/state_rank.c -framework CoreFoundation -o .out/o2 $nlibs || { echo "FAIL: journal_vm: cc line 3"; rc=1; }
built=$((built + 1))
echo "== journal_vm: cc line 4 (src/volmark/main.c)"
cc -std=c17 -O2 -I include -I src/volmark -I src/common $ntfs src/volmark/main.c src/volmark/cli.c src/volmark/volmark.c src/volmark/syncmirror.c src/volmark/vdev.c src/volmark/args.c src/common/mftmirr.c -framework CoreFoundation -o .out/o3 $nlibs || { echo "FAIL: journal_vm: cc line 4"; rc=1; }
built=$((built + 1))
echo "== journal_vm: cc line 5 (tests/tools/setvolflags.c)"
cc -std=c17 -O2 -Wall -Wextra -Werror -D_DARWIN_C_SOURCE=1 $ntfs tests/tools/setvolflags.c -framework CoreFoundation -o .out/o4 $nlibs || { echo "FAIL: journal_vm: cc line 5"; rc=1; }
built=$((built + 1))
echo "== journal_vm: cc line 6 (tests/tools/logfile_mark.c)"
cc -std=c17 -O2 -Wall -Wextra -Werror -D_DARWIN_C_SOURCE=1 $ntfs tests/tools/logfile_mark.c -framework CoreFoundation -o .out/o5 $nlibs || { echo "FAIL: journal_vm: cc line 6"; rc=1; }
built=$((built + 1))
cd "$root/dmn_mirror_vm" && mkdir -p .out || exit 2
echo "== dmn_mirror_vm: cc line 1 (tests/integration/daemon/dmn_mirror_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -DNTFSMAC_TEST_SEAMS -I include -I src/daemon -I src/sanitize -I src/journal -I src/probe tests/integration/daemon/dmn_mirror_vm.c src/daemon/spawn.c src/daemon/unreaped.c src/daemon/spawn_holder.c src/daemon/usermap.c src/daemon/usermap_file.c src/daemon/status.c src/daemon/errwatch.c src/daemon/errwatch_io.c src/daemon/session.c src/daemon/ctl_journal.c src/daemon/ctl_repair_mirror.c src/daemon/ctl_parse.c src/daemon/da.c src/daemon/da_filter.c src/probe/nfc.c src/probe/nfc_utf8.c src/journal/journal.c src/common/log.c src/options/options.c src/options/argv_check.c src/sanitize/label.c src/sanitize/display.c src/sanitize/leaf.c src/sanitize/verdict.c src/common/label_cp.c src/policy/policy.c src/probe/state.c src/common/state_rank.c -framework DiskArbitration -framework CoreFoundation -o .out/o0 || { echo "FAIL: dmn_mirror_vm: cc line 1"; rc=1; }
built=$((built + 1))
echo "== dmn_mirror_vm: cc line 2 (tests/integration/daemon/journal_stub.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 tests/integration/daemon/journal_stub.c -o .out/o1 || { echo "FAIL: dmn_mirror_vm: cc line 2"; rc=1; }
built=$((built + 1))
echo "== dmn_mirror_vm: cc line 3 (src/probe/main.c)"
cc -std=c17 -O2 -I include -I src/probe -I src/common $ntfs src/probe/main.c src/probe/cli.c src/probe/probe.c src/probe/devio.c src/probe/names.c src/probe/nfc.c src/probe/state.c src/probe/text.c src/probe/json.c src/common/mftmirr.c src/common/state_rank.c -framework CoreFoundation -o .out/o2 $nlibs || { echo "FAIL: dmn_mirror_vm: cc line 3"; rc=1; }
built=$((built + 1))
echo "== dmn_mirror_vm: cc line 4 (src/volmark/main.c)"
cc -std=c17 -Wall -Wextra -O2 -I include -I src/volmark -I src/common $ntfs src/volmark/main.c src/volmark/cli.c src/volmark/volmark.c src/volmark/syncmirror.c src/volmark/vdev.c src/volmark/args.c src/common/mftmirr.c -framework CoreFoundation -o .out/o3 $nlibs || { echo "FAIL: dmn_mirror_vm: cc line 4"; rc=1; }
built=$((built + 1))
echo "== dmn_mirror_vm: cc line 5 (tests/tools/logfile_mark.c)"
cc -std=c17 -O2 -Wall -Wextra -Werror -D_DARWIN_C_SOURCE=1 $ntfs tests/tools/logfile_mark.c -framework CoreFoundation -o .out/o4 $nlibs || { echo "FAIL: dmn_mirror_vm: cc line 5"; rc=1; }
built=$((built + 1))
cd "$root/xpc_vm" && mkdir -p .out || exit 2
echo "== xpc_vm: cc line 1 (tests/integration/daemon/xpc_vm.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -I include -I src/daemon tests/integration/daemon/xpc_vm.c src/daemon/ctl.c src/daemon/ctl_peer.c src/daemon/ctl_sys.c src/daemon/ctl_parse.c src/daemon/ctl_xpc.c src/daemon/instance.c src/daemon/status.c -framework Security -framework CoreFoundation -o .out/o0 || { echo "FAIL: xpc_vm: cc line 1"; rc=1; }
built=$((built + 1))
echo "== xpc_vm: cc line 2 (src/cli/authz.c)"
cc -std=c17 -Wall -Wextra -Werror -O2 -I include -I src/daemon -I src/cli src/cli/authz.c src/cli/cli.c src/cli/client.c src/cli/cmd_journal.c src/cli/cmd_repair.c src/cli/json.c src/cli/priv.c src/cli/reasons.c src/cli/render.c src/cli/req.c src/cli/xpc_client.c src/cli/main.c src/daemon/ctl_parse.c -framework Security -framework CoreFoundation -o .out/o1 || { echo "FAIL: xpc_vm: cc line 2"; rc=1; }
built=$((built + 1))
echo "guest-build: $built cc lines run, exit $rc"
exit $rc
