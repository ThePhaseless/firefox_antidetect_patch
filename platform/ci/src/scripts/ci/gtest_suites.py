#!/usr/bin/env python3
"""The gtest suites of the engine and the platform each one is on: the ONE source is the series' tools/gtest-suites.json (`python tools/engine.py gtest-list
--write` writes it from the hooks and the moz.build files), read here and nowhere copied. Stdlib only.

Its shape is a JSON array with one record per suite, sorted by name:

    {"suite": "StealthGLMultisample", "windows_only": false, "linux_only": false}

`windows_only` is true when no test of the suite is built on Linux, `linux_only` when none is built on Windows; both false is a suite of both platforms.

Two readers, and no list of suites anywhere else:

  default_filter(rows)   the gtest filter of a run that names none: every suite, `Name.*`, joined by ":" (scripts/release_plan.py)
  absent(rows, platform) the suites that do not exist on a platform ("linux": the Windows-only ones; "win": the Linux-only ones), so that a filter that names
                         one is no loss there (scripts/ci/gtest_run.py)

A file that is missing, is not that array, has a record of another shape, names a suite twice or marks one for both platforms is `Unavailable`, and the caller ends
red with the message: a run never guesses which suites exist.

Its cases: scripts/ci/test_objects_first.py.
"""
from __future__ import annotations

import json
import re
from pathlib import Path

#: Where the series keeps the file, relative to the series' root.
FILE = "tools/gtest-suites.json"
PLATFORMS = ("linux", "win")
_NAME = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
_KEYS = {"suite", "windows_only", "linux_only"}


class Unavailable(Exception):
    """The list of suites cannot be had or is not what the series writes: the caller ends red and prints the message."""


def parse(text: str, where: str = FILE) -> list:
    """The records of the file's text; Unavailable for anything that is not the series' array of records."""
    try:
        rows = json.loads(text)
    except ValueError as exc:
        raise Unavailable("%s is not JSON (%s)" % (where, exc)) from None
    if not isinstance(rows, list) or not rows:
        raise Unavailable("%s is not a non-empty array of suites" % where)
    seen = set()
    for i, row in enumerate(rows):
        if (not isinstance(row, dict) or set(row) != _KEYS or not isinstance(row["suite"], str) or not _NAME.fullmatch(row["suite"])
                or not isinstance(row["windows_only"], bool) or not isinstance(row["linux_only"], bool)):
            raise Unavailable("%s: record %d is not {suite: <name>, windows_only: <bool>, linux_only: <bool>}: %r" % (where, i, row))
        if row["windows_only"] and row["linux_only"]:
            raise Unavailable("%s: suite %s is marked for Windows only and for Linux only: it is on no platform" % (where, row["suite"]))
        if row["suite"] in seen:
            raise Unavailable("%s: suite %s is listed twice" % (where, row["suite"]))
        seen.add(row["suite"])
    return rows


def load(path: "str | Path | None") -> list:
    """The records of the series' tools/gtest-suites.json at `path`; Unavailable when it was not given, is not there or cannot be read."""
    if not path:
        raise Unavailable("no tools/gtest-suites.json was given: which suites exist, and on which platform, is not known")
    try:
        text = Path(path).read_text(encoding="utf-8")
    except OSError as exc:
        raise Unavailable("%s cannot be read (%s): which suites exist, and on which platform, is not known" % (path, exc)) from None
    return parse(text, str(path))


def default_filter(rows: list) -> str:
    """The filter that names every suite of the list (`Name.*`, in the file's order, joined by ':')."""
    return ":".join("%s.*" % row["suite"] for row in rows)


def absent(rows: list, platform: str) -> set:
    """The suites that do not exist on `platform` ("linux" or "win"): the ones the file marks for the other platform only."""
    if platform not in PLATFORMS:
        raise ValueError("platform is linux or win, not %r" % platform)
    other = "windows_only" if platform == "linux" else "linux_only"
    return {row["suite"] for row in rows if row[other]}
