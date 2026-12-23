#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
"""coverage.py - which lines, branches and functions of the source a test command runs (scripts/coverage.sh).

Usage: coverage.py --root ROOT --build BUILD --out OUT [--gcov] [--files PREFIX]... -- CMD [ARG...]
       coverage.py --root ROOT --join HOST LINUX --out OUT
ROOT holds src/ and include/; BUILD is a CMake build of it with the option NTFSMAC_COVERAGE. Runs CMD, reads the counters that the programs of BUILD wrote, and writes to OUT:
  coverage.txt    lines, branches and functions of each file, the totals, and the source files that BUILD does not
                  compile: they have no number and are not in the totals
  never-run.txt   the functions that were not run, as FILE:LINE NAME
  coverage.lcov   the sums, for other tools
--files PREFIX: only the files whose path below ROOT starts with it. --gcov: BUILD is a build of gcc with the C flag
--coverage; its counters are read with gcov (Environment A, coverage.sh --linux).
--join HOST LINUX: one table of two results of the same source, HOST from a build of clang and LINUX from one with --gcov
(coverage.sh --all). Runs nothing. A file that LINUX has is taken from there, whole: its tests are there, and the numbers
of two compilers for one file cannot be added. Every other file is taken from HOST. The table says where each file is
from, has a total for each side and one for both, and lists the source files that neither build compiles.
Exit: 0, or 1 when CMD failed (the numbers are written, and may be too low) or a tool did, 2 usage error.

Three things make a simple measurement wrong:
  - A program writes its counters when it ends in the normal way. A child that ends by _exit(), exec or a signal loses
    them. With %c in the file name (continuous mode) the counters are the file itself, so nothing is lost. But then a
    parent and its child count into one file, and lines that ran show 0: cmake/coverage_fork.c, which the option links
    into each program, gives the child a file of its own.
  - One source file can be in several programs, compiled with other macros. One report over all programs keeps, for a
    function, the copy of the first program. So each program is read alone, with the counters of its own runs only, and
    the results are added by source line. The program of a counter file is found by the names of its functions, which
    are in both, byte for byte. Two programs with the same functions are an error.
  - A source file that is compiled but is in no program is read from its object file and counts as not run.

Functions are told apart by file and line: a static inline function of a header has another name in each file that
includes it. A count is right for a block, not for each statement: when a process ends inside a function that the block
calls, the rest of the block counts as run too. The tests themselves (test_*.c, also below src/) are not counted. Without
--gcov macOS only (Mach-O, the tools of Xcode).

With --gcov each object file has its own counters, so rules two and three hold without more work. Rule one does not: gcc
keeps the counters over fork() and exec, but a process that ends by _exit() or a signal loses them. gcc also counts other
branches than clang, and only the lines that have a statement (clang: each line of a block, also an empty one): do not
compare the two numbers.
"""
import argparse
import collections
import glob
import json
import os
import re
import subprocess
import sys
import tempfile

# %c: continuous mode; %m: one number for each program; %p: the process id
PATTERN = "%c%m-%p.profraw"
NAMES = ("__DATA", "__llvm_prf_names")  # the section with the names of the functions that have counters
FILES = ["src/", "include/"]  # what is measured (--files)


def tool(*argv, start=("xcrun",)):
    r = subprocess.run((*start, *argv), stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if r.returncode != 0:
        sys.exit("coverage: %s failed:\n%s" % (" ".join(argv[:3]), r.stderr.decode(errors="replace")[-2000:]))
    return r.stdout


def programs(build, tmp):
    """{program: the bytes of its function names} for each program of BUILD that has counters"""
    found = {}
    out = os.path.join(tmp, "names")
    for dirpath, dirnames, filenames in os.walk(build):
        dirnames[:] = sorted(d for d in dirnames if d != "CMakeFiles")
        for name in sorted(filenames):
            path = os.path.join(dirpath, name)
            if os.path.islink(path) or not os.access(path, os.X_OK) or not os.path.isfile(path):
                continue
            with open(path, "rb") as f:
                if f.read(4) != b"\xcf\xfa\xed\xfe":  # a 64-bit Mach-O file
                    continue
            r = subprocess.run(["xcrun", "segedit", path, "-extract", *NAMES, out], stderr=subprocess.DEVNULL)
            if r.returncode == 0:
                with open(out, "rb") as f:
                    names = f.read()
                os.unlink(out)
                if names:
                    found[path] = names
    return found


def raw_files_of(progs, raw):
    """({program: its counter files}, the number of the files that are of no program)"""
    of = collections.defaultdict(list)
    last = {}  # %m -> program: nearly always the right one, so that not every file is compared with every program
    unknown = 0
    for path in sorted(glob.glob(os.path.join(raw, "*.profraw"))):
        with open(path, "rb") as f:
            data = f.read()
        number = os.path.basename(path).rsplit("-", 1)[0]
        if number not in last or progs[last[number]] not in data:
            owners = [p for p, names in progs.items() if names in data]
            if len(owners) > 1:
                sys.exit("coverage: these programs have the same functions, so their counters cannot be told apart:\n  "
                         + "\n  ".join(owners))
            if not owners:
                unknown += 1
                continue
            last[number] = owners[0]
        of[last[number]].append(path)
    return of, unknown


class Source:
    def __init__(self):
        self.lines = collections.Counter()
        self.branches = collections.Counter()
        self.funcs = collections.Counter()
        self.names = {}


def add_lcov(text, root, total):
    """Adds one lcov export to TOTAL. Returns how many counts were less than zero; they are taken as 0."""
    negative = 0

    def count(text):
        nonlocal negative
        n = 0 if text == "-" else int(text)
        if n < 1 << 63:
            return n
        negative += 1  # llvm-cov writes -1 as 2^64 - 1
        return 0

    src = None
    names = {}
    for line in text.splitlines():
        key, _, rest = line.partition(":")
        if key == "SF":
            rel = os.path.relpath(os.path.realpath(os.path.join(root, rest)), root)
            src = total.setdefault(rel, Source()) if is_source(rel) else None
            names = {}
        elif src is None:
            continue
        elif key == "FN":
            at, name = rest.split(",", 1)
            names[name] = int(at)
            src.names[int(at)] = name.split(":")[-1]
        elif key == "FNDA":
            n, name = rest.split(",", 1)
            src.funcs[names[name]] += count(n)
        elif key == "DA":
            at, n = rest.split(",")[:2]
            src.lines[int(at)] += count(n)
        elif key == "BRDA":
            at, block, branch, n = rest.split(",")
            src.branches[(int(at), int(block), int(branch))] += count(n)
    return negative


def is_source(rel):
    return rel.startswith(tuple(FILES)) and not os.path.basename(rel).startswith("test_")


def measure(root, build, raw, tmp):
    total = {}
    # a profile without a function of the project: every counter is 0
    none = os.path.join(tmp, "none.profdata")
    with open(os.path.join(tmp, "none.proftext"), "w") as f:
        f.write("nobody\n1\n1\n0\n")
    tool("llvm-profdata", "merge", os.path.join(tmp, "none.proftext"), "-o", none)

    def export(binary, profile):
        out = tool("llvm-cov", "export", "-format=lcov", "-instr-profile=" + profile, binary)
        return add_lcov(out.decode(), root, total)

    progs = programs(build, tmp)
    if not progs:
        sys.exit("coverage: no program with counters in %s" % build)
    raws, unknown = raw_files_of(progs, raw)
    negative = 0
    for i, prog in enumerate(sorted(progs)):
        profile = none
        if raws[prog]:
            profile = os.path.join(tmp, "%d.profdata" % i)
            listing = os.path.join(tmp, "files")
            with open(listing, "w") as f:
                f.writelines(p + "\n" for p in raws[prog])
            tool("llvm-profdata", "merge", "-sparse", "--input-files=" + listing, "-o", profile)
        negative += export(prog, profile)

    with open(os.path.join(build, "compile_commands.json")) as f:
        for c in json.load(f):
            rel = os.path.relpath(os.path.realpath(os.path.join(c["directory"], c["file"])), root)
            obj = os.path.join(c["directory"], c["output"])
            if is_source(rel) and rel not in total and os.path.exists(obj):
                export(obj, none)
                total.setdefault(rel, Source())  # a file without code, for example only tables
    note = "%d programs, %d of them started by the command" % (len(progs), sum(1 for p in progs if raws[p]))
    if unknown:
        note += "\n%d counter files left out: not complete (the process ended while it started), or of no program" % unknown
    if negative:
        note += "\n%d counts below zero taken as 0: two processes counted into one file" % negative
    return total, note


def add_gcov(doc, root, total):
    """Adds one JSON document of gcov (one object file) to TOTAL."""
    for f in doc["files"]:
        rel = os.path.relpath(os.path.realpath(os.path.join(doc["current_working_directory"], f["file"])), root)
        if not is_source(rel):
            continue
        src = total.setdefault(rel, Source())
        for fn in f["functions"]:
            src.funcs[fn["start_line"]] += fn["execution_count"]
            src.names[fn["start_line"]] = fn["name"]
        for line in f["lines"]:
            src.lines[line["line_number"]] += line["count"]
            for i, b in enumerate(line["branches"]):
                src.branches[(line["line_number"], 0, i)] += b["count"]


def measure_gcov(root, build):
    total = {}
    objects = sorted(glob.glob(os.path.join(build, "**", "*.gcno"), recursive=True))
    if not objects:
        sys.exit("coverage: no object file with counters in %s" % build)
    for path in objects:  # without a .gcda file beside it no program with this object file ran: every count is 0
        for doc in tool("gcov", "--json-format", "--stdout", "--branch-probabilities", path, start=()).splitlines():
            add_gcov(json.loads(doc), root, total)
    if not total:
        sys.exit("coverage: gcov has no counters for the files that are measured")
    ran = sum(1 for p in objects if os.path.exists(p[:-len("gcno")] + "gcda"))
    return total, "%d object files, %d of them in a program that ran" % (len(objects), ran)


def share(counts):
    run, n = sum(1 for v in counts.values() if v), len(counts)
    return "%5d of %5d %6s" % (run, n, "%.1f%%" % (100.0 * run / n) if n else "-")


def read_result(path, root):
    """The counts of an earlier run, from the coverage.lcov in the directory PATH."""
    total = {}
    try:
        with open(os.path.join(path, "coverage.lcov")) as f:
            add_lcov(f.read(), root, total)
    except OSError as e:
        sys.exit("coverage: no result in %s: %s" % (path, e.strerror))
    return total


def join(root, host, linux):
    """(the counts of both results, {file: its side}, the note)"""
    host, linux = read_result(host, root), read_result(linux, root)
    lost = sum(1 for p in linux if p in host for n, runs in host[p].lines.items() if runs and linux[p].lines.get(n) == 0)
    note = ("host: clang on macOS; A: gcc in Environment A. Measured on both sides and taken from A: %d.\n"
            "The two compilers count lines and branches in different ways, so \"total of both\" is a sum over different\n"
            "files: do not compare it with the total of one side." % len(set(host) & set(linux)))
    if lost:
        note += "\nlines of the files from A that show 0 here but ran on the host: %d" % lost
    return {**host, **linux}, {**dict.fromkeys(host, "host"), **dict.fromkeys(linux, "A")}, note


def write(root, total, out, note, sides=None):
    """Writes the three files. SIDES, only for --join: {file: the side that it is from}. Returns the table."""
    built = sorted(total)
    missing = []
    for dirpath, dirnames, filenames in os.walk(os.path.join(root, "src")):
        dirnames.sort()
        missing += [os.path.relpath(os.path.join(dirpath, n), root) for n in sorted(filenames) if n.endswith(".c")]
    missing = [m for m in missing if is_source(m) and m not in total]
    width = max(len(p) for p in [*built, "total of both"])
    row = "%-" + str(width) + "s  %s  %s  %s  %s"

    def add_row(name, s, side=""):
        text.append((row % (name, share(s.lines), share(s.branches), share(s.funcs), side)).rstrip())

    def add_total(name, files):
        everything = Source()
        for p in files:
            for kind in ("lines", "branches", "funcs"):
                getattr(everything, kind).update({(p, k): v for k, v in getattr(total[p], kind).items()})
        add_row(name, everything)

    text = [(row % ("file", "lines run".ljust(21), "branches run".ljust(21), "functions run".ljust(21),
                    "measured by" if sides else "")).rstrip()]
    for p in built:
        add_row(p, total[p], sides[p] if sides else "")
    if sides:
        for side in ("host", "A"):
            add_total("total of " + side, [p for p in built if sides[p] == side])
    add_total("total of both" if sides else "total", built)
    text.append("")
    text.append(note)
    if sides:
        text.append("source files that neither build compiles, so not measured and not in the totals:%s" % ("" if missing else " none"))
        text += ["  " + m for m in missing]
    elif missing:
        text.append("not compiled by this build, so not measured and not in the totals:")
        text += ["  " + m for m in missing]
    with open(os.path.join(out, "coverage.txt"), "w") as f:
        f.write("\n".join(text) + "\n")
    with open(os.path.join(out, "never-run.txt"), "w") as f:
        for p in built:
            f.writelines("%s:%d %s\n" % (p, at, total[p].names[at]) for at, n in sorted(total[p].funcs.items()) if not n)
    with open(os.path.join(out, "coverage.lcov"), "w") as f:
        for p in built:
            s = total[p]
            f.write("SF:%s\n" % p)
            f.writelines("FN:%d,%s\nFNDA:%d,%s\n" % (at, s.names[at], n, s.names[at]) for at, n in sorted(s.funcs.items()))
            f.writelines("BRDA:%d,%d,%d,%d\n" % (k + (n,)) for k, n in sorted(s.branches.items()))
            f.writelines("DA:%d,%d\n" % x for x in sorted(s.lines.items()))
            f.write("end_of_record\n")
    return "\n".join(text)


def main():
    ap = argparse.ArgumentParser(usage=re.search(r"Usage: (.*\n.*)", __doc__).group(1))
    for name in ("--root", "--out"):
        ap.add_argument(name, required=True, type=os.path.realpath)
    ap.add_argument("--build", type=os.path.realpath)
    ap.add_argument("--join", nargs=2)
    ap.add_argument("--gcov", action="store_true")
    ap.add_argument("--files", action="append")
    ap.add_argument("cmd", nargs="*")
    a = ap.parse_args()
    if a.join:
        if a.build or a.gcov or a.files or a.cmd:
            ap.error("--join takes only --root and --out")
        total, sides, note = join(a.root, *a.join)
        os.makedirs(a.out, exist_ok=True)
        print(write(a.root, total, a.out, note, sides))
        return 0
    if not a.build or not a.cmd:
        ap.error("--build and a command are needed, or --join")
    FILES[:] = a.files or FILES
    raw = os.path.join(a.out, "profraw")
    os.makedirs(raw, exist_ok=True)
    for old in glob.glob(os.path.join(raw, "*.profraw")):
        os.unlink(old)
    rc = subprocess.run(a.cmd, env=dict(os.environ, LLVM_PROFILE_FILE=os.path.join(raw, PATTERN))).returncode
    if a.gcov:
        total, note = measure_gcov(a.root, a.build)
    else:
        with tempfile.TemporaryDirectory(prefix="ntfsmac-coverage.") as tmp:
            total, note = measure(a.root, a.build, raw, tmp)
    for old in glob.glob(os.path.join(raw, "*.profraw")):  # some hundred MB
        os.unlink(old)
    print(write(a.root, total, a.out, note))
    print("functions that were not run: %s" % os.path.join(a.out, "never-run.txt"))
    if rc != 0:
        print("coverage: the command failed (status %d): the numbers may be too low" % rc, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
