"""port-07, port-09, mirror-01: the steps that keep the series portable stay in checks.yml, unconditioned, and `engine.py check` reads the copies."""
import copy
import inspect

import pytest
import yaml

import engine
from engine import ROOT

WORKFLOW = ROOT / ".github" / "workflows" / "checks.yml"
# Every check of its job runs after a red one (scripts/ci/test_workflow_steps_bind.py): the `if` asks only for what the step reads.
AFTER_A_RED = "!cancelled() && steps.packages.outcome == 'success'"
CANDIDATE = "${{ %s && contains(github.workflow_ref, '/release.yml@') }}" % AFTER_A_RED
# (job, command, the condition the step has)
STEPS = [("rules", "python tools/engine.py deferred", CANDIDATE),
         ("rules", "python tools/engine.py check", "${{ %s }}" % AFTER_A_RED),
         ("port-dry", 'python tools/engine.py port-dry --source "$RUNNER_TEMP/port-dry.git"', None)]
# (job, id) of the step whose outcome the conditions above read: skipped or passed, the checks are skipped and the job stays green
GIVERS = [("rules", "packages")]


def _doc():
    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


def _steps(doc, job, command):
    # the whole command and nothing after it: `|| true` or a flag such as `--write` is another command
    return [s for s in doc["jobs"].get(job, {}).get("steps", []) if str(s.get("run", "")).strip() == command]


def problems(doc) -> list:
    out = []
    for name, command, condition in STEPS:
        job, found = doc["jobs"].get(name, {}), _steps(doc, name, command)
        if len(found) != 1:
            out.append("%s: not one step runs `%s`" % (name, command))
            continue
        if found[0].get("if") != condition or "if" in job:
            out.append("%s: `%s` has another condition" % (name, command))
        if found[0].get("continue-on-error") or job.get("continue-on-error"):
            out.append("%s: `%s` can fail and pass" % (name, command))
    for name, ident in GIVERS:
        found = [s for s in doc["jobs"].get(name, {}).get("steps", []) if s.get("id") == ident]
        if len(found) != 1 or "if" in found[0] or found[0].get("continue-on-error"):
            out.append("%s: the step `%s` is not one step that always runs and fails the job" % (name, ident))
    return out


def test_the_portability_steps_are_in_the_workflow():
    assert problems(_doc()) == []


@pytest.mark.parametrize("name, command, condition", STEPS)
def test_a_step_taken_out_skipped_or_passed_is_red(name, command, condition):
    for change in (lambda job, step: job["steps"].remove(step), lambda job, step: step.__setitem__("if", "false"),
                   lambda job, step: step.__setitem__("continue-on-error", True),
                   lambda job, step: step.__setitem__("run", command + " || true"), lambda job, step: step.__setitem__("run", command + " --write"),
                   lambda job, step: job.__setitem__("if", "false"), lambda job, step: job.__setitem__("continue-on-error", True)):
        doc = copy.deepcopy(_doc())
        change(doc["jobs"][name], _steps(doc, name, command)[0])
        assert any(command in problem for problem in problems(doc))


@pytest.mark.parametrize("name, ident", GIVERS)
def test_a_giving_step_taken_out_doubled_skipped_or_passed_is_red(name, ident):
    for change in (lambda steps, step: steps.remove(step), lambda steps, step: steps.append(dict(step)),
                   lambda steps, step: step.__setitem__("if", False), lambda steps, step: step.__setitem__("continue-on-error", True)):
        doc = copy.deepcopy(_doc())
        steps = doc["jobs"][name]["steps"]
        change(steps, next(s for s in steps if s.get("id") == ident))
        assert any("`%s`" % ident in problem for problem in problems(doc))


def _check_reads_the_copies(source: str) -> bool:
    return "copies.undeclared(ROOT, series_folders())" in source


def test_engine_check_reads_the_copies():
    source = inspect.getsource(engine.check)
    assert _check_reads_the_copies(source)
    assert not _check_reads_the_copies(source.replace("copies.undeclared", "nothing"))
