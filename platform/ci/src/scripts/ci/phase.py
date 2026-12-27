"""One phase of a leg, run as a command that leaves events behind.

    python3 scripts/ci phase build -- ./mach build --keep-going

runs the command with its output on the console AND in logs/<phase>.log, and
appends to events.jsonl one "start" and one "end" event (seconds, exit code).
A `-Wundefined-inline` warning makes the phases that compile red, also when the
command succeeds: the file that uses the function is missing its *Inlines.h
include, and only the link says so, an hour later, or not at all on one system
(candidate 51237677265). The build phase reads the objects step's log too: what
that step compiled is not compiled again, so its warnings are not printed again.
When the command fails, the first error lines of its output go into the step
summary, and the memory watch's kills with them: a failed leg says why on
its run page, without downloading a log. The Windows legs of runs 40446702889
and 40466778026 failed with nothing readable at all, and the Linux leg of run
40500378511 needed a 500 KB log searched by hand to find "ld.lld killed".

The exit code is the command's, so the step fails exactly when it did.
"""
from __future__ import annotations

import json
import os
import posixpath
import re
import subprocess
import sys
import time
from pathlib import Path

EVENTS = Path(os.environ.get("CI_EVENTS", "events.jsonl"))
LOGS = Path(os.environ.get("CI_LOGS", "logs"))

# What a failing Firefox build prints when it stops: mach's "E" lines, the
# compilers' and make's errors, Rust's error[...], and the CI's own ERROR lines.
ERROR = re.compile(r"(^|\s)(E\s|error(\[|:)|ERROR|\*\*\* |Error \d+)|KILLED")
WARNING = re.compile(r"warning", re.I)
MAX_ERROR_LINES = 25

# mach puts the time in front of every line (` 0:33.95 `, then a W or an E for its own).
STAMP = r"^\s*\d+:\d+(?:\.\d+)?\s+(?:[WE]\s+)?"
# The phases whose command compiles the browser's C++.
COMPILING = ("build", "gtest")
# The compiler's own line (clang: file:12:3, clang-cl: file(12,3)) and the one of mach's list of warnings at the end.
_UNDEFINED_INLINE = (
    re.compile(r"(?:%s)?(?P<file>(?:[A-Za-z]:)?[^\s:()][^:()]*?)(?::(?P<line>\d+)(?::\d+)?|\((?P<line2>\d+)(?:,\d+)?\)): "
               r"warning: inline function '(?P<name>.+?)' is not defined \[-Wundefined-inline\]" % STAMP),
    re.compile(r"(?:%s)?warning: (?P<file>.+?):(?P<line>\d+)(?::\d+)? \[-Wundefined-inline\] "
               r"inline function '(?P<name>.+?)' is not defined" % STAMP),
)
_USED_HERE = re.compile(r"(?:%s)?(?P<file>(?:[A-Za-z]:)?[^\s:()][^:()]*?)(?::(?P<line>\d+)(?::\d+)?|\((?P<line2>\d+)(?:,\d+)?\)): "
                        r"note: used here" % STAMP)


def clean_path(path: str, root: str) -> str:
    """The file as the tree names it: no root of the checkout, no `../` of a make run from the objdir."""
    path = path.replace("\\", "/")
    root = root.replace("\\", "/").rstrip("/") + "/"
    if path.startswith(root):
        path = path[len(root):]
    path = posixpath.normpath(path)
    while path.startswith("../"):
        path = path[3:]
    return path


def undefined_inlines(lines, root: str = "") -> list:
    """[(file, line, message)], one per function: each `-Wundefined-inline` warning, with where it is used when the compiler says."""
    found, waiting = {}, None
    for text in lines:
        text = text.rstrip()
        m = _UNDEFINED_INLINE[0].match(text) or _UNDEFINED_INLINE[1].match(text)
        if m:
            name = m.group("name")
            waiting = None if name in found and found[name][2] else name
            found.setdefault(name, [clean_path(m.group("file"), root), int(m.groupdict().get("line") or m.groupdict().get("line2")), ""])
            continue
        used = _USED_HERE.match(text)
        if used and waiting:
            found[waiting][2] = " (used in %s:%s)" % (clean_path(used.group("file"), root), used.group("line") or used.group("line2"))
            waiting = None
    return [(path, line, "inline function '%s' is not defined%s: missing *Inlines.h include [-Wundefined-inline]" % (name, used))
            for name, (path, line, used) in found.items()]


def event(phase: str, what: str, **detail) -> dict:
    record = {"t": time.strftime("%Y-%m-%dT%H:%M:%SZ", time.gmtime()),
              "leg": os.environ.get("CI_LEG", ""), "phase": phase, "event": what}
    record.update(detail)
    with EVENTS.open("a", encoding="utf-8") as f:
        f.write(json.dumps(record, sort_keys=True) + "\n")
    return record


def first_errors(lines, limit: int = MAX_ERROR_LINES) -> list:
    out = []
    for line in lines:
        if ERROR.search(line) and not WARNING.search(line):
            out.append(line.rstrip())
            if len(out) == limit:
                break
    return out


def summary(text: str) -> None:
    path = os.environ.get("GITHUB_STEP_SUMMARY")
    if path:
        with open(path, "a", encoding="utf-8") as f:
            f.write(text + "\n")


class BuildMarks:
    """The build's own lines that cut it into phases, as events for cpu_watch.py. The
    first of a kind, and every rust-end: the last one is the one that counts. Never in
    a build's way: a failure here stops the marks and nothing else."""

    def __init__(self, phase: str):
        self.phase, self.seen = phase, set()
        try:
            import cpu_watch
            self.mark = cpu_watch.build_mark if phase == "build" else None
        except Exception:
            self.mark = None

    def see(self, line: str):
        if self.mark is None:
            return
        try:
            name = self.mark(line)
            if name and (name == "rust-end" or name not in self.seen):
                self.seen.add(name)
                event(self.phase, "mark", mark=name)
        except Exception:
            self.mark = None


def run(phase: str, argv: list) -> int:
    LOGS.mkdir(parents=True, exist_ok=True)
    log_path = LOGS / ("%s.log" % phase)
    event(phase, "start", argv=" ".join(argv))
    started = time.monotonic()
    marks = BuildMarks(phase)
    with log_path.open("w", encoding="utf-8", errors="replace") as log:
        proc = subprocess.Popen(argv, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                                text=True, encoding="utf-8", errors="replace", bufsize=1)
        for line in proc.stdout:
            sys.stdout.write(line)
            log.write(line)
            marks.see(line)
        code = proc.wait()
    seconds = round(time.monotonic() - started)
    missing = _missing_inlines(phase, log_path)
    for path, line, message in missing:
        print("::error file=%s,line=%d::%s" % (path, line, message), flush=True)
    if code == 0 and not missing:
        event(phase, "end", exit=0, seconds=seconds)
        summary("✅ **%s** %s in %s" % (os.environ.get("CI_LEG", ""), phase, clock(seconds)))
        return 0
    code = code or 1
    lines = log_path.read_text(encoding="utf-8", errors="replace").splitlines()
    errors = (["%s:%d: %s" % row for row in missing] + first_errors(lines))[:MAX_ERROR_LINES]
    killed = [l for l in _memwatch_lines() if "KILLED" in l]
    event(phase, "end", exit=code, seconds=seconds, errors=errors[:10], killed=killed)
    body = "\n".join(killed + errors) or "(no error line recognised; last lines)\n" + "\n".join(lines[-15:])
    summary("❌ **%s** %s failed after %s (exit %d)\n\n```\n%s\n```"
            % (os.environ.get("CI_LEG", ""), phase, clock(seconds), code, body))
    return code


def _missing_inlines(phase: str, log_path: Path) -> list:
    """The `-Wundefined-inline` warnings of a phase that compiles: its own log, and for the build the objects step's too."""
    if phase not in COMPILING:
        return []
    paths = [log_path] + ([LOGS / "objects.log"] if phase == "build" else [])
    lines = [line for path in paths if path.is_file() for line in path.read_text(encoding="utf-8", errors="replace").splitlines()]
    return undefined_inlines(lines, os.getcwd())


def _memwatch_lines() -> list:
    path = Path(os.environ.get("CI_MEMWATCH", "memwatch.log"))
    try:
        return path.read_text(encoding="utf-8", errors="replace").splitlines()
    except OSError:
        return []


def clock(seconds: int) -> str:
    h, rest = divmod(int(seconds), 3600)
    return "%dh%02dm" % (h, rest // 60) if h else "%dm%02ds" % divmod(rest, 60)
