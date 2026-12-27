#!/usr/bin/env python3
"""Our xpcshell tests on the candidate's packaged binary, `firefox -xpcshell`, without Mozilla's harness and without a build.

The package has the shell (browser/app/nsBrowserApp.cpp: `-xpcshell` is handled before anything else) and not the harness: testing/xpcshell/head.js,
the modules of `resource://testing-common/` (Assert, TestUtils, StructuredLog, AppInfo, httpd, ...) and the head files of the manifests are test files
of the source tree, never shipped. This script is the part of Mozilla's runner (testing/xpcshell/runxpcshelltests.py) that the package needs:

  fetch  the unmodified Mozilla files the tests need, at the tag of the series' UPSTREAM.json, from the lock (scripts/ci/xpcshell_support.json: a path
         and a sha256 each); a file whose bytes are not the locked ones is a red, never a quiet substitute
  run    for each declared file (scripts/ci/xpcshell_tests.json): read the manifest that lists it (ours beside it in the series, else Mozilla's of the
         folder: head files, prefs, firefox-appdir, environment), build the
         command of buildXpcsCmd / buildCmdHead / buildCmdTestFile, run it with the runner's environment (no non-local connection), parse the
         structured log head.js prints, and write junit + a result JSON. Exit 1 when a test fails or is skipped, a process dies or times out or leaves a minidump, a file
         collects no test, or fewer tests were collected than the declared minimum
  check  the declared list is exactly the set of our xpcshell tests that the series holds (discover): one the list does not run is a red, so is a
         listed one that the series does not have, so a new test of ours cannot be left out of the leg unseen
  prefs  every preference the packaged engine has (default branch: name, type, value, locked; user branch of a fresh profile), written by
         scripts/ci/prefs_dump.js in `-xpcshell` mode, as a sorted JSON
  prefs-stale    the dump of the engine just published and the series' tools/prefs-declared.json on main: red, with a FAIL line that says to empty the rows on main, when a
         row is stale against that dump (release-closed.yml runs it after a release is published; the judgment is the one prefs-compare applies to a candidate's baseline)
  prefs-compare  two such dumps: zero differences is green, any added, missing or changed preference (name, both values, the locked flag) is red; with
         --control the two are one engine dumped twice and a difference is a broken control (exit 2), not a result. With --declared <file> (the series'
         tools/prefs-declared.json, written by hand, every row read by the pm in its pull request) the rows are applied to the BASELINE (the first dump:
         the published engine) before the comparison, which still has zero differences to allow. A row is one of two kinds: a VALUE row (name, branch,
         type, value, reason, decided_by: the release adds or changes that preference) or a REMOVED row (kind "removed", name, reason, decided_by: the
         release removes that preference, which the published engine has, from every branch). A value row that matches nothing in the candidate, or that
         the baseline already holds, is red; so is a removed row whose name the baseline holds in no branch (stale) or the candidate still holds in
         any branch (not removed); a preference of the baseline that the candidate lacks is accepted only through a removed row (see the declared
         changes below)
         A row of either kind may hold "os" (linux or windows) with "why_os": it applies, and can be stale, on that system only (the dump's meta.os).
  prefs-summary  the verdicts and every difference of a prefs-out folder, as Markdown for the job's summary
  verify-asset  the published engine (`gh release download <tag>`, seal.json and the leg's archive) is the one the seal says: sha256 of the archive
  lock   (a person, on a machine that has the Mozilla tag in git) rewrite the lock: the files every test needs, and for each declared test the manifest of
         Mozilla's folder and its head files, or, when a manifest of OURS lists the test (xpcshell-stealth.toml in its folder of the tree, in any feature), the head files and the
         support-files (`do_get_file` reads them beside the test) that manifest names and that are not ours; each with its sha256, computed from the blobs of the tag

The files of OURS (the tests) come from the series checkout: `<series>/<group>/<folder>/src/<path of the test in the tree>`. Mozilla's come from the
lock. The layout the shell sees is the one of an objdir's `_tests/xpcshell/<folder>`: the test and the head files side by side, the working directory
there, so `resource://test/` and `do_get_file` mean what they mean in Mozilla's runs.

What is NOT done, on purpose: the manifest's skip-if / run-if (our list is declared per leg: a test that must not run on a system is not in it, and one
that is skipped by the shell is red), the profiler (MOZ_PROFILER_STARTUP: no test of ours reads it), the crash reporter, retries.

KNOWN MOZILLA DEFECTS (scripts/ci/known_defects.py). `run` judges every crash it finds by the core's matcher (--defects-checker, the core's MAIN) against the list
(--defects, the series' tools/mozilla-defects.json) for the engine's Firefox version (the mozilla_tag of --series's UPSTREAM.json). One crash record per `.extra`
of the file's process folders, from the annotations (a field the evidence cannot give is left out, and a row naming it cannot match):
  process  `backgroundtask` when BackgroundTaskName is there, else ProcessType (default is `parent`, content is `tab`, the others as they are)
  phase    `exit` when ShutdownProgress is there; `run` for the process we started when a test of the file had started; else absent
  thread   the CrashedThreadName / CrashingThreadName annotation, else the name ThreadIdNameMapping gives the id of the CrashingThread annotation
  frames   always absent: a minidump is not walked here
  reason   MozCrashReason
A matched crash is named (D<n>) in the summary and in the junit's system-out, and it alone is excused: the `left a minidump` line, and the exit code when it is a signal or
an NTSTATUS. Every other error of the file stays: a failed test, a task that never started, no test collected. An unmatched crash, and a crash with a matcher that was not given,
are red as ever. `run` without --defects-checker or --defects is red.

    python3 scripts/ci/xpcshell_run.py fetch --series engine-series --lock scripts/ci/xpcshell_support.json --into xpc-support
    python3 scripts/ci/xpcshell_run.py run --binary ff/firefox --series engine-series --support xpc-support --out xpcshell-result
    python3 scripts/ci/xpcshell_run.py lock --git <source> --series <series> --out scripts/ci/xpcshell_support.json
"""
from __future__ import annotations

import argparse
import concurrent.futures
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import time
import tomllib
import urllib.error
import urllib.request
from pathlib import Path
from xml.sax.saxutils import escape, quoteattr

sys.path.insert(0, str(Path(__file__).resolve().parent))  # the sibling modules, however this file is loaded (tools/tests loads it by its path)

from git_network import WAITS_S  # noqa: E402  the one rule of this repository for a server that refuses: how long to wait before each new try

HERE = Path(__file__).resolve().parent
LIST = HERE / "xpcshell_tests.json"
LOCK = HERE / "xpcshell_support.json"

# What every test needs, whatever it is (paths in Mozilla's tree). The directories are listed by the lock and take their files, not their folders.
HARNESS = "testing/xpcshell/head.js"
MODULES_DIR = "testing/modules"
# The files that the build puts in `resource://testing-common/` next to testing/modules (TESTING_JS_MODULES of other moz.build files) and that head.js
# or one of our tests imports. Add one here when a test of ours imports another, then run `lock`.
MODULES_EXTRA = (
    "toolkit/modules/tests/modules/PromiseTestUtils.sys.mjs",
    "tools/code-coverage/PerTestCoverageUtils.sys.mjs",
    "netwerk/test/httpserver/httpd.sys.mjs",
)
MODULES_SKIP = ("moz.build",)
PROFILES_DIR = "testing/profiles"
PROFILE_NAME = "xpcshell"
RAW = "https://raw.githubusercontent.com/%s/%s/%s"

TIMEOUT_S = 180
PER_FILE_ERROR_LINES = 6


# ----------------------------------------------------------------------------------------------------------------------------------------------
# the declared list and the lock
# ----------------------------------------------------------------------------------------------------------------------------------------------
def load_list(path: Path) -> dict:
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    files = data.get("files")
    if not isinstance(files, list) or not files or not all(isinstance(f, str) and f for f in files):
        raise SystemExit("%s: `files` must be a non-empty list of paths in the tree" % path)
    if len(set(files)) != len(files):
        raise SystemExit("%s: a file is declared twice" % path)
    minimum = data.get("min_tests")
    if not isinstance(minimum, int) or minimum < 1:
        raise SystemExit("%s: `min_tests` must be a positive integer" % path)
    return {"files": files, "min_tests": minimum}


def load_lock(path: Path) -> dict:
    data = json.loads(Path(path).read_text(encoding="utf-8"))
    if not data.get("mozilla_tag") or not isinstance(data.get("files"), dict) or not data["files"]:
        raise SystemExit("%s: no tag or no files" % path)
    return data


def write_lf(path: Path, text: str) -> None:
    """Text with LF only, on Windows too (the lock is committed; the rest is read by people and tools that take either)."""
    with open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(text)


def sha256_of(path: Path) -> str:
    return hashlib.sha256(Path(path).read_bytes()).hexdigest()


def upstream(series: Path) -> dict:
    return json.loads((Path(series) / "UPSTREAM.json").read_text(encoding="utf-8"))


def check_lock_matches_upstream(lock: dict, up: dict) -> None:
    if lock["mozilla_tag"] != up.get("mozilla_tag"):
        raise SystemExit("the lock is for %s and the series says %s: run `lock` on the new tag (scripts/ci/xpcshell_run.py)"
                         % (lock["mozilla_tag"], up.get("mozilla_tag")))


def series_srcs(series: Path) -> list:
    """The src folders of the series: `<group>/<folder>/src` and `<group>/<area>/<folder>/src` (fingerprint/js-surface/branding is three deep)."""
    return sorted(set(Path(series).glob("*/*/src")) | set(Path(series).glob("*/*/*/src")))


def locate_test(series: Path, rel: str) -> Path:
    """The file of ours at `rel` (a path in the tree): `<series>/<folder>/src/<rel>`, the folder two or three deep, exactly one."""
    found = sorted(p for p in (src / rel for src in series_srcs(series)) if p.is_file())
    if len(found) != 1:
        raise FileNotFoundError("%s: %d files in the series (`*/*/src/%s` or `*/*/*/src/%s`), exactly one is needed" % (rel, len(found), rel, rel))
    return found[0]


def ours_folders(series: Path, folder: str) -> list:
    """The folders of ours that are `folder` (a path in the tree): `<src>/<folder>` of every feature. One folder of the tree is spread over the series
    (a test in one feature, the manifest that lists it in another), and the export puts them back together."""
    return [src / folder for src in series_srcs(series)]


def ours_file(series: Path, rel: str):
    """The file of ours at `rel` (a path in the tree) in whichever feature has it, or None when none does; two features with it is an error."""
    found = [p for p in (src / rel for src in series_srcs(series)) if p.is_file()]
    if len(found) > 1:
        raise ValueError("%s: %d files in the series (%s), at most one is needed" % (rel, len(found), ", ".join(str(p) for p in found)))
    return found[0] if found else None


XPCSHELL_DIRS = ("unit", "xpcshell")


def is_xpcshell_dir(parts) -> bool:
    """A folder name of Mozilla's xpcshell tests: `unit`, `xpcshell`, or `unit_<kind>` (every xpcshell folder of the tree is `tests/unit`, `test/unit`,
    `tests/xpcshell` or a `unit_*` next to them)."""
    return any(p in XPCSHELL_DIRS or p.startswith("unit_") for p in parts)


def discover(series: Path) -> list:
    """The xpcshell tests of OURS in the series, computed from the checkout: every `test_*.js` / `test_*.mjs` of `<group>/<folder>/src/` that is in an
    xpcshell folder (see is_xpcshell_dir), or whose folder holds an `xpcshell*.toml` of ours (in any feature). The series' src holds only the files a feature ADDS (what
    it modifies is in hooks.patch), so each one is ours. Paths in the tree, sorted."""
    found = set()
    for src in series_srcs(series):
        if not src.is_dir():
            continue
        for path in src.rglob("test_*"):
            if path.suffix not in (".js", ".mjs") or path.name.endswith(".sys.mjs") or not path.is_file():
                continue
            rel = path.relative_to(src)
            if is_xpcshell_dir(rel.parts[:-1]) or any(any(f.glob("xpcshell*.toml")) for f in ours_folders(series, rel.parent.as_posix())):
                found.add(rel.as_posix())
    return sorted(found)


def check_list(series: Path, files: list) -> list:
    """The reds of the list against the series, as lines: a test of ours that the list does not run, a listed file that the series does not have (or has
    twice), a listed file that is not an xpcshell test of ours by the rule of `discover` (the rule and the list must say the same)."""
    ours = set(discover(series))
    reasons = []
    for rel in sorted(ours - set(files)):
        reasons.append("%s: an xpcshell test of ours that the declared list does not run (add it to scripts/ci/xpcshell_tests.json and run `lock`)" % rel)
    for rel in files:
        try:
            locate_test(series, rel)
        except FileNotFoundError as exc:
            reasons.append("%s: declared, and the series does not have it (%s)" % (rel, exc))
            continue
        if rel not in ours:
            reasons.append("%s: declared, but it is not an xpcshell test of ours by the rule of discover (test_*.js or test_*.mjs in a unit/xpcshell folder, "
                           "or beside an xpcshell*.toml of ours)" % rel)
    return reasons


def check_cmd(series: Path, list_path: Path) -> int:
    declared = load_list(list_path)
    reasons = check_list(series, declared["files"])
    for reason in reasons:
        print("RED " + reason)
    print("check: %d declared, %d found in the series, %d problem(s)" % (len(declared["files"]), len(discover(series)), len(reasons)))
    return 1 if reasons else 0


# ----------------------------------------------------------------------------------------------------------------------------------------------
# fetch
# ----------------------------------------------------------------------------------------------------------------------------------------------
def _download(url: str, opener=urllib.request.urlopen, sleep=time.sleep) -> bytes:
    """The bytes of `url`, with as many tries as `WAITS_S` has waits, and one more. A 404 is not tried again: waiting does not change it."""
    for n, wait in enumerate((*WAITS_S, None), start=1):
        try:
            with opener(urllib.request.Request(url, headers={"User-Agent": "ci"}), timeout=60) as response:
                return response.read()
        except (urllib.error.URLError, OSError, TimeoutError) as exc:
            if wait is None or (isinstance(exc, urllib.error.HTTPError) and exc.code == 404):
                raise RuntimeError("%s: %s" % (url, exc)) from exc
            print("%s: %s, try %d of %d: again in %d s" % (url, exc, n, len(WAITS_S) + 1, wait), flush=True)
            sleep(wait)


def fetch(series: Path, lock_path: Path, into: Path, opener=urllib.request.urlopen, sleep=time.sleep) -> int:
    lock = load_lock(lock_path)
    up = upstream(series)
    check_lock_matches_upstream(lock, up)
    owner_repo = re.sub(r"^https://github\.com/|\.git$", "", up["mozilla_repository"])
    base = RAW % (owner_repo, lock["mozilla_tag"], "")
    into = Path(into)
    bad = []

    def one(item):
        rel, want = item
        data = _download(base + rel, opener=opener, sleep=sleep)
        got = hashlib.sha256(data).hexdigest()
        if got != want:
            return "%s: sha256 %s, the lock has %s" % (rel, got, want)
        target = into / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(data)
        return ""

    started = time.monotonic()
    with concurrent.futures.ThreadPoolExecutor(max_workers=8) as pool:
        for result in pool.map(lambda item: _safe(one, item), sorted(lock["files"].items())):
            if result:
                bad.append(result)
    for line in bad:
        print("FETCH FAIL " + line)
    size = sum(p.stat().st_size for p in into.rglob("*") if p.is_file()) if into.exists() else 0
    print("fetch: %d files, %d bytes, %.1f s, tag %s, %d bad" % (len(lock["files"]), size, time.monotonic() - started, lock["mozilla_tag"], len(bad)))
    return 1 if bad else 0


def _safe(function, item):
    try:
        return function(item)
    except Exception as exc:  # noqa: BLE001 - a failed fetch is a red line, not a traceback
        return "%s: %s" % (item[0], exc)


def verify_asset(directory: Path, leg: str) -> int:
    """The published engine as downloaded (`gh release download <tag> --pattern seal.json --pattern 'firefox-*-stealth-<leg>.*'`): exactly one archive of
    the leg, named in the release's seal.json, with the sha256 the seal has. Anything else is a red, never a quiet use of the archive."""
    directory = Path(directory)
    try:
        seal = json.loads((directory / "seal.json").read_text(encoding="utf-8"))
        assets = seal["assets"]
    except (OSError, ValueError, KeyError, TypeError) as exc:
        print("RED seal.json of the release could not be read: %s" % exc)
        return 1
    archives = sorted(p for p in directory.glob("firefox-*-stealth-%s.*" % leg) if p.is_file())
    if len(archives) != 1:
        print("RED expected one firefox-*-stealth-%s archive in %s, found %d: %s" % (leg, directory, len(archives), [p.name for p in archives]))
        return 1
    archive = archives[0]
    record = assets.get(archive.name) if isinstance(assets, dict) else None
    want = record.get("sha256") if isinstance(record, dict) else None
    if not want:
        print("RED %s is not in the assets of seal.json (tag %s)" % (archive.name, seal.get("tag")))
        return 1
    got = sha256_of(archive)
    if got != want:
        print("RED %s: sha256 %s, seal.json (tag %s) has %s" % (archive.name, got, seal.get("tag"), want))
        return 1
    print("verify-asset: %s is the %s archive of the seal, sha256 %s" % (archive.name, seal.get("tag"), got))
    return 0


# ----------------------------------------------------------------------------------------------------------------------------------------------
# every preference of the packaged engine, and the comparison of two engines
# ----------------------------------------------------------------------------------------------------------------------------------------------
PREFS_SCRIPT = HERE / "prefs_dump.js"
PREFS_TYPES = ("string", "int", "bool", "invalid", "error")
PREFS_BRANCHES = ("default", "user")
PREFS_OUTPUT_LINES = 40  # the shell's output that a red without a dump prints
EXIT_CONTROL = 2  # prefs-compare --control: the same engine dumped twice differs; the control is broken, so no result is read from the runs


def prefs_dump(binary, out: Path, root: Path | None = None, timeout: float = TIMEOUT_S, script: Path = PREFS_SCRIPT) -> int:
    """One dump: `firefox -xpcshell -g <gre> -a <gre>/browser -f prefs_dump.js -e "quit(0);"` with the leg's environment (environment()), a FRESH empty
    profile folder at a fixed place (`root`, emptied first: the same path for every dump, so that nothing that holds the path can differ between two
    runs) and PREFS_DUMP_OUT. The output is read back and written again sorted, LF only, with a `meta` that prefs-compare ignores. Red when the shell
    exits non-zero, hangs, or writes no (or no usable) dump."""
    out = Path(out)
    out.parent.mkdir(parents=True, exist_ok=True)
    root = (Path(root) if root else Path(tempfile.gettempdir()) / "prefs-dump-root").resolve()  # absolute: the shell runs with it as its working directory
    shutil.rmtree(root, ignore_errors=True)
    exe = list(binary) if isinstance(binary, (list, tuple)) else [str(binary)]
    # absolute: the shell runs with `root` as its working directory, and a relative `ff/firefox` is looked up there (FileNotFoundError on Linux)
    exe[-1] = str(Path(exe[-1]).resolve())
    xre = Path(exe[-1]).parent
    raw = root / "dump-raw.json"
    env = environment(xre, root)  # makes root/profile, root/temp, root/temp/moz-appdata
    env["PREFS_DUMP_OUT"] = str(raw)
    command = exe + ["-xpcshell", "-g", str(xre), "-a", str(xre / "browser"), "-f", str(Path(script).resolve()), "-e", "quit(0);"]
    rc, output, seconds, timed_out = run_command(command, env, root, timeout)
    write_lf(out.with_suffix(".log"), output)
    if timed_out:
        print("RED prefs: the shell timed out after %d s (%s)" % (timeout, out.name))
        return 1
    if rc != 0:
        print("RED prefs: the shell exited with %s (%s); the shell's output (last %d lines):\n%s" % (rc, out.name, PREFS_OUTPUT_LINES, "\n".join(output.splitlines()[-PREFS_OUTPUT_LINES:])))
        return 1
    try:
        dump = json.loads(raw.read_text(encoding="utf-8"))
        problems = dump_problems(dump)
    except (OSError, ValueError) as exc:
        # a shell that exits 0 after a JavaScript error (a script that does not parse) writes nothing: its own output is the cause
        print("RED prefs: no readable dump at PREFS_DUMP_OUT (%s): %s; the shell's output (last %d lines):\n%s"
              % (out.name, exc, PREFS_OUTPUT_LINES, "\n".join(output.splitlines()[-PREFS_OUTPUT_LINES:]) or "(none)"))
        return 1
    if problems:
        print("RED prefs: the dump %s is not usable: %s" % (out.name, "; ".join(problems[:10])))
        return 1
    dump["meta"] = dict(dump.get("meta") or {}, os="windows" if os.name == "nt" else "linux", seconds=round(seconds, 3),
                        default_count=len(dump["default"]), user_count=len(dump["user"]))
    write_lf(out, json.dumps(dump, sort_keys=True, indent=1, ensure_ascii=True) + "\n")
    print("prefs: %s: %d default, %d user, %.1f s" % (out.name, len(dump["default"]), len(dump["user"]), seconds))
    return 0


def _value_ok(entry: dict) -> bool:
    kind, value = entry.get("type"), entry.get("value")
    if kind == "bool":
        return isinstance(value, bool)
    if kind == "int":
        return isinstance(value, int) and not isinstance(value, bool)
    if kind in ("string", "error"):
        return isinstance(value, str)
    return value is None  # invalid


def dump_problems(dump) -> list:
    """What makes a dump not a dump: not an object, no default branch or an empty one (a shell that listed nothing is not a measurement of zero
    differences), an entry without a known type or whose value does not have that type, a default entry without a boolean `locked`."""
    if not isinstance(dump, dict):
        return ["not a JSON object"]
    problems = []
    for branch in PREFS_BRANCHES:
        entries = dump.get(branch)
        if not isinstance(entries, dict):
            problems.append("no `%s` object" % branch)
            continue
        if branch == "default" and not entries:
            problems.append("the default branch is empty")
        for name, entry in sorted(entries.items()):
            if not isinstance(entry, dict) or entry.get("type") not in PREFS_TYPES or not _value_ok(entry):
                problems.append("%s pref %r is malformed: %r" % (branch, name, entry))
            elif branch == "default" and entry.get("type") not in ("invalid", "error") and not isinstance(entry.get("locked"), bool):
                problems.append("default pref %r has no boolean `locked`: %r" % (name, entry))
    return problems


def _show(entry: dict) -> str:
    text = "%s:%s" % (entry.get("type"), json.dumps(entry.get("value"), ensure_ascii=True))
    return text + (" locked=%s" % json.dumps(entry["locked"]) if "locked" in entry else "")


def prefs_diff(a: dict, b: dict) -> list:
    """Every difference between two dumps, as {branch, name, kind: changed|missing|added, a, b}: `missing` is in `a` and not in `b`, `added` the
    reverse. An entry is its type, its value (compared as JSON text, so 1 is not true and "5" is not 5) and, on the default branch, its locked flag.
    Nothing is ignored here: what a release declares to change is applied to the baseline BEFORE this (apply_declared), never subtracted from it."""
    found = []
    for branch in PREFS_BRANCHES:
        left, right = a.get(branch, {}), b.get(branch, {})
        for name in sorted(set(left) | set(right)):
            if name not in right:
                found.append({"branch": branch, "name": name, "kind": "missing", "a": left[name], "b": None})
            elif name not in left:
                found.append({"branch": branch, "name": name, "kind": "added", "a": None, "b": right[name]})
            elif json.dumps(left[name], sort_keys=True) != json.dumps(right[name], sort_keys=True):
                found.append({"branch": branch, "name": name, "kind": "changed", "a": left[name], "b": right[name]})
    return found


# ----------------------------------------------------------------------------------------------------------------------------------------------
# the declared changes: what this release changes in the preferences against the latest published engine
# ----------------------------------------------------------------------------------------------------------------------------------------------
DECLARED = ("name", "branch", "type", "value", "reason", "decided_by")  # the fields of a VALUE row of tools/prefs-declared.json, all of them required, no "kind"
REMOVED = ("kind", "name", "reason", "decided_by")  # the fields of a REMOVED row, all of them required and no other: kind is "removed"
DECLARED_TYPES = ("string", "int", "bool")
# a row of either kind may hold BOTH os and why_os, for a difference that only one system has: it applies (and can be stale) on that system alone
SYSTEM_FIELDS = ("os", "why_os")
SYSTEMS = ("linux", "windows")  # the values of a dump's meta.os (prefs_dump)


def _is_removed(row: dict) -> bool:
    return row.get("kind") == "removed"


def _text(value) -> bool:
    return isinstance(value, str) and bool(value.strip())


def declared_problems(rows) -> list:
    """What makes the declared file not a list of rows: not a list, or a row that is not usable. A VALUE row is an object with exactly DECLARED (no "kind"):
    a name, a branch that is default or user, a type that is string, int or bool, a value that has that type, a reason and a decided_by that are text.
    A REMOVED row is an object with exactly REMOVED ("kind": "removed", a name, a reason and a decided_by that are text). A row with another "kind", or
    any other set of fields, is not usable. A (branch, name) twice among the value rows, a name twice among the removed rows, and a name that is both
    removed and the name of a value row (any branch) are not usable. A row of either kind may also have "os" (linux or windows) with "why_os" (text): one
    without the other, or another system, is not usable."""
    if not isinstance(rows, list):
        return ["not a JSON list of rows"]
    found, seen, gone = [], set(), set()
    for number, row in enumerate(rows, 1):
        if isinstance(row, dict) and any(field in row for field in SYSTEM_FIELDS):
            if not all(field in row for field in SYSTEM_FIELDS):
                found.append("row %d has os or why_os without the other: a row of one system says which and why: %r" % (number, row))
                continue
            if row["os"] not in SYSTEMS or not _text(row["why_os"]):
                found.append("row %d is malformed (os is %s, and why_os is text): %r" % (number, " or ".join(SYSTEMS), row))
                continue
            row = {field: value for field, value in row.items() if field not in SYSTEM_FIELDS}
        if isinstance(row, dict) and "kind" in row:
            if row["kind"] != "removed" or sorted(row) != sorted(REMOVED):
                found.append("row %d is not a removed row (exactly the fields %s, kind \"removed\"; a value row has no kind): %r" % (number, ", ".join(REMOVED), row))
            elif not isinstance(row["name"], str) or not row["name"]:
                found.append("row %d is malformed (a removed row has a name): %r" % (number, row))
            elif not _text(row["reason"]) or not _text(row["decided_by"]):
                found.append("row %d (%s) has no reason or no decided_by" % (number, row["name"]))
            elif row["name"] in gone:
                found.append("row %d: %s is declared removed twice" % (number, row["name"]))
            else:
                gone.add(row["name"])
            continue
        if not isinstance(row, dict) or sorted(row) != sorted(DECLARED):
            found.append("row %d has not exactly the fields %s: %r" % (number, ", ".join(DECLARED), row))
            continue
        entry = {"type": row["type"], "value": row["value"]}
        if not isinstance(row["name"], str) or not row["name"] or row["branch"] not in PREFS_BRANCHES or row["type"] not in DECLARED_TYPES or not _value_ok(entry):
            found.append("row %d is malformed (a name, a branch default or user, a type string, int or bool, and a value of that type): %r" % (number, row))
        elif not _text(row["reason"]) or not _text(row["decided_by"]):
            found.append("row %d (%s) has no reason or no decided_by" % (number, row["name"]))
        elif (row["branch"], row["name"]) in seen:
            found.append("row %d: %s %s is declared twice" % (number, row["branch"], row["name"]))
        else:
            seen.add((row["branch"], row["name"]))
    for name in sorted(gone & {name for _, name in seen}):
        found.append("%s is declared both removed and with a value: one or the other" % name)
    return found


def rows_of_system(rows: list, dump: dict):
    """(the rows that hold on the system `dump` was taken on, None), or (None, why not): a row without os holds on every system, a row with os only on it.
    A row with os against a dump that does not say its system cannot be judged."""
    system = (dump.get("meta") or {}).get("os")
    if system not in SYSTEMS and any("os" in row for row in rows):
        return None, "a row has os and the dump does not say which system it was taken on (meta.os is %r)" % (system,)
    return [row for row in rows if row.get("os", system) == system], None


def _declared_entry(row: dict) -> dict:
    """The entry a row declares: its type and value, and on the default branch not locked (a row says nothing else, so nothing else is allowed)."""
    entry = {"type": row["type"], "value": row["value"]}
    return dict(entry, locked=False) if row["branch"] == "default" else entry


def stale_row_problem(row: dict, baseline: dict):
    """Why one row is STALE against `baseline` (a dump of the latest published engine), else None: a VALUE row when the baseline already holds exactly what it declares, a
    REMOVED row when the baseline holds that name in no branch. The one place that says it: prefs-compare (declared_row_problems) and prefs-stale ask it."""
    if _is_removed(row):
        name = row["name"]
        if not any(name in baseline.get(branch, {}) for branch in PREFS_BRANCHES):
            return "stale removed row: %s: the baseline holds no such preference in any branch; remove the row from the declared file" % name
        return None
    branch, name, wanted = row["branch"], row["name"], _declared_entry(row)
    base = baseline.get(branch, {}).get(name)
    if base is not None and json.dumps(base, sort_keys=True) == json.dumps(wanted, sort_keys=True):
        return "stale row: %s %s: the baseline already holds %s; remove the row from the declared file" % (branch, name, _show(base))
    return None


def declared_row_problems(rows: list, baseline: dict, candidate: dict) -> list:
    """The rows that are red. A VALUE row: STALE when the baseline (the latest published engine) already holds exactly what the row declares (the release
    that published it has gone: the row is removed), and MATCHES NOTHING when the candidate has no such preference or holds another type, value or locked
    flag. A REMOVED row: STALE when the baseline holds that name in no branch (nothing to remove: remove the row), and NOT REMOVED when the candidate
    still holds that name in any branch."""
    found = []
    for row in rows:
        stale = stale_row_problem(row, baseline)
        if stale:
            found.append(stale)
        if _is_removed(row):
            name = row["name"]
            for branch in PREFS_BRANCHES:
                if name in candidate.get(branch, {}):
                    found.append("removed row not removed: %s %s: the candidate still holds %s" % (branch, name, _show(candidate[branch][name])))
            continue
        branch, name, wanted = row["branch"], row["name"], _declared_entry(row)
        cand = candidate.get(branch, {}).get(name)
        if cand is None:
            found.append("row matches nothing: %s %s: the candidate has no such preference (the row declares %s)" % (branch, name, _show(wanted)))
        elif json.dumps(cand, sort_keys=True) != json.dumps(wanted, sort_keys=True):
            found.append("row matches nothing: %s %s: the candidate holds %s, the row declares %s" % (branch, name, _show(cand), _show(wanted)))
    return found


def prefs_stale(published: Path, declared: Path) -> int:
    """The release is closed when the series' main holds no row of the release just published: `published` is the dump of the published engine, `declared` the
    series' tools/prefs-declared.json on main. 0 when no row is stale against that dump (a row of the NEXT release, which the published engine does not hold yet, stays);
    1 with a FAIL line that says to empty the rows on main when any is, and for a dump or a file that is not usable. The judgment is declared_row_problems' own
    (stale_row_problem), the one prefs-compare applies to the baseline of every candidate."""
    try:
        dump = json.loads(Path(published).read_text(encoding="utf-8"))
        problems = dump_problems(dump)
    except (OSError, ValueError) as exc:
        problems, dump = ["unreadable: %s" % exc], None
    if problems:
        print("RED prefs-stale: %s is not usable: %s" % (Path(published).name, "; ".join(problems[:10])))
        return 1
    try:
        rows = json.loads(Path(declared).read_text(encoding="utf-8"))
        row_problems = declared_problems(rows)
    except (OSError, ValueError) as exc:
        rows, row_problems = [], ["unreadable: %s" % exc]
    if row_problems:
        print("RED prefs-stale: the declared changes %s are not usable: %s" % (Path(declared).name, "; ".join(row_problems[:10])))
        return 1
    here, problem = rows_of_system(rows, dump)
    if problem:
        print("RED prefs-stale: %s" % problem)
        return 1
    stale = [problem for problem in (stale_row_problem(row, dump) for row in here) if problem]
    for problem in stale:
        print("RED prefs-stale: declared %s" % problem)
    if stale:
        print("FAIL release closed: tools/prefs-declared.json on main still holds %d row(s) that the published engine already has: empty the rows on main "
              "(a pull request that removes them from the file; the next candidate is red until it is merged)" % len(stale))
        return 1
    other = len(rows) - len(here)
    print("prefs-stale: %d row(s) in %s, none that the published engine holds%s: the release is closed"
          % (len(rows), Path(declared).name, " (%d of the other system not judged here)" % other if other else ""))
    return 0


def apply_declared(baseline: dict, rows: list) -> dict:
    """A copy of the baseline dump with every VALUE row written into its branch and every REMOVED row's name deleted from every branch: the comparison
    then has zero differences to allow. A pref of the baseline that the candidate lacks is accepted only through such a removed row."""
    applied = json.loads(json.dumps(baseline))
    for row in rows:
        if _is_removed(row):
            for branch in PREFS_BRANCHES:
                applied.get(branch, {}).pop(row["name"], None)
        else:
            applied.setdefault(row["branch"], {})[row["name"]] = _declared_entry(row)
    return applied


def prefs_compare(path_a: Path, path_b: Path, out: Path | None = None, control: bool = False, declared: Path | None = None) -> int:
    """0 when the two dumps have no difference at all; 1 for any difference (every one is printed: pref name, both values) or a dump that is not
    usable; with `control` (one engine dumped twice) a difference or an unusable dump is a BROKEN CONTROL and the exit is EXIT_CONTROL.
    `declared` is the series' file of declared changes: its rows (value rows and removed rows) are checked against both dumps (declared_row_problems: red on
    a stale row, red on a value row that the candidate does not have as declared, red on a removed row that the candidate still holds) and applied to the
    baseline `path_a` before the comparison (apply_declared: a removed name is deleted from every branch); a file that is not a list of rows is red."""
    red = EXIT_CONTROL if control else 1
    label = "BROKEN CONTROL (the same engine dumped twice differs: the dump is not repeatable, nothing measured with it can be read)" if control else "RED"
    dumps = []
    for path in (path_a, path_b):
        try:
            dump = json.loads(Path(path).read_text(encoding="utf-8"))
            problems = dump_problems(dump)
        except (OSError, ValueError) as exc:
            problems, dump = ["unreadable: %s" % exc], None
        if problems:
            print("%s prefs-compare: %s is not usable: %s" % (label, Path(path).name, "; ".join(problems[:10])))
            return red
        dumps.append(dump)
    rows, row_problems = [], []
    if declared is not None:
        try:
            rows = json.loads(Path(declared).read_text(encoding="utf-8"))
            row_problems = declared_problems(rows)
        except (OSError, ValueError) as exc:
            rows, row_problems = [], ["unreadable: %s" % exc]
        if row_problems:
            print("%s prefs-compare: the declared changes %s are not usable: %s" % (label, Path(declared).name, "; ".join(row_problems[:10])))
            return red
        here, problem = rows_of_system(rows, dumps[1])
        if problem:
            print("%s prefs-compare: %s" % (label, problem))
            return red
        if len(here) < len(rows):
            print("prefs-compare: %d row(s) of the other system not applied" % (len(rows) - len(here)))
        rows = here
        row_problems = declared_row_problems(rows, dumps[0], dumps[1])
        dumps[0] = apply_declared(dumps[0], rows)
    diff = prefs_diff(*dumps)
    bad = bool(diff or row_problems)
    result = {"a": str(path_a), "b": str(path_b), "control": control, "verdict": "red" if bad else "green", "differences": diff,
              "declared": [{"branch": r["branch"], "name": r["name"], "type": r["type"], "value": r["value"]} for r in rows if not _is_removed(r)],
              "removed": [{"name": r["name"]} for r in rows if _is_removed(r)], "declared_problems": row_problems,
              "count": {branch: len(dumps[0][branch]) for branch in PREFS_BRANCHES}}
    if out:
        Path(out).parent.mkdir(parents=True, exist_ok=True)
        write_lf(Path(out), json.dumps(result, sort_keys=True, indent=1, ensure_ascii=True) + "\n")
    unreadable = sorted(n for dump in dumps for branch in PREFS_BRANCHES for n, e in dump[branch].items() if e["type"] in ("invalid", "error"))
    if unreadable:
        print("prefs-compare: %d prefs the dump could not read as a string, int or bool: %s" % (len(unreadable), unreadable[:20]))
    values = [r for r in rows if not _is_removed(r)]
    if values:
        print("prefs-compare: %d declared changes applied to the baseline: %s" % (len(values), ", ".join("%s %s" % (r["branch"], r["name"]) for r in values)))
    if len(values) < len(rows):
        removed = [r["name"] for r in rows if _is_removed(r)]
        print("prefs-compare: %d removed prefs deleted from the baseline: %s" % (len(removed), ", ".join(removed)))
    for problem in row_problems:
        print("%s prefs-compare: declared %s" % (label, problem))
    if not bad:
        print("prefs-compare: %s and %s have no difference (%d default, %d user prefs)" % (Path(path_a).name, Path(path_b).name, len(dumps[0]["default"]), len(dumps[0]["user"])))
        return 0
    if not diff:
        return red
    print("%s prefs-compare: %d differences between %s (a) and %s (b)" % (label, len(diff), Path(path_a).name, Path(path_b).name))
    for item in diff:
        if item["kind"] == "changed":
            print("  %s %s: a=%s b=%s" % (item["branch"], item["name"], _show(item["a"]), _show(item["b"])))
        elif item["kind"] == "missing":
            print("  %s %s: only in a: %s" % (item["branch"], item["name"], _show(item["a"])))
        else:
            print("  %s %s: only in b: %s" % (item["branch"], item["name"], _show(item["b"])))
    return red


def prefs_summary(directory: Path, title: str) -> int:
    """Markdown for the job's summary: the verdict of the control and of the comparison, and every difference (the first 200 of each)."""
    print("### %s" % title)
    for name in ("control-diff.json", "diff.json"):
        path = Path(directory) / name
        if not path.is_file():
            print("- %s: not produced" % name)
            continue
        data = json.loads(path.read_text(encoding="utf-8"))
        print("- %s: %s, %d differences (%d default prefs)" % (name, data["verdict"], len(data["differences"]), data["count"]["default"]))
        for row in data.get("declared", []):
            print("  - declared `%s %s` = `%s:%s` (applied to the baseline)" % (row["branch"], row["name"], row["type"], json.dumps(row["value"])))
        for row in data.get("removed", []):
            print("  - removed `%s` (deleted from the baseline)" % row["name"])
        for problem in data.get("declared_problems", []):
            print("  - declared %s" % problem)
        for item in data["differences"][:200]:
            print("  - `%s %s` %s: a=`%s` b=`%s`" % (item["branch"], item["name"], item["kind"], json.dumps(item["a"]), json.dumps(item["b"])))
    return 0


# ----------------------------------------------------------------------------------------------------------------------------------------------
# the manifest of a folder, and the files the command needs
# ----------------------------------------------------------------------------------------------------------------------------------------------
def manifest_entry(manifest_text: str, name: str) -> dict:
    """The keys of a test of an xpcshell.toml: [DEFAULT] and the section of the test, the section over the default. A test that has no section of its
    own (the tag's manifest does not know ours) has the defaults of its folder, as it does in the tree."""
    data = tomllib.loads(manifest_text)
    entry = dict(data.get("DEFAULT", {}))
    entry.update(data.get(name, {}))
    return entry


def our_manifest_entry(series: Path, rel: str):
    """The entry of the test `rel` (a path in the tree) in an `xpcshell*.toml` of OURS in its folder of the tree, whichever feature of the series has the
    manifest (xpcshell-stealth.toml: a manifest of ours, registered by its moz.build), as manifest_entry reads it; None when none of ours lists the test
    (then the folder's manifest is Mozilla's, from the lock). Two manifests of ours that list it is an error."""
    folder, name = Path(rel).parent.as_posix(), Path(rel).name
    listing = []
    for ours in ours_folders(series, folder):
        for manifest in sorted(ours.glob("xpcshell*.toml")):
            data = tomllib.loads(manifest.read_text(encoding="utf-8"))
            if name in data:
                entry = dict(data.get("DEFAULT", {}))
                entry.update(data[name])
                listing.append((manifest, entry))
    if len(listing) > 1:
        raise ValueError("%s is listed by %d manifests of ours (%s), one is needed" % (rel, len(listing), ", ".join(str(m) for m, _ in listing)))
    return listing[0][1] if listing else None


def head_files(entry: dict) -> list:
    value = entry.get("head", "")
    return [f for f in (value.split() if isinstance(value, str) else list(value)) if f]


def support_files(entry: dict) -> list:
    """`support-files = ["client-cert.p12"]` of a manifest of OURS: the files the test reads from its folder (`do_get_file`), as plain names beside the
    test. A name that Mozilla's harness would read differently (a glob, a path outside the folder, `!/` from the objdir) is refused, never staged half."""
    value = entry.get("support-files", [])
    names = [f for f in (value.split() if isinstance(value, str) else list(value)) if f]
    for name in names:
        if name.startswith(("!", "/")) or any(c in name for c in "*?[") or ".." in Path(name).parts or "\\" in name:
            raise ValueError("support-files %r of a manifest of ours is not a plain file name beside the test (no glob, no .., no !/)" % name)
    return names


def prefs_lines(entry: dict) -> list:
    """`prefs = ["a=1", "b=true", "c=text"]` of a manifest as user_pref lines (mozprefs' cast: bool, int, else a string)."""
    out = []
    for item in entry.get("prefs", []) or []:
        key, _, value = item.partition("=")
        key, value = key.strip(), value.strip()
        if value in ("true", "false"):
            literal = value
        elif re.fullmatch(r"-?\d+", value):
            literal = value
        else:
            literal = json.dumps(value.strip("'\"") if value[:1] in "'\"" and value[-1:] == value[:1] else value)
        out.append('user_pref(%s, %s);' % (json.dumps(key), literal))
    return out


def base_prefs(support: Path) -> str:
    """testing/profiles/<each profile of "xpcshell" in profiles.json>/user.js, interpolated as the runner does (`%(server)s` is `dummyserver`)."""
    profiles = json.loads((support / PROFILES_DIR / "profiles.json").read_text(encoding="utf-8"))[PROFILE_NAME]
    text = ""
    for name in profiles:
        text += (support / PROFILES_DIR / name / "user.js").read_text(encoding="utf-8").replace("%(server)s", "dummyserver") + "\n"
    return text


def build_modules_dir(support: Path, target: Path) -> Path:
    """What the build calls `_tests/modules`: testing/modules/* and the other TESTING_JS_MODULES that head.js and the tests import, in one folder."""
    target.mkdir(parents=True, exist_ok=True)
    for source in sorted((support / MODULES_DIR).iterdir()):
        if source.is_file() and source.name not in MODULES_SKIP:
            shutil.copyfile(source, target / source.name)
    for rel in MODULES_EXTRA:
        shutil.copyfile(support / rel, target / Path(rel).name)
    return target


def js_native(path) -> str:
    """A path that the shell hands to an nsIFile: native separators, backslashes doubled inside the JS string (the runner's replace)."""
    return str(path).replace("\\", "\\\\")


def js_forward(path) -> str:
    """A path that the shell hands to load(): forward slashes."""
    return str(path).replace("\\", "/")


def build_command(binary, xre: Path, app: Path, head_js: Path, mozinfo: Path, prefs: Path, modules: Path, heads: list, test_file: Path, test_name: str) -> list:
    """runxpcshelltests.py buildXpcsCmd + buildCmdHead + buildCmdTestFile + the run arguments, in the order the runner has them. `-xpcshell` is the
    package's own switch (the runner says `--xpcshell`; nsBrowserApp.cpp's IsFlag takes both)."""
    exe = list(binary) if isinstance(binary, (list, tuple)) else [str(binary)]
    return exe + [
        "-xpcshell",
        "-g", str(xre),
        "-a", str(app),
        "-m",
        "-e", 'const _HEAD_JS_PATH = "%s";' % js_forward(head_js),
        "-e", 'const _MOZINFO_JS_PATH = "%s";' % js_native(mozinfo),
        "-e", 'const _PREFS_FILE = "%s";' % js_native(prefs),
        "-e", 'const _TESTING_MODULES_DIR = "%s";' % js_native(modules),
        "-f", str(head_js),
        "-e", "const _HEAD_FILES = [%s];" % ", ".join('"%s"' % js_forward(h) for h in heads),
        "-e", "const _JSDEBUGGER_PORT = 0;",
        "-e", 'const _TEST_FILE = ["%s"];' % js_forward(test_file),
        "-e", 'const _TEST_NAME = "%s";' % test_name,
        "-e", 'const _EXPECTED = "pass";',
        "-e", "_execute_test(); quit(0);",
    ]


def environment(xre: Path, root: Path, base: dict | None = None) -> dict:
    """buildCoreEnvironment + buildEnvironment + setupTempDir + setupProfileDir of the runner: the content sandbox off (the tests bind sockets), no
    connection outside the machine, one profile and one temp folder per run, the library path of the package."""
    env = dict(os.environ if base is None else base)
    env["XPCOM_DEBUG_BREAK"] = "stack-and-abort"
    env["MOZ_CRASHREPORTER"] = "1"
    env["MOZ_CRASHREPORTER_NO_REPORT"] = "1"
    env["MOZ_DISABLE_NONLOCAL_CONNECTIONS"] = "1"
    env["MOZ_DISABLE_CONTENT_SANDBOX"] = "1"
    env["MOZ_DISABLE_SOCKET_PROCESS"] = "1"
    profile, temp = root / "profile", root / "temp"
    appdata = temp / "moz-appdata"
    for d in (profile, temp, appdata):
        d.mkdir(parents=True, exist_ok=True)
    env["XPCSHELL_TEST_PROFILE_DIR"] = str(profile)
    env["XPCSHELL_TEST_TEMP_DIR"] = str(temp)
    env["MOZ_APP_DATA"] = str(appdata / "AppData" / "Roaming")
    env["MOZ_LOCAL_APP_DATA"] = str(appdata / "Local")
    if os.name == "nt":
        env["PATH"] = env.get("PATH", "") + ";" + str(xre)
    else:
        env["LD_LIBRARY_PATH"] = str(xre) + (":" + env["LD_LIBRARY_PATH"] if env.get("LD_LIBRARY_PATH") else "")
    return env


def mozinfo_text() -> str:
    """The few keys of mozinfo.json that a test of ours could read (os, bits, processor, debug...); head.js loads it only when a test asks for `mozinfo`."""
    return json.dumps({"os": "win" if os.name == "nt" else "linux", "bits": 64, "processor": "x86_64", "debug": False, "appname": "firefox",
                       "xpcshell": True, "headless": False, "e10s": True, "toolkit": "windows" if os.name == "nt" else "gtk"})


# ----------------------------------------------------------------------------------------------------------------------------------------------
# the structured log of head.js
# ----------------------------------------------------------------------------------------------------------------------------------------------
STARTING = re.compile(r"\| Starting (setup )?(.*)$")


def parse_log(text: str) -> dict:
    """The tests of one file from the JSON lines head.js prints (StructuredLog.sys.mjs).

    A test is an add_task / add_test (named by its function: «<file> | Starting <name>»); the add_setup ones are not tests but a failure in them
    fails the file. A file without any (run_test()) has one test, `run_test`. A status with an `expected` field is an unexpected one (the logger
    writes it only when the status differs), a SKIP is not a pass, and a log line at ERROR or CRITICAL is a failure that belongs to the file."""
    started, orphans, errors, task_errors = [], [], [], {}
    statuses: dict = {}
    first_time = last_time = None
    for line in text.splitlines():
        try:
            event = json.loads(line)
        except ValueError:
            continue
        if not isinstance(event, dict) or "action" not in event:
            continue
        when = event.get("time")
        if isinstance(when, (int, float)):
            first_time = when if first_time is None else first_time
            last_time = when
        action = event["action"]
        if action == "log":
            level = str(event.get("level", "")).upper()
            match = STARTING.search(str(event.get("message", "")))
            if match and level == "INFO":
                started.append({"name": match.group(2), "setup": bool(match.group(1)), "time": when})
            elif level in ("ERROR", "CRITICAL"):
                errors.append(str(event.get("message", ""))[:300])
                if started:  # an exception that escapes a task is logged at ERROR, with no failed status: it belongs to the task that was running
                    task_errors.setdefault(len(started) - 1, []).append(str(event.get("message", ""))[:300])
        elif action == "test_status":
            statuses.setdefault(event.get("subtest") or "", []).append(event)
    names = {t["name"] for t in started}
    tests, seen = [], {}
    for i, task in enumerate(started):
        nxt = started[i + 1]["time"] if i + 1 < len(started) else last_time
        seconds = round((nxt - task["time"]) / 1000.0, 3) if isinstance(nxt, (int, float)) and isinstance(task["time"], (int, float)) else None
        seen[task["name"]] = seen.get(task["name"], 0) + 1
        name = task["name"] or "<anonymous %d>" % (i + 1)
        if seen[task["name"]] > 1:
            name += "#%d" % seen[task["name"]]
        tests.append({"name": name, "key": task["name"], "setup": task["setup"], "seconds": seconds, "errors": task_errors.get(i, [])})
    orphans = [s for s in statuses if s and s not in names]
    if not any(not t["setup"] for t in tests):
        # run_test(): the statuses are named by the function the assertion is in; one test for all of them
        every = [e for events in statuses.values() for e in events]
        if every:
            seconds = round((last_time - first_time) / 1000.0, 3) if first_time is not None and last_time is not None else None
            tests = [t for t in tests if t["setup"]] + [{"name": "run_test", "key": "run_test", "setup": False, "seconds": seconds, "errors": list(errors)}]
            statuses = dict(statuses, run_test=every)
            orphans = []
    for test in tests:
        events = statuses.get(test["key"], [])
        bad = [e for e in events if "expected" in e and e.get("status") != "SKIP"]
        skipped = [e for e in events if e.get("status") == "SKIP"]
        test["asserts"] = len(events)
        if bad:
            test["status"], test["message"] = "FAIL", str(bad[0].get("message", bad[0].get("status")))[:300]
        elif skipped:
            test["status"], test["message"] = "SKIP", str(skipped[0].get("message", "skipped"))[:300]
        elif test.get("errors"):
            test["status"], test["message"] = "FAIL", test["errors"][0]
        else:
            test["status"], test["message"] = "PASS", ""
    for subtest in orphans:
        bad = [e for e in statuses[subtest] if "expected" in e]
        if bad:
            errors.append("%s: %s" % (subtest, str(bad[0].get("message", bad[0].get("status")))[:300]))
    return {"tests": tests, "errors": errors}


# ----------------------------------------------------------------------------------------------------------------------------------------------
# run
# ----------------------------------------------------------------------------------------------------------------------------------------------
def kill_tree(proc) -> None:
    try:
        if os.name == "nt":
            subprocess.run(["taskkill", "/F", "/T", "/PID", str(proc.pid)], capture_output=True)
        else:
            import signal
            os.killpg(proc.pid, signal.SIGKILL)
    except (OSError, ProcessLookupError):
        pass
    try:
        proc.kill()
    except OSError:
        pass


def run_command(command: list, env: dict, cwd: Path, timeout: float):
    """(return code, output, seconds, timed out). The whole tree is killed at the timeout."""
    kwargs = {"creationflags": subprocess.CREATE_NEW_PROCESS_GROUP} if os.name == "nt" else {"start_new_session": True}
    started = time.monotonic()
    proc = subprocess.Popen(command, env=env, cwd=str(cwd), stdout=subprocess.PIPE, stderr=subprocess.STDOUT, **kwargs)
    timed_out = False
    try:
        out, _ = proc.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        timed_out = True
        kill_tree(proc)
        out, _ = proc.communicate()
    return proc.returncode, (out or b"").decode("utf-8", errors="replace"), time.monotonic() - started, timed_out


CRASH_THREAD_KEY = re.compile(r"thread.*name|crash(ed|ing).*thread|thread.*(crash|id)", re.I)
CRASH_VALUE_CHARS = 300
# The annotations the crash record of the known-defects matcher is built from (the others are kept for people, in `thread` and the artifact).
CRASH_RECORD_KEYS = ("ProcessType", "BackgroundTaskName", "ShutdownProgress", "ThreadIdNameMapping", "CrashingThread", "CrashingThreadId", "CrashedThread", "CrashedThreadId",
                     "CrashingThreadName", "CrashedThreadName")


def crashed(rc, dumps: list) -> bool:
    """A process that ended by a crash: a minidump in its folders, or an exit that is a signal (negative on Linux) or an NTSTATUS (0xC0000005 and the like,
    unsigned in Python on Windows). A plain non-zero exit (exit(5)) is a failure, not evidence of a crash."""
    return bool(dumps) or (isinstance(rc, int) and (rc < 0 or rc >= 0x80000000))


def read_extra(path: Path) -> dict:
    """The annotations of one `.extra` (a JSON object): MozCrashReason, and every key that names the crashing thread or maps thread ids to names. The
    values the file does not have are the string `absent` (said, not left out)."""
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8", errors="replace"))
        if not isinstance(data, dict):
            raise ValueError("not a JSON object")
    except (OSError, ValueError) as exc:
        return {"file": Path(path).name, "error": "unreadable: %s" % exc}
    threads = {k: str(v)[:CRASH_VALUE_CHARS] for k, v in sorted(data.items()) if CRASH_THREAD_KEY.search(k)}
    return {"file": Path(path).name, "MozCrashReason": str(data["MozCrashReason"])[:CRASH_VALUE_CHARS] if "MozCrashReason" in data else "absent",
            "thread": threads or "absent",
            "annotations": {k: str(data[k])[:CRASH_VALUE_CHARS] for k in CRASH_RECORD_KEYS if k in data}}


def _squash(name: str) -> str:
    return re.sub(r"[^a-z]", "", name.lower())


def crash_thread_name(annotations: dict):
    """The crashing thread's name: an annotation that says it (CrashedThreadName, CrashingThreadName), else the name that ThreadIdNameMapping (`id:name,id:name`)
    gives the id an annotation says (CrashingThread, CrashedThreadId, ...); None when the evidence does not say."""
    for key, value in annotations.items():
        if _squash(key) in ("crashedthreadname", "crashingthreadname") and value.strip():
            return value.strip()
    ids = [v.strip() for k, v in annotations.items() if _squash(k) in ("crashingthread", "crashingthreadid", "crashedthread", "crashedthreadid") and v.strip()]
    mapping = {}
    for part in annotations.get("ThreadIdNameMapping", "").split(","):
        thread_id, _, name = part.partition(":")
        if name.strip():
            mapping[thread_id.strip()] = name.strip()
    return mapping.get(ids[0]) if len(set(ids)) == 1 else None


def crash_record_of(extra: dict, started: bool):
    """The matcher's record of one crash from one `.extra` of the file's process folders (see the docstring for each field's source); None for an unreadable one."""
    import known_defects
    notes = extra.get("annotations")
    if not isinstance(notes, dict):
        return None
    if notes.get("BackgroundTaskName", "").strip():
        process = "backgroundtask"
    else:
        process = {"default": "parent", "content": "tab"}.get(notes.get("ProcessType", "").strip(), notes.get("ProcessType", "").strip() or None)
    if notes.get("ShutdownProgress", "").strip():
        phase = "exit"
    else:
        phase = "run" if process == "parent" and started else None
    reason = extra.get("MozCrashReason")
    return known_defects.record(process=process, phase=phase, thread=crash_thread_name(notes), reason=None if reason in (None, "absent") else reason)


def crash_records(crash: dict, started: bool) -> list:
    """One record per `.extra` of the file's crash; a crash with no readable `.extra` is one record with nothing in it (it cannot match)."""
    records = [crash_record_of(e, started) for e in crash["extras"]]
    records = [r for r in records if r is not None]
    return records or [{}]


def collect_crash_evidence(root: Path, rc, target: Path) -> dict | None:
    """EVIDENCE ONLY, it never changes a verdict: every `.dmp` and `.extra` under `root` (the folder of the process: its temp, its profile) is copied to
    `target` (inside the run's output folder, which the job uploads) and the annotations of each `.extra` are read. None when the process did not crash."""
    found = sorted(p for p in Path(root).rglob("*") if p.is_file() and p.suffix in (".dmp", ".extra"))
    dumps = [p for p in found if p.suffix == ".dmp"]
    if not crashed(rc, dumps):
        return None
    copied = []
    for p in found:
        target.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(p, target / p.name)
        copied.append(p.name)
    extras = [read_extra(target / p.name) for p in found if p.suffix == ".extra"]
    return {"dumps": [p.name for p in dumps], "copied": copied, "folder": target.name, "extras": extras}


def crash_lines(f: dict) -> list:
    """The crash evidence of one file as summary lines (markdown list)."""
    crash = f.get("crash")
    if not crash:
        return []
    return _crash_lines(f, crash) + ["  - known defects: " + line for line in f.get("known_defects", [])]


def _crash_lines(f: dict, crash: dict) -> list:
    lines = ["- `%s`: exit %s, %d minidump(s) kept in `crash/%s/`: %s" % (f["path"], f["rc"], len(crash["dumps"]), crash["folder"], ", ".join(crash["copied"]) or "none")]
    if not crash["dumps"]:
        lines.append("  - no minidump in the process's folders")
    elif not crash["extras"]:
        lines.append("  - no .extra next to the minidump (MozCrashReason: absent, thread: absent)")
    for e in crash["extras"]:
        if "error" in e:
            lines.append("  - %s: %s" % (e["file"], e["error"]))
            continue
        thread = e["thread"] if e["thread"] == "absent" else ", ".join("%s=%s" % kv for kv in e["thread"].items())
        lines.append("  - %s: MozCrashReason: %s; thread: %s" % (e["file"], e["MozCrashReason"], thread))
    return lines


def run_file(binary, series: Path, support: Path, work: Path, modules: Path, rel: str, timeout: float, logs: Path, base_env: dict | None = None, judge=None) -> dict:
    """One declared file: stage it, run it, judge it. Never raises for a problem of the file: the problem is the file's red.
    `judge` (known_defects.Judge) says which crash is a known Mozilla defect; without one every crash stays red."""
    result = {"path": rel, "rc": None, "seconds": 0.0, "timed_out": False, "tests": [], "errors": [], "collected": 0, "passed": 0, "failed": 0, "ok": False}
    run_dir = None
    try:
        source = locate_test(series, rel)
        folder = Path(rel).parent.as_posix()
        name = Path(rel).name
        # The manifest that lists the test: one of ours in its folder of the tree, in any feature (xpcshell-stealth.toml), else Mozilla's xpcshell.toml of the folder (the lock).
        entry = our_manifest_entry(series, rel)
        ours = entry is not None
        if entry is None:
            manifest = support / folder / "xpcshell.toml"
            if not manifest.is_file():
                raise FileNotFoundError("%s/xpcshell.toml is not in the support folder: the lock lacks it (run `lock`)" % folder)
            entry = manifest_entry(manifest.read_text(encoding="utf-8"), name)
        run_dir = work / hashlib.sha256(rel.encode()).hexdigest()[:8]  # short: Windows paths, and Firefox makes its own folders under it
        stage = run_dir / "stage"
        stage.mkdir(parents=True, exist_ok=True)
        heads = []
        for head in head_files(entry):
            # a head file of ours is in the test's folder of the tree, in any feature of the series; Mozilla's is in the support folder
            origin = ours_file(series, folder + "/" + head)
            if origin is None:
                origin = support / folder / head
            if not origin.is_file():
                raise FileNotFoundError("head file %s/%s of the manifest is in neither the series nor the support folder: the lock lacks it (run `lock`)" % (folder, head))
            shutil.copyfile(origin, stage / head)
            heads.append(stage / head)
        if ours:
            # the support files of a manifest of ours sit beside the test as in the objdir's _tests/xpcshell/<folder> (do_get_file reads them there): ours from the
            # series, Mozilla's (locked, sha256 from the tag) from the support folder
            for support_name in support_files(entry):
                origin = ours_file(series, folder + "/" + support_name)
                if origin is None:
                    origin = support / folder / support_name
                if not origin.is_file():
                    raise FileNotFoundError("support file %s/%s of the manifest is in neither the series nor the support folder: the lock lacks it (run `lock`)" % (folder, support_name))
                (stage / support_name).parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(origin, stage / support_name)
        shutil.copyfile(source, stage / name)
        prefs = run_dir / "user.js"
        write_lf(prefs, base_prefs(support) + "\n".join(prefs_lines(entry)) + "\n")
        mozinfo = run_dir / "mozinfo.json"
        write_lf(mozinfo, mozinfo_text())
        xre = Path(binary[-1] if isinstance(binary, (list, tuple)) else binary).resolve().parent
        appdir = entry.get("firefox-appdir")
        app = (xre / appdir) if appdir else xre
        command = build_command(binary, xre, app, support / HARNESS, mozinfo, prefs, modules, heads, stage / name, rel)
        env = environment(xre, run_dir, base_env)
        for item in entry.get("environment", []) or []:
            key, _, value = item.partition("=")
            env[key] = value
        rc, output, seconds, timed_out = run_command(command, env, stage, timeout)
    except Exception as exc:  # noqa: BLE001 - the file's red, with its reason
        result["errors"].append("%s: %s" % (type(exc).__name__, exc))
        return result
    logs.mkdir(parents=True, exist_ok=True)
    safe = re.sub(r"[^A-Za-z0-9_.-]", "_", rel)
    write_lf(logs / (safe + ".log"), output)
    try:  # evidence of a crash (minidump, annotations): kept before the work folder is removed, and never a reason for a verdict
        crash = collect_crash_evidence(run_dir, rc, logs.parent / "crash" / safe) if run_dir and not timed_out else None
    except Exception as exc:  # noqa: BLE001
        crash = {"dumps": [], "copied": [], "folder": safe, "extras": [{"file": "(collection)", "error": "%s: %s" % (type(exc).__name__, exc)}]}
    if crash:
        result["crash"] = crash
    parsed = parse_log(output)
    tests = [t for t in parsed["tests"] if not t["setup"]]
    result.update(rc=rc, seconds=round(seconds, 3), timed_out=timed_out, tests=tests, errors=list(parsed["errors"]), collected=len(tests))
    result["passed"] = sum(t["status"] == "PASS" for t in tests)
    result["failed"] = len(tests) - result["passed"]
    complete = True
    for setup in (t for t in parsed["tests"] if t["setup"] and t["status"] != "PASS"):
        result["errors"].append("setup %s: %s" % (setup["name"], setup["message"] or setup["status"]))
    if timed_out:
        result["errors"].append("timed out after %d s" % timeout)
    elif rc != 0:
        result["errors"].append("exit code %s" % rc)
    if crash and crash["dumps"]:
        # a minidump is a crash whatever the exit code: a process of the test that died (an automation-only MOZ_CRASH) or a crash the shell survived. It leads the
        # file's errors, so that the verdict's line (the first three) names it.
        reasons = sorted({e["MozCrashReason"] for e in crash["extras"] if "MozCrashReason" in e}) or ["absent"]
        result["errors"].insert(0, "left a minidump (MozCrashReason: %s): %s" % ("; ".join(reasons), ", ".join(crash["dumps"])))
    declared = len(re.findall(r"^\s*add_task\(", source.read_text(encoding="utf-8", errors="replace"), re.M))
    result["declared_tasks"] = declared
    if tests and declared > len(tests) and not (len(tests) == 1 and tests[0]["name"] == "run_test"):
        # a failed assertion aborts the process (head.js _abort_failed_test): the tasks after it are never started, and counting only the started ones would hide them
        result["errors"].append("%d of the %d add_task of the file were never started (the run stopped at a failure)" % (declared - len(tests), declared))
        complete = False
    if not tests:
        result["errors"].append("no test collected (nothing was started or asserted)")
        complete = False
    excused_exit = False
    if crash:  # collect_crash_evidence says there is one: a minidump, or an exit that is a signal or an NTSTATUS
        # KNOWN DEFECTS: the crash alone is excused when the matcher names it; `complete` says every result of the file is there (a result the crash cost stays red)
        if judge is None:
            result["known_defects"] = ["FAIL known defects: no matcher was given (--defects-checker, --defects): the crash stays red"]
        else:
            red, lines, matched = judge.verdict(crash_records(crash, bool(tests)), complete and not timed_out)
            result["known_defects"] = lines
            if matched:
                result["defects"] = matched
            if not red:
                result["errors"] = [e for e in result["errors"] if not e.startswith("left a minidump (MozCrashReason:") and not (e == "exit code %s" % rc and crashed(rc, []))]
                excused_exit = crashed(rc, [])
    result["ok"] = (rc == 0 or excused_exit) and not timed_out and not result["errors"] and result["failed"] == 0 and result["collected"] > 0
    if not result["ok"] and output:
        result["tail"] = output.splitlines()[-PER_FILE_ERROR_LINES:]
    return result


def verdict(files: list, minimum: int) -> dict:
    collected = sum(f["collected"] for f in files)
    reasons = []
    for f in files:
        if not f["ok"]:
            why = "; ".join(f["errors"][:3]) or ", ".join("%s %s" % (t["name"], t["status"]) for t in f["tests"] if t["status"] != "PASS")
            reasons.append("%s: %s" % (f["path"], why or "not ok"))
    if collected < minimum:
        reasons.append("collected %d tests, the declared minimum is %d" % (collected, minimum))
    return {"collected": collected, "passed": sum(f["passed"] for f in files), "failed": sum(f["failed"] for f in files),
            "min_tests": minimum, "files": files, "reasons": reasons, "verdict": "red" if reasons else "green"}


def junit_suite(f: dict, system: str) -> list:
    """The lines of the <testsuite> of one test file: a testcase per test (classname = the path of the file in the tree, name = the test's, the
    function of the add_task), and a testcase `(file)` when the file as a whole failed (an error, a timeout, a process that died)."""
    lines = []
    bad = sum(t["status"] == "FAIL" for t in f["tests"]) + (1 if f["errors"] else 0)
    skipped = sum(t["status"] == "SKIP" for t in f["tests"])
    lines.append("  <testsuite name=%s tests=\"%d\" failures=\"%d\" skipped=\"%d\" time=\"%s\">"
                 % (quoteattr("xpcshell.%s:%s" % (system, f["path"])), len(f["tests"]) + (1 if f["errors"] else 0), bad, skipped, f["seconds"]))
    for t in f["tests"]:
        lines.append("    <testcase classname=%s name=%s time=\"%s\">" % (quoteattr(f["path"]), quoteattr(t["name"]), t.get("seconds") or 0))
        if t["status"] == "FAIL":
            lines.append("      <failure message=%s/>" % quoteattr(t["message"]))
        elif t["status"] == "SKIP":
            lines.append("      <skipped message=%s/>" % quoteattr(t["message"]))
        lines.append("    </testcase>")
    if f["errors"]:
        lines.append("    <testcase classname=%s name=\"(file)\" time=\"0\">" % quoteattr(f["path"]))
        lines.append("      <failure message=%s/>" % quoteattr("; ".join(f["errors"])[:1000]))
        lines.append("    </testcase>")
    if f.get("known_defects"):  # a matched crash is named by its D<n>, an unmatched one by what the matcher said
        lines.append("    <system-out>%s</system-out>" % escape("\n".join(f["known_defects"])))
    lines.append("  </testsuite>")
    return lines


def junit(result: dict, system: str) -> str:
    lines = ['<?xml version="1.0" encoding="UTF-8"?>', "<testsuites>"]
    for f in result["files"]:
        lines += junit_suite(f, system)
    lines.append("</testsuites>")
    return "\n".join(lines) + "\n"


def write_junit_files(result: dict, system: str, directory: Path) -> list:
    """One junit per xpcshell test file, at `<directory>/<path of the file in the tree>.xml`: the package of the named hook tests judge
    (`junit-xpcshell`, scripts/ci/hook_tests_judge.py) reads which file a test is in from the classname, and one file per test file keeps a file that
    reported nothing from hiding behind the others. Returns the paths written."""
    written = []
    for f in result["files"]:
        target = Path(directory) / (f["path"] + ".xml")
        target.parent.mkdir(parents=True, exist_ok=True)
        write_lf(target, junit({"files": [f]}, system))
        written.append(target)
    return written


def summary_table(result: dict) -> str:
    rows = ["| file | tests | passed | seconds | exit | result |", "|---|---|---|---|---|---|"]
    for f in result["files"]:
        rc = "timeout" if f.get("timed_out") else ("-" if f.get("rc") is None else f["rc"])
        rows.append("| %s | %d | %d | %s | %s | %s |" % (f["path"], f["collected"], f["passed"], f["seconds"], rc, ("ok" + (" (crash of known defect %s)" % ", ".join(f["defects"]) if f.get("defects") else "")) if f["ok"] else "RED"))
        for t in f["tests"]:
            rows.append("| &nbsp;&nbsp;%s | | | %s | | %s |" % (t["name"], t.get("seconds"), t["status"]))
    evidence = [line for f in result["files"] for line in crash_lines(f)]
    if evidence:
        rows += ["", "crash evidence (minidumps and annotations, also in the artifact under `crash/`):", ""] + evidence
    return "\n".join(rows) + "\n"


def run(binary, series: Path, support: Path, list_path: Path, lock_path: Path, out: Path, timeout: float = TIMEOUT_S, only: str = "", judge=None) -> int:
    declared = load_list(list_path)
    lock = load_lock(lock_path)
    check_lock_matches_upstream(lock, upstream(series))
    if not isinstance(binary, (list, tuple)):
        binary = str(Path(binary).resolve())  # the working directory of every run is its own folder: the binary is named once, absolutely
    out = Path(out)
    out.mkdir(parents=True, exist_ok=True)
    system = "windows" if os.name == "nt" else "linux"
    missing = [rel for rel, want in lock["files"].items() if not (support / rel).is_file() or sha256_of(support / rel) != want]
    if missing:
        result = {"verdict": "red", "files": [], "collected": 0, "passed": 0, "failed": 0, "min_tests": declared["min_tests"],
                  "reasons": ["the support folder differs from the lock (missing or other bytes): %s" % ", ".join(sorted(missing)[:8])]}
    else:
        work = Path(tempfile.mkdtemp(prefix="xpc-"))
        try:
            modules = build_modules_dir(support, work / "modules")
            files = [run_file(binary, series, support, work, modules, rel, timeout, out / "logs", judge=judge) for rel in declared["files"] if not only or only in rel]
            result = verdict(files, declared["min_tests"])
        finally:
            shutil.rmtree(work, ignore_errors=True)
    # the list against the series: a test of ours the list does not run, or a listed file the series does not have, is red whatever else ran
    problems = check_list(series, declared["files"])
    if problems:
        result["reasons"] = list(result["reasons"]) + problems
        result["verdict"] = "red"
    result.update(system=system, mozilla_tag=lock["mozilla_tag"], seconds=round(sum(f["seconds"] for f in result["files"]), 3))
    write_lf(out / "xpcshell-result.json", json.dumps(result, indent=1) + "\n")
    write_lf(out / "xpcshell-junit.xml", junit(result, system))
    write_junit_files(result, system, out / "junit-xpcshell")
    table = summary_table(result)
    write_lf(out / "xpcshell-summary.md", table)
    print(table)
    print("xpcshell %s: %d collected, %d passed, %d failed, minimum %d, %.1f s: %s"
          % (system, result["collected"], result["passed"], result["failed"], result["min_tests"], result["seconds"], result["verdict"].upper()))
    for reason in result["reasons"]:
        print("RED " + reason)
    return 0 if result["verdict"] == "green" else 1


# ----------------------------------------------------------------------------------------------------------------------------------------------
# lock
# ----------------------------------------------------------------------------------------------------------------------------------------------
def _git(repo: str, *args: str) -> bytes:
    return subprocess.run(["git", "-C", repo, *args], check=True, capture_output=True).stdout


def lock_files(repo: str, tag: str, items: list) -> dict:
    """{path: sha256} of the blobs of `tag` that the declared tests need. `items` is [(folder, name, our_entry, our_dir)] per declared test: with an entry of
    ours (a manifest of ours lists it) the heads and the support files come from that entry, and a head that sits in our_dir (the series) is ours and is not locked; without one the
    folder's xpcshell.toml of the tag is read and locked, with the heads of the test's entry."""
    def blob(path: str) -> bytes:
        return _git(repo, "cat-file", "blob", "%s:%s" % (tag, path))

    wanted = [HARNESS, *MODULES_EXTRA, PROFILES_DIR + "/profiles.json"]
    listing = _git(repo, "ls-tree", "--name-only", "%s:%s" % (tag, MODULES_DIR)).decode().split()
    wanted += [MODULES_DIR + "/" + n for n in listing if n not in MODULES_SKIP and _git(repo, "cat-file", "-t", "%s:%s/%s" % (tag, MODULES_DIR, n)).strip() == b"blob"]
    for name in json.loads(blob(PROFILES_DIR + "/profiles.json"))[PROFILE_NAME]:
        wanted.append("%s/%s/user.js" % (PROFILES_DIR, name))
    for folder, name, ours, our_dirs in items:
        if ours is None:
            manifest = folder + "/xpcshell.toml"
            wanted.append(manifest)
            entry = manifest_entry(blob(manifest).decode("utf-8"), name)
            wanted += ["%s/%s" % (folder, h) for h in head_files(entry)]
        else:
            # the heads and the support files of a manifest of ours: the ones the series has in the test's folder are ours and are not locked
            wanted += ["%s/%s" % (folder, h) for h in head_files(ours) + support_files(ours) if not any((Path(d) / h).is_file() for d in our_dirs or ())]
    return {path: hashlib.sha256(blob(path)).hexdigest() for path in sorted(set(wanted))}


def lock_cmd(repo: str, series: Path, list_path: Path, out: Path) -> int:
    declared = load_list(list_path)
    tag = upstream(series)["mozilla_tag"]
    items = []
    for rel in declared["files"]:
        locate_test(series, rel)
        folder = Path(rel).parent.as_posix()
        items.append((folder, Path(rel).name, our_manifest_entry(series, rel), ours_folders(series, folder)))
    files = lock_files(repo, tag, items)
    write_lf(Path(out), json.dumps({"mozilla_tag": tag, "files": files}, indent=1) + "\n")
    print("lock: %d files at %s -> %s" % (len(files), tag, out))
    return 0


def main(argv=None) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    sub = parser.add_subparsers(dest="cmd", required=True)
    f = sub.add_parser("fetch")
    f.add_argument("--series", required=True, type=Path)
    f.add_argument("--lock", type=Path, default=LOCK)
    f.add_argument("--into", required=True, type=Path)
    r = sub.add_parser("run")
    r.add_argument("--binary", required=True)
    r.add_argument("--series", required=True, type=Path)
    r.add_argument("--support", required=True, type=Path)
    r.add_argument("--list", type=Path, default=LIST)
    r.add_argument("--lock", type=Path, default=LOCK)
    r.add_argument("--out", required=True, type=Path)
    r.add_argument("--timeout", type=float, default=TIMEOUT_S)
    r.add_argument("--only", default="", help="run only the declared files whose path contains this text (a measurement aid; the verdict then lacks the others)")
    r.add_argument("--defects-checker", type=Path, default=None, help="scripts/ci_mozilla_defects.py of a checkout of the core's MAIN (required: a missing one is red)")
    r.add_argument("--defects", type=Path, default=None, help="the series' list of known Mozilla defects, tools/mozilla-defects.json (required: a missing one is red)")
    c = sub.add_parser("check")
    c.add_argument("--series", required=True, type=Path)
    c.add_argument("--list", type=Path, default=LIST)
    v = sub.add_parser("verify-asset")
    v.add_argument("--dir", required=True, type=Path)
    v.add_argument("--leg", required=True)
    pd = sub.add_parser("prefs")
    pd.add_argument("--binary", required=True)
    pd.add_argument("--out", required=True, type=Path)
    pd.add_argument("--root", type=Path, default=None, help="the folder of the fresh profile (emptied first); the same for every dump that is compared")
    pd.add_argument("--timeout", type=float, default=TIMEOUT_S)
    pc = sub.add_parser("prefs-compare")
    pc.add_argument("a", type=Path)
    pc.add_argument("b", type=Path)
    pc.add_argument("--out", type=Path, default=None)
    pc.add_argument("--control", action="store_true", help="a and b are one engine dumped twice: a difference is a broken control (exit 2)")
    pc.add_argument("--declared", type=Path, default=None, help="the series' tools/prefs-declared.json: rows applied to the baseline a (not with --control)")
    pt = sub.add_parser("prefs-stale")
    pt.add_argument("published", type=Path, help="the dump of the engine just published")
    pt.add_argument("--declared", required=True, type=Path, help="the series' tools/prefs-declared.json on main")
    ps = sub.add_parser("prefs-summary")
    ps.add_argument("dir", type=Path)
    ps.add_argument("--title", default="prefs")
    k = sub.add_parser("lock")
    k.add_argument("--git", required=True, help="a git repository that has the Mozilla tag of the series' UPSTREAM.json")
    k.add_argument("--series", required=True, type=Path)
    k.add_argument("--list", type=Path, default=LIST)
    k.add_argument("--out", type=Path, default=LOCK)
    args = parser.parse_args(argv)
    if args.cmd == "fetch":
        return fetch(args.series, args.lock, args.into)
    if args.cmd == "check":
        return check_cmd(args.series, args.list)
    if args.cmd == "verify-asset":
        return verify_asset(args.dir, args.leg)
    if args.cmd == "prefs":
        return prefs_dump(args.binary, args.out, args.root, args.timeout)
    if args.cmd == "prefs-compare":
        if args.declared and args.control:
            parser.error("--declared is not used with --control: the control is one engine dumped twice")
        return prefs_compare(args.a, args.b, args.out, args.control, args.declared)
    if args.cmd == "prefs-stale":
        return prefs_stale(args.published, args.declared)
    if args.cmd == "prefs-summary":
        return prefs_summary(args.dir, args.title)
    if args.cmd == "lock":
        return lock_cmd(args.git, args.series, args.list, args.out)
    import known_defects  # beside this script; `fetch` runs from a sparse checkout that does not hold it, so it is not imported at the top
    try:  # closed: no matcher, no list or no version is a red run, not a run that judges its crashes the old way
        judge = known_defects.load_judge(args.defects_checker, args.defects, args.series / "UPSTREAM.json")
    except known_defects.Unavailable as exc:
        print("ERROR: %s" % exc)
        return 1
    return run(args.binary, args.series, args.support.resolve(), args.list, args.lock, args.out, args.timeout, args.only, judge=judge)


if __name__ == "__main__":
    sys.exit(main())
