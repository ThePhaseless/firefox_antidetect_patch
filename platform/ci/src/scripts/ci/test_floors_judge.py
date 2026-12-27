#!/usr/bin/env python3
"""The floors of test_ci.py are exact, they live in a file, and a branch cannot lower its own: floors_judge.py holds them to main's.

Before this, the floors were a dict literal in test_ci.py of the judged branch: a branch lowered a floor by editing it (a commit did, by hand: one module 361 to 335, test_release_checks
107 to 105), and a module that brought MORE cases than its floor was green, so a floor drifted below the truth until it meant nothing (test_gate_legs: 95 for 128 cases). Now:

  * scripts/ci/floors.json, one module per line; test_ci.py is red when a module brings another number than its floor, more or fewer;
  * scripts/ci/floors_judge.py compares the branch's floors with MAIN's, in the job `floors` of checks.yml (the titles main runs come from the job `main-titles`, the branch's from the job `tree`), from a checkout of main (the judge, floors.json and retired-cases.json are main's): a
    floor goes down only by exactly the counts of LIVE entries of main's retired-cases.json (the case is one MAIN still runs, from the titles of main's own test_ci.py, and the branch does
    not: an entry whose case main no longer runs is inert, so it cannot excuse a later drop). An entry enters main BEFORE the removal it excuses: it is PENDING while main runs the case (a
    branch that runs it too is no problem, it does not do the removal; test_ci.py does not refuse it either), and INERT once main does not; a case an inert entry names that the branch runs
    again is red (it came back); main without floors.json is said;
  * the entries that retire the cases of the re-launch (feature removed) are in scripts/ci/retired-cases.json.

    python3 scripts/ci/test_floors_judge.py
"""
from __future__ import annotations

import json
import re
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
    code, said = run({"test_a": 10, "test_b": 5}, main, [entry(case="gone")], {"test_a": ["gone", "other"]}, main_titles={"test_a": ["other"]})
    add("floors judge: A NAMED CASE THAT MAIN NO LONGER RUNS AND THE BRANCH RUNS IS RED, even when no floor moved (%s)" % said.strip()[:100], code == 1 and "'gone'" in said and "came back" in said)
    code, said = run({"test_a": 8, "test_b": 5}, main, [entry(case="gone", count=2)], {"test_a": ["gone"]})
    add("floors judge: ... and a pending entry does not excuse the drop of a branch that still runs its case: its count is no drop it makes (%s)" % said.strip()[:90],
        code == 1 and "went from 10 to 8" in said and "no live entry" in said and "came back" not in said)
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
    add("floors judge: an entry whose case main no longer runs, and the branch runs again, is still red (a retired case does not come back)", code == 1 and "came back" in said)
    code, said = run({"test_a": 7, "test_b": 5}, main, [entry(case="gone", count=2), entry(case="old", count=3)], {}, main_titles={"test_a": ["gone"]})
    add("floors judge: of two entries only the live one counts: down 2 is green, down 5 (the inert 3 added) is red",
        run({"test_a": 8, "test_b": 5}, main, [entry(case="gone", count=2), entry(case="old", count=3)], {}, main_titles={"test_a": ["gone"]})[0] == 0 and code == 1)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles=None)
    ok = code == 1 and "the titles main runs cannot be read" in said
    add("floors judge: a --main-titles that is not there is red" + ("" if ok else " (%s)" % said.strip()[:90]), ok)
    code, said = run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles="{not json")
    add("floors judge: a --main-titles that cannot be read is red, and so is one that is not an object", code == 1 and "the titles main runs cannot be read" in said
        and run({"test_a": 8, "test_b": 5}, main, live, {}, main_titles="[]")[0] == 1)
    code, said = run({"test_a": 10, "test_b": 5}, main, [], {}, main_titles=None)
    add("floors judge: --main-titles missing is red even when no floor moved", code == 1)
    code, said = run({"test_a": 10, "test_b": 5}, None, None, {}, main_exists=False, main_titles=None)
    add("floors judge: ... the one exception: main without a floors.json is only said, whatever --main-titles is", code == 0 and "main has no floors.json yet" in said)
    done = subprocess.run([sys.executable, str(JUDGE), "check", "--branch", "b", "--main", "m", "--retired", "r", "--titles", "t"], capture_output=True, text=True)
    add("floors judge: --main-titles is a required argument (usage error, exit 2)", done.returncode == 2 and "--main-titles" in done.stderr)

    # ------------------------------------------------------------------------------------- an entry enters main before the removal: pending while main runs the case
    pending = [entry(case="gone", count=2)]
    code, said = run({"test_a": 10, "test_b": 5}, main, pending, {"test_a": ["gone", "other"]}, main_titles={"test_a": ["gone", "other"]})
    add("floors judge: A PENDING ENTRY DOES NOT BLOCK ANOTHER BRANCH: main runs the case and so does the branch, no floor moved: green (%s)" % said.strip()[:80], code == 0 and said.startswith("OK"))
    two = [entry(case="gone", count=2), entry(case="later", count=3)]
    code, said = run({"test_a": 8, "test_b": 5}, main, two, {"test_a": ["later", "other"]}, main_titles={"test_a": ["gone", "later", "other"]})
    add("floors judge: A BRANCH THAT REMOVES THE CASE OF ONE PENDING ENTRY IS GREEN while another pending entry's case, still run by main and by the branch, stays: down 2 is its entry's count, and down 3 (the entry of the case the branch still runs) is red (%s)"
        % said.strip()[:60], code == 0 and said.startswith("OK")
        and run({"test_a": 7, "test_b": 5}, main, two, {"test_a": ["later", "other"]}, main_titles={"test_a": ["gone", "later", "other"]})[0] == 1)
    code, said = run({"test_a": 8, "test_b": 5}, main, [entry(case="old", count=3), entry(case="gone", count=2)], {"test_a": ["old", "other"]}, main_titles={"test_a": ["gone", "other"]})
    add("floors judge: A RETIRED CASE THAT CAME BACK IS RED: the entry is inert (main no longer runs the case), the branch runs it, and only that is said (the pending entry's drop of 2 is fine) (%s)"
        % said.strip()[:60], code == 1 and said.count("FAIL") == 1 and "came back" in said and "'old'" in said and "went from" not in said)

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
    add("test_ci.py: A PENDING ENTRY KEEPS MAIN'S test_ci.py GREEN: it has no case that refuses a case an entry retires (the entry enters main before the removal; the judge, which has main's titles and the branch's, is the only one that tells a retired case that came back)",
        "read_retired" not in ci and "retires is still run" not in ci and "retired-cases.json" not in re.sub(r"#[^\n]*", "", ci)
        and fj.check({"test_a": 10}, {"test_a": 10}, [entry(case="gone")], {"test_a": ["gone", "other"]}, {"test_a": ["gone", "other"]}) == [])
    retired, problems = fj.read_retired(HERE / "retired-cases.json")
    add("retired-cases.json: valid entries of the form {module, case, count, reason, decided_by, date}; the re-launch's are there, 'feature removed (re-launch)' decided by pm",
        not problems and len(retired) > 0 and any(e["reason"] == "feature removed (re-launch)" and e["decided_by"] == "pm" for e in retired)
        and {"test_release_builder", "test_release_checks"} <= {e["module"] for e in retired} and len({(e["module"], e["case"]) for e in retired}) == len(retired))

    # ---------------------------------------------------------------------------------------------------------- checks.yml
    import yaml
    all_jobs = yaml.safe_load((ROOT / ".github" / "workflows" / "checks.yml").read_text(encoding="utf-8"))["jobs"]
    tree, titles_job, floors_job = all_jobs["tree"], all_jobs.get("main-titles", {}), all_jobs.get("floors", {})
    steps = tree["steps"]
    names = [s.get("name") for s in steps]
    plan = next((s for s in steps if s.get("name") == "The plan's own tests"), {})
    keep_plan = next((s for s in steps if s.get("name") == "The plan's titles and floors, for the floors judge"), {})
    keep_plan_up = next((s for s in steps if str(s.get("uses", "")).startswith("actions/upload-artifact") and (s.get("with") or {}).get("name") == "plan-titles"), {})
    fsteps = floors_job.get("steps", [])
    judge = next((s for s in fsteps if str(s.get("name", "")).startswith("The floors of the plan's own tests")), {})
    jrun = judge.get("run", "")
    tsteps = titles_job.get("steps", [])
    titles_step = next((s for s in tsteps if s.get("name") == "The titles main's test_ci.py runs, from main's own tree"), {})
    trun = titles_step.get("run", "")

    def whole_main_checkout(job_steps, later_step):
        """The checkout of this repository at main, whole (main's tree is materialized from it, the judge is read from it), a step of its own that comes before `later_step`."""
        found = next((s for s in job_steps if (s.get("with") or {}).get("path") == ".series-main"), {})
        return (found.get("uses", "").startswith("actions/checkout") and found["with"].get("ref") == "${{ needs.core-ref.outputs.series_main }}" and "github.repository" in found["with"].get("repository", "")
                and "sparse-checkout" not in found["with"] and "continue-on-error" not in found and "if" not in found and job_steps.index(found) < job_steps.index(later_step))

    add("checks: the floors are held to main's in the jobs `main-titles` and `floors`: each has a checkout of this repository at main (whole: main's tree is materialized from it), a failed checkout is a failed job",
        whole_main_checkout(tsteps, titles_step) and whole_main_checkout(fsteps, judge) and "core-ref" in titles_job.get("needs", []) and "core-ref" in floors_job.get("needs", []))
    add("checks: test_ci.py writes the titles it runs (--titles) in the step of the plan's own tests, and the judge comes after it: the job `floors` needs `tree`, which keeps the titles and the floors file it judged",
        "python3 scripts/ci/test_ci.py --titles \"$RUNNER_TEMP/titles.json\"" in plan.get("run", "") and bool(judge) and "tree" in floors_job.get("needs", [])
        and steps.index(plan) < steps.index(keep_plan) < steps.index(keep_plan_up)
        and 'cp "$RUNNER_TEMP/titles.json" scripts/ci/floors.json "$RUNNER_TEMP/plan-titles-out/"' in keep_plan.get("run", "") and "continue-on-error" not in keep_plan and "if" not in keep_plan)
    add("checks: the judge is main's, and so are the floors and the entries it compares with; the branch's own floors.json (the one `tree` kept) is the other side; the step binds",
        "python3 .series-main/platform/ci/src/scripts/ci/floors_judge.py check" in jrun and '--main-titles "$RUNNER_TEMP/main/main-titles.json"' in jrun and "--main .series-main/platform/ci/src/scripts/ci/floors.json" in jrun
        and "--retired .series-main/platform/ci/src/scripts/ci/retired-cases.json" in jrun and '--branch "$RUNNER_TEMP/plan/floors.json"' in jrun and '--titles "$RUNNER_TEMP/plan/titles.json"' in jrun
        and "continue-on-error" not in judge and "if" not in judge and "|| true" not in jrun and judge.get("shell") == "bash" and jrun.count("floors_judge.py check") == jrun.count(".series-main/platform/ci/src/scripts/ci/floors_judge.py check") == 1
        and "materialize" not in jrun)
    add("checks: MAIN'S TITLES come from main's own test_ci.py, run from main's own tree (main's series materialized, `.series` beside it), after the missing-floors exit; the step binds, so a failure is a red job; "
        "the job `floors` needs it and reads the file it keeps, non-empty, before the judge",
        "python3 .series-main/tools/engine.py materialize --into \"$RUNNER_TEMP/tree-main\"" in trun
        and "(cd \"$RUNNER_TEMP/tree-main\" && python3 \"$RUNNER_TEMP/tree-main/scripts/ci/test_ci.py\" --titles \"$RUNNER_TEMP/main-titles-out/main-titles.json\")" in trun
        and 'test -s "$RUNNER_TEMP/main-titles-out/main-titles.json"' in trun and "ln -s \"$GITHUB_WORKSPACE/.series-main\" \"$RUNNER_TEMP/tree-main/.series\"" in trun
        and trun.index("exit 0") < trun.index("engine.py materialize") < trun.index("/test_ci.py") < trun.index('test -s "$RUNNER_TEMP/main-titles-out/main-titles.json"')
        and "|| true" not in trun and "set +e" not in trun and titles_step.get("shell") == "bash" and "continue-on-error" not in titles_step and "if" not in titles_step
        and "main-titles" in floors_job.get("needs", []) and 'test -s "$RUNNER_TEMP/main/main-titles.json"' in jrun and jrun.index("exit 0") < jrun.index('test -s "$RUNNER_TEMP/main/main-titles.json"') < jrun.index("floors_judge.py check"))
    add("checks: a main without floors.json is said and the judge's step goes on (the first merge ends this), and nothing else falls back: the judge is never the branch's copy",
        '[ ! -f .series-main/platform/ci/src/scripts/ci/floors.json ]' in jrun and "the first merge ends this" in jrun and "exit 0" in jrun
        and jrun.index("exit 0") < jrun.index("floors_judge.py check") and "cp " not in jrun
        and '[ ! -f .series-main/platform/ci/src/scripts/ci/floors.json ]' in trun and "no-floors.txt" in trun)

    # ---------------------------------------------------------------------------------------------------------- the move: the same checks, the same floors, the same titles
    # The step names of the job `tree` as they were (cabfaf5316e), with None for a step that has only `uses`. The floors check moved out of `tree` (its checkout of main and its step), and the three
    # steps that hand its inputs to the job `floors` came in; nothing else of `tree` changed.
    tree_before = [
        "The series (this repository, this commit)", None, "The wheelhouse of the run's py-deps-tools job", "The closed directories of the series",
        "The source tree, the Mozilla tag with our series applied (tools/engine.py)", "Our python tests of the tree, as junit", "The junit holds a test that ran",
        "The tree's juggler/ is the union of the series' <folder>/src/juggler, file for file and byte for byte",
        "The series on main (the floors, the entries that retire cases, and the judge of both)", "The plan's own tests",
        "Keep the junit (the part of this job, junitpart-py-checks)", "Keep the junit (the part of this job, junitpart-py-checks) (second attempt)",
        "The floors of the plan's own tests are not lower than main's, but by an entry of main's list whose case main still runs",
        "Check asset names match the version this tree builds", "Check the declared upstream source matches the version this tree builds",
        "Our sources and our build files - the text checks", "Juggler's tests without a browser", "The wrapper's list of required suites has a leg in the gate for each",
        "Every suite of the list has its legs in gate.yml", "The release scripts refuse what they must", "Keep the junit of Juggler's tests",
        "Keep the junit of Juggler's tests (second attempt)"]
    moved = {"The series on main (the floors, the entries that retire cases, and the judge of both)",
             "The floors of the plan's own tests are not lower than main's, but by an entry of main's list whose case main still runs"}
    came = {"The plan's titles and floors, for the floors judge", "Keep the plan's titles and floors (for the job floors)", "Keep the plan's titles and floors (for the job floors) (second attempt)"}
    judge_args = [a for a in jrun.split("floors_judge.py check", 1)[-1].split() if a.startswith("--")]
    add("checks: TITLES AND FLOORS ARE THE SAME BEFORE AND AFTER THE MOVE: no step of the job `tree` is gone but the two that moved to `floors`/`main-titles` (the checkout of main and the judge step), the three that came are the hand-over of "
        "the judge's inputs, the judge has the five arguments it had, and each job that reads a file reads what the other kept by its artifact's name",
        [n for n in names if n not in came] == [n for n in tree_before if n not in moved] and sum(1 for n in names if n in came) == 3
        and judge_args == ["--branch", "--main", "--retired", "--titles", "--main-titles"]
        and (next((s for s in fsteps if (s.get("with") or {}).get("name") == "plan-titles"), {}).get("uses", "")).startswith("actions/download-artifact")
        and (next((s for s in fsteps if (s.get("with") or {}).get("name") == "main-titles"), {}).get("uses", "")).startswith("actions/download-artifact")
        and (keep_plan_up.get("with") or {}).get("path") == "${{ runner.temp }}/plan-titles-out"
        and any((s.get("with") or {}).get("name") == "main-titles" and str(s.get("uses", "")).startswith("actions/upload-artifact") for s in tsteps))
    add("checks: the job `main-titles` starts with `tree` (it needs the wheelhouse and the core-ref, as `tree` does, and not `tree`), on the same runner and with the same Python and wheelhouse, installed offline by hash, "
        "and it reads no closed directory and no secret (main's tree is not this run's engine)",
        titles_job.get("needs") == tree["needs"] == ["py-deps-tools", "core-ref"] and titles_job.get("runs-on") == tree["runs-on"] and titles_job.get("timeout-minutes") == tree["timeout-minutes"]
        and any((s.get("with") or {}).get("name") == "py-deps-tools-checks-linux" for s in tsteps)
        and any('--no-index --find-links "$RUNNER_TEMP/py-deps" --require-hashes -r "$RUNNER_TEMP/py-deps/lock.txt"' in str(s.get("run", "")) for s in tsteps)
        and "--closed" not in trun and "fetch_closed" not in json.dumps(titles_job) and "secrets." not in json.dumps(titles_job) and "secrets." not in json.dumps(floors_job)
        and any((s.get("with") or {}).get("python-version") == "3.12" for s in tsteps))
    return out


# The regression rows of tools/regressions.json name these (pytest from the series' root runs them; test_ci.py runs cases() above):
def _the_case(start: str) -> None:
    found = [(name, ok) for name, ok in cases() if name.startswith(start)]
    assert len(found) == 1 and found[0][1], "the case %r: %r" % (start, found)


def test_a_pending_entry_does_not_block_another_branch():
    """The floors judge refused any branch that ran the case an entry retires, even while main ran it too: a retirement that entered main before its removal blocked every other branch."""
    _the_case("floors judge: A PENDING ENTRY DOES NOT BLOCK ANOTHER BRANCH")


def test_a_branch_that_removes_the_case_of_a_pending_entry_is_green():
    """The branch that removes one case, with its entry pending on main, was red when another pending entry's case was still run by it."""
    _the_case("floors judge: A BRANCH THAT REMOVES THE CASE OF ONE PENDING ENTRY IS GREEN")


def test_a_retired_case_that_came_back_is_red():
    """An inert entry (main no longer runs the case) whose case the branch runs is said as a case that came back, and nothing else is said of the pending entries beside it."""
    _the_case("floors judge: A RETIRED CASE THAT CAME BACK IS RED")


def test_a_pending_entry_keeps_mains_test_ci_green():
    """test_ci.py had a case that was red for any entry whose case it still ran: the first cycle of a retirement (entry first, removal after) made main's own test_ci.py red."""
    _the_case("test_ci.py: A PENDING ENTRY KEEPS MAIN'S test_ci.py GREEN")


def test_titles_and_floors_are_the_same_before_and_after_the_move():
    """The floors check took 364 s of the 15 minutes of the job `tree` (a second tree, main's, materialized and its test_ci.py run after the rest): it is now the jobs `main-titles` (beside `tree`) and
    `floors` (after both), with the same judge, the same five arguments, the same floors file and titles, and no other step of `tree` gone."""
    _the_case("checks: TITLES AND FLOORS ARE THE SAME BEFORE AND AFTER THE MOVE")


def test_main_titles_start_with_tree_and_read_no_closed_directory():
    """The job `main-titles` must not wait for `tree` (the whole point of the move) and must be what the step was: the same runner, Python and wheelhouse, and no closed directory or secret."""
    _the_case("checks: the job `main-titles` starts with `tree`")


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
