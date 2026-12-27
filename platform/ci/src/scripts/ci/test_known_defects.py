#!/usr/bin/env python3
"""The known Mozilla defects, as the CI scripts that find crashes use them (known_defects.py, gtest_run.py, xpcshell_run.py).

A crash that comes from a defect of Mozilla's own Firefox is excused by name, exactly, by the core's matcher (scripts/ci_mozilla_defects.py of the core's main) and
by nothing else: no skip, no threshold, no rerun, and a result the crash cost stays red. These cases hold the side of the series: the closed failures (no matcher, no
list, no version is a red run, never a run that judges crashes the old way), the crash record each script builds from its evidence, a D31-like crash that is named and
does not by itself fail the test, the same crash with another thread or frame that stays red, the results that stay required, and the workflow steps that hand the
matcher, the list and the version to the scripts.

The matcher is faked here with the same API (load, problems, match, verdict, CannotRun) and the same exact-equality rule: the cases hold the wiring, the core's own tests
hold the matcher. No machine path is read.

    python3 scripts/ci/test_known_defects.py
"""
from __future__ import annotations

import contextlib
import hashlib
import io
import json
import os
import shutil
import subprocess
import sys
import tarfile
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import gtest_run  # noqa: E402
import gtest_suites  # noqa: E402
import known_defects as kd  # noqa: E402

#: The core's ONE parser of gdb's text of a core (scripts/ci_crash_record.py of its main) and a real core's gdb text (a `-backgroundtask` process of Firefox 159.0 that crashed
#: at the exit: the FSBroker thread of D31, tests/data/known_mozilla_defects/ of the core), as test data: gtest_run.py in a job takes the parser from a checkout of the core's main
#: (`--crash-record`), never from here; the copy is the core's at 658e27b3df2b and is held to its hash, so that nobody edits it in place.
TESTDATA = HERE / "testdata"
PARSER_COPY = TESTDATA / "ci_crash_record.py.txt"
PARSER_SHA256 = "fb330e9a976b82726eccf0d82bfc1fca7c93c6741da3dea09cc551a82e4b789d"
FSBROKER_GDB = TESTDATA / "gdb-core.FSBroker14298.14187.1796087906.txt"
MOZ_CRASH = "MOZ_CRASH(mozilla::detail::MutexImpl::mutexLock: pthread_mutex_lock failed)"
FSBROKER_FRAMES = ["pthread_kill", "raise", "??", "<signal handler called>", "mozilla::detail::MutexImpl::lock()", "??", "??", "??", "??", "??", "??"]

#: The series' tools/gtest-suites.json, a fixture of its shape: gtest_run.py is red without it.
SUITES_FILE = HERE / "testdata" / "gtest-suites.json"
SUITES = gtest_suites.load(SUITES_FILE)

CHECKOUT = "actions/checkout@34e114876b0b11c390a56381ad16ebd13914f8d5"

FAKE_MATCHER = r'''
import json
from pathlib import Path


class CannotRun(Exception):
    pass


def load(path):
    try:
        return json.loads(Path(path).read_bytes().decode("utf-8"))
    except (OSError, ValueError) as exc:
        raise CannotRun(str(exc))


def parse_version(version):
    parts = str(version).split(".")
    if len(parts) < 2 or not all(p.isdigit() for p in parts):
        raise CannotRun("the engine version %r is not major.minor" % (version,))
    return int(parts[0]), int(parts[1])


def problems(rows, version, name="x"):
    parse_version(version)
    return [] if isinstance(rows, list) else ["FAIL %s: the file is not a JSON array of rows" % name]


def match(rows, version, crash):
    for row in rows:
        sig = row["signature"]
        if any(k in sig and sig[k] != crash.get(k) for k in ("process", "phase", "thread", "reason")):
            continue
        if "frames" in sig and crash.get("frames", [])[:len(sig["frames"])] != sig["frames"]:
            continue
        return row
    return None


def verdict(rows, version, crashes, measurements_complete, name="x"):
    lines = problems(rows, version, name)
    red = bool(lines)
    for crash in crashes:
        if not isinstance(crash.get("process"), str) or not isinstance(crash.get("phase"), str):
            lines.append("FAIL crash: the crash record has no string process or phase")
            red = True
            continue
        row = match(rows, version, crash)
        if row is None:
            lines.append("FAIL crash: no known defect matches: the crash stays red (%s)" % json.dumps(crash, sort_keys=True))
            red = True
        else:
            lines.append("MATCHED %s (not filed): %s" % (row["id"], row["why"]))
    if not measurements_complete:
        red = True
        lines.append("FAIL measurements: a measurement is missing")
    return red, lines
'''

D31 = {"id": "D31", "bug": "", "firefox": {"from": "159.0", "to": "159.*"},
       "signature": {"process": "backgroundtask", "phase": "exit", "thread": "FSBroker"},
       "seen": "oss-invisible/firefox_antidetect_patch/actions/runs/1", "why": "the broker thread is still running at shutdown"}
D31_FRAMES = dict(D31, signature={"process": "backgroundtask", "phase": "exit", "frames": ["mozilla::FSBroker::Run", "std::function<void ()>::operator()"]})
D31_OTHER_FRAME = dict(D31, signature={"process": "backgroundtask", "phase": "exit", "frames": ["mozilla::Other::Run"]})
UPSTREAM = {"mozilla_repository": "https://github.com/mozilla-firefox/firefox", "mozilla_tag": "FIREFOX_159_0_RELEASE"}

GDB = '''Core was generated by `/x/firefox -backgroundtask fsbroker'.
Program terminated with signal SIGSEGV, Segmentation fault.
#0  0x00007f01 in mozilla::FSBroker::Run (this=0x1) at FSBroker.cpp:12
[Current thread is 2 (Thread 0x7f (LWP 7) "%s")]

Thread 3 (Thread 0x7e (LWP 8) "Other"):
#0  0x0001 in poll () from /lib/libc.so.6
#1  0x0002 in other::loop (a=1) at O.cpp:3

Thread 2 (Thread 0x7f (LWP 7) "%s"):
#0  0x00007f01 in mozilla::FSBroker::Run (this=0x1) at FSBroker.cpp:12
#1  0x00007f02 in std::function<void ()>::operator() (this=0x3) at f.h:5
#2  <signal handler called>

Thread 1 (Thread 0x7d (LWP 6) "GeckoMain"):
#0  0x0003 in main () at m.cpp:1
'''


def write(path: Path, text: str) -> Path:
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)
    return path


def make(folder: Path, rows=(), upstream=UPSTREAM):
    """(checker, defects, upstream) paths: a fake matcher, a list of known defects and the series' UPSTREAM.json."""
    return (write(folder / "core" / "scripts" / "ci_mozilla_defects.py", FAKE_MATCHER),
            write(folder / "series" / "tools" / "mozilla-defects.json", json.dumps(list(rows)) + "\n"),
            write(folder / "series" / "UPSTREAM.json", json.dumps(upstream) + "\n"))


def parser_of(folder: Path):
    """The core's crash-record parser as a job has it: a file `scripts/ci_crash_record.py` of a checkout of the core's main, imported by path."""
    return kd.import_crash_record(write(folder / "core" / "scripts" / "ci_crash_record.py", PARSER_COPY.read_text(encoding="utf-8")))


def judge_of(folder: Path, rows=()):
    return kd.load_judge(*make(folder, rows))


def unavailable(*args) -> str:
    """The message of the Unavailable that load_judge raises, '' when it raises none."""
    try:
        kd.load_judge(*args)
    except kd.Unavailable as exc:
        return str(exc)
    return ""


def scenario(folder: Path, judge, thread="FSBroker", report="whole", status=-11, text=None, parser=True,
             pid=4242, core_name="core.SuiteA.4242.1796087906", other_cores=(), core_mtime=None, old_cores=()):
    """gtest_run.run on a suite whose process dies on `status` with a core that gdb reads as GDB says. Returns (exit code, what was said, the reports folder)."""
    root = folder / "run"
    (root / "bin").mkdir(parents=True, exist_ok=True)
    (root / "bin" / "firefox").write_text("x", encoding="utf-8")
    cores, reports = folder / "cores", folder / "reports"
    cores.mkdir(exist_ok=True)
    said = []
    for name, mtime in old_cores:   # cores that were there before the suite started, with the modification time they are given
        (cores / name).write_text("core", encoding="utf-8")
        os.utime(cores / name, (mtime, mtime))

    child_pid = pid

    class Child:
        pid = child_pid

        def __init__(self, args, cwd=None, env=None, preexec_fn=None):
            self.env = env

        def wait(self, timeout=None):
            target = Path(self.env["GTEST_OUTPUT"][5:])
            if report == "whole":
                target.write_text(json.dumps({"tests": 1, "failures": 0, "disabled": 0}), encoding="utf-8")
            elif report == "failed":
                target.write_text(json.dumps({"tests": 2, "failures": 1, "disabled": 0}), encoding="utf-8")
            (cores / core_name).write_text("core", encoding="utf-8")
            for other in other_cores:   # written after the suite's own, so that they are the freshest
                (cores / other).write_text("core", encoding="utf-8")
            if core_mtime is not None:   # every core of the suite gets one modification time: the clock of the file system says nothing about which came first
                for written in (core_name, *other_cores):
                    os.utime(cores / written, (core_mtime, core_mtime))
            return status

    class Listing:
        returncode, stdout, stderr = 0, "SuiteA.\n  One\n", ""

    saved = gtest_run.subprocess.Popen, gtest_run.subprocess.run, gtest_run.backtrace
    gtest_run.subprocess.Popen = Child
    gtest_run.subprocess.run = lambda *a, **k: Listing()
    gtest_run.backtrace = lambda app, core, debugger="gdb", run=None: GDB % (thread, thread) if text is None else text
    try:
        code = gtest_run.run(root, "SuiteA.*", reports=reports, out=said.append, cores=cores, judge=judge, gtest_suites=SUITES,
                             parser=parser_of(folder) if parser is True else parser)
    finally:
        gtest_run.subprocess.Popen, gtest_run.subprocess.run, gtest_run.backtrace = saved
    return code, said, reports


class Stub:
    """A judge that says what the matcher's rule says (a match excuses the crash only; a result that is missing is red) and records what it was asked."""

    def __init__(self):
        self.asked = []

    def verdict(self, crashes, complete):
        self.asked.append((crashes, complete))
        return (not complete), ["MATCHED D31 (not filed): the broker thread"] + ([] if complete else ["FAIL measurements: a measurement is missing"]), ["D31"]


def group_closed() -> list:
    out = []

    def add(name, ok):
        out.append(("known defects: " + name, bool(ok)))

    with tempfile.TemporaryDirectory() as tmp:
        folder = Path(tmp)
        checker, defects, upstream = make(folder, [D31])
        add("the engine's Firefox version is the mozilla_tag of the series' UPSTREAM.json: FIREFOX_159_0_RELEASE is 159.0, FIREFOX_159_0_1_RELEASE is 159.0.1",
            kd.engine_version(upstream) == "159.0"
            and kd.engine_version(write(folder / "u2.json", json.dumps({"mozilla_tag": "FIREFOX_159_0_1_RELEASE"}))) == "159.0.1")
        add("a version that cannot be read is Unavailable, never a guess: no file, no tag, a tag of another shape",
            "UPSTREAM.json" in unavailable(checker, defects, folder / "none.json")
            and "mozilla_tag" in unavailable(checker, defects, write(folder / "u3.json", "{}"))
            and "mozilla_tag" in unavailable(checker, defects, write(folder / "u4.json", json.dumps({"mozilla_tag": "v159"}))))
        good = kd.load_judge(checker, defects, upstream)
        add("a judge has the core's matcher imported by path, the series' rows and the engine's version", good.version == "159.0" and good.rows == [D31] and good.checker.CannotRun)
        add("no --defects-checker is Unavailable and says which flag (nothing judges a crash without the core's matcher)",
            "--defects-checker is missing" in unavailable(None, defects, upstream) and "--defects-checker is missing" in unavailable("", defects, upstream))
        add("a matcher that is not there is Unavailable, naming the path and the core's main",
            "does not exist" in unavailable(folder / "none.py", defects, upstream) and "core's main" in unavailable(folder / "none.py", defects, upstream))
        add("a file that is not the matcher (no verdict) or does not import is Unavailable",
            "has no" in unavailable(write(folder / "x.py", "def load(p): pass\n"), defects, upstream)
            and "cannot be imported" in unavailable(write(folder / "y.py", "raise RuntimeError('boom')\n"), defects, upstream))
        add("no --defects is Unavailable, and so is a list that is not there",
            "--defects is missing" in unavailable(checker, None, upstream) and "does not exist" in unavailable(checker, folder / "none.json", upstream))
        add("a list that is not a JSON array, or not JSON, is Unavailable",
            "not a JSON array" in unavailable(checker, write(folder / "o.json", "{}\n"), upstream)
            and "cannot be read" in unavailable(checker, write(folder / "n.json", "not json"), upstream))
        parser_path = folder / "core" / "scripts" / "ci_crash_record.py"
        write(parser_path, PARSER_COPY.read_text(encoding="utf-8"))
        loaded = kd.import_crash_record(parser_path)
        add("the core's crash-record parser is imported by path, with the API the callers use (record, process_type, crashing_thread, function_name, reason_of, thread_name)",
            all(callable(getattr(loaded, name)) for name in kd.CRASH_RECORD_API)
            and hashlib.sha256(PARSER_COPY.read_bytes()).hexdigest() == PARSER_SHA256)

        def no_parser(path) -> str:
            try:
                kd.import_crash_record(path)
            except kd.Unavailable as exc:
                return str(exc)
            return ""
        add("a missing, wrong or absent parser is Unavailable with the reason: no --crash-record, a file that is not there (the core's main has none yet), one that does not import, one without the API",
            "--crash-record is missing" in no_parser(None) and "--crash-record is missing" in no_parser("")
            and "does not exist" in no_parser(folder / "none.py") and "core's main" in no_parser(folder / "none.py")
            and "cannot be imported" in no_parser(write(folder / "p1.py", "raise RuntimeError('boom')\n"))
            and "has no" in no_parser(write(folder / "p2.py", "def record(text, core_name): pass\n"))
            and "process_type" in no_parser(write(folder / "p3.py", "def record(text, core_name): pass\n"))
            and "has no" in no_parser(write(folder / "p4.py", "record = process_type = crashing_thread = function_name = reason_of = 1\n")))
        add("a crash record keeps the fields the evidence gave and drops the others (None, no frames)",
            kd.record(process="parent", phase=None, thread="T", frames=[], reason=None) == {"process": "parent", "thread": "T"}
            and kd.record() == {} and kd.record(frames=["a"]) == {"frames": ["a"]})
        crash = kd.record(process="backgroundtask", phase="exit", thread="FSBroker")
        add("Judge.verdict: a match is named and not red; the same crash is red when a measurement is missing (the match excuses the crash only), and red when nothing matches",
            good.verdict([crash], True) == (False, ["MATCHED D31 (not filed): the broker thread is still running at shutdown"], ["D31"])
            and good.verdict([crash], False)[0] is True and good.verdict([crash], False)[2] == ["D31"]
            and any("measurement" in line for line in good.verdict([crash], False)[1])
            and good.verdict([dict(crash, thread="Other")], True)[0] is True and good.verdict([dict(crash, thread="Other")], True)[2] == [])
        add("Judge.verdict: a record the matcher cannot take is red with the matcher's words, not an error and not a pass",
            good.verdict([{"thread": "FSBroker"}], True)[0] is True and good.verdict([{}], True)[2] == [])
    return out


def group_gtest() -> list:
    out = []

    def add(name, ok):
        out.append(("known defects: gtest: " + name, bool(ok)))

    add("gtest_run has no parser of gdb's text of its own: process_type, function_name, crashing_thread and the tables of its own are gone; the core's one parser reads the core",
        not any(hasattr(gtest_run, name) for name in ("process_type", "function_name", "crashing_thread", "CORE_BY", "THREAD_HEADER", "CURRENT_THREAD", "FRAME", "CHILD_TYPES")))
    real = FSBROKER_GDB.read_text(encoding="utf-8")
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        folder = base / "real"
        folder.mkdir()
        stub = Stub()
        code, said, _ = scenario(folder, stub, text=real)
        asked = stub.asked[0][0][0] if stub.asked else {}
        # the real FSBroker core (a `--backg` cut at 80 characters by the kernel): the process is backgroundtask, as the core's parser says (a plain firefox line would be a parent)
        add("the real FSBroker core of D31 (gdb's text of a -backgroundtask process that crashed at the exit) is a backgroundtask, a crash at the exit, with the MOZ_CRASH text and the frames of the crashing thread",
            asked == {"process": "backgroundtask", "phase": "exit", "thread": "SuiteA", "frames": FSBROKER_FRAMES, "reason": MOZ_CRASH} and code == 0)
        folder = base / "noreason"
        folder.mkdir()
        stub = Stub()
        scenario(folder, stub, text=real.replace('"' + MOZ_CRASH + '"', "<error: Cannot access memory>"))
        add("the reason is the MOZ_CRASH text only, never the signal: the core of a crash with no such line has no reason although the signal is named in the log",
            "reason" not in stub.asked[0][0][0] and stub.asked[0][0][0]["process"] == "backgroundtask")
        # the cores are named core.%e.%p.%t: the suite's own is the one whose %p is its pid (never the freshest), its thread is %e without Mozilla's instance number
        folder = base / "named"
        folder.mkdir()
        stub = Stub()
        code, said, _ = scenario(folder, stub, text=real, pid=14187, core_name="core.FSBroker14298.14187.1796087906", other_cores=("core.Other.999.1796087907",))
        asked_named = stub.asked[0][0][0] if stub.asked else {}
        add("a core named core.FSBroker14298.14187.1796087906 is the suite's own core (its %p is the pid) though a fresher core of another process is there; its thread is FSBroker, from %e with the instance digits dropped",
            asked_named.get("thread") == "FSBroker" and asked_named.get("process") == "backgroundtask" and (folder / "cores" / "core.Other.999.1796087907").exists()
            and not (folder / "cores" / "core.FSBroker14298.14187.1796087906").exists())
        folder = base / "ownpid"
        folder.mkdir()
        stub = Stub()
        scenario(folder, stub, text="no gdb on this machine: the core is x", pid=14187, core_name="core.FSBroker14298.14187.1796087906")
        folder = base / "otherpid"
        folder.mkdir()
        stranger = Stub()
        scenario(folder, stranger, text="no gdb on this machine: the core is x", pid=14187, core_name="core.FSBroker14298.14188.1796087906")
        add("own_core is true only for the suite's own pid: the same core text with %p of the suite is a parent, with another pid (a child's core) it claims no process",
            stub.asked[0][0][0].get("process") == "parent" and "process" not in stranger.asked[0][0][0] and stranger.asked[0][0][0].get("thread") == "FSBroker")
        # which core is the suite's does not depend on the clock of the file system (the cores are chosen by what was there before the suite started and by their names, never by a
        # modification time: two files written in one tick of the clock have equal ones, and one written just after the suite started may carry an earlier one)
        for label, kwargs, thread in (
                ("a core of a child written as the suite started but carrying a modification time from long before", dict(core_name="core.FSBroker14298.14188.1796087906", core_mtime=1.0), "FSBroker"),
                ("two cores of children with the same modification time: the later dump (%t) is chosen, whatever the order the directory lists them in",
                 dict(core_name="core.Newer.14188.1796087950", other_cores=("core.Older.14189.1796087900",), core_mtime=1000000000.0), "Newer"),
                ("two cores of children with the same modification time, the later dump named last", dict(core_name="core.Older.14188.1796087900", other_cores=("core.Newer.14189.1796087950",),
                                                                                                          core_mtime=1000000000.0), "Newer"),
                ("a core that was there before the suite started, with a modification time later than the suite's own",
                 dict(core_name="core.Child.14188.1796087906", core_mtime=1.0, old_cores=(("core.Stale.8.1796087999", 4000000000.0),)), "Child")):
            folder = base / ("clock%d" % len(list(base.iterdir())))
            folder.mkdir()
            stub = Stub()
            scenario(folder, stub, text="no gdb on this machine: the core is x", pid=14187, **kwargs)
            got = stub.asked[0][0][0] if stub.asked else {}
            add("the core of the suite does not depend on the clock: %s (thread %s)" % (label, thread), got.get("thread") == thread and "process" not in got)
        folder = base / "noreport-real"
        folder.mkdir()
        stub = Stub()
        scenario(folder, stub, text=real, report="none")
        add("the phase stays this script's own: `exit` when the suite's report was written, absent when it was not", "phase" not in stub.asked[0][0][0] and asked["phase"] == "exit")
        folder = base / "noparser"
        folder.mkdir()
        stub = Stub()
        code, said, _ = scenario(folder, stub, text=real, parser=None)
        add("a crash with no parser of the core is red, and the log says why: no crash-record parser was given (--crash-record); the matcher was not asked",
            code == 1 and any("no crash-record parser of the core was given" in line for line in said) and not stub.asked)
        folder = base / "nocore"
        folder.mkdir()
        stub = Stub()
        code, said, _ = scenario(folder, stub, text="no gdb on this machine: the core is x")
        add("with no gdb text the record has the own-core process `parent` and the phase, and nothing else is claimed (no frames, no reason; the thread is only %e of the core's name)",
            stub.asked[0][0][0] == {"process": "parent", "phase": "exit", "thread": "SuiteA"})

    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        for label, rows, kwargs, want_green in (
                ("a D31-like crash (backgroundtask, exit, the FSBroker thread) that the list names", [D31], {}, True),
                ("the same crash matched by its top frames", [D31_FRAMES], {}, True),
                ("the same crash with another thread", [D31], {"thread": "Other"}, False),
                ("the same crash with another frame", [D31_OTHER_FRAME], {}, False),
                ("a crash and an empty list", [], {}, False)):
            folder = base / ("g%d" % len(list(base.iterdir())))
            folder.mkdir()
            code, said, reports = scenario(folder, judge_of(folder, rows), **kwargs)
            text = "\n".join(said)
            if want_green:
                add("%s is named and the suite is green (exit 0, the core dropped, D31 in the log and in known-defects.txt)" % label,
                    code == 0 and "MATCHED D31" in text and "the crash of SuiteA matched" in text and (reports / "known-defects.txt").is_file()
                    and "D31" not in (reports / "SuiteA.json").read_text(encoding="utf-8") and not list((folder / "cores").iterdir()))
            else:
                add("%s stays red, as before (exit 1, no D<n>)" % label,
                    code == 1 and "MATCHED" not in text and not (reports / "known-defects.txt").exists() and "SuiteA: exited -11 (SIGSEGV)" in said)
        folder = base / "nojudge"
        folder.mkdir()
        code, said, _ = scenario(folder, None)
        add("without a judge the crash stays red and the log says why", code == 1 and any("no matcher of known Mozilla defects was given" in line for line in said))
        folder = base / "failed"
        folder.mkdir()
        code, said, _ = scenario(folder, judge_of(folder, [D31]), report="failed")
        add("a matched crash does not excuse a failed test of the suite: its report says 1 failure and the run is red", code == 1 and any("MATCHED D31" in line for line in said))
        folder = base / "noreport"
        folder.mkdir()
        stub = Stub()
        code, said, _ = scenario(folder, stub, report="none")
        add("a matched crash with no report (the suite's results are missing) is red: the judge is told the measurements are not complete, and `left no report` is said",
            code == 1 and stub.asked[0][1] is False and "SuiteA: left no report" in said and any("measurement is missing" in line for line in said))
        folder = base / "complete"
        folder.mkdir()
        stub = Stub()
        code, _, _ = scenario(folder, stub, report="whole")
        add("with its report the same crash is judged complete, with the record built from the evidence", code == 0 and stub.asked[0][1] is True
            and stub.asked[0][0][0]["process"] == "backgroundtask" and stub.asked[0][0][0]["phase"] == "exit")

        # the command line: closed
        checker, defects, upstream = make(base / "cli", [D31])
        calls = []
        saved = gtest_run.run
        gtest_run.run = lambda *a, **k: calls.append((a, k)) or 0
        old = dict(__import__("os").environ)
        __import__("os").environ["GTEST_FILTER_INPUT"] = "SuiteA.*"

        def main(*extra):
            buf = io.StringIO()
            with contextlib.redirect_stdout(buf):
                code = gtest_run.main(["--root", str(base / "run")] + list(extra))
            return code, buf.getvalue()
        try:
            parser_file = write(base / "cli" / "core" / "scripts" / "ci_crash_record.py", PARSER_COPY.read_text(encoding="utf-8"))
            full = ["--upstream", str(upstream), "--defects-checker", str(checker), "--defects", str(defects), "--gtest-suites", str(SUITES_FILE), "--crash-record", str(parser_file)]
            code0, text0 = main()
            code1, text1 = main("--upstream", str(upstream), "--defects", str(defects))
            code2, text2 = main("--upstream", str(upstream), "--defects-checker", str(checker))
            code3, text3 = main("--defects-checker", str(checker), "--defects", str(defects))
            code4, text4 = main("--upstream", str(upstream), "--defects-checker", str(base / "none.py"), "--defects", str(defects))
            not_run = not calls
            code5, _ = main(*full)
            calls_before = len(calls)
            code6, text6 = main(*full[:-4], "--crash-record", str(parser_file))
            code7, text7 = main(*full[:-4], "--crash-record", str(parser_file), "--gtest-suites", str(base / "no-suites.json"))
            nothing_more = len(calls) == calls_before
            code8, text8 = main(*full[:-2])
            code9, text9 = main(*full[:-2], "--crash-record", str(base / "none.py"))
            code10, text10 = main(*full[:-2], "--crash-record", str(write(base / "cli" / "bad.py", "raise RuntimeError('boom')\n")))
            nothing_more = nothing_more and len(calls) == calls_before
        finally:
            gtest_run.run = saved
            __import__("os").environ.clear()
            __import__("os").environ.update(old)
        add("the command line is closed: no matcher, no list, no UPSTREAM.json or a matcher that is not there is red (exit 1) with the reason, and nothing ran",
            (code0, code1, code2, code3, code4) == (1, 1, 1, 1, 1) and not_run and "--defects-checker is missing" in text0 and "--defects-checker is missing" in text1
            and "--defects is missing" in text2 and "UPSTREAM.json" in text3 and "does not exist" in text4)
        add("the command line with the four gives the run a judge for Firefox 159.0 that holds the series' rows, and the core's parser",
            code5 == 0 and len(calls) == 1 and calls[0][1]["judge"].version == "159.0" and calls[0][1]["judge"].rows == [D31]
            and callable(calls[0][1]["parser"].record) and calls[0][1]["gtest_suites"] == SUITES)
        add("the command line with no --crash-record, one that is not there or one that does not import is red (exit 1) with the reason, and nothing ran: a crash is never read by a parser of this script's own",
            (code8, code9, code10) == (1, 1, 1) and nothing_more and "--crash-record is missing" in text8 and "does not exist" in text9 and "cannot be imported" in text10)
        add("the command line with no tools/gtest-suites.json, or one that is not there, is red (exit 1) with the reason, and nothing ran: which suites a platform has is never guessed",
            (code6, code7) == (1, 1) and nothing_more and "tools/gtest-suites.json" in text6 and "no-suites.json" in text7)
    return out


def workflows() -> list:
    out = []

    def add(name, ok):
        out.append(("known defects: " + name, bool(ok)))

    import yaml
    wf = ROOT / ".github" / "workflows"
    release = yaml.safe_load((wf / "release.yml").read_text(encoding="utf-8"))["jobs"]
    for job in ("gtest-cross", "gtest-linux"):
        steps = release[job]["steps"]
        names = [s.get("name") for s in steps]
        core = next((s for s in steps if s.get("name") == "Core's main (the matcher of the known Mozilla defects)"), {})
        run = next(s for s in steps if s.get("name") == "Engine gtests (gtests=true only)")
        listed = next((s for s in steps if s.get("name") == "The series' list of known Mozilla defects, on main"), {})
        lw = listed.get("with", {})
        w = core.get("with", {})
        add("release.yml %s: the matcher and the ONE crash-record parser are the core's MAIN (a checkout of oss-invisible/core at ref main, sparse: those two files, pinned by SHA) before the gtests run, only when they run" % job,
            core.get("uses", "").startswith(CHECKOUT) and w.get("repository") == "oss-invisible/core" and w.get("ref") == "${{ needs.plan.outputs.core_main }}"
            and w.get("sparse-checkout").split() == ["scripts/ci_mozilla_defects.py", "scripts/ci_crash_record.py"] and w.get("path") == ".core-main"
            and core.get("if") == "needs.plan.outputs.gtests == 'true'"
            and names.index("Core's main (the matcher of the known Mozilla defects)") < names.index("Engine gtests (gtests=true only)"))
        add("release.yml %s: the list is the series' MAIN (a sparse checkout at ref main of this repository into .defects-main, pinned by SHA), never the judged commit, before the gtests run, only when they run" % job,
            listed.get("uses", "").startswith(CHECKOUT) and lw.get("repository") == "${{ github.repository }}" and lw.get("ref") == "${{ needs.plan.outputs.series_main }}" and lw.get("path") == ".defects-main"
            and lw.get("sparse-checkout") == "/tools/mozilla-defects.json" and lw.get("sparse-checkout-cone-mode") is False
            and listed.get("if") == "needs.plan.outputs.gtests == 'true'"
            and names.index("The series' list of known Mozilla defects, on main") < names.index("Engine gtests (gtests=true only)"))
        text = run["run"]
        add("release.yml %s: gtest_run.py gets the commit's UPSTREAM.json (the version), the core's main matcher and the series' main list, and a list read from .series is red" % job,
            "--upstream .series/UPSTREAM.json" in text and "--defects-checker .core-main/scripts/ci_mozilla_defects.py" in text
            and "--crash-record .core-main/scripts/ci_crash_record.py" in text and "--defects .defects-main/tools/mozilla-defects.json" in text and ".series/tools/mozilla-defects.json" not in text
            and "continue-on-error" not in run and "|| true" not in text)
    xp = yaml.safe_load((wf / "xpcshell.yml").read_text(encoding="utf-8"))["jobs"]["xpcshell"]["steps"]
    names = [s.get("name") for s in xp]
    core = next((s for s in xp if s.get("name") == "Core's main (the matcher of the known Mozilla defects)"), {})
    listed = next((s for s in xp if s.get("name") == "The series' list of known Mozilla defects, on main"), {})
    run = next(s for s in xp if "xpcshell_run.py run" in s.get("run", ""))
    add("xpcshell.yml: the matcher is the core's main and the list is the series' on main (both checkouts pinned by SHA, sparse: the one file each), before the tests run",
        core.get("uses", "").startswith(CHECKOUT) and core["with"]["repository"] == "oss-invisible/core" and core["with"]["ref"] == "${{ needs.mains.outputs.core_main }}"
        and core["with"]["sparse-checkout"] == "scripts/ci_mozilla_defects.py"
        and listed.get("uses", "").startswith(CHECKOUT) and listed["with"]["ref"] == "${{ needs.mains.outputs.series_main }}" and listed["with"]["path"] == ".defects-main"
        and listed["with"]["sparse-checkout"] == "/tools/mozilla-defects.json" and listed["with"]["sparse-checkout-cone-mode"] is False
        and names.index(core["name"]) < xp.index(run) and names.index(listed["name"]) < xp.index(run))
    add("xpcshell.yml: `xpcshell_run.py run` (main's copy) gets the matcher and the list; the version is read from --series's UPSTREAM.json, and nothing makes the step pass",
        ".series-main/platform/ci/src/scripts/ci/xpcshell_run.py run" in run["run"] and "--defects-checker .core-main/scripts/ci_mozilla_defects.py" in run["run"]
        and "--defects .defects-main/tools/mozilla-defects.json" in run["run"] and "--series engine-series" in run["run"]
        and "continue-on-error" not in run and "|| true" not in run["run"])
    return out


#: The line the steps say on the console while the series' main has no list of known defects, and while main's xpcshell_run.py cannot judge them.
NO_LIST_SAID = "series main has no tools/mozilla-defects.json yet: no defect is known, every crash is red"
NO_JUDGE_SAID = "main's xpcshell_run.py does not judge known defects yet: every crash is red, as main judges it"

#: A runner that records what it was given: its arguments and, for --defects, the content of the file it names (None when there is no such file).
RECORDER = r"""
import json, os, sys
a = sys.argv[1:]
rec = {"argv": a}
if "--defects" in a:
    p = a[a.index("--defects") + 1]
    rec["path"] = p
    rec["content"] = open(p, encoding="utf-8").read() if os.path.isfile(p) else None
open("seen.json", "w", encoding="utf-8").write(json.dumps(rec))
"""


def _run_step(script: str, files: dict, env_extra: dict | None = None) -> tuple:
    """Run a step's `run` text with bash -eo pipefail in a scratch folder holding `files` ({relative path: text or bytes}), with fake sudo, xvfb-run and python3
    in front of the PATH: (exit code, console text, what the recording runner saw or None)."""
    with tempfile.TemporaryDirectory() as td:
        base = Path(td)
        bindir = base / "bin"
        bindir.mkdir()
        py = Path(sys.executable).as_posix()
        for name, body in (("sudo", "exit 0"), ("xvfb-run", 'while [ "$1" = -a ] || [ "$1" = -s ]; do [ "$1" = -s ] && shift; shift; done\nexec "$@"'), ("python3", 'exec "%s" "$@"' % py), ("python", 'exec "%s" "$@"' % py)):
            (bindir / name).write_bytes(("#!/bin/sh\n" + body + "\n").encode())
        work = base / "work"
        work.mkdir()
        for rel, data in files.items():
            f = work / rel
            f.parent.mkdir(parents=True, exist_ok=True)
            f.write_bytes(data if isinstance(data, bytes) else data.encode("utf-8"))
        env = dict(os.environ, PATH=str(bindir) + os.pathsep + os.environ.get("PATH", ""), **(env_extra or {}))
        done = subprocess.run([shutil.which("bash") or "bash", "-eo", "pipefail", "-c", script], cwd=str(work), env=env, capture_output=True, text=True)
        seen = work / "seen.json"
        return done.returncode, done.stdout + done.stderr, (json.loads(seen.read_text(encoding="utf-8")) if seen.is_file() else None)


def _empty_tar() -> bytes:
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode="w") as t:
        info = tarfile.TarInfo("gtest-suite")
        info.size = 0
        t.addfile(info, io.BytesIO(b""))
    return buf.getvalue()


def group_main_without_list() -> list:
    """The steps that hand the list of known defects to the judges, while the series' main has no list yet (and while main's xpcshell_run.py does not take the flags)."""
    out = []

    def add(name, ok):
        out.append(("known defects: " + name, bool(ok)))

    import yaml
    wf = ROOT / ".github" / "workflows"
    release = yaml.safe_load((wf / "release.yml").read_text(encoding="utf-8"))["jobs"]
    LIST = ".defects-main/tools/mozilla-defects.json"
    MAIN_LIST = '[{"id": "D31"}]'
    for job in ("gtest-cross", "gtest-linux"):
        step = next(s for s in release[job]["steps"] if s.get("name") == "Engine gtests (gtests=true only)")
        base = {"gtest-run/gtest-bin.tar": _empty_tar(), ".series/platform/ci/src/scripts/ci/gtest_run.py": RECORDER}
        code0, text0, seen0 = _run_step(step["run"], base)
        code1, text1, seen1 = _run_step(step["run"], dict(base, **{LIST: MAIN_LIST}))
        add("release.yml %s: main without tools/mozilla-defects.json: the step says so on the console and gtest_run.py gets a list that exists and is [] (no defect is known, every crash is red)" % job,
            code0 == 0 and NO_LIST_SAID in text0 and seen0 is not None and seen0.get("content") is not None and json.loads(seen0["content"]) == []
            and "--defects-checker" in seen0["argv"] and "--crash-record" in seen0["argv"])
        add("release.yml %s: main with tools/mozilla-defects.json: that file is the list gtest_run.py gets, untouched, and nothing is said about a missing list" % job,
            code1 == 0 and NO_LIST_SAID not in text1 and seen1 is not None and seen1.get("path") == LIST and seen1.get("content") == MAIN_LIST)
    steps = yaml.safe_load((wf / "xpcshell.yml").read_text(encoding="utf-8"))["jobs"]["xpcshell"]["steps"]
    step = next(s for s in steps if "xpcshell_run.py run" in s.get("run", ""))
    script = step["run"].replace("${{ matrix.kind }}", "win")
    runner = ".series-main/platform/ci/src/scripts/ci/xpcshell_run.py"
    old_runner = "#!/usr/bin/env python3\n" + RECORDER
    new_runner = "#!/usr/bin/env python3\n# takes --defects-checker and --defects\n" + RECORDER
    env = {"FF_EXE": "ff/firefox.exe"}
    code0, text0, seen0 = _run_step(script, {runner: old_runner}, env)
    code1, text1, seen1 = _run_step(script, {runner: new_runner}, env)
    code2, text2, seen2 = _run_step(script, {runner: new_runner, LIST: MAIN_LIST}, env)
    add("xpcshell.yml: a main runner that does not take --defects-checker is run without the two flags, and the step says it judges every crash red as main does",
        code0 == 0 and NO_JUDGE_SAID in text0 and seen0 is not None and "--defects" not in seen0["argv"] and "--defects-checker" not in seen0["argv"]
        and seen0["argv"][:1] == ["run"] and "--series" in seen0["argv"])
    add("xpcshell.yml: a main runner that takes the flags, with main without tools/mozilla-defects.json: the step says so and the runner gets a list that exists and is []",
        code1 == 0 and NO_LIST_SAID in text1 and NO_JUDGE_SAID not in text1 and seen1 is not None and "--defects-checker" in seen1["argv"]
        and seen1.get("content") is not None and json.loads(seen1["content"]) == [])
    add("xpcshell.yml: a main runner that takes the flags, with main's list: the runner gets the matcher and that file, untouched, and nothing is said",
        code2 == 0 and NO_LIST_SAID not in text2 and NO_JUDGE_SAID not in text2 and seen2 is not None
        and seen2["argv"][seen2["argv"].index("--defects-checker") + 1] == ".core-main/scripts/ci_mozilla_defects.py"
        and seen2.get("path") == LIST and seen2.get("content") == MAIN_LIST)
    return out


def cases() -> list:
    out = []
    for group in (group_closed, group_gtest, workflows, group_main_without_list):
        try:
            out += group()
        except Exception as exc:  # noqa: BLE001 - a group that cannot run is red, with the reason
            out.append(("known defects: %s: stopped on %s: %s" % (group.__name__, type(exc).__name__, exc), False))
    return out


if __name__ == "__main__":
    results = cases()
    for label, ok in results:
        print(("ok    " if ok else "FAIL  ") + label)
    print("%d/%d cases as expected" % (sum(ok for _, ok in results), len(results)))
    sys.exit(0 if all(ok for _, ok in results) else 1)
