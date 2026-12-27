"""The round of a pull request runs `engine.py hook-locals`, and the verdict of the round waits for it (hook-02 point 3, C16 and C17).

`export` runs no test and no check. `check` reads only the lines a hunk shows; the whole function of Mozilla's file at the tag is read by `hook-locals
--source` alone, so a hook that passes a local of that function is found by a step of the job `rebuilds` of checks.yml, which runs it on the tree the series
makes. That step has to be there, it has to be able to fail the round, and the round's verdict (the job `gate` of series.yml, which needs the call of
checks.yml) has to wait for the job that holds it. Candidate 49151618710 (job 151201201783) was the first to refuse such a hook, after an export that had not run it.

The workflows are read as YAML, by their keys. `problems` says what is wrong with a pair (checks.yml, series.yml); the real files give none, and a checks.yml
without the step, a step that cannot fail the round, a gate that does not wait for the call of checks.yml, and a call that is not checks.yml each give one.

    python -m pytest -q tools/tests/test_the_round_runs_hook_locals_and_the_verdict_waits_for_it.py
"""
import copy
from pathlib import Path

import pytest
import yaml

ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = ROOT / ".github" / "workflows"
COMMAND = "engine.py hook-locals"
JOB = "rebuilds"
VERDICT = "gate"
CALLED = "./.github/workflows/checks.yml"
# Every check of its job runs after a red one (scripts/ci/test_workflow_steps_bind.py): the step's `if` asks only for the tree it reads.
GUARD = "${{ !cancelled() && steps.materialize.outcome == 'success' }}"
# The step whose outcome GUARD reads: skipped or passed, hook-locals is skipped and the job stays green.
GIVER = "materialize"


def load(name):
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def needs_of(job):
    needs = job.get("needs") or []
    return [needs] if isinstance(needs, str) else list(needs)


def waited_for(jobs, start):
    """The jobs `start` waits for, directly or through the jobs it needs."""
    seen, todo = set(), needs_of(jobs[start])
    while todo:
        name = todo.pop()
        if name in seen or name not in jobs:
            continue
        seen.add(name)
        todo += needs_of(jobs[name])
    return seen


def hook_locals_steps(job):
    return [s for s in job.get("steps") or [] if COMMAND in str(s.get("run", ""))]


def problems(checks, series):
    """What is wrong with the round, as sentences; [] when a step of the job `rebuilds` runs hook-locals, nothing can skip or pass it, and the verdict waits for it."""
    out = []
    jobs = checks.get("jobs") or {}
    holders = [name for name, job in jobs.items() if hook_locals_steps(job)]
    job = jobs.get(JOB)
    if job is None or JOB not in holders:
        return ["no step of the job %s of checks.yml runs `%s` (the jobs that do: %s)" % (JOB, COMMAND, ", ".join(holders) or "none")]
    if "if" in job or job.get("continue-on-error"):
        out.append("the job %s can be skipped or passed (an `if`, a `continue-on-error`)" % JOB)
    for step in hook_locals_steps(job):
        if step.get("if") != GUARD or step.get("continue-on-error"):
            out.append("the step of the job %s that runs `%s` can be skipped or passed (an `if`, a `continue-on-error`)" % (JOB, COMMAND))
    givers = [s for s in job.get("steps") or [] if s.get("id") == GIVER]
    if len(givers) != 1 or "if" in givers[0] or givers[0].get("continue-on-error"):
        out.append("the step `%s` of the job %s is not one step that always runs and fails the job" % (GIVER, JOB))
    rounds = series.get("jobs") or {}
    if VERDICT not in rounds:
        return out + ["series.yml has no job %s, the verdict of the round" % VERDICT]
    waited = waited_for(rounds, VERDICT)
    calls = [name for name in waited if rounds[name].get("uses") == CALLED]
    if not calls:
        out.append("the job %s of series.yml does not wait for a job that calls checks.yml, so it does not wait for the job %s" % (VERDICT, JOB))
    for name in calls:
        if "if" in rounds[name] or rounds[name].get("continue-on-error"):
            out.append("the call of checks.yml by the job %s of series.yml can be skipped or passed" % name)
    return out


def test_the_round_of_the_real_series_runs_hook_locals_and_the_verdict_waits_for_it():
    assert problems(load("checks.yml"), load("series.yml")) == []


def test_a_checks_yml_without_the_step_is_refused():
    checks = load("checks.yml")
    job = checks["jobs"][JOB]
    job["steps"] = [s for s in job["steps"] if COMMAND not in str(s.get("run", ""))]
    found = problems(checks, load("series.yml"))
    assert len(found) == 1 and "no step of the job rebuilds" in found[0], found


def test_the_step_in_a_job_the_verdict_does_not_wait_for_is_refused():
    checks, series = load("checks.yml"), load("series.yml")
    series["jobs"]["checks"]["uses"] = "./.github/workflows/another.yml"       # the verdict waits for a call, but not the one that holds the job rebuilds
    found = problems(checks, series)
    assert len(found) == 1 and "does not wait for a job that calls checks.yml" in found[0], found
    series = load("series.yml")
    series["jobs"]["gate"]["needs"] = []
    found = problems(checks, series)
    assert len(found) == 1 and "does not wait for a job that calls checks.yml" in found[0], found


def test_the_step_in_another_job_of_checks_yml_is_not_the_job_rebuilds():
    checks = load("checks.yml")
    job = checks["jobs"][JOB]
    moved = [s for s in job["steps"] if COMMAND in str(s.get("run", ""))]
    job["steps"] = [s for s in job["steps"] if s not in moved]
    checks["jobs"]["rules"]["steps"] += moved
    found = problems(checks, load("series.yml"))
    assert len(found) == 1 and "no step of the job rebuilds" in found[0] and "rules" in found[0], found


@pytest.mark.parametrize("where", ["job", "step"])
@pytest.mark.parametrize("key, value", [("continue-on-error", True), ("if", "always()")])
def test_a_step_or_a_job_that_can_be_passed_or_skipped_is_refused(where, key, value):
    checks = copy.deepcopy(load("checks.yml"))
    job = checks["jobs"][JOB]
    target = job if where == "job" else hook_locals_steps(job)[0]
    target[key] = value
    found = problems(checks, load("series.yml"))
    assert len(found) == 1 and "can be skipped or passed" in found[0], found


@pytest.mark.parametrize("change", [lambda steps, step: steps.remove(step), lambda steps, step: steps.append(dict(step)),
                                    lambda steps, step: step.__setitem__("if", False), lambda steps, step: step.__setitem__("continue-on-error", True)],
                         ids=["out", "twice", "skipped", "passed"])
def test_the_step_that_gives_the_tree_taken_out_doubled_skipped_or_passed_is_refused(change):
    checks = load("checks.yml")
    steps = checks["jobs"][JOB]["steps"]
    change(steps, next(s for s in steps if s.get("id") == GIVER))
    found = problems(checks, load("series.yml"))
    assert len(found) == 1 and "the step `materialize`" in found[0], found


def test_a_call_of_checks_yml_that_can_be_skipped_is_refused():
    series = load("series.yml")
    series["jobs"]["checks"]["if"] = "github.event_name == 'push'"
    found = problems(load("checks.yml"), series)
    assert len(found) == 1 and "the call of checks.yml" in found[0] and "can be skipped or passed" in found[0], found
