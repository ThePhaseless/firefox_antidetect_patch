#!/usr/bin/env python3
"""tools/prebuild.py judges every pull request and candidate: the step `Pre-build static checks (prebuild)` of the job `rebuilds` of checks.yml binds.

The job `rebuilds` is the one that has the engine's objects: `engine.py materialize --into source` makes the Mozilla tag and the series' branch `engine` (whose
tree `materialize` proves to be `exported_tree` of UPSTREAM.json, the tree of the source commit `exported_from`), and no job has the source branch itself. So the
step reads `--head engine` from `source`; on a pull request it adds `--base`, main's series (the second checkout, at the base commit) applied on the same tag.
The step's exit is prebuild's: 1 on any FAIL, 0 otherwise (WARN and NOTE do not change it), so the step may not hide it.

    python3 scripts/ci/test_prebuild_judge.py
"""
from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
WORKFLOWS = HERE.parent.parent / ".github" / "workflows"
STEP = "Pre-build static checks (prebuild)"


def problems(doc: dict) -> list:
    """What is wrong with the step in the job `rebuilds` of the checks workflow `doc`, one line each; [] when it binds."""
    steps = (doc.get("jobs", {}).get("rebuilds", {}).get("steps")) or []
    found = [s for s in steps if s.get("name") == STEP]
    if len(found) != 1:
        return ["the job `rebuilds` has %d steps named %r, not one" % (len(found), STEP)]
    step = found[0]
    run = "\n".join(l for l in str(step.get("run", "")).splitlines() if not l.strip().startswith("#"))
    out = []
    if "continue-on-error" in step or "continue-on-error" in str(doc.get("jobs", {}).get("rebuilds", {}).get("continue-on-error", "")):
        out.append("continue-on-error on the step or its job")
    if step.get("if") != "${{ !cancelled() && steps.materialize.outcome == 'success' }}":
        out.append("the `if` of the step is not the one that only asks for the tree: it must run on every round, after a red step too")
    if "|| true" in run or "set +e" in run or "|| :" in run:
        out.append("the step hides prebuild's exit code")
    if "tools/prebuild.py" not in run:
        out.append("the step does not run tools/prebuild.py")
    if "--head engine" not in run or "--source source" not in run:
        out.append("no `--source source --head engine` (the tree `materialize` made and proved to be exported_tree)")
    if "--base" not in run or "pull_request" not in run:
        out.append("no --base on a pull request")
    if str((step.get("env") or {}).get("EVENT", "")) != "${{ github.event_name }}":
        out.append("the step does not read the event name")
    names = [s.get("name") for s in steps]
    mat = next((i for i, s in enumerate(steps) if "engine.py materialize" in str(s.get("run", ""))), None)
    if mat is None or steps.index(step) < mat:
        out.append("the step does not come after `engine.py materialize`")
    base = [s for s in steps if str((s.get("with") or {}).get("path", "")) == ".series-base"]
    if len(base) != 1 or base[0].get("if") != "${{ !cancelled() && steps.materialize.outcome == 'success' && github.event_name == 'pull_request' }}" \
            or base[0]["with"].get("ref") != "${{ github.event.pull_request.base.sha }}" or base[0]["with"].get("persist-credentials") is not False:
        out.append("the base series is not a checkout of the pull request's base commit into .series-base, on a pull request only")
    elif names.index(STEP) < steps.index(base[0]):
        out.append("the base is checked out after the step that reads it")
    return out


def cases() -> list:
    import yaml

    text = (WORKFLOWS / "checks.yml").read_text(encoding="utf-8")
    doc = yaml.safe_load(text)
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    add("prebuild: the job `rebuilds` of checks.yml runs the step and it binds (no continue-on-error, no `|| true`, no `if` but the tree's, --head engine, --base on a pull request)",
        problems(doc) == [])
    step = next((s for s in doc["jobs"]["rebuilds"]["steps"] if s.get("name") == STEP), {})
    add("prebuild: the base is applied by the base's own engine.py, with the same tag, into a branch of `source`",
        ".series-base/tools/engine.py apply --source source" in step.get("run", "") and "--base prebuild-base" in step.get("run", ""))

    def mutate(old, new):
        copy = yaml.safe_load(text.replace(old, new, 1))
        return problems(copy)

    run_line = "python .series/tools/prebuild.py \"${args[@]}\""
    add("prebuild: red on a step with continue-on-error", mutate("      - name: %s\n" % STEP, "      - name: %s\n        continue-on-error: true\n" % STEP) != [])
    add("prebuild: red on a step with `|| true`", mutate(run_line, run_line + " || true") != [])
    guard = "      - name: %s\n        if: ${{ !cancelled() && steps.materialize.outcome == 'success' }}\n" % STEP
    add("prebuild: red on a step with another `if`", guard in text and mutate(guard, "      - name: %s\n        if: always()\n" % STEP) != [])
    add("prebuild: red on a step without --base on a pull request", mutate("args+=(--base prebuild-base)", "true") != [])
    add("prebuild: red on a step that does not read the tree materialized here", mutate("--head engine", "--head main") != [])
    add("prebuild: red on a workflow without the step", problems({"jobs": {"rebuilds": {"steps": []}}}) != [])
    return out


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
