#!/usr/bin/env python3
"""The kinds release.yml had before kind=red-on-old run and skip exactly the jobs they ran and skipped.

The explicit `if:` on node, the py-deps jobs, build and the gtest jobs (and the new ones on checks, still-head, junit-py, the gate and the judge) must leave every
other kind as it was: a failed, skipped or cancelled `checks` blocks what it blocked. This test derives the run/skip outcome of EVERY job from release.yml before the
change and from release.yml now (the job graph, `needs:` and `if:`, evaluated by gh_expr.py with GitHub's semantics), for each existing kind and event, each result of
`checks`, of the guard and of the jobs below them, a reuse, a re-run, a compile-only run, the gtests on and off, and a cancel, and is red if any job's outcome differs
(the new verdict job is the one job that is new: it must skip in all of them).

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
#: The jobs a later commit of release.yml changes on purpose for the kinds that existed (a check or a replacement of runs that a candidate and a release run): the expected
#: graph holds their `needs` and `if` as that commit wrote them, and the fixture check compares each of them with `git show <commit>`, as it compares every other job with
#: the parent's. None of them runs for kind=red-on-old (test_red_on_old.py).
CHANGED_BY = {
    "supersede": "df558e3485",  # a newer candidate replaces the older ones: a new job of candidates
    "publish": "e458416309",  # publish needs wrapper-refs
    "wrapper-refs": "e458416309",  # the wrapper tests the hooks name are checked right after the plan
}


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
    """(name, kind, inputs.kind, plan outputs, forced results, cancelled) for every combination below."""
    shapes = (  # the kinds and events the workflow serves: (plan kind, inputs.kind, tag-ish label)
        ("candidate by hand", "candidate", "candidate"), ("release by hand", "release", "release"),
        ("push or schedule: a candidate with no inputs", "candidate", ""))
    for (label, kind, input_kind), checks, guard, reuse, attempt, stop, gtests, below, cancelled in itertools.product(
            shapes, ("success", "failure", "skipped", "cancelled"), (None, "failure", "skipped", "cancelled"), ("", "123"), ("1", "2"), ("", "objects"), ("true", "false"),
            (None, ("py-deps-build-mach", "failure"), ("py-deps-build-core", "cancelled"), ("py-deps-build-lavapipe", "skipped"), ("node", "failure"), ("build", "failure"),
             ("build", "cancelled"), ("gtest-cross", "failure"), ("gtest-linux", "cancelled"), ("linux-deps-gtest", "failure"), ("gate", "failure"),
             ("watch-1", "failure")),
            (False, True)):
        forced = {"plan": "success", "checks": checks}
        if guard:
            forced["still-head"] = guard
        if below:
            forced[below[0]] = below[1]
        outputs = {"plan": {"kind": kind, "attempt": attempt, "reuse_run_id": reuse, "gtests": gtests, "gtest_filter": "StealthA.*", "stop_after": stop,
                            "node_label": "latitude-7-" + attempt},
                   "watch-1": {"verdict": "continue"}, "watch-2": {"verdict": "done"}}
        name = "%s, checks %s, guard %s, reuse %r, attempt %s, stop_after %r, gtests %s, %s%s" % (
            label, checks, guard or "unforced", reuse, attempt, stop, gtests, "%s %s" % below if below else "nothing else forced", ", cancelled" if cancelled else "")
        yield name, input_kind, outputs, forced, cancelled


def outcomes(jobs: dict, input_kind: str, outputs: dict, forced: dict, cancelled: bool) -> dict:
    context = {"github": {"run_attempt": "1", "run_id": "7", "event": {"inputs": {"kind": input_kind}}}, "inputs": {"kind": input_kind},
               "runner": {"environment": "self-hosted"}}
    return e.jobs_after(jobs, forced, context, outputs, cancelled)


def compare(before: dict, after: dict) -> list:
    """The scenarios in which a job that exists in both graphs ends differently, or a new job runs: as "<scenario>: <job> <before> -> <after>"."""
    found, checked = [], 0
    for name, input_kind, outputs, forced, cancelled in scenarios():
        was = outcomes(before, input_kind, outputs, forced, cancelled)
        now = outcomes(after, input_kind, outputs, forced, cancelled)
        checked += 1
        for job in was:
            if was[job] != now.get(job):
                found.append("%s: %s %s -> %s" % (name, job, was[job], now.get(job)))
        for job in NEW_JOBS:
            if now.get(job) != "skipped":
                found.append("%s: the new job %s is %s, not skipped" % (name, job, now.get(job)))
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
    out.append(("graph unchanged: the jobs the parent had are all still there, and the only new job is the red-on-old verdict",
                set(fixture) <= set(after) and sorted(set(after) - set(fixture)) == sorted(NEW_JOBS)))
    differences, checked = compare(fixture, after)
    out.append(("graph unchanged: for kind candidate and release and for a push or a schedule, under every result of `checks`, of the guard and of the jobs below, with a reuse, a re-run, "
                "a compile-only run, the gtests on and off and a cancel (%d runs of %d jobs), no job runs or skips differently from the parent's release.yml%s"
                % (checked, len(fixture), "" if not differences else ": %d differences, the first: %s" % (len(differences), "; ".join(differences[:3]))),
                checked > 3000 and not differences))
    # the comparison itself catches a change: a graph with the explicit `if` of the node loosened (the guard no longer asked) differs
    loosened = json.loads(json.dumps(after))
    loosened["node"]["if"] = loosened["node"]["if"].replace(" && needs.still-head.result == 'success'", "", 1)
    out.append(("graph unchanged: the comparison is red for a node that no longer asks the guard (it finds differences in a graph where one `if` is changed)",
                bool(compare(fixture, loosened)[0])))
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
