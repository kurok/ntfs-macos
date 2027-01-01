#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""tests/integration/daemon/dmn_waits.sh, the questions and waits of the VM suites, with stand-ins: no VM (T-M7-82).

A wait for "the volume is gone" or "the volume left Mounted" must not end because the daemon did not answer: a crash
at the event that a case tests would then count as a pass. The helper file is sourced in a shell whose PATH starts
with stand-ins for sudo, launchctl, hdiutil, ps and mount, and $CLI is a stand-in for the command-line tool: one that
prints an error and exits 1, one that hangs, one with an empty list, and some with a volume. Checked:
  - Answers: the helpers with each of these stand-ins; the definitions that the suites had before (OLD_FORMS) are run
    with the same ones, and must be wrong there, else the stand-ins do not show the fault;
  - Waits: wait_for ends at its number of seconds although the check is slow, and leaves the caller's variables alone;
  - Holders: nobody holds a device only when lsof gave a list without it (T-M7-142);
  - Suites: no script that sources dmn_lib.sh has a definition of its own of these helpers, no wait is built on an
    empty answer, I-DMN-14, I-DMN-16 and each S-DISC repetition compare the daemon's process id;
  - CopyLists: every tar list that sends dmn_lib.sh to a guest sends the helper file too, and all that build_tools compiles;
  - KillDaemon: tests/stress/disconnect/run.sh refuses --kill-daemon (the negative proof) in a criterion run;
  - Watch: dmn_watch.pl, which runs beside a wait, shows a late question, and is quiet about one in time.
Usage: tests/unit/ci/test_dmn_waits.py   (exit 0 = all pass, 77 = no perl)
  DMN_WAITS=FILE tests the helpers of FILE instead, for a mutation check.
"""
import os
import re
import shutil
import stat
import subprocess
import sys
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
REPO = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
LIB = "tests/integration/daemon/dmn_lib.sh"
WAITS = "tests/integration/daemon/dmn_waits.sh"
WAITS_FILE = os.environ.get("DMN_WAITS") or os.path.join(REPO, WAITS)
DISC_RUN = "tests/stress/disconnect/run.sh"
WATCH = "tests/integration/daemon/dmn_watch.pl"
UNMOUNT = "tests/integration/daemon/dmn_unmount_guest.sh"

sys.path.insert(0, HERE)
import check_guest_sources  # noqa: E402  (logical_lines, covered: the tar lists of the VM scripts)

# the stand-ins for the command-line tool: $1 is list or status
HEAD = "BSD    LABEL  STATE  MOUNT  MOUNTPOINT  REASON"
CLIS = {
    "error": 'echo "ntfsmac: the daemon does not answer" >&2; exit 1',
    "hang": "exec sleep 25",
    "empty": 'case $1 in list) echo "No NTFS volumes." ;; *) echo "The daemon does not know this volume." >&2; exit 1 ;; esac',
    # the first question is answered, then the daemon is gone
    "dies": 'n=$(cat "$T/asked" 2>/dev/null || echo 0); echo $((n + 1)) >"$T/asked"\n'
            '[ "$n" -eq 0 ] || { echo "ntfsmac: the daemon does not answer" >&2; exit 1; }\n'
            'echo "%s"; echo "disk9  VOL  Mounted  rw  /Volumes/VOL  -"' % HEAD,
    # the session journal is busy for the first two questions
    "busy": 'n=$(cat "$T/asked" 2>/dev/null || echo 0); echo $((n + 1)) >"$T/asked"\n'
            '[ "$n" -ge 2 ] || { echo "The daemon is busy with the session journal (a repair or a mount is running)."; exit 1; }\n'
            'echo "disk9:"; echo "  state: Mounted"; echo "  mount: rw"',
    # question N gets the state N of $FAKE_STATES (STATE or STATE/MOUNT), later ones the last
    "flaps": 'n=$(($(cat "$T/asked" 2>/dev/null || echo 0) + 1)); echo $n >"$T/asked"\n'
             'set -- $FAKE_STATES; [ $n -le $# ] || n=$#; shift $((n - 1))\n'
             'echo "disk9:"; echo "  state: ${1%/*}"; case $1 in */*) echo "  mount: ${1#*/}" ;; esac',
    # the row is there, and then the answer to `status` stops in the middle: the daemon died, or the deadline ended it
    "half": 'case $1 in list) echo "%s"; echo "disk9  VOL  Mounted  rw  /Volumes/VOL  -" ;; *) printf "disk9:\\n  state: Mou"; exit 1 ;; esac' % HEAD,
    "halfhang": 'case $1 in list) echo "%s"; echo "disk9  VOL  Mounted  rw  /Volumes/VOL  -" ;; '
                '*) printf "disk9:\\n  state: Mou"; exec sleep 25 ;; esac' % HEAD,
    # the two forms of the reason line: the token alone, and the token with its text
    "reason": 'echo "disk9:"; echo "  state: Failed"; echo "  reason: spawn"',
    "reasontext": 'echo "disk9:"; echo "  state: Failed"; echo "  reason: spawn: The file system program did not start: see the log."',
}
for _state in ("Mounted", "Unmounting", "Failed", "Appeared"):
    CLIS[_state] = ('case $1 in list) echo "%s"; echo "disk9  VOL  %s  rw  /Volumes/VOL  -" ;; '
                    'status) echo "$2:"; echo "  state: %s"; echo "  mount: rw" ;; esac' % (HEAD, _state, _state))
# A stand-in never hands a command that it does not know to the host: it writes it down, and the test fails (check_refused).
REFUSE = 'refuse() { echo "${0##*/} $*" >>"$T/refused"; echo "stand-in ${0##*/}: refused: $*" >&2; exit 97; }\n'
STUBS = {
    "sudo": REFUSE + '[ "$1" = -n ] && shift; case $1 in launchctl | lsof) exec "$@" ;; *) refuse "$@" ;; esac',
    # a whole list (FAKE_LSOF=list: $FAKE_ROWS after a line that every list has), no list (fail: as an error, or as for a
    # process that has ended), or one that the time limit cut off before the line of the holder
    "lsof": 'echo x >>"$T/lsof.asked"\ncase ${FAKE_LSOF:-fail} in list) ;; cut) echo "launchd 1 root cwd DIR 1,18 704 2 /"; exit 142 ;;\n'
            'later) [ "$(wc -l <"$T/lsof.asked")" -ge 3 ] || exit 1 ;; *) exit 1 ;; esac\n'
            'case $* in *"-F ftn"*) echo p4242 ;; *) echo "launchd 1 root cwd DIR 1,18 704 2 /" ;; esac\n'
            '[ -z "${FAKE_ROWS:-}" ] || printf "%s\\n" "$FAKE_ROWS"',
    "launchctl": '[ -z "${FAKE_PID:-}" ] || printf "\\tstate = running\\n\\tpid = %s\\n" "$FAKE_PID"',
    "ps": 'printf "%s\\n" "${FAKE_PS:-}"',
    "mount": 'printf "%s\\n" "${FAKE_MOUNT:-}"',
    "hdiutil": '[ "${FAKE_HDIUTIL:-}" != hang ] || exec sleep 25\n[ "${FAKE_HDIUTIL:-}" != fail ] || { echo "attach failed"; exit 1; }\n'
               'echo "$*" >"$T/hdiutil.args"; echo "/dev/disk9   "; echo "/dev/disk9s1  "',
    "osascript": 'echo "$*" >>"$T/osascript.args"\ncase ${FAKE_AE:-} in yes) echo "Macintosh HD" ;; hang) exec sleep 25 ;;\n'
                 '*) echo "execution error: Not authorized to send Apple events to Finder. (-1743)" >&2; exit 1 ;; esac',
}
# what the suites had before T-M7-82 (dmn_lib.sh, disc_guest.sh, dmn_kill_guest.sh at e9f5529)
OLD_FORMS = '''
list() { "$CLI" list 2>&1; }
row() { list | awk -v b="$1" '$1 == b { print }'; }
sget() { "$CLI" status "$1" 2>&1 | sed -n "s/^  $2: //p" | head -1; }
state_of() { sget "$1" state; }
gone() { [ -z "$(row "$1")" ]; }
left_mounted() { [ "$(state_of "$1")" != Mounted ]; }
'''


# the same for the questions to lsof before T-M7-142
OLD_LSOF = '''
dev_holders() { tmo 60 sudo -n lsof -nP 2>/dev/null | grep -E "/dev/r?$1(s[0-9]+)?\\$"; }
no_device_holder() { [ -z "$(dev_holders "$1")" ]; }
'''


def read(rel):
    with open(os.path.join(REPO, rel), encoding="utf-8") as f:
        return f.read()


def check_refused(case, t):
    """fail when a stand-in in the directory T was asked for something that it does not simulate"""
    p = os.path.join(t, "refused")
    if os.path.exists(p):
        with open(p) as f:
            case.fail("a command that the stand-ins do not simulate: " + f.read())


def body_of(rel, *names):
    """the text of the functions NAMES of a script (one line, or up to the first line that is only `}`)"""
    text, out = read(rel), []
    for n in names:
        m = re.search(r"(?m)^%s\(\) \{(.*\}$|(\n|.)*?\n\}$)" % re.escape(n), text)
        assert m, "%s has no function %s" % (rel, n)
        out.append(m.group(0))
    return "\n".join(out) + "\n"


def functions(text):
    """names of the functions that a shell text defines (also `name() {` inside another line, as `if x; then f() {`)"""
    return set(re.findall(r"^[ \t]*([A-Za-z_]\w*)\(\)", text, re.M))


class Helpers(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.t = self.tmp.name
        self.bin = os.path.join(self.t, "bin")
        os.mkdir(self.bin)
        for name, body in list(STUBS.items()) + [("cli-" + k, v) for k, v in CLIS.items()]:
            p = os.path.join(self.bin, name)
            with open(p, "w") as f:
                f.write("#!/bin/sh\n" + body + "\n")
            os.chmod(p, os.stat(p).st_mode | stat.S_IXUSR)

    def sh(self, cli, code, source=None, **env):
        """run CODE in a shell that has sourced the helpers, with the stand-in CLI -> (exit status, stdout)

        Only a stand-in that hangs gets the short limit: one that answers can need more than 1 s on a busy host (T-M7-176).
        """
        ask, attach = ("1" if h else "20" for h in (cli.endswith("hang"), env.get("FAKE_HDIUTIL") == "hang"))
        asked = os.path.join(self.t, "asked")
        if os.path.exists(asked):
            os.unlink(asked)
        e = dict(os.environ, PATH=self.bin + ":" + os.environ.get("PATH", "/usr/bin:/bin"), T=self.t, DMN_ASK_S=ask, DMN_ATTACH_S=attach,
                 CLI=os.path.join(self.bin, "cli-" + cli), INSTALL="/opt/x", LABEL="org.example.job")
        e.update(env)
        pre = 'set -u\n. "$0" || exit 99\n' if source is None else source
        r = subprocess.run(["sh", "-c", pre + "\n" + code, WAITS_FILE], env=e, capture_output=True, text=True, timeout=60)
        self.assertNotEqual(r.returncode, 99, "%s cannot be sourced: %s" % (WAITS_FILE, r.stderr))
        self.assertNotIn("not found", r.stderr, r.stderr)
        check_refused(self, self.t)
        return r.returncode, r.stdout

    def true(self, cli, code, **env):
        self.assertEqual(self.sh(cli, code, **env)[0], 0, "with the stand-in '%s' this must be true: %s" % (cli, code))

    def false(self, cli, code, **env):
        self.assertNotEqual(self.sh(cli, code, **env)[0], 0, "with the stand-in '%s' this must be false: %s" % (cli, code))


class Answers(Helpers):
    def test_no_answer_is_not_gone_and_not_left_mounted(self):
        for cli in ("error", "hang"):
            for code in ("gone disk9", "left_mounted disk9", "settled_after disk9", "answers", "same_daemon 42"):
                with self.subTest(cli=cli, code=code):
                    t0 = time.time()
                    self.false(cli, code, FAKE_PID="42")
                    self.assertLess(time.time() - t0, 20, "a question has a deadline of its own")

    def test_an_empty_list_is_an_answer(self):
        self.true("empty", "answers")
        self.true("empty", "gone disk9")
        self.true("empty", "settled_after disk9")
        self.false("empty", "left_mounted disk9")  # a volume that is gone has no state

    def test_a_volume_that_is_there(self):
        self.false("Mounted", "gone disk9")
        self.true("Mounted", "gone disk8")
        self.false("Mounted", "left_mounted disk9")
        for s in ("Unmounting", "Failed", "Appeared"):
            self.true(s, "left_mounted disk9")
            self.false(s, "gone disk9")
        self.false("Unmounting", "settled_after disk9")
        self.true("Failed", "settled_after disk9")
        self.false("Failed", "settled_after disk9", FAKE_PS="/opt/x/ntfsmac-volmark")

    def test_a_daemon_that_dies_between_two_questions(self):
        # "it answers" and "there is no row" must come from ONE answer: here the first answer has the row
        self.false("dies", "gone disk9")

    def test_the_old_forms_fail_with_these_stand_ins(self):
        for cli in ("error", "hang"):
            old = OLD_FORMS if cli == "error" else OLD_FORMS.replace('"$CLI"', 'perl -e "alarm 1; exec @ARGV" "$CLI"')
            for code in ("gone disk9", "left_mounted disk9"):
                self.assertEqual(self.sh(cli, code, source=old)[0], 0, "the stand-in '%s' does not show the fault: %s" % (cli, code))

    def test_same_daemon(self):
        self.true("empty", "same_daemon 42", FAKE_PID="42")
        self.false("empty", "same_daemon 42", FAKE_PID="43")
        self.false("empty", "same_daemon 42", FAKE_PID="")
        self.false("empty", "same_daemon ''", FAKE_PID="")  # a pid that was never recorded proves nothing
        self.true("empty", "new_daemon 42", FAKE_PID="43")
        self.false("empty", "new_daemon 42", FAKE_PID="42")
        self.false("empty", "new_daemon 42", FAKE_PID="")

    def test_a_busy_journal_is_asked_again(self):
        self.assertEqual(self.sh("busy", "sget disk9 state")[1], "Mounted\n")
        self.true("busy", "has_state disk9 Mounted")

    def test_half_an_answer_is_no_state(self):
        for cli in ("half", "halfhang"):
            for code in ("left_mounted disk9", "settled_after disk9", "has_state disk9 Mou", "status_of disk9", "sget disk9 state"):
                with self.subTest(cli=cli, code=code):
                    self.false(cli, code)
            self.assertEqual(self.sh(cli, "state_of disk9")[1], "")
        self.true("Mounted", "status_of disk9")
        self.assertEqual(self.sh("Mounted", "sget disk9 state"), (0, "Mounted\n"))

    def test_the_reason_is_the_token(self):
        for cli in ("reason", "reasontext"):
            with self.subTest(cli=cli):
                self.assertEqual(self.sh(cli, "reason_of disk9")[1], "spawn\n")
        self.assertEqual(self.sh("reasontext", "sget disk9 reason")[1], "spawn: The file system program did not start: see the log.\n")

    def test_processes_mounts_and_paths(self):
        self.true("empty", "no_workers", FAKE_PS="1 /sbin/launchd")
        self.false("empty", "no_workers", FAKE_PS="77 /opt/x/ntfsmac-worker")
        self.true("empty", "no_fuse_mounts", FAKE_MOUNT="/dev/disk3s1 on / (apfs)")
        self.false("empty", "no_fuse_mounts", FAKE_MOUNT="/dev/disk7s1 on /Volumes/V (macfuse, local)")
        self.true("empty", 'path_gone "$T/none"')
        self.false("empty", 'path_gone "$T/bin"')
        self.false("empty", "path_gone ''")  # an unknown mount point is not a removed one

    def test_attach_image(self):
        self.assertEqual(self.sh("empty", 'attach_image "$T/a.img"'), (0, "disk9\n"))
        with open(os.path.join(self.t, "hdiutil.args")) as f:
            self.assertIn("attach -nomount", f.read())
        self.assertEqual(self.sh("empty", 'attach_image_auto "$T/a.img"'), (0, "disk9\n"))
        with open(os.path.join(self.t, "hdiutil.args")) as f:
            self.assertNotIn("-nomount", f.read())
        for how in ("fail", "hang"):
            t0 = time.time()
            rc, out = self.sh("empty", 'attach_image "$T/a.img"', FAKE_HDIUTIL=how)
            self.assertEqual((rc != 0, out), (True, ""), how)
            self.assertLess(time.time() - t0, 20)


class Waits(Helpers):
    def test_the_number_is_seconds_not_rounds(self):
        t0 = time.time()
        self.false("empty", "slow() { sleep 2; return 1; }; wait_for 3 slow")
        self.assertLess(time.time() - t0, 9, "3 rounds of a check of 2 s would take 9 s")
        t0 = time.time()
        self.false("empty", "wait_for 2 false")
        self.assertGreaterEqual(time.time() - t0, 2, "a wait is never shorter than its number")

    def test_a_check_with_a_deadline_does_not_change_the_wait(self):
        # tmo and wait_for in one shell: with a shared variable the limit of the question became the end of the wait. This
        # stand-in only prints an error, so the short limit here costs no answer.
        t0 = time.time()
        self.false("error", "wait_for 4 gone disk9", DMN_ASK_S="1")
        dt = time.time() - t0
        self.assertTrue(4 <= dt < 15, dt)

    def test_wait_settled_needs_the_same_end_state_twice(self):
        for states, asked in (("Mounted", 2), ("Failed", 2), ("Mounting Mounted", 3),
                              ("Mounted Unmounting Failed", 4),       # Mounted was not the end
                              ("Mounted Failed", 4),                  # two end states, but not the same one
                              ("Mounted/rw Mounted/ro", 4)):          # the same state in another mode
            with self.subTest(states=states):
                self.true("flaps", "wait_settled 10 disk9", FAKE_STATES=states)
                with open(os.path.join(self.t, "asked")) as f:
                    self.assertEqual(int(f.read()), asked)
        t0 = time.time()
        self.true("flaps", "steady_row disk9", FAKE_STATES="Mounted")
        self.assertGreaterEqual(time.time() - t0, 0.5)
        self.false("flaps", "wait_settled 1 disk9", FAKE_STATES="Mounting")
        for cli in ("error", "empty", "half"):
            self.false(cli, "wait_settled 1 disk9")  # no answer is no state

    def ae(self, code, **env):
        """run CODE after apple_events -> (its stdout, how often osascript was called in all)"""
        out = self.sh("empty", code, AE_FILE=os.path.join(self.t, "ae"), **env)[1]
        with open(os.path.join(self.t, "osascript.args")) as f:
            return out, len(f.read().splitlines())

    AE = 'if apple_events %s; then echo "yes $ae_rc"; else echo "no $ae_rc $ae_out"; fi'

    def test_apple_events_are_asked_once_for_all_suites(self):
        no = "no 1 execution error: Not authorized to send Apple events to Finder. (-1743)\n"
        self.assertEqual(self.ae(self.AE % ""), (no, 1))
        self.assertEqual(self.ae(self.AE % "", FAKE_AE="yes"), (no, 1))  # the next suite: the kept answer
        # a person attends, or the permission must be there: a kept "no" does not count, and a kept "yes" does
        self.assertEqual(self.ae(self.AE % "5"), (no, 2))
        self.assertEqual(self.ae(self.AE % "5", FAKE_AE="yes"), ("yes 0\n", 3))
        self.assertEqual(self.ae(self.AE % "5"), ("yes 0\n", 3))
        self.assertEqual(self.ae(self.AE % ""), ("yes 0\n", 3))

    def test_apple_events_have_a_limit(self):
        t0 = time.time()
        out, n = self.ae(self.AE % "", FAKE_AE="hang")
        self.assertTrue(9 <= time.time() - t0 < 20, "10 s, not the 40 s and 45 s of the real questions")
        self.assertRegex(out, r"^no [1-9]")
        self.assertEqual(self.ae(self.AE % "", FAKE_AE="hang"), (out, 1))

    def test_the_callers_variables_stay(self):
        rc, out = self.sh("empty", "i=7 t=8 s=9 n=10 p=11; wait_for 1 false; wait_for 1 gone disk9; tmo 5 true; settled_row disk9; "
                                   "wait_settled 1 disk9; AE_FILE=$T/ae; apple_events; "
                                   "same_daemon 1; attach_image x >/dev/null; echo $i $t $s $n $p")
        self.assertEqual(out, "7 8 9 10 11\n")

    def test_tmo(self):
        self.true("empty", "tmo 5 true")
        self.false("empty", "tmo 5 false")
        t0 = time.time()
        self.false("empty", "tmo 1 sleep 30")
        self.assertLess(time.time() - t0, 10)


class Watch(Helpers):
    # the case (group 700) waits in a question that no signal ends; 802 is a process of the watcher itself (%d)
    PS = ("  700   700     1 S    01:00 sh\n  700   801   700 U    00:03 ntfsmac\n  700   802    %d S    00:00 ntfsmac\n"
          "    1    90     1 Ss   10:00 ntfsmacd\n    1    91     1 Ss   10:00 otherd\n    1    92     1 Ss   10:00 thirdd")
    REPORT = "".join("Process:          %s [%s]\nUUID:  0\n  Thread 0x%s  10 samples\n  10  %s + 4 (x + 4) [0x1]\n\n" % r for r in (
        ("ntfsmac", "801", "a1", "caseframe"), ("ntfsmac", "802", "a2", "ownframe"), ("ntfsmacd", "90", "a3", "daemonframe"),
        ("otherd", "91", "a4", "otherframe"), ("thirdd", "92", "a5", "thirdframe"))).replace(
            "caseframe + 4 (x + 4) [0x1]", "caseframe + 4 (x + 4) [0x1] (blocked by turnstile waiting for otherd [91] thread 0xa4)")

    def watch(self, lines, late, cli="Mounted"):
        """run the watcher with LINES in its file; with LATE nothing more comes until it has looked -> its output"""
        with open(os.path.join(self.bin, "spindump"), "w") as f:
            f.write('#!/bin/sh\nwhile [ "$1" != -o ]; do shift; done\nprintf "%s" "$FAKE_REPORT" >"$2"\n')
        with open(os.path.join(self.bin, "ps"), "w") as f:  # the parent of ps is the look, whose parent is the watcher
            f.write('#!/bin/sh\nw=$(/bin/ps -o ppid= -p $PPID)\nprintf "$FAKE_PS\\n" $w\n')
        for n in ("spindump", "ps"):
            os.chmod(os.path.join(self.bin, n), 0o755)
        ask, log = os.path.join(self.t, "ask"), os.path.join(self.t, "log")
        for p, text in ((ask, lines), (log, "an old line\n")):
            with open(p, "w") as f:
                f.write(text)
        env = dict(os.environ, PATH=self.bin + ":" + os.environ["PATH"], T=self.t, FAKE_PS=self.PS, FAKE_REPORT=self.REPORT)
        with open(os.path.join(self.t, "out"), "w+") as out:
            p = subprocess.Popen(["perl", os.path.join(REPO, WATCH), str(int(time.time() * 1000)), ask, log,
                                  os.path.join(self.bin, "cli-" + cli), "disk9", "700"], stdout=out, stderr=out, env=env)
            if late:
                def seen(what, end=time.time() + 40):
                    while time.time() < end:
                        with open(out.name) as f:
                            if what in f.read():
                                return True
                        time.sleep(0.1)
                    return False
                self.assertTrue(seen("LATE"))
                with open(log, "a") as f:
                    f.write("a new line\n")
                self.assertTrue(seen("log: a new line"))
                with open(ask, "a") as f:
                    f.write("answer 'Appeared'\nend\n")
            self.assertEqual(p.wait(timeout=90), 0)
            out.seek(0)
            return out.read()

    def test_a_question_that_hangs_is_shown(self):
        out = self.watch("question\nanswer 'Unmounting'\nquestion\n", True)
        for want in (r"\d ms: process: 801 700 U +00:03 ntfsmac\n", r"process: 90 1 Ss", r"asked again: list: after \d+ ms: BSD .*disk9 ",
                     r"asked again: status disk9: after \d+ ms: .*state: Mounted", r"stack: +10 +caseframe", r"stack: +10 +daemonframe",
                     r"stack: +10 +otherframe", r"answer 'Appeared', after [3-9]\d{3,} ms|answer 'Appeared', after \d{5,} ms",
                     r"ms: 2 questions, the longest \d{4,} ms\nwatch: end\n$"):
            self.assertRegex(out, want)
        for no in ("process: 802", "process: 91", "ownframe", "thirdframe", "an old line"):
            self.assertNotIn(no, out)
        self.assertEqual(out.count("LATE"), 1)

    def test_answers_in_time_are_two_lines(self):
        out = self.watch("question\nanswer 'Unmounting'\nquestion\nanswer 'Appeared'\nend\n", False)
        self.assertRegex(out, r"ms: 2 questions, the longest \d+ ms\nwatch: end\n$")
        self.assertNotIn("LATE", out)

    def test_the_question_of_the_case_is_has_state(self):
        code = body_of(UNMOUNT, "asked_state") + "work=$T; "
        self.true("Appeared", code + "asked_state disk9 Appeared")
        self.false("Unmounting", code + "asked_state disk9 Appeared")
        self.false("error", code + "asked_state disk9 Appeared")
        with open(os.path.join(self.t, "ask")) as f:
            self.assertEqual(f.read(), "question\nanswer 'Appeared'\nquestion\nanswer 'Unmounting'\nquestion\nanswer ''\n")


def suites():
    """the shell scripts that source dmn_lib.sh, and dmn_lib.sh itself (relative paths)"""
    out = [LIB]
    for top, dirs, files in os.walk(os.path.join(REPO, "tests")):
        dirs[:] = [d for d in dirs if d not in ("results", "__pycache__")]
        for f in files:
            rel = os.path.relpath(os.path.join(top, f), REPO)
            if f.endswith(".sh") and re.search(r'^\. "\$d/%s"' % re.escape(LIB), read(rel), re.M):
                out.append(rel)
    return sorted(out)


# A guest that is only files, for the real case code: the daemon is a pid in a file and answers through the stand-ins. A
# SIGKILL of it (or, with CRASH=1, the event itself: the yank or the kill of the worker) makes it silent for 3 s; then
# "launchd" has a new one, which mounts an image that is still attached again, read-only. $T/vol is the volume.
SIM_TICK = """now=$(date +%s)
if [ -f "$T/down" ] && [ "$now" -ge "$(cat "$T/down")" ]; then
	rm "$T/down"; echo $(($(cat "$T/pids") + 1)) >"$T/pids"; cp "$T/pids" "$T/pid"
	[ ! -f "$T/vol" ] || { echo "Mounted ro" >"$T/vol"; mkdir -p "$T/mp"; }
fi
crash() { : >"$T/pid"; echo $(($(date +%s) + 3)) >"$T/down"; }
"""
SIM = {
    "cli": REFUSE + SIM_TICK + """[ ! -f "$T/down" ] || { echo "ntfsmac: the daemon does not answer" >&2; exit 1; }
read -r state mount 2>/dev/null <"$T/vol" || state=
case $1 in
list) echo "%s"; [ -z "$state" ] || echo "disk9  VOL  $state  $mount  $T/mp  dirty_flag_journal" ;;
status) [ -n "$state" ] || { echo "The daemon does not know this volume." >&2; exit 1; }
	printf 'disk9:\\n  state: %%s\\n  mount: %%s\\n  mountpoint: %%s\\n  reason: dirty_flag_journal\\n' "$state" "$mount" "$T/mp" ;;
unmount) echo "Appeared none" >"$T/vol" ;;
*) refuse "$@" ;;
esac""" % HEAD,
    "launchctl": REFUSE + SIM_TICK + '[ "$1" = print ] || refuse "$@"; p=$(cat "$T/pid"); [ -z "$p" ] || printf "\\tpid = %s\\n" "$p"',
    # the two kills are simulated; every other command that changes something, first of all a kill, would act on the host
    "sudo": REFUSE + SIM_TICK + """[ "$1" = -n ] && shift
case $* in
"kill -9 5555") rm -rf "$T/worker" "$T/mp.dead"; mv "$T/mp" "$T/mp.dead"; echo "Appeared none" >"$T/vol"; [ -z "${CRASH:-}" ] || crash ;;
"kill -9 $(cat "$T/pid")") crash ;;
"launchctl print "* | "cat $T/"* | "grep "* | "sh -c rm -f $T/journal/*") exec "$@" ;;
*) refuse "$@" ;;
esac""",
    "ps": 'case $* in *-p*) exec /bin/ps "$@" ;; esac; [ ! -f "$T/worker" ] || echo "5555 $INSTALL/ntfsmac-worker"',
    "mount": ":",
    "sleep": "exec /bin/sleep 0.1",  # the waits are on the wall clock, so shorter pauses change no result
    "hdiutil": REFUSE + """case $1 in
attach) m=ro; [ -d "$T/mp.dead" ] || { m=rw; : >"$T/worker"; }
	mkdir -p "$T/mp"; [ $m = rw ] || cp -R "$T/mp.dead/." "$T/mp/"
	echo "Mounted $m" >"$T/vol"; echo "/dev/disk9" ;;
detach) ! grep -q Mounted "$T/vol" 2>/dev/null || exit 16; rm -f "$T/vol" ;;
info) ;;
*) refuse "$@" ;;
esac""",
}
for _tool in ("umount", "diskutil", "pkill", "killall", "osascript", "open"):
    SIM[_tool] = REFUSE + 'refuse "$@"'
SIM_LIB = """
INSTALL=$T/inst CLI=$T/bin/cli LOG=$T/log CLOG=$T/clog JDIR=$T/journal
prepare() { work=$T/work; mkdir -p "$work/bin"; printf '#!/bin/sh\\necho flags_after=0x0001\\n' >"$work/bin/setvolflags"; chmod +x "$work/bin/setvolflags"; }
start_daemon() { echo 4242 >"$T/pid"; echo 4242 >"$T/pids"; echo "notification: x" >"$LOG"; }
finish() { echo "result: $fail check(s) failed"; [ "$fail" -eq 0 ]; }
journal_count() { echo 1; }
reset_journal() { rm -rf "$T/mp" "$T/mp.dead"; }
dev_holders() { :; }
# the shell has a kill of its own, which no stand-in on PATH can replace: only the writer, a child of the suite, gets a signal
kill() {
	for _k in "$@"; do :; done
	[ "$1" = -0 ] || [ "$_k" = "${wpid:-none}" ] || { echo "kill $*" >>"$T/refused"; return 97; }
	command kill "$@"
}
yank_image() { rm -rf "$T/worker" "$T/vol"; mv "$T/mp" "$T/mp.dead"; [ -z "${CRASH:-}" ] || { : >"$T/pid"; echo $(($(date +%s) + 3)) >"$T/down"; }; }
"""


class Holders(Helpers):
    """T-M7-142: "nobody holds the device" needs a list from lsof: one that failed or was cut off is no look"""
    HOLDER = "ntfsmac-w 5555 root 5u BLK 1,9 0x4000000 700 /dev/%s"
    SAY = 'pass() { echo "PASS: $*"; }; failf() { echo "FAIL: $*"; }; note() { echo "NOTE: $*"; }\n'

    def test_only_a_list_without_the_device_is_no_holder(self):
        self.true("empty", "no_device_holder disk9", FAKE_LSOF="list")
        self.true("empty", "no_device_holder disk9", FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % "disk99s1")
        for dev in ("disk9", "rdisk9", "disk9s1", "rdisk9s2"):
            self.false("empty", "no_device_holder disk9", FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % dev)
        for how in ("fail", "cut"):
            self.false("empty", "no_device_holder disk9", FAKE_LSOF=how)
            self.false("empty", "dev_holders disk9", FAKE_LSOF=how)
        self.assertEqual(self.sh("empty", "dev_holders disk9", FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % "disk9"),
                         (0, self.HOLDER % "disk9" + "\n"))
        self.assertEqual(self.sh("empty", "dev_holders disk9", FAKE_LSOF="list"), (0, ""))

    def test_the_old_forms_fail_with_these_stand_ins(self):
        for how in ("fail", "cut"):
            self.true("empty", OLD_LSOF + "no_device_holder disk9", FAKE_LSOF=how)

    def device(self, **env):
        code = self.SAY + body_of(LIB, "check_no_device_holder") + "check_no_device_holder ID disk9 0"
        return self.sh("empty", code, **env)

    def test_the_check_says_that_it_could_not_look(self):
        rc, out = self.device(FAKE_LSOF="list")
        self.assertEqual((rc, out), (0, "PASS: ID: no process holds /dev/disk9 within 0 s\n"))
        rc, out = self.device(FAKE_LSOF="fail")
        self.assertNotEqual(rc, 0)
        self.assertRegex(out, r"^FAIL: ID: could not look")
        rc, out = self.device(FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % "rdisk9")
        self.assertNotEqual(rc, 0)
        self.assertRegex(out, r"^FAIL: ID: a process still holds /dev/disk9 after 0 s\nNOTE: ntfsmac-w 5555 ")

    def test_a_failed_look_is_asked_again(self):
        self.true("empty", "wait_for 20 no_device_holder disk9", FAKE_LSOF="later")

    def test_other_holders_of_the_stray_suite(self):
        code = body_of("tests/integration/daemon/dmn_stray_guest.sh", "other_holders", "no_other_holder")
        code = "APPLE_SERVER_DIR=/Apple/\n" + code + "no_other_holder disk9"
        self.true("empty", code, FAKE_LSOF="list")
        self.true("empty", code, FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % "disk9", FAKE_PS="/Apple/UVFSService")
        self.false("empty", code, FAKE_LSOF="list", FAKE_ROWS=self.HOLDER % "disk9", FAKE_PS="/opt/x/ntfsmac-worker")
        self.false("empty", code, FAKE_LSOF="fail")

    def dirfds(self, **env):
        code = body_of("tests/integration/daemon/dmn_labels_guest.sh", "dirfd_look", "dirfds") + "DIRFD_S=0\ndirfds"
        return self.sh("empty", code, **dict({"FAKE_PID": "4242"}, **env))[1].strip()

    def test_directory_descriptors_of_the_daemon(self):
        rows = "fcwd\ntDIR\nn/\nf3\ntDIR\nn/Volumes/A\nf4\ntREG\nn/Volumes/A/x\nf5\ntDIR\nn/Volumes/B\nf6\ntDIR\nn/private/var"
        self.assertEqual(self.dirfds(FAKE_LSOF="list", FAKE_ROWS=rows), "2")
        self.assertEqual(self.dirfds(FAKE_LSOF="list"), "0")
        self.assertEqual(self.dirfds(FAKE_LSOF="fail"), "-1")
        self.assertEqual(self.dirfds(FAKE_LSOF="list", FAKE_PID=""), "-1")
        # -1 before and after is no growth of 0
        text = read("tests/integration/daemon/dmn_labels_guest.sh")
        self.assertRegex(text, r'if \[ "\$n0" -ge 0 \] && \[ "\$n1" -ge 0 \]; then\n\s*eq "I-DMN-33: growth')

    # `ps -axo` lists the module, and `ps -p PID` says if it still runs
    MODULE_PS = 'ps() { case $* in *-p*) [ -n "${ALIVE:-}" ] ;; *) for m in $MODULES; do echo "$m /x/io.macfuse.app.fsmodule.macfuse-local"; done ;; esac; }\n'

    def modules(self, **env):
        code = self.MODULE_PS + body_of("tests/stress/kill/kill_guest.sh", "module_all", "modules_idle") + "modules_idle"
        return self.sh("empty", code + ' || { rc=$?; echo "$modules_why"; exit $rc; }', **env)

    def test_modules_idle_needs_a_look_at_every_module_that_runs(self):
        serves = "fsmodule 77 user 5u CHR 1,9 0t0 700 /dev/rdisk12s1"
        self.assertEqual(self.modules(MODULES="77", ALIVE="1", FAKE_LSOF="list")[0], 0)
        self.assertEqual(self.modules(MODULES="", FAKE_LSOF="fail")[0], 0)
        self.assertNotEqual(self.modules(MODULES="77", ALIVE="1", FAKE_LSOF="list", FAKE_ROWS=serves)[0], 0)
        self.assertNotEqual(self.modules(MODULES="77 78", ALIVE="1", FAKE_LSOF="list")[0], 0)  # at most one may stay
        for how in ("fail", "cut"):
            rc, out = self.modules(MODULES="77", ALIVE="1", FAKE_LSOF=how)
            self.assertNotEqual(rc, 0, how)
            self.assertIn("could not look", out)
        # it ended after ps had listed it: not a failure
        self.assertEqual(self.modules(MODULES="77", FAKE_LSOF="fail")[0], 0)


@unittest.skipUnless(sys.platform == "darwin", "the guest scripts are written for macOS")
class Simulation(unittest.TestCase):
    """the case code of the suites in the simulated guest: what they report when the daemon crashes at the event"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.addCleanup(self.tmp.cleanup)
        self.t = os.path.realpath(self.tmp.name)
        self.d = os.path.join(self.t, "d")
        for p in ("bin", "inst", "journal", "home/ntfsmac/deps/bin", "d/fixtures", "d/tests/integration/daemon", "d/tests/stress"):
            os.makedirs(os.path.join(self.t, p))
        for name, body in SIM.items():
            self.write("bin/" + name, "#!/bin/sh\n" + body + "\n")
        self.write("home/ntfsmac/deps/bin/ntfsfix", "#!/bin/sh\nexit 0\n")
        self.write("d/fixtures/clean-64m-4k.img", "image")
        lib = read(LIB)
        # neither the "guest only" check nor the system's own PATH: every tool that changes something is a stand-in
        for cut in (r"(?m)^\[ .*hv_vmm_present.*\n", r"(?m)^PATH=/sbin.*\n"):
            lib, n = re.subn(cut, "", lib)
            self.assertEqual(n, 1, cut)
        self.write("d/" + LIB, lib + SIM_LIB)
        shutil.copy(os.path.join(REPO, WAITS), os.path.join(self.d, WAITS))

    def write(self, rel, text):
        with open(os.path.join(self.t, rel), "w") as f:
            f.write(text)
        os.chmod(os.path.join(self.t, rel), 0o755)

    def run_script(self, text, *args, **env):
        text, n = re.subn(r"(?m)^\[ .*hv_vmm_present.*\n", "", text)
        self.assertEqual(n, 1)
        self.write("suite.sh", text)
        e = dict(os.environ, PATH=os.path.join(self.t, "bin") + ":/usr/bin:/bin:/usr/sbin:/sbin", T=self.t, HOME=os.path.join(self.t, "home"),
                 INSTALL=os.path.join(self.t, "inst"), **env)
        r = subprocess.run(["sh", os.path.join(self.t, "suite.sh"), self.d] + list(args), env=e, capture_output=True, text=True, timeout=150)
        self.assertNotRegex(r.stderr, r"unbound variable|command not found|syntax error")
        check_refused(self, self.t)
        return r.stdout, [ln for ln in r.stdout.split("\n") if ln.startswith("FAIL:")]

    def disc(self, **env):
        shutil.copytree(os.path.join(REPO, "tests/stress/disconnect"), os.path.join(self.d, "tests/stress/disconnect"))
        out = os.path.join(self.t, "out")
        _, fails = self.run_script(read("tests/stress/disconnect/disc_guest.sh"), out, DISC_REPS="2", DISC_WORKLOADS="fsync",
                                   DISC_CONTROLS="", **env)
        with open(os.path.join(out, "reps.tsv")) as f:
            return fails, [(c[0] + "." + c[1], c[4]) for c in (ln.split("\t") for ln in f.read().splitlines())]

    def test_a_kill_that_is_not_simulated_is_refused(self):
        self.write("pid", "4343\n")
        victim = subprocess.Popen(["/bin/sleep", "60"])  # a process of this test, should a kill get through
        try:
            e = dict(os.environ, T=self.t, PATH=os.path.join(self.t, "bin") + ":/usr/bin:/bin")
            for cmd in ("sudo -n kill -9 %d", "sudo -n sh -c 'kill -9 %d'", '. "$T/d/%s" >/dev/null 2>&1; kill -9 %%d' % LIB):
                with self.subTest(cmd=cmd):
                    r = subprocess.run(["sh", "-c", "d=$T/d; " + cmd % victim.pid], env=e, capture_output=True, text=True, timeout=60)
                    self.assertEqual(r.returncode, 97, r.stderr)
                    time.sleep(0.2)
                    self.assertIsNone(victim.poll(), "the kill reached a process of the host")
                    with self.assertRaisesRegex(AssertionError, "kill -9 %d" % victim.pid):
                        check_refused(self, self.t)
                    os.unlink(os.path.join(self.t, "refused"))
        finally:
            victim.kill()
            victim.wait()

    def test_disconnect_passes_with_a_daemon_that_stays(self):
        self.assertEqual(self.disc(), ([], [("S-DISC-04.1", "pass"), ("S-DISC-04.2", "pass")]))

    def test_disconnect_kill_daemon_fails_that_repetition_only(self):
        self.assertEqual(self.disc(DISC_KILL_DAEMON="1"), (["FAIL: S-DISC-04.1: the daemon is still the same process and answers"],
                                                           [("S-DISC-04.1", "fail"), ("S-DISC-04.2", "pass")]))

    def test_disconnect_a_crash_at_every_yank_fails_every_repetition(self):
        fails, reps = self.disc(CRASH="1")
        self.assertEqual([len(fails)] + reps, [2, ("S-DISC-04.1", "fail"), ("S-DISC-04.2", "fail")])

    def dmn(self, start, **env):
        """one case, from its line to the next of the `# ----- I-DMN-NN` lines of dmn_kill_guest.sh"""
        text = read("tests/integration/daemon/dmn_kill_guest.sh")
        parts = re.split(r"(?m)^# -{60,} ", text)
        head = [p for p in parts if p.startswith("#!")]
        case = [p for p in parts if p.startswith(start)]
        self.assertEqual((len(head), len(case)), (1, 1), start)
        # after a crash the volume is Mounted (ro) again, so this wait runs to its end: 6 s show the same as 60 s
        return self.run_script(head[0] + "# " + case[0].replace("wait_for 60 left_mounted", "wait_for 6 left_mounted") + "finish\n", **env)[1]

    def test_dmn_14_and_16(self):
        for start, cid in (("I-DMN-14 a: ", "I-DMN-14 a"), ("I-DMN-16: ", "I-DMN-16")):
            for crash in ("", "1"):
                with self.subTest(case=cid, crash=crash):
                    fails = self.dmn(start, CRASH=crash)
                    self.reset()
                    self.assertEqual("FAIL: %s: the daemon is still the same process and answers" % cid in fails, crash == "1", fails)
                    if not crash:
                        self.assertEqual(fails, [])

    def reset(self):
        for n in ("vol", "worker", "down", "pid", "pids"):
            if os.path.exists(os.path.join(self.t, n)):
                os.unlink(os.path.join(self.t, n))
        for n in ("mp", "mp.dead", "work"):
            shutil.rmtree(os.path.join(self.t, n), ignore_errors=True)


class Suites(unittest.TestCase):
    def test_no_definition_twice(self):
        shared = functions(read(WAITS))
        for need in ("answers", "gone", "left_mounted", "settled_after", "same_daemon", "no_workers", "no_fuse_mounts",
                     "path_gone", "wait_settled", "apple_events", "sget", "list", "attach_image", "wait_for", "tmo",
                     "lsof_list", "dev_holders", "no_device_holder"):
            self.assertIn(need, shared)
        found = suites()
        for need in ("tests/stress/disconnect/disc_guest.sh", "tests/stress/kill/kill_guest.sh", "tests/stress/soak/mix_guest.sh",
                     "tests/integration/daemon/dmn_kill_guest.sh", "tests/integration/daemon/attach_vm_guest.sh"):
            self.assertIn(need, found)
        for rel in found:
            self.assertEqual(functions(read(rel)) & shared, set(), "%s defines helpers of %s again" % (rel, WAITS))
        # it had old copies of 17 functions of the library (T-M7-134); a suite may replace one on purpose (kill_guest.sh: failf)
        rel = "tests/integration/daemon/attach_vm_guest.sh"
        self.assertEqual(functions(read(rel)) & functions(read(LIB)), set(), "%s defines functions of %s again" % (rel, LIB))

    def test_no_wait_on_an_empty_answer(self):
        for rel in suites():
            for ln in read(rel).split("\n"):
                if "wait_for" in ln and not ln.lstrip().startswith("#"):
                    self.assertNotRegex(ln, r"!= Mounted|-z .*\$\(row|sh -c .*dmn_lib\.sh", rel)

    # a function in the text for a new shell: "\\$(name" in double quotes, "$(name" in single quotes, or the first word
    SH_C = r"""sh -c (?:"(?:[^"\\]|\\.)*?(?:\\\$\(|\\`)(\w+)|'[^']*?(?:\$\(|`)(\w+)|["'](?:! )?(\w+))"""

    def in_new_shell(self, text, names):
        text = "\n".join(ln for ln in text.split("\n") if not ln.lstrip().startswith("#"))
        return [n for m in re.findall(self.SH_C, text) for n in m if n in names]

    def test_no_function_of_the_library_in_a_new_shell(self):
        # `sh -c` does not know it: the command is not found, and a wait for it takes its whole time (T-M7-142)
        names = functions(read(LIB)) | functions(read(WAITS))
        for bad in ('wait_for 90 sh -c "[ \\"\\$(workers)\\" = 0 ]" || true', "sh -c '[ \"$(workers)\" = 0 ]'", 'sh -c "no_workers"'):
            self.assertTrue(self.in_new_shell(bad, names), bad)
        for good in ('sh -c "[ \'$(journal_count)\' = 0 ]"', "sh -c '[ -z \"$1\" ]' _ \"$(our_images)\"", '# sh -c "no_workers"'):
            self.assertFalse(self.in_new_shell(good, names), good)
        for rel in suites():
            self.assertEqual(self.in_new_shell(read(rel), names | functions(read(rel))), [], rel)

    def test_no_empty_list_of_holders_is_an_answer(self):
        for rel in suites() + [LIB, WAITS]:
            self.assertNotRegex(read(rel), r'\[ -[nz] "\$\((dev_holders|other_holders)', rel)
            for ln in read(rel).split("\n"):
                if re.search(r"\blsof\b.*\|.*grep -q.*return 1", ln):
                    self.fail("%s: an empty answer of lsof is taken for a list: %s" % (rel, ln))

    def test_no_plain_sleep_after_the_wait_for_the_end_of_an_attach(self):
        # wait_settled looks twice, 0.5 s apart; about 60 s of the daemon stage were such sleeps (T-M7-133)
        for rel in suites():
            if rel.startswith("tests/integration/"):
                self.assertNotRegex(read(rel), r"wait_for \S+ settled_(row|s) [^\n]*\n\s*sleep |settled_(row|s) [^\n]*; sleep ", rel)

    def test_the_library_sources_the_helpers(self):
        self.assertRegex(read(LIB), r'(?m)^\. "\$d/%s"' % re.escape(WAITS))

    def test_the_daemon_process_is_compared(self):
        """the pid is read before the event, and compared after the wait for its end"""
        kill = read("tests/integration/daemon/dmn_kill_guest.sh")
        for cid, start, event in (("I-DMN-14 a", '\necho "== I-DMN-14 a', 'sudo -n kill -9 "$wp"'),
                                  ("I-DMN-16", '\necho "== I-DMN-16', 'yank_image "$img"')):
            part = kill[kill.index(start):]
            part = part[:part.index("next_attach_ro")]
            pid, ev, chk = part.index("=$(daemon_pid)"), part.index(event), part.index('check_same_daemon "%s"' % cid)
            self.assertTrue(pid < ev < chk, cid)
            self.assertLess(part.index("wait_for", ev), chk, cid)
        disc = read("tests/stress/disconnect/disc_guest.sh")
        rep = disc[disc.index("\none_rep() {"):disc.index("\nrun_rep() {")]
        self.assertTrue(rep.index("=$(daemon_pid)") < rep.index('yank_image "$img"') < rep.index("wait_for 120 gone")
                        < rep.index('check_same_daemon "$id.$n"'))


class CopyLists(unittest.TestCase):
    TAR_RE = re.compile(r'\(cd "\$root" && tar -cf - ([^)|]*)\)\s*\|')

    def lists(self, text):
        return [m.group(1).split() for ln in check_guest_sources.logical_lines(text) if not ln.lstrip().startswith("#")
                for m in [self.TAR_RE.search(ln)] if m]

    def gaps(self, text):
        """(lists with dmn_lib.sh, those of them without the helper file)"""
        with_lib = [t for t in self.lists(text) if check_guest_sources.covered(LIB, t)]
        return with_lib, [t for t in with_lib if not check_guest_sources.covered(WAITS, t)]

    def test_every_list_with_the_library_has_the_helpers(self):
        senders = []
        for top in ("tests", "vm", "scripts", "packaging"):
            for d, dirs, files in os.walk(os.path.join(REPO, top)):
                dirs[:] = [x for x in dirs if x not in ("results", "__pycache__")]
                for f in files:
                    if not f.endswith(".sh"):
                        continue
                    rel = os.path.relpath(os.path.join(d, f), REPO)
                    text = read(rel)
                    with_lib, missing = self.gaps(text)
                    self.assertEqual(missing, [], "%s sends %s to a guest without %s" % (rel, LIB, WAITS))
                    if with_lib:
                        senders.append(rel)
                        # what the list really packs, not only what it names
                        for t in with_lib:
                            tar = subprocess.run(["tar", "-cf", "-"] + t, cwd=REPO, stdout=subprocess.PIPE, check=True).stdout
                            names = subprocess.run(["tar", "-tf", "-"], input=tar, stdout=subprocess.PIPE, check=True).stdout.decode().split("\n")
                            self.assertIn(LIB, names)
                            self.assertIn(WAITS, names)
        self.assertIn("tests/integration/daemon/dmn_vm.sh", senders)
        self.assertIn("tests/integration/daemon/attach_vm.sh", senders)

    def test_every_list_with_the_library_has_what_it_builds(self):
        text = read(LIB)
        ccs = check_guest_sources.parse(text)[2]
        psrc = re.search(r'psrc="([^"]*)"', text).group(1).split()
        ccs.append({"srcs": psrc, "incs": ["include", "src/probe", "src/common"]})
        need = set()
        for c in ccs:
            todo = [s for s in c["srcs"] if s.startswith(("src/", "tests/"))]
            while todo:
                f = todo.pop()
                if f in need:
                    continue
                need.add(f)
                self.assertTrue(os.path.isfile(os.path.join(REPO, f)), f)
                todo += [h for i in check_guest_sources.INC_RE.findall(read(f)) for h in [check_guest_sources.resolve(REPO, i, f, c["incs"])] if h]
        for f in ("src/probe/devio.c", "src/cli/authz.c", "src/daemon/ctl_parse.c", "tests/tools/setvolflags.c", "include/ntfsmac/ctl_proto.h"):
            self.assertIn(f, need)
        for rel in ("tests/integration/daemon/dmn_vm.sh", "tests/integration/daemon/attach_vm.sh"):
            for t in self.gaps(read(rel))[0]:
                self.assertEqual([f for f in sorted(need) if not check_guest_sources.covered(f, t)], [], rel)

    def test_a_list_without_the_helpers_is_found(self):
        line = '(cd "$root" && tar -cf - include %s src) |\n\ttart exec -i "$name" /bin/sh -c \'tar -xf -\'\n'
        self.assertEqual([len(x) for x in self.gaps(line % LIB)], [1, 1])
        self.assertEqual([len(x) for x in self.gaps(line % (LIB + " \\\n\t" + WAITS))], [1, 0])
        self.assertEqual([len(x) for x in self.gaps(line % "tests/integration/daemon")], [1, 0])
        self.assertEqual([len(x) for x in self.gaps(line % "tests/stress/kill")], [0, 0])


class KillDaemon(unittest.TestCase):
    def run_sh(self, *args):
        with tempfile.TemporaryDirectory() as t:
            out = os.path.join(t, "out")
            # PYTHON=false: should the refusal ever be missing, the script stops at its first step and no guest is made
            r = subprocess.run(["sh", os.path.join(REPO, DISC_RUN), "--out", out] + list(args), capture_output=True, text=True,
                               timeout=60, env=dict(os.environ, PYTHON="false"))
            self.assertFalse(os.path.exists(out), "refused before anything is made")
            return r

    def test_refused_in_a_criterion_run_and_with_a_fault(self):
        for args in (["--full", "--kill-daemon"], ["--kill-daemon", "--full"], ["--reps", "20", "--kill-daemon"],
                     ["--reps", "020", "--kill-daemon"], ["--fault", "hash", "--kill-daemon"]):
            r = self.run_sh(*args)
            self.assertEqual(r.returncode, 2, args)
            self.assertIn("--kill-daemon", r.stderr)
            self.assertNotIn("unknown option", r.stderr)

    def test_off_by_default_and_in_the_plan(self):
        s = read(DISC_RUN)
        self.assertRegex(s, r"(?m)^kill_daemon=$")
        self.assertIn('echo "kill_daemon=$kill_daemon"', s)
        for rel in ("vm/macos/run-suite.sh", "scripts/test-all.sh", "scripts/ci-local.sh"):
            self.assertNotIn("kill-daemon", read(rel))


if __name__ == "__main__":
    if not shutil.which("perl"):
        print("SKIP: perl is not installed (the deadlines of the helpers use it)")
        sys.exit(77)
    unittest.main(verbosity=2)
