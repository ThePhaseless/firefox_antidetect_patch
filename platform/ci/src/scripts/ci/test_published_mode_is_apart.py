"""The published mode of the reusable workflows leaves a candidate's run exactly as it was (decision ci-09; the design of published-gate.yml).

published-gate.yml (the proof on an engine that is already published) runs gate.yml, xpcshell.yml and hook-tests-judge.yml with inputs that a candidate never sets:
`release_tag` and `base_tag` (gate.yml, xpcshell.yml) and `series_ref` (hook-tests-judge.yml). A candidate's run must not change by a character of meaning, so the rule is
mechanical and is held here for the four workflows that a candidate's gate runs (gate.yml, xpcshell.yml, package-ab.yml, hook-tests-judge.yml):

  1. a step that is only for the published mode has `if: inputs.<new> != ''` and nothing else reads the new input in a step that both modes run;
  2. a step that is only for the candidate keeps its text and only adds `inputs.<new> == ''` to its condition: its condition without that clause is the one it had
     (PREVIOUS below; no step of these files had a condition when the published mode was added, and the one that is taken apart keeps its text in two steps);
  3. no other text of a job names the new inputs; the only places are the steps of 1 and 2 and the `with:` of the jobs that call another workflow (CALLS below);
  4. with every new input empty, a step of 1 does not run, a step of 2 runs as before, and each `with:` of a call evaluates to what it was (the added keys, to the
     default of the called workflow's input); with the input set, the two kinds swap;
  5. the new inputs are strings that default to '' and are never required.
  6. only published-gate.yml sets them: no other workflow that calls gate.yml or xpcshell.yml passes `release_tag` or `base_tag` (gate.yml hands xpcshell.yml its own
     two inputs as they came), and gate.yml has callers besides published-gate.yml, so a candidate's gate always runs with them empty.

Run: python scripts/ci/test_published_mode_is_apart.py (or pytest). Cases for scripts/ci/test_ci.py: cases().
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"

import gh_expr  # noqa: E402
import py_junit  # noqa: E402
import test_every_download_of_the_gate_has_a_limit_and_a_second_try as download_rule  # noqa: E402
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402

# the new inputs of each workflow
NEW_INPUTS = {
    "gate.yml": ("release_tag", "base_tag"),
    "xpcshell.yml": ("release_tag", "base_tag"),
    "package-ab.yml": (),
    "hook-tests-judge.yml": ("series_ref",),
}
# the input whose emptiness says "a candidate" in each file
MODE = {"gate.yml": "release_tag", "xpcshell.yml": "release_tag", "package-ab.yml": None, "hook-tests-judge.yml": "series_ref"}
# the steps that are only for the candidate: the condition each had before the published mode (None - none), by job and name
PREVIOUS = {
    "gate.yml": {
        "gate": {
            "Download asset": None,
            "The series commit the build recorded": None,
            "The series commit of the binary (this run's own is proved equal to the pushed commit)": None,
            "Checkout the series at the binary's commit (the tests of the declared security state live in it)": None,
            "The seal of the binary": None,
        },
        "wrapper-e2e": {"Download asset": None, "Seal of the binary under test": None},
    },
    "xpcshell.yml": {"prefs": {"Checkout the series (the resolver and the declared rows)": None, "The latest published engine": None}},
    "hook-tests-judge.yml": {"judge": {"The series (this repository, this commit), with the list of named tests": None,
                                       "The series at this commit (its history, for the rows that are due)": None}},
}
# the three mains a run pins once (scripts/ci/main_pins.py): the gate hands them to every workflow it calls, as they came, in a candidate's run and in the published mode alike
PINS = {"series_main": "${{ inputs.series_main }}", "core_main": "${{ inputs.core_main }}", "wrapper_main": "${{ inputs.wrapper_main }}"}
# the jobs that call a workflow and the `with:` they pass: key -> (what the candidate passed before, or None for a key the published mode added)
CALLS = {
    "gate.yml": {
        "xpcshell": {"build_run_id": "${{ inputs.build_run_id }}", "wrapper_ref": "${{ inputs.wrapper_ref }}", **PINS, "published_tag": None, "release_tag": None, "base_tag": None},
        "package-ab": {"build_run_id": "${{ inputs.build_run_id }}", **PINS, "published_tag": "${{ inputs.published_tag }}"},
    },
}
# the jobs added to pin the mains of a run that no caller pinned (a push to latitude/*-oracles, a dispatch): their steps are the pin and nothing the published mode reads
PIN_JOBS = {"xpcshell.yml": {"mains": 2}, "package-ab.yml": {"mains": 2}}
# the steps of each job before the published mode (dd524fc729, the last export of main before it): a step that is added is a published-only step (`!= ''`), or the candidate half
# of a step that had to be split in two (ADDED_FOR_THE_CANDIDATE), and nothing else; a published-only step that lost its condition would be one more step here
STEPS_BEFORE = {
    "gate.yml": {"playwright-firefox": 4, "gate": 31, "wrapper-e2e": 48, "wrapper-e2e-complete": 5, "host-gate": 5},
    "xpcshell.yml": {"xpcshell": 24, "junit": 2, "prefs": 15},
    "package-ab.yml": {"package-ab": 16},
    "hook-tests-judge.yml": {"judge": 17},
}
# gate: the `invisible_core seal` line, which sat at the end of the step that installs the core under test (see the file). wrapper-e2e-complete: the four steps of the verdict
# of the network oracle that runs in parts (two downloads, the join, what it kept), and the four of the suite that runs in parts (its download, the code that joins,
# the judgement over the parts, what it keeps as the result of the suite), and the two of the host oracle that runs in parts on Linux (its download, the join), and the two of the coherence bench on every value (its download, the judge), which run in both modes
# wrapper-e2e: the step that prints what the program of GitHub wrote about renewing the job of a dual-stack leg, which runs in both modes (the same step as the wrapper's e2e.yml), and the wheel of the core under test for the rows of the Linux distributions
# wrapper-e2e also: the two steps of the wrapper.e2e.doh legs (the telemetry host)
ADDED_FOR_THE_CANDIDATE = {"gate.yml": {"gate": 1, "wrapper-e2e": 4, "wrapper-e2e-complete": 12}}
CALLED = {("gate.yml", "xpcshell"): "xpcshell.yml", ("gate.yml", "package-ab"): "package-ab.yml"}


def load(name: str) -> dict:
    import yaml
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def names(thing, inputs) -> bool:
    text = json.dumps(thing, default=str)
    return any(re.search(r"inputs\.%s\b" % re.escape(i), text) for i in inputs)


def steps_of(doc):
    for job_id, job in doc["jobs"].items():
        for step in job.get("steps") or []:
            yield job_id, step


def context(file, mode_value, **inputs):
    given = {"build_run_id": "123", "published_tag": "", "wrapper_ref": "w", "core_ref": "c", "seal_tag": "t", "release_tag": "", "base_tag": "", "series_ref": ""}
    given.update(inputs)
    if MODE[file]:
        given[MODE[file]] = mode_value
    return {"inputs": given, "github": {"event_name": "workflow_dispatch", "run_id": "9", "workflow": "x"}, "env": {}, "matrix": {"leg": "linux-x86_64"}}


def kinds(file):
    """(published-only steps, candidate-only steps, others that name a new input) as (job, step) lists."""
    mode = MODE[file]
    published, candidate, wrong = [], [], []
    for job_id, step in steps_of(load(file)):
        if file == "gate.yml" and download_rule.is_second_attempt(step):
            continue  # it runs only when its first attempt, judged here, ran and failed (test_every_download_of_the_gate_has_a_limit_and_a_second_try.py)
        cond = gh_expr.bare(step.get("if", "")) if "if" in step else ""
        if mode and cond == "inputs.%s != ''" % mode:
            published.append((job_id, step))
        elif mode and re.match(r"inputs\.%s == ''( &&|$)" % mode, cond):
            candidate.append((job_id, step))
        elif names(step, NEW_INPUTS[file]):
            wrong.append((job_id, step.get("name")))
    return published, candidate, wrong


def test_the_new_inputs_are_strings_that_default_to_empty_and_are_never_required():
    for file, inputs in NEW_INPUTS.items():
        declared = (load(file).get(True) or {})["workflow_call"]["inputs"]
        for name in inputs:
            assert name in declared, (file, name)
            assert declared[name].get("type") == "string" and declared[name].get("default") == "" and not declared[name].get("required"), (file, name, declared[name])
        # and nothing else was added: a workflow without new inputs has its inputs as they were
    assert set((load("package-ab.yml").get(True) or {})["workflow_call"]["inputs"]) >= {"build_run_id", "published_tag", "candidate_tag"}
    assert not names(load("package-ab.yml"), ("release_tag", "base_tag", "series_ref")), "package-ab.yml has no published mode of its own: it is called with the engines it compares"


def test_a_step_that_reads_a_new_input_is_a_published_only_step_or_a_candidate_only_step_and_nothing_else_does():
    for file in NEW_INPUTS:
        wrong = kinds(file)[2]
        assert wrong == [], "%s: a step names a new input and is neither published-only (`if: inputs.<x> != ''`) nor candidate-only (`if: inputs.<x> == ''`): %s" % (file, wrong)


def test_a_candidate_only_step_keeps_its_text_and_only_adds_the_clause_to_its_condition():
    for file in NEW_INPUTS:
        mode = MODE[file]
        previous = PREVIOUS.get(file, {})
        found = {}
        for job_id, step in kinds(file)[1]:
            cond = gh_expr.bare(step["if"])
            clause = "inputs.%s == ''" % mode
            rest = None if cond == clause else cond[len(clause + " && "):]
            found.setdefault(job_id, {})[step["name"]] = rest
            # the clause is in the condition and nowhere else of the step (an env, a with or a run that read it would be a second reading)
            others = {k: v for k, v in step.items() if k != "if"}
            assert not names(others, NEW_INPUTS[file]), (file, job_id, step["name"], "a candidate-only step reads a new input beside its condition")
        assert found == previous, "%s: the candidate-only steps are not the ones declared (PREVIOUS): %s" % (file, found)


def test_no_text_of_a_job_names_a_new_input_but_its_published_and_candidate_steps_and_the_with_of_a_call():
    for file, inputs in NEW_INPUTS.items():
        calls = CALLS.get(file, {})
        for job_id, job in load(file)["jobs"].items():
            rest = {k: v for k, v in job.items() if k != "steps"}
            if job_id in calls:
                # a call: only its `with:` may name them, and only the keys declared
                assert set(job["with"]) == set(calls[job_id]), (file, job_id, sorted(job["with"]))
                rest = {k: v for k, v in rest.items() if k != "with"}
            assert not names(rest, inputs), "%s / %s names a new input outside its steps" % (file, job_id)
    # the called workflows keep the keys they had: a key named in CALLS with a value is passed as it was, and a key the published mode added is an input of the callee
    for (file, job_id), callee in CALLED.items():
        declared = (load(callee).get(True) or {})["workflow_call"]["inputs"]
        for key, was in CALLS[file][job_id].items():
            assert key in declared, (file, job_id, key, "the called workflow has no such input")
            if was is None:
                assert declared[key].get("default") == "" and not declared[key].get("required"), (callee, key, "an added key must default to ''")


def test_with_every_new_input_empty_the_published_steps_do_not_run_and_the_candidate_steps_run_as_before():
    for file in NEW_INPUTS:
        published, candidate, _ = kinds(file)
        if not MODE[file]:
            assert published == [] and candidate == [], file
            continue
        assert published and candidate, file
        for mode_value, runs_published in (("", False), ("firefox-9" if MODE[file] == "release_tag" else "c" * 40, True)):
            ctx = context(file, mode_value, base_tag="firefox-8")
            for job_id, step in published:
                assert gh_expr.step_runs(step, ctx) is runs_published, (file, job_id, step["name"], mode_value)
            for job_id, step in candidate:
                assert gh_expr.step_runs(step, ctx) is (not runs_published), (file, job_id, step["name"], mode_value)
        # the published steps come as twins: a published-only step has no candidate step of its own name, and every candidate step that a twin replaces is a step above
        assert len(published) >= len(candidate) - 1, file


def test_the_with_of_each_call_is_what_it_was_with_the_new_inputs_empty():
    for file, calls in CALLS.items():
        jobs = load(file)["jobs"]
        for job_id, was in calls.items():
            callee = (load(CALLED[(file, job_id)]).get(True) or {})["workflow_call"]["inputs"]
            for published_tag in ("", "firefox-9"):
                ctx = context(file, "", published_tag=published_tag)
                for key, expression in was.items():
                    now = gh_expr.render(jobs[job_id]["with"][key], ctx)
                    if expression is None:
                        assert now == callee[key].get("default", ""), (file, job_id, key, now, "an added key is the called workflow's own default when the new inputs are empty")
                    else:
                        assert now == gh_expr.render(expression, ctx), (file, job_id, key, now)
            # and with the release set, the release is what the engine legs test and base_tag what package-ab compares with
            ctx = context(file, "firefox-74", base_tag="firefox-73")
            if job_id == "xpcshell":
                assert [gh_expr.render(jobs[job_id]["with"][k], ctx) for k in ("published_tag", "release_tag", "base_tag")] == ["firefox-74", "firefox-74", "firefox-73"]
            if job_id == "package-ab":
                assert gh_expr.render(jobs[job_id]["with"]["published_tag"], ctx) == "firefox-73"


def test_every_step_that_was_added_is_a_published_only_step_or_the_declared_half_of_a_split_one():
    for file, before in STEPS_BEFORE.items():
        doc = load(file)
        published = kinds(file)[0]
        # the second attempt of an upload is not a step of its own: it comes with its first attempt, which is the step counted (and test_every_upload_is_tried_a_second_time.py holds the pair)
        assert upload_rule.problems(file, doc) == [], file
        if file == "gate.yml":
            assert download_rule.problems(doc) == [], file
        for job_id, job in doc["jobs"].items():
            if not job.get("steps"):
                assert job_id not in before, (file, job_id)
                continue
            if job_id in PIN_JOBS.get(file, {}):
                assert len(job["steps"]) == PIN_JOBS[file][job_id] and "main_pins.py" in str(job["steps"]), (file, job_id, "the job that pins the mains is a checkout and the pin")
                continue
            here = len([1 for j, _ in published if j == job_id])
            added = ADDED_FOR_THE_CANDIDATE.get(file, {}).get(job_id, 0)
            counted = len([s for s in job["steps"] if not upload_rule.is_second_attempt(s) and not (file == "gate.yml" and download_rule.is_second_attempt(s))])
            assert counted - here - added == before.get(job_id), "%s / %s has %d steps (without the second attempts), %d published-only, %d split; it had %s" % (file, job_id, counted, here, added, before.get(job_id))


def test_the_published_twin_of_a_step_is_beside_it_and_has_its_own_step_id():
    # GitHub refuses two steps of a job with one id, even when each has an `if`: a twin that the candidate step's later steps read through its id has its own
    for file in NEW_INPUTS:
        for job_id, job in load(file)["jobs"].items():
            ids = [s["id"] for s in job.get("steps") or [] if "id" in s]
            assert len(ids) == len(set(ids)), (file, job_id, ids)


#: the workflow that runs the published mode, the only one that sets its inputs
PUBLISHED_CALLER = "published-gate.yml"


def test_only_published_gate_sets_the_published_mode_of_the_gate_every_other_caller_leaves_it_empty():
    """A candidate's xpcshell leg never takes a published tag because no caller but published-gate.yml gives gate.yml a `release_tag` or a `base_tag`, and gate.yml hands
    xpcshell.yml only its own two inputs as they came: read here from every workflow that calls either, so a caller that starts passing one is red, by file and key."""
    import yaml
    callers, wrong = [], []
    for path in sorted(WORKFLOWS.glob("*.yml")):
        doc = yaml.safe_load(path.read_text(encoding="utf-8")) or {}
        for job_id, job in (doc.get("jobs") or {}).items():
            target = str((job or {}).get("uses", "")).rsplit("/", 1)[-1]
            if str((job or {}).get("uses", "")) not in ("./.github/workflows/gate.yml", "./.github/workflows/xpcshell.yml"):
                continue
            given = (job.get("with") or {})
            if target == "gate.yml" and path.name != PUBLISHED_CALLER:
                callers.append("%s / %s" % (path.name, job_id))
            for key in ("release_tag", "base_tag"):
                if key not in given or path.name == PUBLISHED_CALLER:
                    continue
                if path.name == "gate.yml" and target == "xpcshell.yml" and given[key] == "${{ inputs.%s }}" % key:
                    continue
                wrong.append("%s, job %s, passes %s: %r to %s" % (path.name, job_id, key, given[key], target))
    assert not wrong, "only %s sets the published mode; these callers set it too, and a candidate's gate would take a published tag: %s" % (PUBLISHED_CALLER, "; ".join(wrong))
    assert callers, "gate.yml has no caller besides %s: the candidate's gate that this file keeps apart from the published mode is not found" % PUBLISHED_CALLER


def cases() -> list:
    return py_junit.cases_of(globals(), "published mode is apart: ")


if __name__ == "__main__":
    bad = [c for c in cases() if not c[1]]
    for c in cases():
        print(("ok   " if c[1] else "RED  ") + c[0])
    sys.exit(1 if bad else 0)
