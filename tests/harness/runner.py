# SPDX-License-Identifier: GPL-2.0-or-later
"""Run cases and produce the case records of a result file."""

import os
import shutil
import sys
import tempfile
import time
import traceback

from .core import Ctx, Fail, Skip


def evidence_of(case, run_id, results_dir):
    """The evidence files of a case, relative to results_dir."""
    return sorted("evidence/%s/%s" % (run_id, fn) for fn in os.listdir(os.path.join(results_dir, "evidence", run_id))
                  if fn.startswith(case.id + "."))


def unfinished(cases, run_id, results_dir, dur, reason):
    """Records for the cases that a stopped run has not finished: the first of them was running, the others never started."""
    records = []
    for c in cases:
        if not records:
            status, note = "error", "%s: this case had not ended" % reason
            ev_dir = os.path.join(results_dir, "evidence", run_id)
            os.makedirs(ev_dir, exist_ok=True)
            with open(os.path.join(ev_dir, c.id + ".log"), "a", encoding="utf-8") as f:
                f.write("%s end %s: %s - %s\n" % (time.strftime("%H:%M:%S", time.gmtime()), c.id, status, note))
            evidence = evidence_of(c, run_id, results_dir)
        else:
            status, note, dur, evidence = "skip", "not run: %s in %s" % (reason, cases[0].id), 0, []
        sys.stderr.write("%-5s %s %.1fs (%s)\n" % (status.upper(), c.id, dur, note))
        records.append({"id": c.id, "status": status, "duration_s": dur, "evidence": evidence, "note": note})
    return records


def run_cases(cases, env, run_id, results_dir, transport, tmp_root=None, quiet=False, meta=None, on_record=None):
    """Run cases in order. Evidence goes to <results_dir>/evidence/<run_id>/<ID>.*;
    returned evidence paths are relative to results_dir. `meta`, if given, collects ctx.meta of every case.
    `on_record`, if given, gets each record as soon as its case has ended."""
    records = []
    ev_dir = os.path.join(results_dir, "evidence", run_id)
    for c in cases:
        work = tempfile.mkdtemp(prefix="ntfsmac-case-", dir=tmp_root)
        ctx = Ctx(c, env, work, ev_dir, transport, quiet=quiet)
        t0 = time.monotonic()
        status, note = "pass", None
        ctx.log("start %s (env %s)" % (c.id, env))
        try:
            c.func(ctx)
        except Skip as e:
            msg = str(e).strip()
            if msg:
                status, note = "skip", msg
            else:
                status, note = "error", "skip raised without a note"
        except Fail as e:
            status, note = "fail", str(e) or "failed"
        except AssertionError as e:
            status, note = "fail", str(e) or "assertion failed"
        except Exception as e:
            status, note = "error", "%s: %s" % (type(e).__name__, e)
            ctx.log("traceback:\n" + traceback.format_exc())
        dur = round(time.monotonic() - t0, 3)
        if meta is not None:
            meta.update(ctx.meta)
        if ctx.close() and status == "pass":
            status, note = "error", "cleanup failed (see log)"
        if ctx.result_notes and status != "skip":
            note = "; ".join(x for x in [note] + ctx.result_notes if x)
        ctx.log_final("end %s: %s%s" % (c.id, status, (" - " + note) if note else ""))
        shutil.rmtree(work, ignore_errors=True)
        evidence = evidence_of(c, run_id, results_dir)
        records.append({"id": c.id, "status": status, "duration_s": dur, "evidence": evidence, "note": note})
        if on_record is not None:
            on_record(records[-1])
        if not quiet:
            sys.stderr.write("%-5s %s %.1fs%s\n" % (status.upper(), c.id, dur, (" (" + note + ")") if note else ""))
    return records
