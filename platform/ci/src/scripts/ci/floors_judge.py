#!/usr/bin/env python3
"""The floors of scripts/ci/test_ci.py, and the judge that keeps a branch from lowering its own.

`scripts/ci/floors.json` holds, for each module test_ci.py runs, the exact number of cases it brings (one module per line). test_ci.py is red when a module brings another number: more
(a case was added: raise the floor with it) or fewer (a case was lost). The floor is a file and not a literal in test_ci.py, so that a judge can compare it with MAIN's:

    python3 floors_judge.py check --branch scripts/ci/floors.json --main <main's floors.json> --retired <main's retired-cases.json> --titles <titles.json> --main-titles <main's titles.json>

The judge is main's and the files it compares with are main's, never the branch's. A floor may go DOWN only by entries of main's `scripts/ci/retired-cases.json`, an array of
{module, case, count, reason, decided_by, date}: `case` is the exact title of a case that is retired, `count` is how much its retirement lowers the floor of `module`. An entry enters main BEFORE
the removal it excuses (that merge is its own decision: test_ci.py does not refuse an entry whose case it still runs), and has two states, told by main's titles for the module:

  * PENDING: main still runs the case. The entry is LIVE for a branch that does not run the case: it excuses the drop of exactly its count. A branch that still runs the case is no problem
    (that branch does not do the removal), and the entry excuses nothing for it;
  * INERT: main no longer runs the case (the merge that removes it is done). The entry stays in the file, allows nothing, and cannot excuse another drop of the same size. A branch that runs
    the case again is red: the retired case came back.

For each module whose floor is lower than main's:

  * the drop must be the sum of the counts of some of that module's LIVE entries (an entry lowers by exactly its count: no part of it, no more than all of them);
  * any other drop is red;
  * a module that is in main's floors and no longer in the branch's is a drop to zero, judged the same way.

`--titles` is the file `test_ci.py --titles <file>` writes, {module: [title, ...]}, run from the branch's tree; `--main-titles` is the same file written by main's test_ci.py, run from main's
tree. An entry lowers a floor only from its decision until the merge that removes the case from main: the judge itself ends its use, nobody deletes it (git keeps it). A `--main-titles` that is
missing or cannot be read is red (main's floors being absent is the one thing only said).

Main without a floors.json yet is SAID, not failed (the first merge ends this); a file that is there and cannot be read, or an entry that is malformed, is red.

Exit codes: 0 green (or main has no floors yet), 1 red, 2 wrong usage.
"""
from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ENTRY_KEYS = {"module", "case", "count", "reason", "decided_by", "date"}
_DATE = re.compile(r"^\d{4}-\d{2}-\d{2}$")


def read_floors(path) -> tuple:
    """(floors, problems): {module: int} of a floors.json, or why it cannot be one."""
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return {}, ["%s: cannot be read as json (%s)" % (path, exc)]
    if not isinstance(data, dict) or not all(isinstance(k, str) and type(v) is int and v >= 0 for k, v in data.items()):
        return {}, ["%s: not an object of module -> a whole number of cases" % path]
    return data, []


def read_retired(path) -> tuple:
    """(entries, problems) of a retired-cases.json; a file that is not there is an empty list (nothing is retired)."""
    p = Path(path) if path else None
    if p is None or not p.is_file():
        return [], []
    try:
        data = json.loads(p.read_text(encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return [], ["%s: cannot be read as json (%s)" % (path, exc)]
    if not isinstance(data, list):
        return [], ["%s: not an array of entries" % path]
    good, problems = [], []
    for i, row in enumerate(data):
        where = "%s entry %d" % (path, i)
        if not isinstance(row, dict) or set(row) != ENTRY_KEYS:
            problems.append("%s: exactly the keys %s" % (where, sorted(ENTRY_KEYS)))
        elif not all(isinstance(row[k], str) and row[k].strip() for k in ("module", "case", "reason", "decided_by")) or type(row["count"]) is not int or row["count"] < 1 \
                or not _DATE.match(str(row["date"])):
            problems.append("%s: module, case, reason and decided_by are words, count is a whole number from 1, date is YYYY-MM-DD" % where)
        else:
            good.append(row)
    return good, problems


def sums(counts: list) -> set:
    """Every total that some of the counts make (the empty choice, 0, excluded), by the sums reachable so far: fifty-five entries are fifty-five steps, not 2**55 choices."""
    reach = {0}
    for count in counts:
        reach |= {total + count for total in reach}
    reach.discard(0)
    return reach


def exact(floors: dict, brought: dict) -> list:
    """Why the cases a module brings are not its floor: the exact rule of test_ci.py. `brought` is {module: number of cases}."""
    why = []
    for module, floor in floors.items():
        if module not in brought:
            why.append("%s: a floor of %d for a module test_ci.py does not run" % (module, floor))
        elif brought[module] != floor:
            why.append("%s: brings %d cases, its floor is %d" % (module, brought[module], floor))
    return why


def live(retired: list, titles: dict, main_titles: dict) -> list:
    """The entries that can lower a floor: main still runs the case they name, and the branch does not."""
    return [e for e in retired if e["case"] in (main_titles.get(e["module"]) or []) and e["case"] not in (titles.get(e["module"]) or [])]


def check(branch: dict, main: dict, retired: list, titles: dict, main_titles: dict) -> list:
    """The problems of a branch's floors against main's, its retired list and the titles the branch and main run; empty when green."""
    why = []
    for entry in retired:
        # INERT (main no longer runs the case) and run by the branch: it came back. PENDING (main still runs it) and run by the branch: the branch does not do the removal, nothing to say.
        if entry["case"] in (titles.get(entry["module"]) or []) and entry["case"] not in (main_titles.get(entry["module"]) or []):
            why.append("%s: the case %r is retired by main's list (%s, decided by %s on %s), main no longer runs it, and the branch runs it again: the retired case came back"
                       % (entry["module"], entry["case"], entry["reason"], entry["decided_by"], entry["date"]))
    for module, was in sorted(main.items()):
        now = branch.get(module, 0)
        if now >= was:
            continue
        drop = was - now
        counts = [e["count"] for e in live(retired, titles, main_titles) if e["module"] == module]
        if drop not in sums(counts):
            why.append("%s: the floor went from %d to %d (down %d) and main's retired-cases.json has %s for it: a floor goes down only by entries whose case main still runs, and by exactly their counts"
                       % (module, was, now, drop, ("entries of %s" % sorted(counts)) if counts else "no live entry"))
    return why


def read_titles(path, whose: str) -> tuple:
    """({module: [title]}, problems) of a titles file written by test_ci.py --titles, or why it cannot be one."""
    try:
        data = json.loads(Path(path).read_text(encoding="utf-8"))
        if not isinstance(data, dict):
            raise ValueError("not an object")
    except (OSError, ValueError) as exc:
        return {}, ["%s: the titles %s cannot be read (%s)" % (path, whose, exc)]
    return data, []


def main(argv: list | None = None) -> int:
    ap = argparse.ArgumentParser(prog="floors_judge.py", description=__doc__.split("\n", 1)[0])
    sub = ap.add_subparsers(dest="command", required=True)
    p = sub.add_parser("check")
    p.add_argument("--branch", required=True)
    p.add_argument("--main", required=True, help="main's floors.json; a file that is not there is said, not failed")
    p.add_argument("--retired", required=True, help="main's retired-cases.json (a file that is not there is an empty list)")
    p.add_argument("--titles", required=True, help="the titles the branch runs, as test_ci.py --titles writes them")
    p.add_argument("--main-titles", required=True, help="the titles main runs, as main's test_ci.py --titles writes them from main's tree")
    a = ap.parse_args(argv)
    if not Path(a.main).is_file():
        print("main has no floors.json yet (%s): the floors are not compared with main's (the first merge ends this)" % a.main)
        return 0
    branch, why = read_floors(a.branch)
    main_floors, more = read_floors(a.main)
    retired, entry_problems = read_retired(a.retired)
    titles, more_titles = read_titles(a.titles, "the branch runs")
    main_titles, main_more = read_titles(a.main_titles, "main runs")
    why += more_titles + main_more
    why += more + entry_problems
    if not why:
        why += check(branch, main_floors, retired, titles, main_titles)
    for line in why:
        print("FAIL %s" % line)
    if why:
        return 1
    print("OK floors: %d modules, none lower than main's without live entries, no retired case still runs" % len(branch))
    return 0


if __name__ == "__main__":
    sys.exit(main())
