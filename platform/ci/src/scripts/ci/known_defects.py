#!/usr/bin/env python3
"""The client of the known-Mozilla-defects matcher, for the scripts that find crashes (gtest_run.py, xpcshell_run.py). Stdlib only.

THE MATCHER IS THE CORE'S, AND THE CORE'S MAIN: scripts/ci_mozilla_defects.py (`load`, `problems`, `match`, `verdict`, `CannotRun`). A job checks out the
core's main (sparse: that file) and hands its path to the script with `--defects-checker`; the list of defects is a JSON file of the series
(tools/mozilla-defects.json), handed with `--defects`; the engine's Firefox version is the Mozilla tag of the series' UPSTREAM.json (FIREFOX_159_0_RELEASE is 159.0).
This module imports the matcher by path and never carries a copy of it.

CLOSED, never the old way: a missing `--defects-checker` or `--defects`, a file that does not exist, a matcher that lacks the API, a list that is not an
array and a version that cannot be read are all `Unavailable`, and the script ends red with the message. A script is never run as if no matcher existed.

THE RULE the matcher holds, and this module keeps: a match excuses the crash and nothing else. The caller says whether `measurements_complete` (every result the
test was to produce is present); a crash that cost a result stays red as a missing result even when the defect matched. No skip, no threshold, no rerun.

The crash record the caller builds from its own evidence is {"process", "phase", "thread", "frames", "reason"}; a field the evidence cannot give is left out
(`record` drops None), and then a row of the list that names that field cannot match. A caller that reads gdb's text of a core does not parse it: the core has ONE
parser, scripts/ci_crash_record.py of its main (`record`, `process_type`, `crashing_thread`, `function_name`, `reason_of`, `thread_name`), fetched like the matcher and imported
by path (`import_crash_record`, `--crash-record`); a missing or wrong one is `Unavailable` as a missing matcher is.

Its cases: scripts/ci/test_known_defects.py.
"""
from __future__ import annotations

import importlib.util
import json
import re
from pathlib import Path

_TAG = re.compile(r"^FIREFOX_(\d+)_(\d+)((?:_\d+)*)_RELEASE$")
_MATCHED = re.compile(r"^MATCHED (D\d+)\b")
API = ("load", "problems", "verdict", "CannotRun")
#: What the core's crash-record parser (scripts/ci_crash_record.py of its main) gives a caller that reads gdb's text of a core.
CRASH_RECORD_API = ("record", "process_type", "crashing_thread", "function_name", "reason_of", "thread_name")


class Unavailable(Exception):
    """The judge of known defects cannot be had: the caller ends red and prints the message."""


def engine_version(upstream: "str | Path | None") -> str:
    """159.0 (or 159.0.1) from the `mozilla_tag` of the series' UPSTREAM.json."""
    if not upstream or not Path(upstream).is_file():
        raise Unavailable("the series' UPSTREAM.json (%s) does not exist: the engine's Firefox version is not known, so no crash can be judged against the list of known defects" % (upstream or "not given"))
    try:
        tag = json.loads(Path(upstream).read_text(encoding="utf-8")).get("mozilla_tag")
    except (OSError, ValueError, AttributeError) as exc:
        raise Unavailable("%s cannot be read as the series' UPSTREAM.json (%s)" % (upstream, exc)) from exc
    m = _TAG.match(tag) if isinstance(tag, str) else None
    if not m:
        raise Unavailable("%s: mozilla_tag %r is not FIREFOX_<major>_<minor>[_<patch>]_RELEASE" % (upstream, tag))
    return "%s.%s%s" % (m.group(1), m.group(2), m.group(3).replace("_", "."))


def import_checker(path: "str | Path | None"):
    """The matcher module, imported by path; Unavailable when the path is missing, is not a file, does not import or lacks the API."""
    if not path:
        raise Unavailable("--defects-checker is missing: the matcher of known Mozilla defects (scripts/ci_mozilla_defects.py of the core's main) must be given, and a crash is never judged without it")
    if not Path(path).is_file():
        raise Unavailable("--defects-checker %s does not exist: the core's main has no matcher of known Mozilla defects yet, and the crashes cannot be judged" % path)
    spec = importlib.util.spec_from_file_location("ci_mozilla_defects_of_the_core", str(path))
    try:
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    except Exception as exc:  # noqa: BLE001 - whatever the file does, the judge is not available
        raise Unavailable("--defects-checker %s cannot be imported (%s: %s)" % (path, type(exc).__name__, exc)) from exc
    lacking = [name for name in API if not hasattr(module, name)]
    if lacking:
        raise Unavailable("--defects-checker %s has no %s: it is not the matcher of known Mozilla defects" % (path, ", ".join(lacking)))
    return module


def import_crash_record(path: "str | Path | None"):
    """The core's crash-record parser (scripts/ci_crash_record.py of its main), imported by path; Unavailable when the path is missing, is not a file, does not import or
    lacks the API: a crash is never read by a parser of the caller's own."""
    if not path:
        raise Unavailable("--crash-record is missing: the core's crash-record parser (scripts/ci_crash_record.py of the core's main) must be given, and a crash is never read without it")
    if not Path(path).is_file():
        raise Unavailable("--crash-record %s does not exist: the core's main has no crash-record parser yet, and the crashes cannot be read" % path)
    spec = importlib.util.spec_from_file_location("ci_crash_record_of_the_core", str(path))
    try:
        module = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(module)
    except Exception as exc:  # noqa: BLE001 - whatever the file does, the parser is not available
        raise Unavailable("--crash-record %s cannot be imported (%s: %s)" % (path, type(exc).__name__, exc)) from exc
    lacking = [name for name in CRASH_RECORD_API if not callable(getattr(module, name, None))]
    if lacking:
        raise Unavailable("--crash-record %s has no %s: it is not the core's crash-record parser" % (path, ", ".join(lacking)))
    return module


class Judge:
    """The matcher, the list of known defects and the engine's version, ready to give a verdict on the crashes of one test."""

    def __init__(self, checker, rows: list, version: str, name: str):
        self.checker, self.rows, self.version, self.name = checker, rows, version, name

    def verdict(self, crashes: list, measurements_complete: bool) -> "tuple[bool, list, list]":
        """(red, lines, matched ids) of a test that met `crashes`. Red when any crash has no match, when a measurement is missing, when the list has a problem."""
        try:
            red, lines = self.checker.verdict(self.rows, self.version, crashes, measurements_complete, name=self.name)
        except self.checker.CannotRun as exc:
            return True, ["FAIL known defects: the matcher cannot run (%s). Fix: give it a readable list and a version. Rule: a crash that cannot be judged stays red" % exc], []
        lines = [str(line) for line in lines]
        return bool(red), lines, [m.group(1) for m in map(_MATCHED.match, lines) if m]


def load_judge(checker: "str | Path | None", defects: "str | Path | None", upstream: "str | Path | None") -> Judge:
    """The judge of one run; Unavailable (closed) when any of the three is missing or unusable."""
    module = import_checker(checker)
    if not defects:
        raise Unavailable("--defects is missing: the series' list of known Mozilla defects (tools/mozilla-defects.json) must be given, and a crash is never judged without it")
    if not Path(defects).is_file():
        raise Unavailable("--defects %s does not exist: a list of known defects ([] when none is known) must be there, and a crash is never judged without it" % defects)
    try:
        rows = module.load(defects)
    except module.CannotRun as exc:
        raise Unavailable("the list of known defects cannot be read (%s)" % exc) from exc
    if not isinstance(rows, list):
        raise Unavailable("--defects %s is not a JSON array of rows ([] when no defect is known)" % defects)
    version = engine_version(upstream)
    try:
        module.problems([], version, name=str(defects))
    except module.CannotRun as exc:
        raise Unavailable("the engine version %s cannot be used by the matcher (%s)" % (version, exc)) from exc
    return Judge(module, rows, version, "tools/mozilla-defects.json")


def add_arguments(parser) -> None:
    parser.add_argument("--defects-checker", type=Path, default=None,
                        help="scripts/ci_mozilla_defects.py of a checkout of the core's MAIN (required: a missing one is red)")
    parser.add_argument("--defects", type=Path, default=None,
                        help="the series' list of known Mozilla defects, tools/mozilla-defects.json (required: a missing one is red)")


def record(process=None, phase=None, thread=None, frames=None, reason=None) -> dict:
    """A crash record with only the fields the evidence gave (None, and an empty list of frames, are absent)."""
    out = {"process": process, "phase": phase, "thread": thread, "frames": list(frames) if frames else None, "reason": reason}
    return {key: value for key, value in out.items() if value is not None}
