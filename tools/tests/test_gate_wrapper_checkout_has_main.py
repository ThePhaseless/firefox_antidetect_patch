"""The wrapper's tests that compare a list with main's read `origin/main`; the checkout of a wrapper-e2e leg is one commit deep, so main is fetched into it (rule ci-14).

The wrapper's tests/test_differences_have_a_stock_test.py reads origin/main (scripts/ci_differences_have_a_stock_test.py: "origin/main cannot be read: the debt
may only shorten against it") and the wrapper's own tests.yml fetches it for them (`git fetch --no-tags --depth=1 origin main:refs/remotes/origin/main`). The legs
of the `wrapper-e2e` job of gate.yml check the wrapper out at wrapper_ref with fetch-depth 1 and no main, so every wrapper.unit.* leg was red on it (candidate
48882421045, job 150370461030).

    python -m pytest -q tools/tests/test_gate_wrapper_checkout_has_main.py
"""
import re
from pathlib import Path

import yaml

ROOT = Path(__file__).resolve().parents[2]
RULE = "ci-14 (a comparison with main reads main: the wrapper's tests/test_differences_have_a_stock_test.py)"
# main of the wrapper is the commit this run pinned (WRAPPER_MAIN, the input wrapper_main), never the branch name: the branch moves during a run
FETCH_MAIN = re.compile(r'git fetch\b(?=[^\n]*--depth[ =]1)(?=[^\n]*\borigin\b)[^\n]*"\+\$\{?WRAPPER_MAIN\}?:refs/remotes/origin/main"')


def wrapper_e2e_steps():
    doc = yaml.safe_load((ROOT / ".github" / "workflows" / "gate.yml").read_text(encoding="utf-8"))
    return doc["jobs"]["wrapper-e2e"]["steps"]


def wrapper_checkout_index(steps):
    """The checkout of the wrapper at wrapper_ref, in the workspace root (no path): the tree its tests run in."""
    found = [i for i, s in enumerate(steps)
             if str(s.get("uses", "")).startswith("actions/checkout@") and s["with"].get("repository") == "oss-invisible/playwright"
             and "wrapper_ref" in str(s["with"].get("ref", "")) and not s["with"].get("path")]
    assert len(found) == 1, "FAIL gate.yml / wrapper-e2e: expected one checkout of the wrapper at wrapper_ref in the workspace root, found %d. Rule: %s" % (len(found), RULE)
    return found[0]


def test_the_wrapper_checkout_of_a_leg_is_followed_by_the_fetch_of_main_into_origin_main():
    steps = wrapper_e2e_steps()
    at = wrapper_checkout_index(steps)
    fetches = [i for i, s in enumerate(steps) if i > at and FETCH_MAIN.search(str(s.get("run", "")))]
    assert fetches, ("FAIL gate.yml / wrapper-e2e: no step after the checkout of the wrapper fetches main one commit deep into refs/remotes/origin/main, so the wrapper's "
                     "tests that read origin/main say 'origin/main cannot be read'. Fix: add a step `git fetch --no-tags --depth=1 origin \"+$WRAPPER_MAIN:refs/remotes/origin/main\"` "
                     "(shell: bash, env WRAPPER_MAIN: ${{ inputs.wrapper_main }}) right after that checkout. Rule: %s" % RULE)
    first = fetches[0]
    step = steps[first]
    assert step.get("env", {}).get("WRAPPER_MAIN") == "${{ inputs.wrapper_main }}", "the fetch reads the wrapper's main this run pinned, not the branch name"
    assert step.get("shell") == "bash" and "working-directory" not in step, "the fetch runs with bash in the workspace root, where the wrapper is checked out (Windows legs too)"
    for i in range(at + 1, first):
        assert "pytest" not in str(steps[i].get("run", "")), "FAIL gate.yml / wrapper-e2e: step %r runs the tests before main is fetched. Rule: %s" % (steps[i].get("name"), RULE)


def test_every_leg_of_the_job_runs_the_fetch_and_the_checkout_stays_one_commit_deep():
    steps = wrapper_e2e_steps()
    at = wrapper_checkout_index(steps)
    assert steps[at]["with"].get("fetch-depth") == 1, "the wrapper checkout stays one commit deep: main is added to it, the history is not"
    found = [i for i, s in enumerate(steps) if i > at and FETCH_MAIN.search(str(s.get("run", "")))]
    assert found, "FAIL gate.yml / wrapper-e2e: no step fetches main into refs/remotes/origin/main after the wrapper checkout. Rule: %s" % RULE
    first = found[0]
    assert "if" not in steps[first], "the fetch has no condition: every wrapper-e2e leg (wrapper.unit.* among them) has main"
