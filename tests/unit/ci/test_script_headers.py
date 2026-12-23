#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""The help of the shell scripts, and the check that a guest script runs in a guest (T-M7-136).

Many scripts answer --help with their own header: `awk` or `sed` prints lines of "$0". With a fixed last line the help
loses its end, or prints code, as soon as the header changes. This test finds every such printer and compares what it
prints with the comment lines of the header. It runs `SCRIPT --help`, and for tart.sh, which needs tart first, the
printer alone.

A guest script installs, mounts and removes as root, so it must stop at once on a machine that is no guest: it asks
kern.hv_vmm_present, or sources dmn_lib.sh, which does.
"""
import os
import re
import subprocess
import unittest

REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__)))))
# a command of the script that prints lines of the script itself, with the filters after it. An argument is quoted or bare
_ARG = r"""(?:'[^']*'|"(?!\$\{?0)[^"]*"|[^\s|;&'"$()]+)"""
PRINTER = re.compile(r"""\b(?:sed|awk|head|tail)(?:[ \t]+%s)+[ \t]+"?\$(?:0\b|\{0\})"?(?:[ \t]*\|[ \t]*(?:sed|awk|head|tail)(?:[ \t]+%s)+)*"""
                     % (_ARG, _ARG))
# a last line that is a number: head, and `4,7p` or `7q` of sed
FIXED = re.compile(r"\bhead\b|\bsed\b[^|]*\b(?:\d+,\d+[ \t]*p|\d+[ \t]*q)\b")
# {script: reason}: --help is not run, only the printer. An entry that is not true any more fails.
PRINTER_ONLY = {"vm/macos/tart.sh": "needs tart before it reads its arguments, and has no --help"}


def read(rel):
    with open(os.path.join(REPO, rel), encoding="utf-8") as f:
        return f.read()


def shell_scripts():
    out = []
    for top in ("packaging", "scripts", "tests", "vm"):
        for dp, dn, fns in os.walk(os.path.join(REPO, top)):
            dn[:] = [d for d in dn if os.path.relpath(os.path.join(dp, d), REPO) != "tests/results"]
            out += [os.path.relpath(os.path.join(dp, fn), REPO) for fn in fns if fn.endswith(".sh")]
    return sorted(out)


def header(text):
    """the comment lines after `#!`, without the comment sign"""
    out = []
    for line in text.splitlines()[1:]:
        if not line.startswith("#"):
            break
        out.append(re.sub(r"^# ?", "", line))
    return out


def code_of(text):
    return "\n".join(x for x in text.splitlines() if not x.lstrip().startswith("#"))


def printers():
    """{script: its printer commands}, for every script that prints lines of itself"""
    found = {rel: PRINTER.findall(code_of(read(rel))) for rel in shell_scripts()}
    return {rel: cmds for rel, cmds in found.items() if cmds}


class Help(unittest.TestCase):
    def test_the_whole_header_and_no_code(self):
        found = printers()
        self.assertGreaterEqual(len(found), 30, "the search does not find the scripts any more")
        for rel, cmds in sorted(found.items()):
            path = os.path.join(REPO, rel)
            # with `sh -c COMMAND NAME`, NAME is "$0"
            argv = ["sh", "-c", cmds[0], path] if rel in PRINTER_ONLY else ["sh", path, "--help"]
            with self.subTest(script=rel):
                r = subprocess.run(argv, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
                self.assertEqual(r.returncode, 0)
                got = r.stdout.decode("utf-8").splitlines()
                self.assertEqual([x for x in got if x.startswith("set -")], [])
                got, want = [re.sub(r"^# ?", "", x) for x in got], header(read(rel))
                self.assertEqual(got[-1:], want[-1:], "the help does not end with the header")
                # only the licence line and the empty line after it may be missing at the start
                self.assertEqual(got, want[len(want) - len(got):])
                self.assertEqual([x for x in want[:len(want) - len(got)] if x and not x.startswith("SPDX-")], [])

    def test_no_fixed_last_line(self):
        self.assertEqual([(rel, c) for rel, cmds in sorted(printers().items()) for c in cmds if FIXED.search(c)], [])

    def test_no_stale_exemption(self):
        found = printers()
        for rel in PRINTER_ONLY:
            self.assertIn(rel, found, "prints no header: take it out of PRINTER_ONLY")
            self.assertNotIn("--help", code_of(read(rel)), "%s handles --help: take it out of PRINTER_ONLY" % rel)

    def test_the_search_knows_every_form(self):
        fixed = ("""sed -n '4,7p' "$0\"""", """sed -n "4,7p" "$0\"""", """sed -n 4,7p "$0\"""", "sed -n 4,7p $0", """sed -n -e '4,7p' "${0}\"""",
                 """sed 7q "$0\"""", """head -n 7 "$0\"""", """head -7 "$0" | sed 's/^# //'""", """tail -n +4 "$0" | head -n 4""")
        good = ("""awk 'NR < 4 { next } /^#/ { print; next } { exit }' "$0" | sed 's/^# \\{0,1\\}//'""",
                """sed -n '4,/^set -eu$/p' "$0" | sed '$d' | sed 's/^# \\{0,1\\}//'""")
        other = ("""here=$(cd -- "$(dirname -- "$0")" && pwd)""", """awk '{ print $0 }' "$f\"""", """head -n 1 "$f"; echo "$0: no\"""",
                 """echo "$f" | head -n 1 || echo "$0\"""")
        for cmd in fixed + good:
            self.assertEqual(PRINTER.findall("\t-h) %s; exit 0 ;;" % cmd), [cmd])
            self.assertEqual(bool(FIXED.search(cmd)), cmd in fixed, cmd)
        for text in other:
            self.assertEqual(PRINTER.findall(text), [], text)


class GuestOnly(unittest.TestCase):
    CHECK = re.compile(r"""^\[ "\$\(/usr/sbin/sysctl -n kern\.hv_vmm_present 2>/dev/null\)" = 1 \] \|\| \{ echo "\$0: guest only" >&2; exit 2; \}$""")

    def test_every_guest_script_refuses_another_machine(self):
        guest = [rel for rel in shell_scripts() if rel.startswith("tests/") and rel.endswith("_guest.sh")]
        self.assertGreaterEqual(len(guest), 15, "the search does not find the scripts any more")
        for rel in guest:
            code = code_of(read(rel)).splitlines()
            with self.subTest(script=rel):
                self.assertTrue([x for x in code if "kern.hv_vmm_present" in x or re.match(r"\s*\. .*dmn_lib\.sh", x)],
                                "no check of kern.hv_vmm_present")

    def test_the_scripts_that_install_check_first(self):
        """they install the product with sudo: nothing but `set` may come before the check"""
        for rel in ("packaging/pkg_vm_guest.sh", "packaging/pkg_release_vm_guest.sh", "packaging/pkg_preflight_vm_guest.sh",
                    "daemon/attach_vm_guest.sh"):
            code = [x for x in code_of(read("tests/integration/" + rel)).splitlines() if x]
            self.assertEqual(code[0], "set -u", rel)
            self.assertRegex(code[1], self.CHECK, rel)


if __name__ == "__main__":
    unittest.main()
