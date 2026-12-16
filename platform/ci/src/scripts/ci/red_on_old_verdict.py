#!/usr/bin/env python3
"""The verdict of a release.yml run of kind=red-on-old.

The run builds a never-merged branch and runs only the gtests a regression row names, to prove them red on the old code. A red gtest is the point, so
the verdict does not read the tests: it reads whether the run PROVED anything.

  green  the build of every leg succeeded, the node was not lost, every gtest job ended, and every gtest leg produced its reports
         (the artifact `gtest-reports-<leg>` holds at least one gtest report that reads as JSON), WHATEVER the reports say
  red    a build failed, a node was lost, a gtest job did not end, or a leg has no report; never green on a missing report

    python3 red_on_old_verdict.py --reports DIR --build R --gtest-win R --gtest-linux R --node R --watch VERDICT [VERDICT ...] [--junit-out DIR]

--junit-out DIR --judge FILE turns each leg's gtest JSON into junit XML (a testcase per test, a <failure> for a failed one), for the registry prover, which reads
artifacts named `junit-*` or `junitpart-*`: the workflow uploads each as a part, `junitpart-*` (the judge reads `junit-*` by kind and would refuse another), as `junitpart-gtest-red-on-old-<leg>`. What a gtest case IS (failed, skipped, not run, passed) is decided by the one
reader of the candidate's gtest reports, `gtest_outcome` of tools/hook_tests_judge.py (the named hook tests judge, main's copy: --judge); this file keeps no second
reading of it.

DIR holds one folder per artifact, as download-artifact puts them with a pattern. Prints one line (the verdict, and per leg what it reported), exits 0 for
green and 1 for red. Its cases: scripts/ci/test_red_on_old.py.
"""
from __future__ import annotations

import argparse
import importlib.util
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import legs  # noqa: E402

#: What latitude_node.py's watch says when a machine was lost, or the watch gave the run up.
NODE_LOST = ("lost", "failed")


def reports_of(folder: Path) -> list:
    """The gtest reports in `folder`: the JSON files that read as a report (gtest's own: a `tests` count). A backtrace or a log is not one."""
    found = []
    for path in sorted(folder.glob("*.json")) if folder.is_dir() else []:
        try:
            report = json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError):
            continue
        if isinstance(report, dict) and isinstance(report.get("tests"), int):
            found.append(report)
    return found


def seconds(value) -> str:
    """gtest writes a time as "0.002s"; junit wants the number."""
    try:
        return "%.3f" % float(str(value).rstrip("s"))
    except ValueError:
        return "0.000"


def load_judge(path):
    """The named hook tests judge (tools/hook_tests_judge.py), loaded from its file: the one reader of gtest reports, `gtest_outcome(case)` and `PASSED`."""
    spec = importlib.util.spec_from_file_location("hook_tests_judge_for_red_on_old", str(path))
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    if not callable(getattr(module, "gtest_outcome", None)) or not hasattr(module, "PASSED"):
        raise AttributeError("%s has no gtest_outcome and PASSED: it is not the judge that reads the gtest reports" % path)
    return module


def junit_of(reports: list, leg: str, judge) -> str:
    """One junit XML for a leg: each test of each gtest report is a testcase (classname = its suite, name = the test); `judge.gtest_outcome(case)` says what it is:
    failed (a <failure> with gtest's message), skipped or not run (a <skipped>), anything but passed otherwise (an <error>). A suite that left no report gives no case
    (the verdict is red for it)."""
    root = ET.Element("testsuites", name="gtest-red-on-old-%s" % leg)
    for report in reports:
        for suite in report.get("testsuites", []):
            cases = suite.get("testsuite", [])
            element = ET.SubElement(root, "testsuite", name=str(suite.get("name", "")), tests=str(len(cases)),
                                    failures=str(sum(1 for c in cases if c.get("failures"))))
            for case in cases:
                node = ET.SubElement(element, "testcase", classname=str(case.get("classname") or suite.get("name", "")), name=str(case.get("name", "")),
                                     time=seconds(case.get("time", "0")))
                outcome = judge.gtest_outcome(case)
                if outcome == "failed":
                    for failure in case.get("failures", []) or [{}]:
                        text = str(failure.get("failure", ""))
                        ET.SubElement(node, "failure", message=text.splitlines()[0] if text else "", type=str(failure.get("type", ""))).text = text
                elif outcome == "skipped" or outcome.startswith("not run"):
                    ET.SubElement(node, "skipped", message=outcome)
                elif outcome != judge.PASSED:
                    ET.SubElement(node, "error", message=outcome)
    ET.indent(root)
    return '<?xml version="1.0" encoding="UTF-8"?>\n' + ET.tostring(root, encoding="unicode") + "\n"


def write_junit(reports_dir: Path, out: Path, judge) -> list:
    """junitpart-gtest-red-on-old-<leg>/gtest.xml under `out`, for every leg that has reports; the artifacts the run uploads (their names start with junit-)."""
    written = []
    for leg in legs.LEGS:
        reports = reports_of(Path(reports_dir) / ("gtest-reports-%s" % leg.leg))
        if reports:
            path = Path(out) / ("junitpart-gtest-red-on-old-%s" % leg.leg) / "gtest.xml"
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(junit_of(reports, leg.leg, judge), encoding="utf-8")
            written.append(path)
    return written


def judge(reports_dir: Path, build: str, gtests: dict, node: str, watches: list):
    """(green, the line to print). `gtests` maps a leg's name to the result of its gtest job."""
    problems, said = [], []
    if build != "success":
        problems.append("the build ended %s" % (build or "with no result"))
    if node != "success":
        problems.append("the node job ended %s" % (node or "with no result"))
    lost = [w for w in watches if w in NODE_LOST]
    if lost:
        problems.append("a node was lost (the watch said %s)" % ", ".join(lost))
    for leg in legs.LEGS:
        result = gtests.get(leg.leg, "")
        if result != "success":
            problems.append("%s: the gtest job ended %s" % (leg.leg, result or "with no result"))
        reports = reports_of(Path(reports_dir) / ("gtest-reports-%s" % leg.leg))
        if not reports:
            problems.append("%s: no gtest report (the artifact gtest-reports-%s is missing or holds none)" % (leg.leg, leg.leg))
            continue
        tests, failed = sum(r.get("tests", 0) for r in reports), sum(r.get("failures", 0) + r.get("errors", 0) for r in reports)
        said.append("%s: %d suites, %d tests, %d failed" % (leg.leg, len(reports), tests, failed))
    if problems:
        return False, "red-on-old verdict: red: " + "; ".join(problems)
    return True, "red-on-old verdict: green (the run proved what it ran; a red gtest is the point): " + "; ".join(said)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--reports", type=Path, required=True)
    ap.add_argument("--build", default="")
    ap.add_argument("--gtest-win", default="")
    ap.add_argument("--gtest-linux", default="")
    ap.add_argument("--node", default="")
    ap.add_argument("--watch", nargs="*", default=[])
    ap.add_argument("--junit-out", type=Path, help="also write junitpart-gtest-red-on-old-<leg>/gtest.xml here, from each leg's reports (whatever the verdict)")
    ap.add_argument("--judge", type=Path, help="tools/hook_tests_judge.py (main's), whose gtest_outcome says what each gtest case is; needed with --junit-out")
    a = ap.parse_args(argv)
    green, line = judge(a.reports, a.build, {"win-x86_64": a.gtest_win, "linux-x86_64": a.gtest_linux}, a.node, a.watch)
    print(line)
    if a.junit_out:
        # Whatever the verdict says; a judge that cannot be loaded is red (no junit, nothing for the prover to read), never a junit written another way.
        try:
            write_junit(a.reports, a.junit_out, load_judge(a.judge))
        except (OSError, ImportError, AttributeError, TypeError, SyntaxError) as exc:
            print("ERROR: the junit of the gtest reports cannot be made: %s: %s" % (type(exc).__name__, exc))
            return 1
    return 0 if green else 1


if __name__ == "__main__":
    sys.exit(main())
