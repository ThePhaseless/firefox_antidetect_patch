#!/usr/bin/env python3
"""The steps that are there to STOP a run bind: they are read as YAML, by their keys, not as text.

The tests of the checks (checks.yml, job `tree`), the guard, the reuse, the GeoIP database and the protocol mirror compared the text of a step (its `run`, its `name`). A step
whose text is right and whose KEYS make it harmless passed them all: `continue-on-error: true` on the mirror check, `if: matrix.kind == 'linux'` on the
database step (the Windows legs launch without it), `|| true` on the verify line, `exit 1` turned into `exit 0` after the guard's sleep. Each of those was
tried on a copy of the workflows and the old tests stayed green; these are red under each of them.

For every step named here: no `continue-on-error`; the `if` it has is the one written below (none, when none is written); no `|| true` and no `set +e`
unless the step says it needs one; and, for the ones that carry a rule in their script, the rule.

The gtests of a candidate are no input: release.yml has no `gtests` input, the plan is given none, the plan says gtests=true for every candidate that links, and the
gtest steps of the jobs gtest-linux and gtest-cross run on that and on nothing of the run's inputs. A copy of the workflow without one of those steps, with an `if` that reads an
input, with the input back or with the plan handed one is red (`candidate_gtest_problems`, run on the workflow and on each mutated copy).

    python3 scripts/ci/test_workflow_steps_bind.py
"""
from __future__ import annotations

import copy
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))

import test_red_on_old as red_on_old  # noqa: E402

WORKFLOWS = HERE.parent.parent / ".github" / "workflows"
GEOIP_BUILD = "python scripts/ci_lab_geoip.py build --pin ci/geoip.json"
GEOIP_STEP = "The GeoIP database (made by the repository, same bytes every run)"
VERIFY_STEP = "The leg ran with the pinned GeoIP database"
VERDICT_STEP = "Verdict - required suite"
MIRROR_STEP = "The core's protocol mirror"
GUARD_STEP = "Still the head of the branch"
REUSE_STEP = "A green run built this tree already (a push to main only)"
GTEST_JOBS = ("gtest-linux", "gtest-cross")
GTEST_STEP = "Engine gtests"
CHECK_STEPS = ("Check asset names match the version this tree builds",
               "Check the declared upstream source matches the version this tree builds",
               "Juggler's tests without a browser",
               "The release scripts refuse what they must")


def load(name):
    import yaml

    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def step_of(doc, job, name):
    """The one step of `job` whose name starts with `name` (KeyError / StopIteration are a FAIL that names it, see `cases`)."""
    found = [s for s in doc["jobs"][job]["steps"] if str(s.get("name", "")).startswith(name)]
    if len(found) != 1:
        raise KeyError("%s/%s: %d steps start with %r" % (doc.get("name"), job, len(found), name))
    return found[0]


def binding(step, expected_if=None):
    """Why a step does NOT bind, or '' when it does: no continue-on-error, the `if` it is written with, no `|| true`, no `set +e`."""
    if "continue-on-error" in step:
        return "continue-on-error: %r" % (step["continue-on-error"],)
    if step.get("if") != expected_if:
        return "if: %r instead of %r" % (step.get("if"), expected_if)
    run = step.get("run", "")
    if re.search(r"\|\|\s*true\b", run):
        return "`|| true` in its script"
    if re.search(r"^\s*set \+e\b", run, re.M):
        return "`set +e` in its script"
    return ""


def swallows(run: str) -> bool:
    """Whether a script says `|| true` (any spacing, a word boundary after `true`): a failure it swallows."""
    return re.search(r"\|\|\s*true\b", run) is not None


def guard_binds(step) -> bool:
    """The guard's step binds: no continue-on-error, no `if`, no `|| true` in its script (its `set +e` is the one it needs: a case below reads its exit code)."""
    return "continue-on-error" not in step and "if" not in step and not swallows(step.get("run", ""))


def candidate_gtest_problems(doc, plan_gtests) -> list:
    """Why a candidate would not run its gtests under `doc` (release.yml), as a list of reasons; empty when it does.

    `plan_gtests` is what the plan outputs for a candidate that was given no input about the gtests. Read: the workflow's inputs (none named gtests); the plan step (hands the plan
    nothing about the gtests); each gtest job (an `Engine gtests` step, no continue-on-error, no `if` that reads an input, and one that runs for a candidate)."""
    import gh_expr

    problems = []
    on = doc.get("on", doc.get(True)) or {}
    if "gtests" in ((on.get("workflow_dispatch") or {}).get("inputs") or {}):
        problems.append("the workflow has a `gtests` input")
    plan_step = step_of(doc, "plan", "Plan")
    if re.search(r"--gtests\b|\bGTESTS\b|inputs\.gtests", str(plan_step.get("env", "")) + plan_step.get("run", "")):
        problems.append("the plan step is handed the gtests")
    for job in GTEST_JOBS:
        steps = [s for s in doc["jobs"][job]["steps"] if str(s.get("name", "")).startswith(GTEST_STEP)]
        if not steps:
            problems.append("%s has no `%s` step" % (job, GTEST_STEP))
            continue
        for step in steps:
            if "continue-on-error" in step:
                problems.append("%s: the gtest step has continue-on-error" % job)
            if re.search(r"\binputs\.|github\.event", str(step.get("if", ""))):
                problems.append("%s: the gtest step's `if` reads an input: %r" % (job, step.get("if")))
            runs = {tuple(sorted(inputs.items())): gh_expr.step_runs(step, {"needs": {"plan": {"outputs": {"gtests": plan_gtests}}}, "runner": {"environment": "github-hosted"},
                                                                        "inputs": inputs, "github": {"event": {"inputs": inputs}}})
                    for inputs in ({}, {"gtests": "false"}, {"gtests": False}, {"gtests": "true"})}
            if not all(runs.values()):
                problems.append("%s: the gtest step does not run for a candidate whatever the inputs say: %s" % (job, [dict(k) for k, v in runs.items() if not v]))
    return problems


def the_plans_gtests(kind="candidate") -> str:
    """What release_plan.py outputs as `gtests` for a run by hand of this kind that names no input but its kind."""
    import release_plan

    tag = "firefox-49" if kind == "release" else ""
    return release_plan.plan("workflow_dispatch", kind, tag, "main", "", "branch", last_release="48",
                             core_ref_resolver=lambda wrapper_commit, core_ref, **kw: "v1.0.0", wrapper_commit_resolver=lambda ref: "0" * 40,
                             ref_lister=lambda repository, *refs: "0" * 40 + "\t" + refs[0] + "\n",
                             gtest_suites=[{"suite": "StealthA", "windows_only": False, "linux_only": False}])["gtests"]


def _cases() -> list:
    out = []
    release, gate, checks_yml = load("release.yml"), load("gate.yml"), load("checks.yml")

    def add(name, reason_or_bool):
        ok = reason_or_bool is True or reason_or_bool == ""
        out.append((name + ("" if ok else " [%s]" % reason_or_bool), ok))

    # --- checks.yml: the job `tree`; release.yml: the guard, the reuse ---------------------------------------------------------------------------------
    for name in CHECK_STEPS:
        add("checks: the step %r binds (no continue-on-error, no `if`, no `|| true`)" % name, binding(step_of(checks_yml, "tree", name)))
    guard = step_of(release, "still-head", GUARD_STEP)
    # the guard's script reads the exit code of still_head.py after `set +e`, so `binding` is not asked about that line: the rest of it is
    run = guard["run"]
    add("guard: the step binds (no `if`, no continue-on-error, no `|| true`)",
        guard_binds(guard))
    swallowing = copy.deepcopy(guard)
    swallowing["run"] += "\n  gh run cancel x || true\n"
    add("guard: the step is red when its script swallows a failure (`|| true` after a command); `swallows` sees no space, many spaces and a `;` after, and not `trueish`",
        not guard_binds(swallowing) and guard_binds(guard) and all(swallows(s) for s in ("a ||true", "a ||   true;", "a || true\n")) and not swallows("a || trueish"))
    add("guard: a superseded run (exit code 1) cancels itself, waits for the cancellation, and then FAILS: `still-head` is never green for it, and the node needs it",
        re.search(r'if \[ "\$CODE" = 1 \]; then\s+gh run cancel "\$GITHUB_RUN_ID".*\n\s+sleep \d+\s+exit 1\s+fi', run) is not None)
    add("guard: any other code (go on, could not read) ends in exit 0", run.rstrip().endswith("exit 0"))
    add("guard: it is the LAST step of `still-head`", release["jobs"]["still-head"]["steps"][-1] is guard)
    add("guard: the node still needs `checks` and `still-head`", {"checks", "still-head"} <= set(release["jobs"]["node"]["needs"]))
    add("checks: release.yml's `checks` is a call of checks.yml with no `continue-on-error` and no `if` but the one that leaves out kind=red-on-old",
        release["jobs"]["checks"].get("uses") == "./.github/workflows/checks.yml"
        and release["jobs"]["checks"].get("if") == red_on_old.CHECKS_IF and "continue-on-error" not in release["jobs"]["checks"])
    reuse = step_of(release, "plan", REUSE_STEP)
    add("reuse: the step binds", binding(reuse, None))

    # --- gate.yml: the GeoIP database and the protocol mirror ---------------------------------------------------------------------------------------
    for job in ("gate", "wrapper-e2e"):
        step = step_of(gate, job, GEOIP_STEP)
        add("geoip: %s makes the database on EVERY leg (no `if`, no continue-on-error) with the pin of the checkout" % job,
            binding(step, None) or ("" if step["run"].strip() == GEOIP_BUILD else "script: %r" % step["run"]))
        verify = step_of(gate, job, VERIFY_STEP) if job == "wrapper-e2e" else None
    verify = step_of(gate, "wrapper-e2e", VERIFY_STEP)
    add("geoip: the verification of the evidence binds, and runs whatever pytest said (`if: always()`)", binding(verify, "always()"))
    add("geoip: the verification reads the pin of MAIN when main has one, and calls the script's `verify` with the evidence",
        'GEOIP_PIN=ci/geoip.json\n[ -f wrapper-main/ci/geoip.json ] && GEOIP_PIN=wrapper-main/ci/geoip.json' in "\n".join(l.strip() for l in verify["run"].splitlines())
        and 'ci_lab_geoip.py verify --pin "$GEOIP_PIN" --evidence geoip-evidence.json' in verify["run"])
    verdict = step_of(gate, "wrapper-e2e", VERDICT_STEP)
    add("geoip: the verdict step binds", binding(verdict, None))
    add("geoip: the judge is handed the evidence and the pin of MAIN's checkout when main has one",
        "[ -f wrapper-main/ci/geoip.json ] && GEOIP_PIN=wrapper-main/ci/geoip.json" in verdict["run"]
        and '--geoip geoip-evidence.json --geoip-pin "$GEOIP_PIN"' in verdict["run"])
    mirror = step_of(gate, "gate", MIRROR_STEP)
    add("protocol mirror: the step binds, and runs on EVERY leg (no `if`)", binding(mirror, None))
    add("protocol mirror: it calls `--check` against the binary", "_gen_protocol --check --binary" in mirror["run"])

    # --- release.yml: the gtests of a candidate are no input -----------------------------------------------------------------------------------------
    plan_gtests = the_plans_gtests()
    on = release.get("on", release.get(True))
    add("gtests: release.yml has no `gtests` input: a candidate does not ask for them", "gtests" not in on["workflow_dispatch"]["inputs"])
    add("gtests: the plan says gtests=true for a candidate that was given no input about them, and the plan step is handed none",
        plan_gtests == "true" and not re.search(r"--gtests\b|\bGTESTS\b|inputs\.gtests", str(step_of(release, "plan", "Plan").get("env", "")) + step_of(release, "plan", "Plan")["run"]))
    problems = candidate_gtest_problems(release, plan_gtests)
    add("gtests: a candidate has an `Engine gtests` step in gtest-linux and in gtest-cross, with no `if` that reads an input, that runs whatever the inputs say" + (": %s" % problems if problems else ""),
        not problems)
    release_gtests = the_plans_gtests("release")
    release_problems = candidate_gtest_problems(release, release_gtests)
    add("gtests: a release has them too: the plan says gtests=true for kind=release, and the same gtest steps of gtest-linux and gtest-cross run for it, so the binary it ships is the one whose gtests ran"
        + (": %s" % release_problems if release_problems else ""), release_gtests == "true" and not release_problems)

    def mutated(change):
        copy_of = copy.deepcopy(release)
        change(copy_of)
        return candidate_gtest_problems(copy_of, plan_gtests)

    def without_step(job):
        def change(doc):
            doc["jobs"][job]["steps"] = [s for s in doc["jobs"][job]["steps"] if not str(s.get("name", "")).startswith(GTEST_STEP)]
        return change

    def step_if(job, condition):
        def change(doc):
            for s in doc["jobs"][job]["steps"]:
                if str(s.get("name", "")).startswith(GTEST_STEP):
                    s["if"] = condition
        return change

    def input_back(doc):
        (doc.get("on", doc.get(True)))["workflow_dispatch"]["inputs"]["gtests"] = {"type": "boolean", "default": False}

    def plan_handed_it(doc):
        step_of(doc, "plan", "Plan")["env"]["GTESTS"] = "${{ inputs.gtests }}"

    for name, change in (("a copy with no gtest step in gtest-linux", without_step("gtest-linux")),
                         ("a copy with no gtest step in gtest-cross", without_step("gtest-cross")),
                         ("a copy whose gtest step asks the input (`if: inputs.gtests`)", step_if("gtest-linux", "needs.plan.outputs.gtests == 'true' && inputs.gtests")),
                         ("a copy whose gtest step never runs for a candidate (`if: needs.plan.outputs.gtests == 'false'`)", step_if("gtest-cross", "needs.plan.outputs.gtests == 'false'")),
                         ("a copy with the `gtests` input back", input_back),
                         ("a copy whose plan step is handed the input", plan_handed_it)):
        found = mutated(change)
        add("gtests: red on %s: %s" % (name, found[0] if found else "NOT RED"), bool(found))
    return out


def cases() -> list:
    """The cases; a workflow that lacks what they read is a FAIL that names it, not a crash of the caller."""
    try:
        return _cases()
    except (KeyError, IndexError, TypeError, AttributeError, StopIteration) as exc:
        return [("workflow steps: stopped on %s: %s (the workflow lacks what these cases read)" % (type(exc).__name__, exc), False)]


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
