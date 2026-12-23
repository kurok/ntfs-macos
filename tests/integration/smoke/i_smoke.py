# SPDX-License-Identifier: GPL-2.0-or-later
"""I-SMOKE-02 (T-M7-132): fd_pass.sh as a harness case, so that a full run in Environment B records it.

The script mounts an image through an inherited descriptor and checks that patch 0003 of NTFS-3G refuses a read/write
request on a read-only descriptor and every request on a write-only one. No other test checks the two refusals: the
daemon always passes a descriptor of the right mode. fd_pass is the only command that runs with sudo -n.
"""

import os
import shlex

from harness import Fail, case
from harness.volume import guest_tool

SCRIPT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "fd_pass.sh")
SIZE = 64 * 1024 * 1024
# The checks of fd_pass.sh with its default cases on an image file: build 1, rw 6, ro 7, three refusals of 5 each, ntfsfix 1.
# A check that is left out without a failure is seen by this number (docs/TEST_STRATEGY.md section 4.2).
CHECKS = 30
LIMIT = 300  # seconds; a good run takes about 30


@case("I-SMOKE-02", envs=("B",), title="mount through an inherited descriptor, and the refusals of patch 0003")
def i_smoke_02(ctx):
    vol = ctx.volume(SIZE)
    cmd = "NTFS3G=%s NTFSFIX=%s sh %s %s %d 2>&1" % (
        shlex.quote(guest_tool("ntfs-3g") or "ntfs-3g"), shlex.quote(guest_tool("ntfsfix") or "ntfsfix"),
        shlex.quote(SCRIPT), shlex.quote(vol.img), SIZE)
    r = ctx.sh(cmd, check=False, timeout=LIMIT)
    with open(ctx.evidence_file("fd_pass.txt"), "wb") as f:
        f.write(r.out)
    lines = r.out.decode("utf-8", "replace").splitlines()
    passed = sum(1 for x in lines if x.startswith("PASS: "))
    failed = [x for x in lines if x.startswith("FAIL: ")]
    if r.rc != 0 or failed or passed != CHECKS:
        why = "stopped at the time limit of %d s" % LIMIT if r.rc == 124 else "exit %d" % r.rc
        raise Fail("fd_pass.sh: %s, %d PASS lines, expected exit 0 and %d%s"
                   % (why, passed, CHECKS, "".join("; " + x for x in failed[:5])))
