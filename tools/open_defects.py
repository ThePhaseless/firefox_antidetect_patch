"""The defects the series knows of and has not closed: while one is open, no release is made (tools/open-defects.json).

The job `open-defects` of checks.yml, the plan of release.yml (before any build), publish.yml (before the release is made) and promote.yml (before the approval and before
the tag) run this on the list of main. The file is public, so a row says no more than the area of the defect
(one of AREAS), never what a site can read: the words stay private until the defect is closed, and are then those of its row in tools/regressions.json.
A row closed by a test of the series is closed only in the change that adds that test to tools/regressions.json.
Every row of main stays in the file (tools/tests/test_open_defects.py), in one of three states: open (no further field) stops a
release; closed_by names the test that closes it, a row of tools/regressions.json or, with the prefix `wrapper:`, a test of the wrapper; accepted says who decided to
leave a known defect out and when, and the plan prints it every time. It counts for the release it names and no other: a release (--kind release) takes its number with
--release, and a row accepted for another number is open. No defect can be accepted for a release above LAST_RELEASE_WITH_ACCEPTED: from the next one on, every known
defect is closed with its test. The defects that release leaves in are a closed list (ACCEPTED_FOR_79): an accepted row of any other id is red. A candidate and a
red-on-old run print the rows and go on. A file that is missing or wrong is red for every kind, and no option skips the check.

    python tools/open_defects.py --file tools/open-defects.json --regressions tools/regressions.json --kind release --release N
"""
import argparse
import datetime
import json
import re
import sys
from pathlib import Path

from failure import fail

RULE = "ci-14-the-regression-registry-and-the-known-defects"
KINDS = ("release", "candidate", "red-on-old")
NEEDED = ("id", "area", "since")
AREAS = ("network", "input", "navigation", "graphics", "fonts", "storage", "automation")
ID = re.compile(r"[A-Z]+\d+(/[A-Z]+\d+)*")
STATES = ("closed_by", "accepted")
# The one reason the public file gives, with the release that leaves the defect in: the file says no more about a defect than its area.
ACCEPTED_REASON = "already in a published release, outside the goals of {release}"
# The last release a known defect may be left in: from firefox-80 on every known defect is closed with its test. No option changes it.
LAST_RELEASE_WITH_ACCEPTED = 79
# The defects firefox-79 leaves in: the list is closed. An accepted row names one of them and no other, and the change that closes such a row takes its id out of here.
ACCEPTED_FOR_79 = frozenset({
    "F57", "F100", "F101", "F121", "F244", "F267", "F268", "F269", "F271", "F290", "F357", "F358", "F359",
    "F364", "F365", "F366", "F367", "F369", "F371", "F372", "F374", "F375", "F376", "F378", "F380", "F381",
    "F383", "F384", "F389", "F392", "F394", "F395", "F396", "F399", "F404", "F406", "F409", "F413", "F414",
})
WRAPPER_TEST = re.compile(r"wrapper:tests/[\w./-]+\.py(::[\w\[\]-]+)?")


def is_date(value):
    try:
        return isinstance(value, str) and datetime.date.fromisoformat(value).isoformat() == value
    except ValueError:
        return False


def failed(where, what, fix):
    return fail(f"tools/open-defects.json, {where}", what, fix, RULE)


def problems(rows, registry):
    """What is wrong with the rows, one line each. `registry` is the set of the tests of tools/regressions.json."""
    if not isinstance(rows, list):
        return [failed("the file", "it is not a JSON array of rows", "write the file as one array with one object per defect")]
    found, seen = [], set()
    for number, row in enumerate(rows, 1):
        if not isinstance(row, dict):
            found.append(failed(f"row {number}", "not an object", "write the row as an object with id, area and since"))
            continue
        name = row.get("id") or f"row {number}"
        unknown = sorted(set(row) - set(NEEDED) - set(STATES))
        if unknown:
            found.append(failed(name, f"unknown field {', '.join(unknown)}", f"keep only {', '.join(NEEDED + STATES)}"))
        for key in NEEDED:
            if not isinstance(row.get(key), str) or not row[key].strip():
                found.append(failed(name, f"{key} is missing", f"give the row its {key}"))
        if "id" in row and not (isinstance(row["id"], str) and ID.fullmatch(row["id"])):
            found.append(failed(f"row {number}", "id is a number such as F12, never words", "give the row the number of the defect"))
        if "area" in row and row["area"] not in AREAS:
            found.append(failed(name, f"area is one of {', '.join(AREAS)}", "write one of those words in area"))
        if "since" in row and not is_date(row["since"]):
            found.append(failed(name, "since is not a date YYYY-MM-DD", "write the day the defect was found as YYYY-MM-DD"))
        if name in seen:
            found.append(failed(name, "twice in the file", "keep one row for each defect"))
        seen.add(name)
        if all(key in row for key in STATES):
            found.append(failed(name, "both closed_by and accepted", "keep the one that is true: a test closes the row, or the owner accepted it"))
        if "closed_by" in row:
            test = row["closed_by"]
            if not isinstance(test, str) or not (test in registry or WRAPPER_TEST.fullmatch(test)):
                found.append(failed(name, "closed_by is neither a test of tools/regressions.json nor wrapper:tests/<file>.py", "add the row of the test to tools/regressions.json, or name a test that has one"))
        if "accepted" in row:
            said = row["accepted"]
            if not isinstance(said, dict) or set(said) != {"by", "date", "release", "reason"} or said["by"] != "the owner" or not is_date(said["date"]) or type(said["release"]) is not int or said["reason"] != ACCEPTED_REASON.format(release=said["release"]):
                reason = ACCEPTED_REASON.format(release="N")
                shape = f'{{"by": "the owner", "date": "YYYY-MM-DD", "release": N, "reason": "{reason}"}}'
                found.append(failed(name, f"accepted is {shape}", "write the four fields as shown, or remove accepted and leave the row open"))
            elif said["release"] > LAST_RELEASE_WITH_ACCEPTED:
                found.append(failed(name, f"no defect can be accepted from firefox-{LAST_RELEASE_WITH_ACCEPTED + 1} on: close it with its test",
                                    "remove accepted, add the row of the test that closes the defect to tools/regressions.json and name it in closed_by"))
            if not (isinstance(row.get("id"), str) and row["id"] in ACCEPTED_FOR_79):
                found.append(failed(name, f"the defects firefox-79 leaves in are a closed list: close {name} with its test",
                                    "remove accepted, add the row of the test that closes the defect to tools/regressions.json and name it in closed_by"))
    return found


def gone(rows, main_rows):
    """The ids of main's rows that `rows` no longer has: a row is closed or accepted, never deleted."""
    kept = {row.get("id") for row in rows if isinstance(row, dict)}
    return [row["id"] for row in main_rows if row["id"] not in kept]


def unproven(rows, main_rows, main_registry):
    """The ids of rows this change closes with a test main's registry already had: a row leaves only with the registry row of the test that proves it, added by the
    same change. A `wrapper:` test is registered in the wrapper, which this repository cannot read."""
    before = {row["id"] for row in main_rows if "closed_by" in row}
    return [row["id"] for row in rows if "closed_by" in row and row["id"] not in before and row["closed_by"] in main_registry]


def state(row, release=None):
    """`release` is the number that goes out, None when nothing does: a row accepted for another release is open."""
    if "closed_by" in row:
        return "closed"
    if "accepted" in row and (release is None or row["accepted"]["release"] == release):
        return "accepted"
    return "open"


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--file", required=True)
    parser.add_argument("--regressions", required=True)
    parser.add_argument("--kind", required=True, choices=KINDS)
    parser.add_argument("--release", type=int, help="N of the firefox-N that goes out; required with --kind release")
    options = parser.parse_args(argv)
    if options.kind == "release" and options.release is None:
        parser.error(fail("the command line", "--kind release came with no --release, and a row accepted for another release is open",
                          "add --release N, the number of the firefox-N that goes out", RULE))
    leaving = options.release if options.kind == "release" else None
    try:
        rows = json.loads(Path(options.file).read_text(encoding="utf-8"))
        registry = {row["test"] for row in json.loads(Path(options.regressions).read_text(encoding="utf-8"))}
    except (OSError, ValueError, KeyError, TypeError) as error:
        print(f"RED: the known defects cannot be read: {error}")
        return 1
    wrong = problems(rows, registry)
    if wrong:
        print("RED: " + options.file + " is wrong:\n  " + "\n  ".join(wrong))
        return 1
    for row in rows:
        if state(row, leaving) == "accepted":
            print(f"accepted by the owner on {row['accepted']['date']}, left in this release: {row['id']} ({row['area']})")
    still = [row for row in rows if state(row, leaving) == "open"]
    for row in still:
        only = f", accepted for firefox-{row['accepted']['release']} only" if "accepted" in row else ""
        print(f"open since {row['since']}: {row['id']} ({row['area']}){only}")
    if still and options.kind == "release":
        print(f"RED: {len(still)} known defects are open, and no release is made while one is")
        return 1
    print(f"ok: {len(rows)} rows, {len(still)} open ({options.kind})")
    return 0


if __name__ == "__main__":
    sys.exit(main())
