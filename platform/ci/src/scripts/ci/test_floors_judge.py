#!/usr/bin/env python3
"""The floors of test_ci.py are exact, they live in a file, and a branch cannot lower its own: floors_judge.py holds them to main's.

Before this, the floors were a dict literal in test_ci.py of the judged branch: a branch lowered a floor by editing it (a commit did, by hand: test_latitude_node 361 to 335, test_release_checks
107 to 105), and a module that brought MORE cases than its floor was green, so a floor drifted below the truth until it meant nothing (test_gate_legs: 95 for 128 cases). Now:

  * scripts/ci/floors.json, one module per line; test_ci.py is red when a module brings another number than its floor, more or fewer;
  * scripts/ci/floors_judge.py compares the branch's floors with MAIN's, in the job `tree` of checks.yml, from a checkout of main (the judge, floors.json and retired-cases.json are main's): a
    floor goes down only by exactly the counts of LIVE entries of main's retired-cases.json (the case is one MAIN still runs, from the titles of main's own test_ci.py, and the branch does
    not: an entry whose case main no longer runs is inert, so it cannot excuse a later drop), and a case an entry retires that the branch still runs is red; main without floors.json is said;
  * the entries that retire the cases of the re-launch (feature removed) are in scripts/ci/retired-cases.json.

    python3 scripts/ci/test_floors_judge.py
"""
from __future__ import annotations

import json
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
import floors_judge as fj  # noqa: E402

JUDGE = HERE / "floors_judge.py"


def entry(module="test_a", case="a retired case", count=2, **more):
    return dict({"module": module, "case": case, "count": count, "reason": "feature removed (re-launch)", "decided_by": "pm", "date": "2026-11-28"}, **more)


def run(branch, main, retired, titles, *, main_exists=True, main_titles="main runs every case the entries name"):
    """floors_judge.py check, as a process, over files: (exit code, output). `main_titles` is what main's test_ci.py --titles wrote: by default every case the entries name, in its
    module; a dict is that; None is no file; a string is the text of a file."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / "branch.json").write_text(json.dumps(branch), encoding="utf-8")
        if main_exists:
            (tmp / "main.json").write_text(main if isinstance(main, str) else json.dumps(main), encoding="utf-8")
        if retired is not None:
            (tmp / "retired.json").write_text(retired if isinstance(retired, str) else json.dumps(retired), encoding="utf-8")
        (tmp / "titles.json").write_text(json.dumps(titles), encoding="utf-8")
        if main_titles == "main runs every case the entries name":
            main_titles = {}
            for row in retired if isinstance(retired, list) else []:
                main_titles.setdefault(row["module"], []).append(row["case"])
        if main_titles is not None:
            (tmp / "main-titles.json").write_text(main_titles if isinstance(main_titles, str) else json.dumps(main_titles), encoding="utf-8")
        done = subprocess.run([sys.executable, str(JUDGE), "check", "--branch", str(tmp / "branch.json"), "--main", str(tmp / "main.json"), "--retired", str(tmp / "retired.json"),
                               "--titles", str(tmp / "titles.json"), "--main-titles", str(tmp / "main-titles.json")], capture_output=True, text=True)
        return done.returncode, done.stdout + done.stderr


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    main = {"test_a": 10, "test_b": 5}
    code, said = run({"test_a": 10, "test_b": 5}, main, [], {})
    add("floors judge: floors equal to main's are green", code == 0 and said.startswith("OK"))
    code, said = run({"test_a": 12, "test_b": 5, "test_new": 3}, main, [], {})
    add("floors judge: a floor that goes up, and a new module, are green", code == 0)
    code, said = run({"test_a": 9, "test_b": 5}, main, [], {})
    add("floors judge: LOWERING A FLOOR WITHOUT AN ENTRY IS RED, and the line says by how much (%s)" % said.strip()[:90], code == 1 and "test_a" in said and "went from 10 to 9" in said and "no live entry" in said)
    code, said = run({"test_a": 10, "test_b": 4}, main, [entry("test_a", count=1)], {})
    add("floors judge: an entry of another module does not excuse the drop", code == 1 and "test_b" in said)
    code, said = run({"test_a": 8, "test_b": 5}, main, [entry(count=2)], {"test_a": ["another case"]})
    add("floors judge: an entry lowers a floor by exactly its count: down 2 for an entry of 2 is green", code == 0)
    code, said = run({"test_a": 7, "test_b": 5}, main, [entry(count=2)], {})
    add("floors judge: ... and down 3 for an entry of 2 is red (more than the entry)", code == 1 and "down 3" in said)
    code, said = run({"test_a": 9, "test_b": 5}, main, [entry(count=2)], {})
    add("floors judge: ... and down 1 for an entry of 2 is red (a part of an entry is no entry)", code == 1 and "down 1" in said)
    code, said = run({"test_a": 6, "test_b": 5}, main, [entry(case="one", count=1), entry(case="two", count=3)], {})
    add("floors judge: several entries add up, each by its own count (1 and 3: down 4 is green, and so is down 3 or down 1)",
        code == 0 and run({"test_a": 7, "test_b": 5}, main, [entry(case="one", count=1), entry(case="two", count=3)], {})[0] == 0
        and run({"test_a": 9, "test_b": 5}, main, [entry(case="one", count=1), entry(case="two", count=3)], {})[0] == 0)
    many = [entry(case="case %d" % i, count=1) for i in range(60)]
    big = {"test_a": 300, "test_b": 5}
    add("floors judge: sixty entries are judged at once, not in 2**60 choices (down 26 is green, down 61 is red)",
        run({"test_a": 274, "test_b": 5}, big, many, {})[0] == 0 and run({"test_a": 239, "test_b": 5}, big, many, {})[0] == 1)
    code, said = run({"test_a": 5, "test_b": 5}, main, [entry(case="one", count=1), entry(case="two", count=3)], {})
    add("floors judge: ... and down 5 for entries of 1 and 3 is red", code == 1)
    code, said = run({"test_a": 10, "test_b": 5}, main, [entry(case="gone")], {"test_a": ["gone", "other"]})
    add("floors judge: A NAMED CASE THE BRANCH STILL RUNS IS RED, even when no floor moved (%s)" % said.strip()[:100], code == 1 and "'gone'" in said and "still runs it" in said)
    code, said = run({"test_a": 8, "test_b": 5}, main, [entry(case="gone", count=2)], {"test_a": ["gone"]})
    add("floors judge: ... and an entry that excuses a drop does not excuse a branch that still runs its case", code == 1 and "still runs it" in said)
    code, said = run({"test_b": 5}, main, [entry(count=10)], {})
    add("floors judge: a module that left the floors is a drop to zero, judged by entries like any other", code == 0 and run({"test_b": 5}, main, [], {})[0] == 1)
    code, said = run({"test_a": 10, "test_b": 5}, None, None, {}, main_exists=False)
    add("floors judge: main without a floors.json yet is said and green (the first merge ends this)", code == 0 and "main has no floors.json yet" in said and "first merge" in said)
    code, said = run({"test_a": 10, "test_b": 5}, "{not json", [], {})
    add("floors judge: a main floors.json that cannot be read is red, not a missing one", code == 1 and "cannot be read" in said)
    code, said = run({"test_a": 10, "test_b": 5}, main, "{not json", {})
    add("floors judge: a retired-cases.json that cannot be read is red", code == 1 and "cannot be read" in said)
    code, said = run({"test_a": 10, "test_b": 5}, main, [{"module": "test_a", "case": "x", "count": 1}], {})
    add("floors judge: an entry with a missing key (reason, decided_by, date) is red", code == 1 and "exactly the keys" in said)
    code, said = run({"test_a": 10, "test_b": 5}, main, [entry(count=0)], {})
    add("floors judge: an entry that lowers by nothing is red", code == 1 and "whole number from 1" in said)
    with tempfile.TemporaryDirectory() as tmp:
        (Path(tmp) / "f.json").write_text(json.dumps(main), encoding="utf-8")
        done = subprocess.run([sys.executable, str(JUDGE), "check", "--branch", str(Path(tmp) / "f.json"), "--main", str(Path(tmp) / "f.json"), "--retired", str(Path(tmp) / "none.json"),
                               "--titles", str(Path(tmp) / "none-titles.json"), "--main-titles", str(Path(tmp) / "f.json")], capture_output=True, text=True)
    add("floors judge: a titles file that is not there is red (the cases the branch runs are the proof of which retired case still runs)",
        done.returncode == 1 and "titles the branch runs cannot be read" in done.stdout)
    # ------------------------------------------------------------------------------------- an entry lowers a floor only while MAIN still runs its case
    live = [entry(case="gone", count=2)]
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {"test_a": ["other"]}, main_titles={"test_a": ["gone", "other"]})
    add("floors judge: an entry whose case MAIN STILL RUNS and the branch does not lowers the floor by its count: green", code == 0)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {"test_a": ["other"]}, main_titles={"test_a": ["other"]})
    add("floors judge: THE SAME ENTRY WHEN MAIN NO LONGER HOLDS THE CASE (the removal is merged) ALLOWS NOTHING: the same drop is red (%s)" % said.strip()[:90],
        code == 1 and "went from 10 to 8" in said and "no live entry" in said)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles={})
    add("floors judge: ... also when main's titles do not hold the module at all", code == 1 and "no live entry" in said)
    code, said = run({"test_a": 10, "test_b": 5}, main, live, {"test_a": ["gone"]}, main_titles={})
    add("floors judge: an entry whose case main no longer runs, and the branch runs again, is still red (a retired case does not run)", code == 1 and "still runs it" in said)
    code, said = run({"test_a": 7, "test_b": 5}, main, [entry(case="gone", count=2), entry(case="old", count=3)], {}, main_titles={"test_a": ["gone"]})
    add("floors judge: of two entries only the live one counts: down 2 is green, down 5 (the inert 3 added) is red",
        run({"test_a": 8, "test_b": 5}, main, [entry(case="gone", count=2), entry(case="old", count=3)], {}, main_titles={"test_a": ["gone"]})[0] == 0 and code == 1)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles=None)
    add("floors judge: a --main-titles that is not there is red (%s)" % said.strip()[:90], code == 1 and "the titles main runs cannot be read" in said)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles="{not json")
    add("floors judge: a --main-titles that cannot be read is red, and so is one that is not an object", code == 1 and "the titles main runs cannot be read" in said
        and run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles="[]")[0] == 1)
    code, said = run({"test_a": 10, "test_b": 5}, main, [], {}, main_titles=None)
    add("floors judge: --main-titles missing is red even when no floor moved", code == 1)
    code, said = run({"test_a": 10, "test_b": 5}, None, None, {}, main_exists=False, main_titles=None)
    add("floors judge: ... the one exception: main without a floors.json is only said, whatever --main-titles is", code == 0 and "main has no floors.json yet" in said)
    done = subprocess.run([sys.executable, str(JUDGE), "check", "--branch", "b", "--main", "m", "--retired", "r", "--titles", "t"], capture_output=True, text=True)
    add("floors judge: --main-titles is a required argument (usage error, exit 2)", done.returncode == 2 and "--main-titles" in done.stderr)

    add("floors judge: the floors file of the branch must be whole numbers per module (a string or a negative is red)",
        fj.read_floors(_write({"test_a": "10"}))[1] != [] and fj.read_floors(_write({"test_a": -1}))[1] != [] and fj.read_floors(_write({"test_a": True}))[1] != []
        and fj.read_floors(_write({"test_a": 3}))[1] == [])

    # ---------------------------------------------------------------------------------------------------------- the exact rule of test_ci.py
    add("exact floors: a module that brings more cases than its floor is red, and so is one that brings fewer, and a floor for a module nobody runs",
        fj.exact({"test_a": 3}, {"test_a": 4}) != [] and fj.exact({"test_a": 3}, {"test_a": 2}) != [] and fj.exact({"test_a": 3}, {}) != []
        and fj.exact({"test_a": 3}, {"test_a": 3, "test_other": 9}) == [])
    add("exact floors: the line names the module and both numbers", "test_a: brings 4 cases, its floor is 3" in "".join(fj.exact({"test_a": 3}, {"test_a": 4})))

    # ---------------------------------------------------------------------------------------------------------- the files of the tree
    floors_text = (HERE / "floors.json").read_text(encoding="utf-8")
    floors, bad = fj.read_floors(HERE / "floors.json")
    lines = [l for l in floors_text.splitlines() if l.strip() not in ("{", "}")]
    add("floors.json: whole numbers, one module per line (so a change is a line of a diff), the modules of test_ci.py's floors and this one",
        not bad and len(lines) == len(floors) and all(l.strip().startswith('"test_') for l in lines) and "test_floors_judge" in floors and "test_ci" not in floors)
    ci = (HERE / "test_ci.py").read_text(encoding="utf-8")
    add("test_ci.py: the floors come from floors.json and are held EXACT (no dict literal of floors, no `<` against a floor), the titles it runs can be written for the judge",
        "floors_judge.read_floors(HERE / \"floors.json\")" in ci and "floors_judge.exact(" in ci and "floors = {" not in ci and "if len(parts[name]) < floor" not in ci
        and '"--titles" in sys.argv' in ci)
    retired, problems = fj.read_retired(HERE / "retired-cases.json")
    add("retired-cases.json: valid entries of the form {module, case, count, reason, decided_by, date}; the re-launch's are there, 'feature removed (re-launch)' decided by pm",
        not problems and len(retired) > 0 and any(e["reason"] == "feature removed (re-launch)" and e["decided_by"] == "pm" for e in retired)
        and {"test_latitude_node", "test_release_checks"} <= {e["module"] for e in retired} and len({(e["module"], e["case"]) for e in retired}) == len(retired))

    # ---------------------------------------------------------------------------------------------------------- checks.yml
    import yaml
    tree = yaml.safe_load((ROOT / ".github" / "workflows" / "checks.yml").read_text(encoding="utf-8"))["jobs"]["tree"]
    steps = tree["steps"]
    names = [s.get("name") for s in steps]
    main_checkout = next((s for s in steps if (s.get("with") or {}).get("path") == ".series-main"), {})
    plan = next((s for s in steps if s.get("name") == "The plan's own tests"), {})
    judge = next((s for s in steps if str(s.get("name", "")).startswith("The floors of the plan's own tests")), {})
    jrun = judge.get("run", "")
    add("checks: the floors are held to main's in the job `tree`: a checkout of this repository at main (whole: main's tree is materialized from it), a failed checkout is a failed job",
        main_checkout.get("uses", "").startswith("actions/checkout") and main_checkout["with"].get("ref") == "main" and "github.repository" in main_checkout["with"].get("repository", "")
        and "sparse-checkout" not in main_checkout["with"]
        and "continue-on-error" not in main_checkout and "if" not in main_checkout and steps.index(main_checkout) < steps.index(judge))
    add("checks: test_ci.py writes the titles it runs (--titles) in the step of the plan's own tests, and the judge step comes after it",
        "python3 scripts/ci/test_ci.py --titles \"$RUNNER_TEMP/titles.json\"" in plan.get("run", "") and bool(judge) and steps.index(plan) < steps.index(judge))
    add("checks: the judge is main's, and so are the floors and the entries it compares with; the branch's own floors.json is the other side; the step binds",
        "python3 .series-main/platform/ci/src/scripts/ci/floors_judge.py check" in jrun and '--main-titles "$RUNNER_TEMP/main-titles.json"' in jrun and "--main .series-main/platform/ci/src/scripts/ci/floors.json" in jrun
        and "--retired .series-main/platform/ci/src/scripts/ci/retired-cases.json" in jrun and "--branch scripts/ci/floors.json" in jrun and '--titles "$RUNNER_TEMP/titles.json"' in jrun
        and "continue-on-error" not in judge and "if" not in judge and "|| true" not in jrun and judge.get("shell") == "bash" and jrun.count("floors_judge.py check") == jrun.count(".series-main/platform/ci/src/scripts/ci/floors_judge.py check") == 1)
    add("checks: MAIN'S TITLES come from main's own test_ci.py, run from main's own tree (main's series materialized, `.series` beside it), after the missing-floors exit and before the judge; the step binds, so a failure is a red job",
        "python3 .series-main/tools/engine.py materialize --into \"$RUNNER_TEMP/tree-main\"" in jrun
        and "(cd \"$RUNNER_TEMP/tree-main\" && python3 \"$RUNNER_TEMP/tree-main/scripts/ci/test_ci.py\" --titles \"$RUNNER_TEMP/main-titles.json\")" in jrun and 'test -s "$RUNNER_TEMP/main-titles.json"' in jrun
        and jrun.index("exit 0") < jrun.index("engine.py materialize") < jrun.index("/test_ci.py") < jrun.index('test -s "$RUNNER_TEMP/main-titles.json"') < jrun.index("floors_judge.py check")
        and "|| true" not in jrun and "set +e" not in jrun)
    add("checks: a main without floors.json is said and the step goes on (the first merge ends this), and nothing else falls back: the judge is never the branch's copy",
        '[ ! -f .series-main/platform/ci/src/scripts/ci/floors.json ]' in jrun and "the first merge ends this" in jrun and "exit 0" in jrun
        and jrun.index("exit 0") < jrun.index("floors_judge.py check") and "cp " not in jrun)
    return out


def _write(data) -> Path:
    path = Path(tempfile.mkdtemp()) / "floors.json"
    path.write_text(json.dumps(data), encoding="utf-8")
    return path


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
