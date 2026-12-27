#!/usr/bin/env python3
"""The gtest suites of the engine and the platform each one is on: the ONE source is the series' tools/gtest-suites.json (`python tools/engine.py gtest-list
--write` writes it from the hooks and the moz.build files), read here and nowhere copied. Stdlib only.

Its shape is a JSON array with one record per suite, sorted by name:

    {"suite": "StealthGLMultisample", "windows_only": false, "linux_only": false}

`windows_only` is true when no test of the suite is built on Linux, `linux_only` when none is built on Windows; both false is a suite of both platforms.

A suite of both platforms may carry two more keys, for the single tests that are built on one platform only (a test under `#ifdef XP_WIN`, say):

    {"suite": "StealthWebGPUInstanceEnv", "windows_only": false, "linux_only": false, "windows_only_tests": ["TheHostsVariablesDoNotReachTheInstance"]}

`windows_only_tests` names the tests of the suite built only on Windows, `linux_only_tests` the ones built only on Linux: test names without the suite, a sorted list with no
name twice, never empty, a name in only one of the two, and the keys only on a suite that is not itself marked for one platform.

Three readers, and no list of suites or of tests anywhere else:

  default_filter(rows)   the gtest filter of a run that names none: every suite, `Name.*`, joined by ":" (scripts/release_plan.py)
  absent(rows, platform) the suites that do not exist on a platform ("linux": the Windows-only ones; "win": the Linux-only ones), so that a filter that names
                         one is no loss there (scripts/ci/gtest_run.py)
  absent_tests(rows, platform) the single tests ("Suite.Name") of the suites of both platforms that do not exist on a platform ("linux": the `windows_only_tests`,
                         "win": the `linux_only_tests`), for the series' hook tests judge (tools/hook_tests_judge.py, through gtest_run.py's NOT_ON_TESTS)

A file that is missing, is not that array, has a record of another shape, names a suite twice or marks one for both platforms, or has a key for single tests that does not follow the rules above, is `Unavailable`, and the caller ends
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
_TESTS_KEYS = ("windows_only_tests", "linux_only_tests")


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
        if (not isinstance(row, dict) or not _KEYS <= set(row) or not isinstance(row["suite"], str) or not _NAME.fullmatch(row["suite"])
                or not isinstance(row["windows_only"], bool) or not isinstance(row["linux_only"], bool)):
            raise Unavailable("%s: record %d is not {suite: <name>, windows_only: <bool>, linux_only: <bool>}: %r" % (where, i, row))
        unknown = sorted(set(row) - _KEYS - set(_TESTS_KEYS))
        if unknown:
            raise Unavailable("%s: suite %s has a key that is not one of the series' (%s): %r" % (where, row["suite"], ", ".join(sorted(_KEYS | set(_TESTS_KEYS))), unknown))
        if row["windows_only"] and row["linux_only"]:
            raise Unavailable("%s: suite %s is marked for Windows only and for Linux only: it is on no platform" % (where, row["suite"]))
        if row["suite"] in seen:
            raise Unavailable("%s: suite %s is listed twice" % (where, row["suite"]))
        seen.add(row["suite"])
        for key in _TESTS_KEYS:
            if key not in row:
                continue
            names = row[key]
            if not isinstance(names, list) or not all(isinstance(n, str) and _NAME.fullmatch(n) for n in names):
                raise Unavailable("%s: suite %s: %s is not a list of test names (no suite in them): %r" % (where, row["suite"], key, names))
            if not names:
                raise Unavailable("%s: suite %s: %s is empty: the key is left out when no test is on one platform only" % (where, row["suite"], key))
            if names != sorted(names):
                raise Unavailable("%s: suite %s: %s is not sorted" % (where, row["suite"], key))
            if len(set(names)) != len(names):
                raise Unavailable("%s: suite %s: %s names a test twice" % (where, row["suite"], key))
            if row["windows_only"] or row["linux_only"]:
                raise Unavailable("%s: suite %s is on one platform only: %s is for a suite of both platforms" % (where, row["suite"], key))
        both = sorted(set(row.get(_TESTS_KEYS[0], ())) & set(row.get(_TESTS_KEYS[1], ())))
        if both:
            raise Unavailable("%s: suite %s: %s are in windows_only_tests and in linux_only_tests: they are on no platform" % (where, row["suite"], ", ".join(both)))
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


def absent_tests(rows: list, platform: str) -> set:
    """The single tests ("Suite.Name") that do not exist on `platform` ("linux" or "win"): the `windows_only_tests` of the suites for "linux", the `linux_only_tests` for "win"."""
    if platform not in PLATFORMS:
        raise ValueError("platform is linux or win, not %r" % platform)
    key = _TESTS_KEYS[0] if platform == "linux" else _TESTS_KEYS[1]
    return {"%s.%s" % (row["suite"], name) for row in rows for name in row.get(key, ())}
