"""A row of tools/open-defects.json closed by a test of the wrapper is closed only while that test is registered and green.

The series cannot read the wrapper on a pull request (tools/open_defects.py takes the name on its shape). The job `wrapper-closed` of release.yml reads the
wrapper's registry at the commit of the run and the junit of its legs, and checks every `closed_by: wrapper:tests/<file>.py[::<test>]`: the test is a row of
the wrapper's ci/regressions.json and, on each system that row names, it passed in this run and failed nowhere. A file with no test name means every row of
that file.

    python tools/wrapper_closed.py --file tools/open-defects.json --wrapper <folder holding ci/regressions.json> --results <folder of result-*-<system> folders>
"""
import argparse
import json
import sys
import xml.etree.ElementTree as ET
from pathlib import Path

from failure import fail

PREFIX = "wrapper:"
SYSTEMS = ("linux", "windows")
RULE = "ci-14-the-regression-registry-and-the-known-defects"


def failed(row, what, fix):
    return fail(f"tools/open-defects.json, row {row}", what, fix, RULE)


def module(path):
    return path[: -len(".py")].replace("/", ".")


def outcomes(results):
    """(classname, name, system, passed or None for a skip) of every testcase under `results`; the system is the suffix of the folder of the artifact."""
    for folder in sorted(Path(results).iterdir()):
        system = folder.name.rsplit("-", 1)[-1]
        for report in sorted(folder.rglob("*.xml")):
            for case in ET.parse(report).getroot().iter("testcase"):
                tags = {child.tag for child in case}
                passed = False if tags & {"failure", "error"} else None if "skipped" in tags else True
                yield case.get("classname", ""), case.get("name", ""), system, passed


def is_case(test, classname, name):
    """Whether the testcase is the test `tests/<file>.py::[Class::]name`, any parameter of it when the test names none."""
    path, *parts = test.split("::")
    wanted = parts[-1]
    return classname == ".".join([module(path), *parts[:-1]]) and (name == wanted or "[" not in wanted and name.split("[")[0] == wanted)


def problems(rows, registry, cases):
    found = []
    for row in rows:
        closed = row.get("closed_by", "")
        if not closed.startswith(PREFIX):
            continue
        name = closed[len(PREFIX):]
        listed = [entry for entry in registry if entry["test"] == name or ("::" not in name and entry["test"].startswith(name + "::"))]
        if not listed:
            found.append(failed(row["id"], "the test that closes it is not a row of the wrapper's ci/regressions.json",
                                "add the row of the test to ci/regressions.json of the wrapper, or name in closed_by a test registered there"))
        for entry in listed:
            mine = [(system, passed) for classname, case, system, passed in cases if is_case(entry["test"], classname, case)]
            if any(passed is False for _, passed in mine):
                found.append(failed(row["id"], f"{entry['test']} failed in this run", "correct the product until the test passes; the row stays closed only while it does"))
            for system in entry["os"]:
                if (system, True) not in mine:
                    found.append(failed(row["id"], f"{entry['test']} did not pass on {system} in this run",
                                        "run the test in the wrapper legs of release.yml on every system its row names, without a skip"))
    return found


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--file", required=True)
    parser.add_argument("--wrapper", required=True)
    parser.add_argument("--results", required=True)
    options = parser.parse_args(argv)
    try:
        rows = json.loads(Path(options.file).read_text(encoding="utf-8"))
        registry = json.loads(Path(options.wrapper, "ci", "regressions.json").read_text(encoding="utf-8"))
        cases = list(outcomes(options.results))
        wrong = problems(rows, registry, cases)
    except (OSError, ValueError, KeyError, TypeError, AttributeError, ET.ParseError) as error:
        print(f"RED: the tests that close the defects cannot be read: {error}")
        return 1
    if wrong:
        print("RED:\n  " + "\n  ".join(wrong))
        return 1
    print(f"ok: {sum(str(row.get('closed_by', '')).startswith(PREFIX) for row in rows)} rows closed by a test of the wrapper, {len(cases)} results read")
    return 0


if __name__ == "__main__":
    sys.exit(main())
