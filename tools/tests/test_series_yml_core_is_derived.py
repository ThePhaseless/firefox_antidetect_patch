"""The core checkout of the series' checks (checks.yml, job `rebuilds`, which series.yml calls with
wrapper_ref main and release.yml with the run's own) reads the core the wrapper pins, derived by
the release resolver, never a commit written in the workflow (decision ci-05).

It was a literal sha moved by hand at each port. The job `core-ref` (its step `core`) runs
`release_plan.py --resolve-core-ref --wrapper-ref "$WRAPPER_REF"`, appends its one `core_ref=<ref>`
line to $GITHUB_OUTPUT and gives it as the job's output; the core's wheelhouse (`py-deps-core`, ci-03)
and the checkout of the core in `rebuilds` both take `needs.core-ref.outputs.core_ref`: one core.

    python -m pytest tools/tests
"""
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
CHECKS_YML = ROOT / ".github" / "workflows" / "checks.yml"
SERIES_YML = ROOT / ".github" / "workflows" / "series.yml"


def _rebuilds(text):
    return yaml.safe_load(text)["jobs"]["rebuilds"]["steps"]


def _core_checkout(steps):
    found = [i for i, s in enumerate(steps)
             if s.get("uses", "").startswith("actions/checkout@") and s.get("with", {}).get("repository") == "oss-invisible/core"]
    assert len(found) == 1, "one checkout of the core in the rebuilds job"
    return found[0]


def check(text):
    doc = yaml.safe_load(text)
    jobs = doc["jobs"]
    steps = jobs["rebuilds"]["steps"]
    at = _core_checkout(steps)
    ref = str(steps[at]["with"]["ref"])
    want = "${{ needs.core-ref.outputs.core_ref }}"
    assert ref == want, "the core ref is the output of the job core-ref, not %r" % ref
    assert not re.search(r"[0-9a-f]{40}", ref)
    assert "core-ref" in jobs["rebuilds"].get("needs", []), "rebuilds waits for the job core-ref"
    core = jobs["core-ref"]
    assert core["outputs"]["core_ref"] == "${{ steps.core.outputs.core_ref }}", "core-ref gives its resolver step's output"
    assert str((jobs["py-deps-core"].get("with") or {}).get("core_ref")) == want, "the core's wheelhouse is built from the same core"
    resolver = [s for s in core["steps"] if s.get("id") == "core"]
    assert len(resolver) == 1, "the resolver step `core` in the job core-ref"
    step = resolver[0]
    i_core_step = core["steps"].index(step)
    run = step["run"]
    assert 'args=(--resolve-core-ref --wrapper-ref "$WRAPPER_REF")' in run
    assert 'platform/ci/src/scripts/release_plan.py "${args[@]}"' in run
    assert 'args+=(--core-ref "$CORE_REF")' in run, "a core_ref the caller gives (release.yml: the plan's) is the one resolved"
    assert step["env"]["CORE_REF"] == "${{ steps.round.outputs.core_ref }}", "the core_ref of the round's set: the caller's own, or the series' tools/round-set.json for a series round (decision ci-05)"
    assert step["env"]["WRAPPER_REF"] == "${{ steps.wrapper.outputs.wrapper_commit }}", "the wrapper is the caller's wrapper_ref, as one commit (main by default: the wrapper's main this run pinned)"
    wrapper = [s for s in core["steps"] if s.get("id") == "wrapper"]
    assert len(wrapper) == 1 and wrapper[0]["env"]["WRAPPER_REF"] == "${{ steps.round.outputs.wrapper_ref }}" and wrapper[0]["env"]["WRAPPER_MAIN"] == "${{ steps.pins.outputs.wrapper_main }}"
    assert 'wrapper_commit="$WRAPPER_MAIN"' in wrapper[0]["run"] and 'wrapper_commit="$WRAPPER_REF"' in wrapper[0]["run"], "main, or empty, is the pinned commit; any other ref is itself"
    assert core["steps"].index(wrapper[0]) < i_core_step, "the wrapper commit is resolved before the core is derived from it"
    # decision ci-05, the set of a round: a series round reads the pair of the round set file of the series when the series has it (round_set.py, in bash with pipefail), before the wrapper is read
    round_step = [s for s in core["steps"] if s.get("id") == "round"]
    assert len(round_step) == 1, "the step `round` in the job core-ref"
    assert core["steps"].index(round_step[0]) < core["steps"].index(wrapper[0]), "the set of the round is resolved before the wrapper is read"
    assert round_step[0]["env"] == {"WRAPPER_REF": "${{ inputs.wrapper_ref }}", "CORE_REF": "${{ inputs.core_ref }}"}, "the caller's inputs"
    assert round_step[0].get("shell") == "bash" and '--file .series/tools/round-set.json' in round_step[0]["run"] and 'round_set.py' in round_step[0]["run"] and '| tee -a "$GITHUB_OUTPUT"' in round_step[0]["run"]
    sparse = str(core["steps"][0]["with"].get("sparse-checkout", "")).split()
    assert "tools/round-set.json" in sparse and "platform/ci/src/scripts/ci/round_set.py" in sparse, "the checkout of the series brings the script and the file"
    assert core["outputs"]["wrapper_commit"] == "${{ steps.wrapper.outputs.wrapper_commit }}"
    assert '>> "$GITHUB_OUTPUT"' in run, "its core_ref= line goes to the step's output"
    assert "set -euo pipefail" in run, "a resolver that fails fails the job"
    assert step["env"]["GH_TOKEN"] == "${{ github.token }}", "the resolver reads the wrapper through gh api"
    # the resolver is read from the series checkout, which comes first
    i = core["steps"].index(step)
    assert any(s.get("uses", "").startswith("actions/checkout@") and s.get("with", {}).get("path") == ".series"
               for s in core["steps"][:i])
    return True


def test_the_core_checkout_of_the_checks_is_the_resolver_output_and_not_a_sha():
    assert check(CHECKS_YML.read_text(encoding="utf-8"))


def test_the_series_rounds_call_the_checks_with_the_wrapper_of_main():
    call = yaml.safe_load(SERIES_YML.read_text(encoding="utf-8"))["jobs"]["checks"]
    assert call["uses"] == "./.github/workflows/checks.yml" and call["with"] == {"wrapper_ref": "main"}


def test_no_forty_hex_core_reference_is_written_in_the_workflow():
    steps = _rebuilds(CHECKS_YML.read_text(encoding="utf-8"))
    core = steps[_core_checkout(steps)]["with"]
    assert not any(re.fullmatch(r"[0-9a-f]{40}", str(v)) for v in core.values()), core


def test_the_known_bad_workflow_is_refused():
    """The workflow as it was: a literal commit in the checkout and no resolver step."""
    old = CHECKS_YML.read_text(encoding="utf-8").replace(
        "${{ needs.core-ref.outputs.core_ref }}", "f598297cd22120432c7fbe3508af4926b367e469")
    try:
        check(old)
    except AssertionError:
        return
    raise AssertionError("a literal core commit was accepted")


def test_the_round_reads_the_set_of_the_series_when_it_has_one():
    """A release that renames a pref changes engine and core together (prefs-01) and the wrapper's main pins the new core after the merge: a series round reads the pair
    of the round set file of the series (the core of that release) when the file is there, and the wrapper's main and the core it pins when it is not. Red on the workflow as it
    was: the core step read `inputs.core_ref` (empty for a series round), so the rounds of the 77 read core 74.88.0 and `rebuilds` was red on the three removed prefs."""
    text = CHECKS_YML.read_text(encoding="utf-8")
    assert check(text)
    old = text.replace("${{ steps.round.outputs.core_ref }}", "${{ inputs.core_ref }}")
    try:
        check(old)
    except AssertionError:
        return
    raise AssertionError("a core step that reads the caller's core_ref, not the round's set, was accepted")


def test_a_workflow_with_no_step_for_the_round_set_is_refused():
    """The workflow as it was: no step `round`, the wrapper and the core read the inputs."""
    text = CHECKS_YML.read_text(encoding="utf-8")
    assert "id: round" in text, "checks.yml has no step `round`: the round does not read the set of the series"
    old = text.replace("id: round", "id: not-the-round").replace("steps.round.outputs.wrapper_ref", "inputs.wrapper_ref").replace("steps.round.outputs.core_ref", "inputs.core_ref")
    try:
        check(old)
    except AssertionError:
        return
    raise AssertionError("a workflow with no step `round` was accepted")
