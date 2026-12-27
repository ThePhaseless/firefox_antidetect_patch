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
# The steps of checks.yml that only check: {job: {the id of the one step that gives them what they read: the starts of their names}}. Each runs after a red step of its
# job too (`runs_after_red`), so one round shows every red. A step that is named here and in no job, or a `run` step of a job that is in neither list, is a FAIL.
AFTER_A_RED = {
    "rules": {"packages": ("The repo's tests", "The series' rules", "No hook is still deferred"),
              "judge_core": ("The series' registry of regression tests only grows",)},
    "regressions-prove-linux": {"judge_core": ("The series' rows at this commit",)},
    "regressions-prove-windows": {"judge_core": ("The series' rows at this commit",)},
    "churn": {"tags_present": ("tools/churn.json is what the series gives now", "The real series, against the first measurement")},
    "rebuilds": {"materialize": ("The birth points", "The vendored backports", "No hook passes a local", "Pre-build static checks",
                                 "The core's dev set and the core"),
                 "core_installed": ("The core's checks, against this tree",)},
    "noreply-identity": {"main_pinned": ("every address is a GitHub noreply one", "export commits are named export:")},
    "tree": {"materialize": ("Our python tests of the tree", "The junit holds a test that ran", "The tree's juggler/", "The plan's own tests",
                             "Check asset names", "Check the declared upstream source", "Our sources and our build files",
                             "Juggler's tests without a browser", "The release scripts refuse"),
             "wrapper_list": ("Every suite of the list has its legs",)},
}
# The `run` steps of those jobs that are not of that kind: they give the others what they read, or are the first thing their job does.
GIVES = ("The packages", "Main's budgets", "Prove the rows", "The key of the commits", "The tags that are not there", "The Mozilla tag from Mozilla",
         "The closed directories", "main of the series", "The source tree", "The plan's titles and floors")
SEVERAL_COMMANDS = ("The plan's own tests", "Our sources and our build files", "The release scripts refuse what they must")


def guard_of(setup, step_name):
    cond = "!cancelled() && steps.%s.outcome == 'success'" % setup
    if step_name.startswith("No hook is still deferred"):
        cond += " && contains(github.workflow_ref, '/release.yml@')"
    return "${{ %s }}" % cond


def runs_after_red(steps, red) -> tuple:
    """GitHub's rule for one job, for the `if`s these steps have: (the names that run, the job's conclusion) when the step `red` fails. A step with no `if`, or whose `if`
    names no status function, runs only while the job has not failed; `!cancelled()` runs after a failure and reads the outcome of the step it names."""
    failed, outcomes, ran = False, {}, []
    for step in steps:
        cond = str(step.get("if", ""))
        needed = re.findall(r"steps\.([A-Za-z0-9_]+)\.outcome == 'success'", cond)
        runs = all(outcomes.get(n) == "success" for n in needed) and ("!cancelled()" in cond or "always()" in cond or not failed)
        name = str(step.get("name") or step.get("uses"))
        outcome = "skipped" if not runs else "failure" if name == red else "success"
        if runs:
            ran.append(name)
        if outcome == "failure" and "continue-on-error" not in step:
            failed = True
        if step.get("id"):
            outcomes[step["id"]] = outcome
    return ran, "failure" if failed else "success"


def red_problems(doc) -> list:
    """What keeps one round from showing every red of checks.yml's jobs, and a red from turning its job red."""
    out = []
    for job, groups in AFTER_A_RED.items():
        steps = doc["jobs"][job]["steps"]
        checks = []
        for setup, starts in groups.items():
            for start in starts:
                step = step_of(doc, job, start)
                checks.append(str(step["name"]))
                why = binding(step, guard_of(setup, start))
                if why:
                    out.append("%s/%s: %s" % (job, start, why))
        for step in steps:
            name = str(step.get("name", ""))
            if "run" in step and name not in checks and not name.startswith(GIVES):
                out.append("%s/%s: a `run` step in neither list (AFTER_A_RED, GIVES)" % (job, name))
        for red in checks:
            ran, conclusion = runs_after_red(steps, red)
            if conclusion != "failure":
                out.append("%s: a red %r leaves the job %s" % (job, red, conclusion))
            # a step that reads what the red one gives is the only one that may not run
            gives = step_of(doc, job, red).get("id")
            hidden = [c for c in checks if c not in ran and not (gives and "steps.%s.outcome" % gives in str(step_of(doc, job, c).get("if")))]
            if hidden:
                out.append("%s: a red %r hides %s" % (job, red, ", ".join(hidden)))
    for name in SEVERAL_COMMANDS:
        run = step_of(doc, "tree", name).get("run", "")
        lines = [x for x in run.strip().splitlines()]
        if lines[0] != "rc=0" or lines[-1] != 'exit "$rc"' or not all(x.endswith(" || rc=1") for x in lines[1:-1]):
            out.append("tree/%s: a red command does not let the next one run, or does not turn the step red" % name)
    return out


# A step whose outcome another step's `if` asks to be 'success' GIVES that step its condition: skipped, or passed with continue-on-error, it leaves the job green with the
# readers not run. So it is one step of its job, with no `if` and no continue-on-error, in every workflow. A read of 'failure' alone is the retry of a first try and is not
# this. The ones that carry one of the two for a reason are named here with the exact value of both keys: {(workflow, job, id): (if, continue-on-error, why)}.
_CACHE_LEG = ("!cancelled() && needs.plan.outputs.compile_cache == 'disk' && (steps.build.outcome == 'success' || steps.build.outcome == 'failure' || "
              "steps.objects.outcome == 'success' || steps.objects.outcome == 'failure') && steps.cache-worth.outputs.save != 'false' && steps.cache-copy.outcome != 'failure'")
GIVERS_WITH_A_REASON = {
    ("checks.yml", "rules", "judge_core"): (guard_of("packages", ""), None, "itself behind `packages`: skipped only when the job is already red"),
    ("checks.yml", "rebuilds", "core_installed"): (guard_of("materialize", ""), None, "itself behind `materialize`: skipped only when the job is already red"),
    ("checks.yml", "tree", "wrapper_list"): (guard_of("materialize", ""), None, "itself behind `materialize`: skipped only when the job is already red"),
    ("release.yml", "build", "build"): ("needs.plan.outputs.stop_after != 'objects'", None, "a run that stops after the objects links nothing, so nothing of the link follows"),
    ("release.yml", "build", "objects"): (None, "${{ needs.plan.outputs.stop_after == '' }}", "in a full build `Build` compiles the same directories again and is red"),
    ("release.yml", "build", "cache-save"): (_CACHE_LEG, True, "the compile cache is a saving of time, never a condition of the build"),
    ("release.yml", "build", "lavapipe"): ("matrix.leg == 'linux-x86_64' && needs.plan.outputs.stop_after != 'objects'", None, "only the Linux x86_64 leg builds the driver"),
}


def workflows() -> dict:
    return {path.name: load(path.name) for path in sorted(WORKFLOWS.glob("*.yml"))}


def giver_problems(docs, listed=None) -> list:
    """What lets a step's condition be lost in silence in `docs` ({workflow file: document}), and every entry of the list that names no such step."""
    listed = GIVERS_WITH_A_REASON if listed is None else listed
    out, seen = [], set()
    for workflow, doc in docs.items():
        for job, body in (doc.get("jobs") or {}).items():
            steps = body.get("steps") or []
            read = {n for s in steps for n in re.findall(r"steps\.([A-Za-z0-9_-]+)\.outcome\s*==\s*'success'", str(s.get("if", "")))}
            for ident in sorted(read):
                where = (workflow, job, ident)
                found = [s for s in steps if s.get("id") == ident]
                if len(found) != 1:
                    out.append("%s %s/%s: %d steps have this id" % (workflow, job, ident, len(found)))
                    continue
                keys = (found[0].get("if"), found[0].get("continue-on-error"))
                if where in listed:
                    seen.add(where)
                    if keys != listed[where][:2]:
                        out.append("%s %s/%s: not the `if` and continue-on-error the list names: %r" % (workflow, job, ident, keys))
                    elif keys == (None, None):
                        out.append("%s %s/%s: listed, and has neither" % (workflow, job, ident))
                elif keys != (None, None):
                    out.append("%s %s/%s: a step whose outcome is read has an `if` or continue-on-error: %r" % (workflow, job, ident, keys))
    out += ["%s %s/%s: listed, and no step reads it" % where for where in listed if where not in seen]
    return out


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
                             core_ref_resolver=lambda wrapper_commit, core_ref, engines=None, **kw: (engines.append(48) if engines is not None else None) or "v1.0.0", wrapper_commit_resolver=lambda ref: "0" * 40,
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
        add("checks: the step %r binds (no continue-on-error, the `if` that only asks for the tree, no `|| true`)" % name,
            binding(step_of(checks_yml, "tree", name), guard_of("materialize", name)) == "")
    problems = red_problems(checks_yml)
    add("checks: a red step hides no other check of its job, and the job is red (%s)" % ("; ".join(problems) or "every job"), not problems)
    for what, job, start, edit in (
            ("its `if` is removed", "tree", "Check asset names", lambda st: st.pop("if", None)),
            ("it has continue-on-error", "tree", "Juggler's tests without a browser", lambda st: st.update({"continue-on-error": True})),
            ("its `if` is `always()` alone", "rules", "The repo's tests", lambda st: st.update({"if": "always()"})),
            ("its commands stop at the first red one", "tree", "The release scripts refuse", lambda st: st.update({"run": "python3 a.py\npython3 b.py\n"}))):
        doc = copy.deepcopy(checks_yml)
        edit(step_of(doc, job, start))
        add("checks: red when the step %r of the job %s loses the rule: %s" % (start, job, what), bool(red_problems(doc)))
    bare = [{"name": "a", "run": "x"}, {"name": "b", "run": "x"}]
    add("checks: the model of GitHub's rule skips a step with no `if` after a red one, and runs it with `!cancelled()`",
        runs_after_red(bare, "a") == (["a"], "failure") and runs_after_red([bare[0], dict(bare[1], **{"if": "!cancelled()"})], "a") == (["a", "b"], "failure"))
    guard = step_of(release, "still-head", GUARD_STEP)
    # the guard's script reads the exit code of still_head.py after `set +e`, so `binding` is not asked about that line: the rest of it is
    run = guard["run"]
    add("guard: the step binds (no `if`, no continue-on-error, no `|| true`)",
        guard_binds(guard))
    swallowing = copy.deepcopy(guard)
    swallowing["run"] += "\n  gh run cancel x || true\n"
    add("guard: the step is red when its script swallows a failure (`|| true` after a command); `swallows` sees no space, many spaces and a `;` after, and not `trueish`",
        not guard_binds(swallowing) and guard_binds(guard) and all(swallows(s) for s in ("a ||true", "a ||   true;", "a || true\n")) and not swallows("a || trueish"))
    add("guard: a superseded run (exit code 1) cancels itself, waits for the cancellation, and then FAILS: `still-head` is never green for it, and the py-deps jobs, which the build needs, need it",
        re.search(r'if \[ "\$CODE" = 1 \]; then\s+gh run cancel "\$GITHUB_RUN_ID".*\n\s+sleep \d+\s+exit 1\s+fi', run) is not None)
    add("guard: any other code (go on, could not read) ends in exit 0", run.rstrip().endswith("exit 0"))
    add("guard: it is the LAST step of `still-head`", release["jobs"]["still-head"]["steps"][-1] is guard)
    add("guard: the py-deps jobs, which the build needs, still need `still-head` (and not `checks`: the build runs beside them)",
        all(release["jobs"]["py-deps-build-" + n]["needs"] == ["plan", "still-head"] for n in ("core", "mach", "lavapipe")))
    add("checks: release.yml's `checks` is a call of checks.yml with no `continue-on-error` and no `if` but the one that leaves out kind=red-on-old",
        release["jobs"]["checks"].get("uses") == "./.github/workflows/checks.yml"
        and release["jobs"]["checks"].get("if") == red_on_old.CHECKS_IF and "continue-on-error" not in release["jobs"]["checks"])
    reuse = step_of(release, "plan", REUSE_STEP)
    add("reuse: the step binds", binding(reuse, None))

    # --- every workflow: the step that gives another its condition ----------------------------------------------------------------------------------
    docs = workflows()
    found = giver_problems(docs)
    add("givers: every step whose outcome a condition asks to be 'success' is one step that runs and fails its job (%s)" % ("; ".join(found) or "every workflow"), not found)

    def giver(steps, ident):
        return next(s for s in steps if s.get("id") == ident)

    for what, job, ident, change in (
            ("it has `if: false`", "rules", "packages", lambda steps, st: st.update({"if": False})),
            ("it has continue-on-error", "rebuilds", "materialize", lambda steps, st: st.update({"continue-on-error": True})),
            ("it is taken out", "tree", "materialize", lambda steps, st: steps.remove(st)),
            ("its id is there twice", "churn", "tags_present", lambda steps, st: steps.append(dict(st))),
            ("a listed one gets another `if`", "rules", "judge_core", lambda steps, st: st.update({"if": "false"})),
            ("a listed one gets continue-on-error", "rebuilds", "core_installed", lambda steps, st: st.update({"continue-on-error": True}))):
        doc = copy.deepcopy(docs["checks.yml"])
        steps = doc["jobs"][job]["steps"]
        change(steps, giver(steps, ident))
        add("givers: red when the step %s of the job %s loses the rule: %s" % (ident, job, what),
            any("%s/%s:" % (job, ident) in problem for problem in giver_problems(dict(docs, **{"checks.yml": doc}))))
    stale = {**GIVERS_WITH_A_REASON, ("checks.yml", "rules", "gone"): (None, True, "no such step")}
    add("givers: red on an entry of the list that names no step that is read", giver_problems(docs, stale) == ["checks.yml rules/gone: listed, and no step reads it"])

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
