#!/usr/bin/env python3
"""The parts of a suite (scripts/ci/suite_parts.py): the split loses nothing, and the join is red when a part is missing or ran something else."""
from __future__ import annotations

import json
import re
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

from suite_parts import join, record, split

GATE = Path(__file__).resolve().parents[2] / ".github" / "workflows" / "gate.yml"


def gate_problems(text: str) -> tuple:
    """A suite that the gate runs in several legs comes out as one result-<suite>-<os> with its junit: the hook tests judge downloads `result-*` and nothing else
    of a leg. A leg with a suffix keeps a `part-result-*` when no leg of its suite is whole, and wrapper-e2e-complete then uploads the joined one; when one leg
    keeps the suffix-less `result-*` of a split suite, the verdict is an oracle's join (scripts/ci_<oracle>.py ab-join) over all the parts.
    -> (the (suite, os) judged from a joined result, the problems)."""
    legs = {}
    for row in re.findall(r"^ +- \{ (suite: wrapper\.e2e\.[^}]*)\}", text, re.M):
        suite, system = re.match(r"suite: ([\w.]+),", row).group(1), re.search(r" os: (\w+)", row).group(1)
        legs.setdefault((suite, system), []).append(row)
    job = text[text.index("\n  wrapper-e2e-complete:\n"):]
    job = job[:re.search(r"\n  [\w-]+:\n", job[3:]).start() + 3]
    joined, problems = [], []
    for (suite, system), rows in sorted(legs.items()):
        suffixed = [r for r in rows if "suffix:" in r]
        if not suffixed or all("controls: only" in r for r in suffixed):
            continue
        if len(suffixed) < len(rows):
            if "scripts/ci_%s.py ab-join" % suite.rsplit(".", 1)[1] not in job:
                problems.append("%s on %s: split, and no join of an oracle judges its parts" % (suite, system))
            continue
        joined.append((suite, system))
        kept = [s for s in job.split("\n      - name: ") if "upload-artifact@" in s and "name: result-%s-%s\n" % (suite, system) in s]
        path = re.search(r"\n          path: (\S+)", kept[0]) if kept else None
        if not path or "if: always()" not in kept[0] or "%s/%s.%s.xml" % (path.group(1), suite, system) not in job or "rm -rf results/result-%s-%s " % (suite, system) not in job:
            problems.append("%s on %s: every leg is a part, and no result-%s-%s with its junit comes out of wrapper-e2e-complete, the one of an earlier attempt removed first" % (suite, system, suite, system))
    return joined, problems


def cases() -> list:
    args = ["-m", "e2e", "tests/a.py", "tests/b.py::one", "tests/c.py", "tests/b.py::two"]
    one, two = split(args, "1/2"), split(args, "2/2")
    out = [
        ("the marker stays in every part", one[:2] == two[:2] == ["-m", "e2e"]),
        ("every test is in one part and no other", sorted(one[2:] + two[2:]) == sorted(args[2:]) and not set(one[2:]) & set(two[2:])),
        ("the node ids of one file stay together", [t for t in two if "b.py" in t] == ["tests/b.py::one", "tests/b.py::two"]),
    ]
    try:
        split(["tests/a.py"], "2/2")
        out.append(("a part with nothing to run is refused", False))
    except ValueError:
        out.append(("a part with nothing to run is refused", True))

    def lab(tmp: Path, changes: dict) -> list:
        for i in (1, 2):
            leg = tmp / ("leg%d" % i)
            leg.mkdir(parents=True)
            got = dict({"commit": "c", "engine": "e", "database": "d", "test": "t%d" % i, "drop": False}, **(changes if i == 2 else {}))
            if got["drop"]:
                continue
            (tmp / "ff").write_text(got["engine"], encoding="utf-8")
            (tmp / "seal").write_text("{}", encoding="utf-8")
            (tmp / "geo").write_text(json.dumps({"sha256": got["database"], "env": "x", "exists": True}), encoding="utf-8")
            record(leg / "part", "%d/2" % i, got["commit"], tmp / "ff", tmp / "seal", tmp / "geo")
            (leg / "j.xml").write_text('<testsuites><testsuite><testcase classname="m" name="%s"/></testsuite></testsuites>' % got["test"], encoding="utf-8")
        problems, folder = join(tmp, 2, "j.xml", tmp / "out" / "j.xml")
        if not problems and len(list(ET.parse(tmp / "out" / "j.xml").getroot().iter("testcase"))) != 2:
            return ["the joined junit does not have the tests of both parts"]
        return problems

    for title, changes, green in (("two parts that ran the same thing are joined", {}, True), ("a missing part is red", {"drop": True}, False),
                                  ("a part of another commit is red", {"commit": "z"}, False), ("a part with another engine is red", {"engine": "z"}, False),
                                  ("a part with another database is red", {"database": "z"}, False), ("a test that two parts ran is red", {"test": "t1"}, False)):
        with tempfile.TemporaryDirectory() as tmp:
            out.append((title, bool(lab(Path(tmp), changes)) != green))
    joined, problems = gate_problems(GATE.read_bytes().decode("utf-8").replace("\r\n", "\n"))
    out.append(("the gate's suites whose every leg is a part are read from its matrix", ("wrapper.e2e.doh", "windows") in joined))
    out.append(("every split suite of the gate comes out as its result-<suite>-<os>, or an oracle's join judges it: %s" % "; ".join(problems), not problems))
    return out


def test_the_parts_of_a_suite():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


def main() -> int:
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
    return 0 if all(ok for _, ok in found) else 1


if __name__ == "__main__":
    sys.exit(main())
