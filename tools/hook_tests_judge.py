#!/usr/bin/env python3
"""The named hook tests judge: every test a HOOKS.json names exists in this run's results and passed.

Each folder of the series has a HOOKS.json, and each hook of it names the test that proves it (`test`, the grammar of tools/hooks_list.py). The candidate used to
run only the gtests of its filter and the wrapper suites of ci/required-suites.json, so a hook whose test nobody ran, or whose test had been renamed away, was green
(red team H1a and H1b, 2026-11-22). This script reads the list the series carries and the RESULTS OF THIS RUN, and is red for every named test that

  - is not in any result of the run (a name that does not exist, a test removed from a leg, a gtest renamed, a leg that did not report), or
  - is skipped, or did not pass in some result that has it, or
  - (gtest) is not matched by the candidate's gtest filter: it could not have run (the static check).

A hook that the pm declared untestable (`untestable` with `pm: "approvato"`, no test) has nothing to judge. A hook with no test is the debt of `hooks_list.py check`
(rule T1), not of this judge; but a series that names no test at all is red, because a judge that judged nothing is not a verdict (--min-named).

The results it reads, all of this run's own artifacts, no network:

  --results DIR          result-<suite>-<os>/*.xml        the junit of the gate's wrapper legs (pytest, xunit2): wrapper:<path>::<test>
  --gtest-reports DIR    gtest-reports-<leg>/<Suite>.json the gtest json of each suite (platform/ci/src/scripts/ci/gtest_run.py): gtest:<Suite>.<Name>
  --junit DIR            junit-node/<tree path>.xml       node --test, one file per test file (the `checks` job): node:<path>#<title>
                         junit-py/*.xml                   a tree python test:                                     py:<path>::<name>
                         junit-xpcshell/*.xml             an xpcshell test:                                       xpcshell:<path>#<test>
                         junit-cargo/*.xml                a cargo test:                                           cargo:<crate>::<test path>
                         (junit-py, junit-xpcshell and junit-cargo are read when a run has them; no leg writes them today, so a test of those kinds is red)

`static:build/<script>.py` has no result here: checks.yml runs the script and its `--self-test`, and a red there stops the candidate.

`wrapper:` and `py:` accept `::invariant:<name>` and `::case:<name>`: the case is looked for as the test name or as the id of its parameter.

    python3 tools/hook_tests_judge.py --series .series --results results --gtest-reports gtest-reports --junit junit \\
        --gtest-filter "$FILTER" --gtests true [--gtest-run PATH] [--min-named 1] [--summary FILE]

Every red item is a failure of tools/failure.py (repo-04): `FAIL <where>: <what>. Fix: <how>. Rule: docs/decisions/hook-04-one-test-per-hook.md`, with the
folder's HOOKS.json and the hook as the `where` of a test row. The verdict line (`HOOK TESTS RED: ...`, `HOOK TESTS GREEN: ...`) is a total, not a failure, and
stays as it is. The judge is main's and runs from a sparse checkout of tools/ alone, so the decision files are read from the series it judges
(failure.use_decisions_of).

Its cases: tools/tests/test_hook_tests_judge.py. Stdlib only; it imports nothing of the Firefox tree (the one file it loads, gtest_run.py, is read for its NOT_ON and NOT_ON_TESTS tables only; both come from tools/gtest-suites.json, written by `gtest-list --write`, and none is edited by hand).
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import failure  # noqa: E402
from failure import fail  # noqa: E402

RULE = "hook-04-one-test-per-hook"
PM_APPROVED = "approvato"
PLATFORMS = ("linux", "win")
PASSED = "passed"


# --------------------------------------------------------------------------- the list
def series_folders(series: Path) -> list:
    """The folders of the series that carry a HOOKS.json: those SERIES names (it is the list the engine applies), and, in a checkout with no
    SERIES, every HOOKS.json outside a src/ tree."""
    series = Path(series)
    listed = series / "SERIES"
    if listed.is_file():
        names = listed.read_text(encoding="utf-8").split()
    else:
        names = [p.parent.relative_to(series).as_posix() for p in sorted(series.rglob("HOOKS.json"))]
    seen, out = set(), []
    for name in names:
        if name not in seen and "/src/" not in "/%s/" % name and (series / name / "HOOKS.json").is_file():
            seen.add(name)
            out.append(name)
    return out


def is_untestable(entry: dict) -> bool:
    """The pm declared the hook untestable: a reason, `pm: "approvato"`, no test (as tools/hooks_list.py)."""
    return (isinstance(entry.get("untestable"), str) and bool(entry["untestable"].strip()) and entry.get("pm") == PM_APPROVED
            and not entry.get("test"))


def collect(series: Path):
    """-> (named, unnamed, untestable, problems): named is [(folder, hook file, test ref)] without repeats (the first hook of a folder that names it
    stands for the others), the other two are counts of hooks, problems are the HOOKS.json that cannot be read."""
    named, seen, unnamed, untestable, problems = [], set(), 0, 0, []
    for folder in series_folders(series):
        path = Path(series) / folder / "HOOKS.json"
        try:
            entries = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            problems.append(fail(path.as_posix(), "it cannot be read: %s" % exc,
                                 "write the file as a JSON list of hook objects (python -m json.tool %s shows where it breaks)" % path.as_posix(), RULE))
            continue
        if not isinstance(entries, list):
            problems.append(fail(path.as_posix(), "it is not a list", "make the top level of the file a JSON list with one object per hook", RULE))
            continue
        for entry in entries:
            if not isinstance(entry, dict):
                problems.append(fail(path.as_posix(), "it has an entry that is not an object",
                                     "make every entry of the list an object with the hook's `file`, `test` and the other fields", RULE))
                continue
            ref = entry.get("test")
            if isinstance(ref, str) and ref.strip():
                key = (folder, str(entry.get("file", "?")), ref.strip())
                if key not in seen:
                    seen.add(key)
                    named.append(key)
            elif is_untestable(entry):
                untestable += 1
            else:
                unnamed += 1
    return named, unnamed, untestable, problems


# --------------------------------------------------------------------------- the results
def junit_outcome(case) -> str:
    tags = {child.tag for child in case}
    if "error" in tags:
        return "error"
    if "failure" in tags:
        return "failed"
    if "skipped" in tags:
        return "skipped"
    return PASSED


def parse_junit(path: Path):
    """-> [(classname, name, outcome)] of every testcase of a junit file."""
    root = ET.parse(str(path)).getroot()
    return [(case.get("classname") or "", case.get("name") or "", junit_outcome(case)) for case in root.iter("testcase")]


def node_id(classname: str, name: str) -> str:
    """`tests.test_x` + `test_y[p]` -> `tests/test_x.py::test_y[p]`; a capitalised segment is a class and goes after the file
    (the same reading as the wrapper's scripts/ci_verdict.py)."""
    parts = [p for p in classname.split(".") if p]
    module, klass = [], []
    for i, part in enumerate(parts):
        if part[:1].isupper() and module:
            klass = parts[i:]
            break
        module.append(part)
    if not module:
        return name
    return "::".join(["/".join(module) + ".py"] + klass + [name])


class Results:
    def __init__(self):
        self.gtest = {}        # (suite, name) -> {platform: [outcome]}
        self.gtest_legs = set()  # the platforms that have a gtest-reports-<leg> folder
        self.pytest = []       # (source, node id, outcome): source is "wrapper" or "py"
        self.node = {}         # tree path -> [(name, outcome)]
        self.xpcshell = []     # (classname, name, outcome)
        self.cargo = []        # (classname, name, outcome)
        self.files = 0         # result files read
        self.problems = []


def gtest_outcome(case: dict) -> str:
    if case.get("failures"):
        return "failed"
    result = str(case.get("result", "")).upper()
    status = str(case.get("status", "")).upper()
    if result == "SKIPPED":
        return "skipped"
    if status != "RUN" or result in ("SUPPRESSED", "NOTRUN"):
        return "not run (disabled or filtered out)"
    return PASSED if result in ("COMPLETED", "") else result.lower()


def read_gtest(res: Results, folder: Path) -> None:
    if not folder.is_dir():
        return
    for leg in sorted(p for p in folder.iterdir() if p.is_dir()):
        match = re.search(r"(linux|win)", leg.name)
        if not leg.name.startswith("gtest-reports") or not match:
            continue
        platform = match.group(1)
        res.gtest_legs.add(platform)
        for path in sorted(leg.rglob("*.json")):
            try:
                report = json.loads(path.read_text(encoding="utf-8"))
                suites = report["testsuites"]
            except (OSError, ValueError, KeyError, TypeError) as exc:
                res.problems.append(fail(path.as_posix(), "it cannot be read as a gtest report: %s" % exc,
                                         "run the gtest job of this leg again and keep its <Suite>.json (a gtest json with a `testsuites` list); a cut upload is read as this", RULE))
                continue
            res.files += 1
            for suite in suites if isinstance(suites, list) else []:
                for case in suite.get("testsuite", []) if isinstance(suite, dict) else []:
                    key = (str(suite.get("name", "")), str(case.get("name", "")))
                    res.gtest.setdefault(key, {}).setdefault(platform, []).append(gtest_outcome(case))


def read_wrapper(res: Results, folder: Path) -> None:
    if not folder.is_dir():
        return
    for path in sorted(folder.rglob("*.xml")):
        try:
            cases = parse_junit(path)
        except (OSError, ET.ParseError) as exc:
            res.problems.append(fail(path.as_posix(), "it cannot be read as junit: %s" % exc,
                                     "run the wrapper leg that wrote it again and keep the junit pytest writes (--junitxml); a cut upload is read as this", RULE))
            continue
        res.files += 1
        res.pytest += [("wrapper", node_id(c, n), o) for c, n, o in cases]


def read_junit(res: Results, folder: Path) -> None:
    if not folder.is_dir():
        return
    for art in sorted(p for p in folder.iterdir() if p.is_dir()):
        kind = art.name.split("-", 1)[1] if art.name.startswith("junit-") else ""
        for path in sorted(art.rglob("*.xml")):
            try:
                cases = parse_junit(path)
            except (OSError, ET.ParseError) as exc:
                res.problems.append(fail(path.as_posix(), "it cannot be read as junit: %s" % exc,
                                         "run the leg that wrote it again and keep its junit (node --test, pytest or cargo junit writes xml); a cut upload is read as this", RULE))
                continue
            res.files += 1
            if kind == "node":
                tree_path = path.relative_to(art).as_posix()[:-len(".xml")]
                res.node.setdefault(tree_path, []).extend((n, o) for _c, n, o in cases)
            elif kind == "py":
                res.pytest += [("py", node_id(c, n), o) for c, n, o in cases]
            elif kind == "xpcshell":
                res.xpcshell += cases
            elif kind == "cargo":
                res.cargo += cases
            else:
                res.problems.append(fail(path.as_posix(), "it is in %s, which is not a kind of junit this judge knows (node, py, xpcshell, cargo)" % art.name,
                                         "name the artifact that uploads it junit-node, junit-py, junit-xpcshell or junit-cargo, or add the kind to read_junit() in tools/hook_tests_judge.py", RULE))


def read_results(results=None, gtest_reports=None, junit=None) -> Results:
    res = Results()
    if gtest_reports:
        read_gtest(res, Path(gtest_reports))
    if results:
        read_wrapper(res, Path(results))
    if junit:
        read_junit(res, Path(junit))
    return res


# --------------------------------------------------------------------------- the gtest filter
def _glob(pattern: str):
    return re.compile("".join(".*" if c == "*" else "." if c == "?" else re.escape(c) for c in pattern))


def filter_matches(gtest_filter: str, full_name: str) -> bool:
    """gtest's own rule: `positive:patterns-negative:patterns`, `*` and `?`, no positive pattern means all."""
    positive, _, negative = gtest_filter.partition("-")
    pos = [p for p in positive.split(":") if p] or ["*"]
    neg = [p for p in negative.split(":") if p]
    return any(_glob(p).fullmatch(full_name) for p in pos) and not any(_glob(p).fullmatch(full_name) for p in neg)


def load_not_on(path):
    """-> (NOT_ON, NOT_ON_TESTS) of gtest_run.py: the suites that do not exist on a platform, and the single tests that do not exist there inside a suite that does.
    Both are derived from tools/gtest-suites.json (`python tools/engine.py gtest-list --write` writes it from the sources of the series): `windows_only` and
    `linux_only` of a record give NOT_ON, its `windows_only_tests` and `linux_only_tests` give NOT_ON_TESTS. From the copy the gtest jobs ran (--gtest-run), else the one of the series this script lives in. A gtest_run.py with no NOT_ON_TESTS (an older line) has none."""
    path = Path(path) if path else Path(__file__).resolve().parents[1] / "platform" / "ci" / "src" / "scripts" / "ci" / "gtest_run.py"
    spec = importlib.util.spec_from_file_location("gtest_run_for_judge", str(path))
    module = importlib.util.module_from_spec(spec)
    keep, sys.dont_write_bytecode = sys.dont_write_bytecode, True  # reading a table leaves no __pycache__ in the series
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = keep
    return ({k: set(v) for k, v in module.NOT_ON.items()},
            {k: set(v) for k, v in getattr(module, "NOT_ON_TESTS", {}).items()})


# --------------------------------------------------------------------------- judging one reference
def _worst(outcomes: list):
    """None if every outcome passed, else the sorted set of those that did not."""
    bad = sorted({o for o in outcomes if o != PASSED})
    return ", ".join(bad) if bad else None


def judge_gtest(rest: str, res: Results, ctx: dict):
    """'' when the gtest ran and passed on every leg it exists on, else the Failure that says why (its where is the reference; judge() puts the hook there)."""
    ref = "gtest:" + rest
    suite, dot, name = rest.partition(".")
    if not (suite and dot and name):
        return fail(ref, "gtest:<Suite>.<Name> expected", "write the test of the hook as gtest:<Suite>.<Name>, the suite and the test as gtest prints them", RULE)
    if ctx["gtests"] != "true":
        return fail(ref, "the run did not run the gtests (gtests=%s): nothing proves %s.%s" % (ctx["gtests"], suite, name),
                    "run this candidate with gtests=true so the gtest legs report, or name a test that a leg of this run runs", RULE)
    if not filter_matches(ctx["gtest_filter"], "%s.%s" % (suite, name)):
        return fail(ref, "%s.%s is not matched by the gtest filter of this run: it cannot have run" % (suite, name),
                    "add %s to the gtest filter of the run (the plan's gtest_filter) so the test runs, or name a test that the filter matches" % suite, RULE)
    legs = [p for p in PLATFORMS if suite not in ctx["not_on"].get(p, ())]
    if not legs:
        return fail(ref, "the suite %s exists on no platform (NOT_ON of gtest_run.py)" % suite,
                    "do not edit NOT_ON of gtest_run.py: the sources decide (tools/gtest-suites.json, written by `python tools/engine.py gtest-list --write`); name a suite that is built on a platform, or make the sources build %s" % suite, RULE)
    reports = res.gtest.get((suite, name), {})
    judged = []
    for platform in legs:
        if "%s.%s" % (suite, name) in ctx["not_on_tests"].get(platform, ()):
            if reports.get(platform):  # the table cannot excuse a test that ran: a stale entry hides a test that exists
                return fail(ref, "%s.%s is listed as not on the %s leg (NOT_ON_TESTS of gtest_run.py) but ran there" % (suite, name, platform),
                            "do not edit NOT_ON_TESTS of gtest_run.py: the sources decide (tools/gtest-suites.json, written by `python tools/engine.py gtest-list --write`); %s.%s ran on the %s leg, so make "
                            "the #if or the moz.build condition of its source build it there, and write the file again" % (suite, name, platform), RULE)
            continue
        judged.append(platform)
    if not judged:
        return fail(ref, "the test %s.%s exists on no platform (NOT_ON_TESTS of gtest_run.py)" % (suite, name),
                    "name a test that exists on a platform; NOT_ON_TESTS is not edited by hand, the sources decide (tools/gtest-suites.json, written by `python tools/engine.py gtest-list --write`)", RULE)
    for platform in judged:
        if platform not in res.gtest_legs:
            return fail(ref, "the gtest report of the %s leg is not in the run" % platform,
                        "make the gtest job of the %s leg upload gtest-reports-%s-<arch>: the judge reads gtest-reports/gtest-reports-<leg>/<Suite>.json" % (platform, platform), RULE)
        outcomes = reports.get(platform)
        if not outcomes:
            return fail(ref, "%s.%s is in no gtest report of the %s leg (renamed, removed or not run)" % (suite, name, platform),
                        "write the test of the hook as the name the %s report has, or make %s.%s run on that leg again" % (platform, suite, name), RULE)
        bad = _worst(outcomes)
        if bad:
            return fail(ref, "%s.%s on the %s leg: %s" % (suite, name, platform, bad),
                        "make %s.%s pass on the %s leg: correct the test or the hook it proves; a skipped, disabled or filtered-out test is not a pass" % (suite, name, platform), RULE)
    return ""


def _base(segment: str) -> str:
    return segment.split("[", 1)[0]


def _params(segment: str) -> str:
    return segment[segment.index("[") + 1:segment.rindex("]")] if "[" in segment and segment.endswith("]") else ""


def pytest_outcomes(cases, source: str, path: str, test: str) -> list:
    """The outcomes of the tests of `path` that `test` names: the node id, or the node id without its parameters, or the function without its class;
    `invariant:<x>` and `case:<x>` also match the id of a parameter, or a test whose name is exactly `<x>`."""
    found = []
    wanted_param = test.split(":", 1)[1] if test.startswith(("invariant:", "case:")) else None
    for src, nid, outcome in cases:
        if src != source:
            continue
        parts = nid.split("::")
        file, rest = parts[0], parts[1:]
        if not (file == path or file.endswith("/" + path)) or not rest:
            continue
        full = "::".join(rest)
        names = {full, _base(full), rest[-1], _base(rest[-1])}
        params = _params(rest[-1])
        if test in names or (wanted_param is not None and (params in (test, wanted_param) or wanted_param in names)):
            found.append(outcome)
    return found


def judge_pytest(kind: str, rest: str, res: Results, _ctx: dict):
    ref = "%s:%s" % (kind, rest)
    path, sep, test = rest.partition("::")
    if not (path and sep and test):
        return fail(ref, "%s:<path>::<test> expected" % kind, "write the test of the hook as %s:<path>::<test>, the file as the junit names it and the test in it" % kind, RULE)
    outcomes = pytest_outcomes(res.pytest, kind, path, test)
    if not outcomes:
        return fail(ref, "%s is in no %s junit of the run (a name that does not exist, a test removed from a leg, or no leg that runs it)" % (rest, kind),
                    "write the test of the hook as a name the %s junit has, or add the test to a leg of this run that keeps its junit" % kind, RULE)
    bad = _worst(outcomes)
    return fail(ref, "%s: %s" % (rest, bad), "make %s pass in every leg that runs it: correct the test or the hook it proves; a skipped test is not a pass" % rest, RULE) if bad else ""


def judge_node(rest: str, res: Results, _ctx: dict):
    ref = "node:" + rest
    path, _, title = rest.partition("#")
    if not path:
        return fail(ref, "node:<path>[#<title>] expected", "write the test of the hook as node:<path>#<title>, the test file and the title of the test in it", RULE)
    cases = res.node.get(path)
    if cases is None:
        return fail(ref, "no node junit of %s in the run (the `checks` job runs juggler/tests/*.test.mjs and keeps junit-node)" % path,
                    "make the `checks` job run %s with node --test and keep its junit in junit-node, or write the path of a test file it runs" % path, RULE)
    mine = [o for n, o in cases if n == title] if title else [o for _n, o in cases]
    if not mine:
        if title:
            return fail(ref, "%s has no test titled %r in the junit" % (path, title),
                        "write the test of the hook as node:%s#<title> with a title the junit of that file has" % path, RULE)
        return fail(ref, "%s ran no test" % path, "put a test in %s that node --test runs, or name a file that has one" % path, RULE)
    bad = _worst(mine)
    return fail(ref, "%s: %s" % (rest, bad), "make %s pass: correct the test or the hook it proves; a skipped test is not a pass" % rest, RULE) if bad else ""


def judge_xpcshell(rest: str, res: Results, _ctx: dict):
    ref = "xpcshell:" + rest
    path, sep, title = rest.partition("#")
    if not (path and sep and title):
        return fail(ref, "xpcshell:<path>#<test> expected", "write the test of the hook as xpcshell:<path>#<test>, the test file and the test in it", RULE)
    base = path.rsplit("/", 1)[-1]
    mine = [o for c, n, o in res.xpcshell if n == title and (path in c or base in c)]
    if not mine:
        return fail(ref, "%s is in no xpcshell junit of the run (no leg runs xpcshell)" % rest,
                    "add a leg that runs this xpcshell test and keeps junit-xpcshell, or name a test of another kind that a leg runs", RULE)
    bad = _worst(mine)
    return fail(ref, "%s: %s" % (rest, bad), "make %s pass: correct the test or the hook it proves; a skipped test is not a pass" % rest, RULE) if bad else ""


def judge_cargo(rest: str, res: Results, _ctx: dict):
    ref = "cargo:" + rest
    crate, sep, test = rest.partition("::")
    if not (crate and sep and test):
        return fail(ref, "cargo:<crate>::<test path> expected", "write the test of the hook as cargo:<crate>::<test path>, the crate and the full path of the test as cargo test prints it", RULE)
    # the FULL test path only, as `cargo test` prints it: the same final name in another module is another test
    mine = [o for c, n, o in res.cargo if (crate in c or crate in n) and n in (test, "%s::%s" % (crate, test))]
    if not mine:
        return fail(ref, "%s is in no cargo junit of the run (no leg runs cargo tests)" % rest,
                    "add a leg that runs this crate's cargo tests and keeps junit-cargo, or name a test of another kind that a leg runs", RULE)
    bad = _worst(mine)
    return fail(ref, "%s: %s" % (rest, bad), "make %s pass: correct the test or the hook it proves; a skipped test is not a pass" % rest, RULE) if bad else ""


def judge_ref(ref: str, res: Results, ctx: dict):
    """'' when the named test exists in the run and passed, else the Failure that says why not."""
    kind, _, rest = ref.partition(":")
    if kind == "gtest":
        return judge_gtest(rest, res, ctx)
    if kind in ("wrapper", "py"):
        return judge_pytest(kind, rest, res, ctx)
    if kind == "node":
        return judge_node(rest, res, ctx)
    if kind == "static":
        return ""   # a static check has no result file: checks.yml, which the candidate calls, runs it and its --self-test, and its red stops the run (`hooks_list.py check` proves that line exists)
    if kind == "xpcshell":
        return judge_xpcshell(rest, res, ctx)
    if kind == "cargo":
        return judge_cargo(rest, res, ctx)
    return fail(ref, "unknown test reference %r: gtest:, node:, py:, static:, xpcshell:, wrapper: or cargo:" % ref,
                "write the test of the hook with one of the kinds gtest:, node:, py:, static:, xpcshell:, wrapper: or cargo: (the grammar of tools/hooks_list.py)", RULE)


# --------------------------------------------------------------------------- the verdict
def judge(series, results=None, gtest_reports=None, junit=None, gtest_filter="", gtests="true", gtest_run=None, min_named=1):
    """-> (rows, problems, counts): rows are [(folder, hook file, test, status)] with status "PASS" or "FAIL: why", the FAIL rows first."""
    failure.use_decisions_of(Path(series))
    named, unnamed, untestable, problems = collect(Path(series))
    res = read_results(results, gtest_reports, junit)
    problems = problems + res.problems
    ctx = {"gtest_filter": gtest_filter, "gtests": str(gtests).lower(), "not_on": {}, "not_on_tests": {}}
    if any(ref.startswith("gtest:") for _f, _h, ref in named):
        try:
            ctx["not_on"], ctx["not_on_tests"] = load_not_on(gtest_run)
        except Exception as exc:  # noqa: BLE001 - a judge that cannot read its table is red, not green
            problems.append(fail(str(gtest_run or "platform/ci/src/scripts/ci/gtest_run.py"), "NOT_ON of gtest_run.py cannot be read: %s" % exc,
                                 "restore the NOT_ON table of gtest_run.py (suite -> platforms), or hand the judge the copy the gtest jobs ran with --gtest-run", RULE))
    memo, rows = {}, []
    for folder, hook_file, ref in named:
        if ref not in memo:
            memo[ref] = judge_ref(ref, res, ctx)
        bad = memo[ref]
        rows.append((folder, hook_file, ref, fail("%s/HOOKS.json (the hook of %s)" % (folder, hook_file), "the test %s is red: %s" % (ref, bad.what), bad.fix, RULE)
                     if bad else "PASS"))
    if len(memo) < min_named:
        problems.append(fail("the HOOKS.json files of the series (--series %s)" % series,
                             "the series names %d test(s), fewer than the %d the judge needs: a judge that judged nothing is not a verdict "
                             "(%d hook(s) have no test, %d are declared untestable)" % (len(memo), min_named, unnamed, untestable),
                             "give each hook of the series its `test` in its folder's HOOKS.json (gtest:, node:, py:, static:, xpcshell:, wrapper: or cargo:), and point --series at the series checkout", RULE))
    rows.sort(key=lambda r: (not r[3].startswith("FAIL"),))
    counts = {"tests": len(memo), "failed": sum(1 for v in memo.values() if v), "hooks_without_test": unnamed, "untestable": untestable,
              "result_files": res.files}
    return rows, problems, counts


def render(rows, problems, counts) -> str:
    red = bool(problems) or counts["failed"] > 0
    out = ["## Named hook tests: %s" % ("RED" if red else "GREEN"), "",
           "%d named test(s), %d failed; %d hook(s) with no test (the debt of `hooks_list.py check`), %d declared untestable; %d result file(s) read."
           % (counts["tests"], counts["failed"], counts["hooks_without_test"], counts["untestable"], counts["result_files"]), ""]
    for p in problems:
        out.append("- **PROBLEM** %s" % p)
    if problems:
        out.append("")
    out += ["| folder | hook file | test | status |", "|---|---|---|---|"]
    for folder, hook_file, ref, status in rows:
        out.append("| %s | %s | `%s` | %s |" % (folder, hook_file, ref, status.replace("|", "/")))
    return "\n".join(out) + "\n"


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--series", required=True, help="the series checkout: <folder>/HOOKS.json")
    ap.add_argument("--results", help="the gate's result-* artifacts (junit of the wrapper legs)")
    ap.add_argument("--gtest-reports", help="the gtest-reports-* artifacts")
    ap.add_argument("--junit", help="the junit-* artifacts (node, py, xpcshell, cargo)")
    ap.add_argument("--gtest-filter", default=os.environ.get("GTEST_FILTER_INPUT", ""), help="the filter of this run's gtests")
    ap.add_argument("--gtests", default="true", help="'true' when this run ran the gtests")
    ap.add_argument("--gtest-run", help="the gtest_run.py the gtest jobs ran (its NOT_ON and NOT_ON_TESTS); default: the one of the series this script lives in")
    ap.add_argument("--min-named", type=int, default=1, help="fewer named tests than this is red")
    ap.add_argument("--summary", default=os.environ.get("GITHUB_STEP_SUMMARY", ""), help="where the table goes (the step summary)")
    ns = ap.parse_args(argv)
    rows, problems, counts = judge(ns.series, ns.results, ns.gtest_reports, ns.junit, ns.gtest_filter, ns.gtests, ns.gtest_run, ns.min_named)
    text = render(rows, problems, counts)
    if ns.summary:
        with open(ns.summary, "a", encoding="utf-8", newline="\n") as fh:
            fh.write(text)
    for p in problems:
        print(p)
    for _folder, _hook_file, _ref, status in rows:
        if status.startswith("FAIL"):
            print(status)
    red = bool(problems) or counts["failed"] > 0
    print("HOOK TESTS %s: %d named test(s), %d failed, %d hook(s) without a test, %d untestable, %d result file(s)"
          % ("RED" if red else "GREEN", counts["tests"], counts["failed"], counts["hooks_without_test"], counts["untestable"], counts["result_files"]))
    return 1 if red else 0


if __name__ == "__main__":
    sys.exit(main())
