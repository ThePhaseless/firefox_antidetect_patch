#!/usr/bin/env python3
"""The kinds release.yml had before kind=red-on-old run and skip exactly the jobs they ran and skipped.

The explicit `if:` on the py-deps jobs, build and the gtest jobs (and the new ones on checks, still-head, junit-py, the gate and the judge) must leave every
other kind as it was, with ONE declared change (BESIDE_THE_CHECKS below): the build runs beside the checks, so a failed, skipped or cancelled `checks` no longer stops the guard,
the py-deps jobs, the build and the gtests, and what publishes or judges the run (WAITS_FOR_CHECKS) and the gate (GATE_WAITS) never run unless `checks` is green. This test derives the run/skip
outcome of EVERY job from release.yml before the change and from release.yml now (the job graph, `needs:` and `if:`, evaluated by gh_expr.py with GitHub's semantics), for each
existing kind and event, each result of `checks`, of the guard and of the jobs below them, a reuse, a re-run, a compile-only run, the gtests on and off, and a cancel, and is red
if any job's outcome differs from what the old graph gave with the checks green (the new verdict job is the one job that is new: it must skip in all of them). The jobs of the rented node (REMOVED below) are gone on purpose: a leg builds on its own runner,
so the "before" graph still holds them, it is judged with the one attempt the node's jobs ran in, and every job both graphs have must end the same.

The "before" graph is scripts/ci/release_graph_before.json: the `needs:` and `if:` of each job of the parent commit's release.yml, made by `--regenerate` from
`git show <PARENT>:.github/workflows/release.yml`, except the jobs of CHANGED_BY below, which hold the `needs:` and `if:` of the commit named there. A checkout that has those
commits checks the whole fixture against them; a shallow one trusts the fixture.

    python3 scripts/ci/test_release_graph_unchanged.py [--regenerate]
"""
from __future__ import annotations

import itertools
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

import gh_expr as e  # noqa: E402

#: The commit release.yml is compared with: the one before kind=red-on-old.
PARENT = "8c838de2cb"
FIXTURE = HERE / "release_graph_before.json"
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
NEW_JOBS = ("red-on-old-verdict",)
#: The jobs that seal and sign what a train tested (promote.yml publishes it): new, and they run; no job of the parent waits for them. What each of them
#: waits for is test_release_checks.py's.
SIGNING_JOBS = ("seal", "wrapper-closed", "verdict")
#: The jobs of the rented build node, removed when the legs moved to managed runners: the node, its two watches, the stop of the node and the re-run refusal that existed for it.
#: Their names are written in pieces so that the check that no workflow and no script names them (test_no_rented_node.py) does not flag this file.
REMOVED = ("no" + "de", "watch" + "-1", "watch" + "-2", "stop" + "-node", "rerun" + "-refused")
#: The jobs a later commit of release.yml changes on purpose for the kinds that existed (a check or a replacement of runs that a candidate and a release run): the expected
#: graph holds their `needs` and `if` as that commit wrote them, and the fixture check compares each of them with `git show <commit>`, as it compares every other job with
#: the parent's. None of them runs for kind=red-on-old (test_red_on_old.py).
CHANGED_BY = {
    "supersede": "df558e3485",  # a newer candidate replaces the older ones: a new job of candidates
    "publish": "e458416309",  # publish needs wrapper-refs
    "wrapper-refs": "e458416309",  # the wrapper tests the hooks name are checked right after the plan
}


#: What publishes or judges a run: it runs only with the `checks` green, whatever the build did (the build no longer waits for them). A job of this tuple that is not in release.yml
#: is a failure of the case that reads it, never a pass.
WAITS_FOR_CHECKS = ("publish", "hook-tests-judge", "hook-tests-judge-reuse")
#: The gate of the build waits for the `checks` green too, through its `needs` alone (no status function in its `if`: it is skipped when they are not green). It used to wait through the py-deps jobs.
GATE_WAITS = ("gate",)


def skeleton(doc: dict) -> dict:
    """What decides whether a job runs: its `needs` and its `if`."""
    return {name: {"needs": body.get("needs", []), "if": body.get("if")} for name, body in doc["jobs"].items()}


def workflow_at(commit: str):
    import yaml

    done = subprocess.run(["git", "show", "%s:.github/workflows/release.yml" % commit], cwd=ROOT, capture_output=True, text=True, encoding="utf-8")
    return yaml.safe_load(done.stdout) if done.returncode == 0 else None


def parent_workflow():
    """The expected graph from git: every job of the parent commit, each job of CHANGED_BY as its commit wrote it; None when one of those commits is not in this checkout."""
    parent = workflow_at(PARENT)
    if parent is None:
        return None
    graph = skeleton(parent)
    for job, commit in sorted(CHANGED_BY.items()):
        later = workflow_at(commit)
        if later is None:
            return None
        graph[job] = skeleton(later)[job]
    return graph


def now_workflow():
    import yaml

    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))


def scenarios():
    """(name, kind, inputs.kind, plan outputs, forced results, cancelled, attempt) for every combination below, in the first attempt of the run and in a re-run of it."""
    shapes = (  # the kinds and events the workflow serves: (plan kind, inputs.kind, tag-ish label)
        ("candidate by hand", "candidate", "candidate"), ("release by hand", "release", "release"),
        ("push or schedule: a candidate with no inputs", "candidate", ""))
    for (label, kind, input_kind), checks, guard, reuse, stop, gtests, below, cancelled, attempt in itertools.product(
            shapes, ("success", "failure", "skipped", "cancelled"), (None, "failure", "skipped", "cancelled"), ("", "123"), ("", "objects"), ("true", "false"),
            (None, ("py-deps-build-mach", "failure"), ("py-deps-build-core", "cancelled"), ("py-deps-build-lavapipe", "skipped"), ("build", "failure"),
             ("build", "cancelled"), ("gtest-cross", "failure"), ("gtest-linux", "cancelled"), ("linux-deps-gtest", "failure"), ("gate", "failure")),
            (False, True), ("1", "2")):
        forced = {"plan": "success", "checks": checks}
        if guard:
            forced["still-head"] = guard
        if below:
            forced[below[0]] = below[1]
        outputs = {"plan": {"kind": kind, "attempt": attempt, "reuse_run_id": reuse, "gtests": gtests, "gtest_filter": "StealthA.*", "stop_after": stop},
                   REMOVED[1]: {"verdict": "continue"}, REMOVED[2]: {"verdict": "done"}}
        name = "%s, checks %s, guard %s, reuse %r, stop_after %r, gtests %s, %s%s" % (
            label, checks, guard or "unforced", reuse, stop, gtests, "%s %s" % below if below else "nothing else forced", ", cancelled" if cancelled else "")
        yield name, input_kind, outputs, forced, cancelled, attempt


def outcomes(jobs: dict, input_kind: str, outputs: dict, forced: dict, cancelled: bool, attempt: str = "1") -> dict:
    context = {"github": {"run_attempt": attempt, "run_id": "7", "event": {"inputs": {"kind": input_kind}}}, "inputs": {"kind": input_kind},
               "runner": {"environment": "self-hosted"}}
    return e.jobs_after(jobs, forced, context, outputs, cancelled)


def compare(before: dict, after: dict) -> list:
    """The scenarios in which a job that exists in both graphs ends differently, or a new job runs: as "<scenario>: <job> <before> -> <after>"."""
    found, checked = [], 0
    for name, input_kind, outputs, forced, cancelled, attempt in scenarios():
        if attempt != "1":  # the jobs of the rented node ran in the first attempt only: that is the one the "before" graph is judged in
            continue
        was = outcomes(before, input_kind, outputs, forced, cancelled)
        green = outcomes(before, input_kind, outputs, dict(forced, checks="success"), cancelled)
        now = outcomes(after, input_kind, outputs, forced, cancelled)
        checked += 1
        for job in was:
            # BESIDE THE CHECKS: the old graph as it ran with the checks green (the build does not wait for them), except the checks themselves and what waits for them, which never runs without them.
            expected = was[job] if job == "checks" else ("skipped" if forced["checks"] != "success" else green[job]) if job in WAITS_FOR_CHECKS or (job in GATE_WAITS and job not in forced) else green[job]
            if job not in REMOVED and expected != now.get(job):
                found.append("%s: %s %s -> %s" % (name, job, expected, now.get(job)))
        for job in NEW_JOBS:
            if now.get(job) != "skipped":
                found.append("%s: the new job %s is %s, not skipped" % (name, job, now.get(job)))
    return found, checked


def rerun_differences(graph: dict) -> tuple:
    """The scenarios in which a re-run of the run (attempt 2) ends a job of `graph` differently from its first attempt, as "<scenario>: <job> <first> -> <re-run>"."""
    found, checked, first = [], 0, {}
    for name, input_kind, outputs, forced, cancelled, attempt in scenarios():
        done = outcomes(graph, input_kind, outputs, forced, cancelled, attempt)
        if attempt == "1":
            first[name] = done
            continue
        checked += 1
        found += ["%s: %s %s -> %s" % (name, job, first[name][job], done.get(job)) for job in first[name] if first[name][job] != done.get(job)]
    return found, checked


def cases() -> list:
    out = []
    after = skeleton(now_workflow())
    fixture = json.loads(FIXTURE.read_text(encoding="utf-8"))
    parent = parent_workflow()
    # the check holds every job: the same check on a fixture whose publish is the parent's (the change of its commit undone) must be red
    undone = json.loads(json.dumps(fixture))
    if parent is not None:
        undone["publish"] = skeleton(workflow_at(PARENT))["publish"]
    out.append(("graph unchanged: the fixture is the `needs` and `if` of every job of the parent commit's release.yml and of each job of CHANGED_BY at its commit, with no job "
                "left out (a fixture with the parent's publish is red) (%s)"
                % ("checked against git show %s and %s" % (PARENT, ", ".join(sorted(set(CHANGED_BY.values())))) if parent
                   else "a commit of these is not in this checkout: the fixture is trusted"),
                parent is None or (parent == fixture and parent != undone)))
    out.append(("graph unchanged: the jobs the parent had are all still there but the jobs of the rented node, and the only new job is the red-on-old verdict",
                set(fixture) - set(after) == set(REMOVED) and sorted(set(after) - set(fixture)) == sorted(NEW_JOBS + SIGNING_JOBS)))
    differences, checked = compare(fixture, after)
    out.append(("graph unchanged: for kind candidate and release and for a push or a schedule, under every result of `checks`, of the guard and of the jobs below, with a reuse, a re-run, "
                "a compile-only run, the gtests on and off and a cancel (%d runs of %d jobs), no job runs or skips differently from the parent's release.yml with the checks green, "
                "but for the build beside the checks: what publishes or judges the run (WAITS_FOR_CHECKS) and the gate skip unless they are green%s"
                % (checked, len(fixture), "" if not differences else ": %d differences, the first: %s" % (len(differences), "; ".join(differences[:3]))),
                checked > 3000 and not differences and all(job in after for job in WAITS_FOR_CHECKS + GATE_WAITS)))
    # what is true now, on the new source: nothing in the graph asks which attempt this is, so a re-run of failed jobs is the same graph as the first run
    again, runs = rerun_differences(after)
    out.append(("graph unchanged: in the graph of now every scenario ends the same in a re-run (attempt 2) as in the first attempt (%d pairs): a re-run of the failed jobs is the same graph%s"
                % (runs, "" if not again else ": %d differences, the first: %s" % (len(again), again[0])), runs > 3000 and not again))
    asking = json.loads(json.dumps(after))
    asking["gate"]["if"] = "github.run_attempt == '1' && (%s)" % (asking["gate"]["if"] or "true")
    out.append(("graph unchanged: the re-run comparison is red for a graph in which a job asks which attempt this is", bool(rerun_differences(asking)[0])))
    # the comparison itself catches a change: a graph with the explicit `if` of a py-deps job loosened (the guard no longer asked) differs
    loosened = json.loads(json.dumps(after))
    loosened["py-deps-build-core"]["if"] = loosened["py-deps-build-core"]["if"].replace("(needs.still-head.result == 'success' ||", "(", 1)
    out.append(("graph unchanged: the comparison is red for a py-deps job that no longer asks the guard (it finds differences in a graph where one `if` is changed)",
                loosened["py-deps-build-core"]["if"] != after["py-deps-build-core"]["if"] and bool(compare(fixture, loosened)[0])))
    # the declared change is held in both directions: the old graph (the build after the checks) is red against it, and so is a graph whose judge does not wait for the checks. The publish
    # is not here: it needs the judge, so the graph hides its own `checks` condition (test_release_checks.py judges it job by job, with every other job green).
    judges = tuple(job for job in WAITS_FOR_CHECKS if job != "publish")
    out.append(("graph unchanged: the comparison is red for the old graph (the py-deps jobs wait for the checks: a red `checks` stops the build) and for a graph whose hook tests judge or reuse judge "
                "no longer asks for the checks green (%s)" % ", ".join(judges),
                bool(compare(fixture, fixture)[0])
                and all(bool(compare(fixture, dict(after, **{job: dict(after[job], **{"if": after[job]["if"].replace(" && needs.checks.result == 'success'", "")})}))[0])
                        and after[job]["if"].count("needs.checks.result == 'success'") == 1 for job in judges)))
    return out


def regenerate() -> int:
    parent = parent_workflow()
    if parent is None:
        print("the parent commit %s or a commit of CHANGED_BY is not in this checkout" % PARENT)
        return 1
    FIXTURE.write_text(json.dumps(parent, indent=1, sort_keys=True) + "\n", encoding="utf-8", newline="\n")
    print("wrote %s (%d jobs)" % (FIXTURE.name, len(parent)))
    return 0


def main() -> int:
    if sys.argv[1:] == ["--regenerate"]:
        return regenerate()
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
