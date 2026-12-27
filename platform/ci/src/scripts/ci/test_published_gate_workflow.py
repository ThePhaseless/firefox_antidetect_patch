"""The structure of .github/workflows/published-gate.yml, the proof of a published engine, and its place against release.yml.

The code that the workflow runs is held by test_published_gate.py (the reds a to i, the plan); that a candidate's run is unchanged by the published mode of the workflows it
calls, by test_published_mode_is_apart.py. Here:

  1. it is started by hand and only so: `workflow_dispatch` with release_tag, core_ref and wrapper_ref, all required, and nothing else (no push, no schedule, no call);
  2. the first step of its first job refuses any run that is not a dispatch on refs/heads/main, before anything is read;
  3. it has every job that release.yml's reuse path runs after the build, each calling what release.yml's calls (the list is READ from release.yml: a job that
     release.yml starts to run after a build is red here until it has its job or a declared exemption with its reason; the list cannot shrink either);
  4. nothing runs unless `published` was green; `verdict` waits for all, runs always() and is the only job that writes the record `release-plan`;
  5. its permissions are the least (no write), every action is pinned by its commit, and every input it hands to a called workflow is an input that workflow declares;
  6. a release asset is read by ONE road in the published mode: no `gh release download` in any step of gate.yml or xpcshell.yml that is only for the published mode
     (`if: inputs.release_tag != ''`), and the step that takes the release's seal calls published_gate.py (its digest is checked);
  7. the job `published` has 15 minutes, and the computation of that limit stands as a comment on its line.

Cases for scripts/ci/test_ci.py: cases().
"""
from __future__ import annotations

import copy
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"

import gh_expr  # noqa: E402
import py_junit  # noqa: E402
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402

JOBS = ["published", "checks", "gate", "junit-py", "hook-tests-judge", "verdict"]
OUTPUTS = ["series_commit", "num", "base_tag", "build_run_id", "gtest_filter", "assets"]
# the three mains the run reads, pinned once by a step of `published` (scripts/ci/main_pins.py), and what every call is given
PIN_OUTPUTS = ["series_main", "core_main", "wrapper_main"]
PINS_GIVEN = {name: "${{ needs.published.outputs.%s }}" % name for name in PIN_OUTPUTS}
# what release.yml's reuse path runs after the build, and the job of published-gate.yml that does it (the job that calls the same workflow, or has the same steps)
MAPPED = {"checks": "checks", "gate-reuse": "gate", "junit-py": "junit-py", "hook-tests-judge-reuse": "hook-tests-judge"}
# the jobs of that path that the proof has no use for, each with its reason
EXEMPT = {
    "plan": "the plan of a candidate (the tag, the core, the reuse); the proof is given its tag, core and wrapper, and `published` is its first red",
    "wrapper-refs": "the wrapper tests that the hooks name exist at the wrapper commit: the judge reads the results of those tests in this run and is red for a named test with none",
    "supersede": "a newer candidate replaces the older ones of a branch; the proof runs from main by hand and replaces nothing",
    "still-head": "the guard of a candidate that a newer push replaced; the proof is one dispatch of a given commit",
    "linux-deps-gtest": "the packages of the gtest legs; the gtests ran in the build, and their reports are read from it (published_gate.py verify is red when they are not alive)",
}
SHA_PIN = re.compile(r"@[0-9a-f]{40}(\s|$)")


def load(name: str) -> dict:
    import yaml
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def on_of(doc) -> dict:
    return doc.get(True) or doc.get("on") or {}


def ancestors(jobs: dict, name: str) -> set:
    return gh_expr.ancestors(jobs, name)


def reuse_path(release: dict) -> list:
    """The jobs of release.yml that run in a run that reused a green build (a build that exists and is not run again): the proof redoes what runs after that build."""
    context = {"github": {"run_attempt": "1", "run_id": "7", "event": {"inputs": {"kind": "candidate"}}}, "inputs": {"kind": "candidate"}, "runner": {"environment": "self-hosted"}}
    outputs = {"plan": {"kind": "candidate", "attempt": "1", "reuse_run_id": "123", "gtests": "true", "gtest_filter": "A.*", "stop_after": "", "core_ref": "c", "wrapper_commit": "w"}}
    done = gh_expr.jobs_after(release["jobs"], {"plan": "success"}, context, outputs)
    return [name for name, result in done.items() if result == "success"]


def problems(doc: dict, release: dict) -> list:
    found = []

    def say(text):
        found.append(text)

    jobs = doc.get("jobs") or {}
    on = on_of(doc)
    if list(on) != ["workflow_dispatch"]:
        say("triggers %s, expected workflow_dispatch only" % list(on))
    inputs = (on.get("workflow_dispatch") or {}).get("inputs") or {}
    if sorted(inputs) != ["core_ref", "release_tag", "wrapper_ref"] or not all(i.get("required") is True for i in inputs.values()):
        say("inputs %s, expected release_tag, core_ref and wrapper_ref, all required" % sorted(inputs))
    if doc.get("permissions") != {"contents": "read"} or any("write" in str(job.get("permissions", "")) for job in jobs.values()):
        say("permissions: a write, or a top level that is not contents: read")
    if list(jobs) != JOBS:
        say("jobs %s, expected %s in this order" % (list(jobs), JOBS))
        return found
    # 2. the first step refuses
    published = jobs["published"]
    first = (published.get("steps") or [{}])[0]
    run = str(first.get("run", ""))
    if "if" in first or "uses" in first or not all(t in run for t in ("workflow_dispatch", "refs/heads/main", "exit 1")) or first.get("env") != {"EVENT": "${{ github.event_name }}", "REF": "${{ github.ref }}"}:
        say("the first step of `published` is not the refusal of a run that is not a dispatch on main")
    verify = [s for s in published["steps"] if "published_gate.py verify" in str(s.get("run", ""))]
    if len(verify) != 1 or verify[0].get("id") != "verify" or "continue-on-error" in verify[0] or "|| true" in str(verify[0]["run"]) or "--event \"$EVENT\" --ref \"$REF\"" not in str(verify[0]["run"]):
        say("`published` does not run published_gate.py verify once, as the step `verify`, binding, with the event and the ref")
    if published.get("outputs") != {**{name: "${{ steps.verify.outputs.%s }}" % name for name in OUTPUTS}, **{name: "${{ steps.pins.outputs.%s }}" % name for name in PIN_OUTPUTS}}:
        say("the outputs of `published` are not %s, each from the step verify, and %s, each from the step pins" % (OUTPUTS, PIN_OUTPUTS))
    pins = [s for s in published["steps"] if "main_pins.py" in str(s.get("run", ""))]
    if len(pins) != 1 or pins[0].get("id") != "pins" or "continue-on-error" in pins[0] or "|| true" in str(pins[0]["run"]) or "if" in pins[0] \
            or '--series "$GITHUB_REPOSITORY"' not in str(pins[0]["run"]) or published["steps"].index(pins[0]) < 1:
        say("`published` does not pin the three mains once, as the step `pins` (main_pins.py --series \"$GITHUB_REPOSITORY\"), binding, after the refusal of a run that is not a dispatch on main")
    # 3. the jobs of release.yml's reuse path
    reuse = reuse_path(release)
    for name in MAPPED:
        if name not in reuse:
            say("release.yml no longer runs %s after a reused build: the mapping of the proof (MAPPED) is stale" % name)
    for name in reuse:
        if name not in MAPPED and name not in EXEMPT:
            say("release.yml's reuse path runs %s: published-gate.yml has no job for it and no declared exemption" % name)
    if len(reuse) < 9:
        say("the reuse path of release.yml has %d jobs, it had 9: the list shrank" % len(reuse))
    for source, target in MAPPED.items():
        theirs, ours = release["jobs"].get(source) or {}, jobs.get(target) or {}
        if theirs.get("uses") != ours.get("uses"):
            say("%s calls %s in release.yml and %s calls %s here" % (source, theirs.get("uses"), target, ours.get("uses")))
        if not theirs.get("uses") and theirs.get("steps") != ours.get("steps"):
            say("%s has not the steps of release.yml's %s" % (target, source))
        if theirs.get("uses"):
            called = (on_of(load(Path(theirs["uses"]).name)).get("workflow_call") or {}).get("inputs") or {}
            for key in ours.get("with") or {}:
                if key not in called:
                    say("%s hands %s to %s, which has no such input" % (target, key, theirs["uses"]))
            for key in theirs.get("with") or {}:
                if key not in (ours.get("with") or {}):
                    say("%s does not hand %s over, which release.yml's %s does" % (target, key, source))
            if sorted((theirs.get("secrets") or {})) != sorted((ours.get("secrets") or {})):
                say("%s hands other secrets than release.yml's %s" % (target, source))
    # what each job is given
    if (jobs["checks"].get("with") or {}) != {"wrapper_ref": "${{ inputs.wrapper_ref }}", "kind": "candidate", "core_ref": "${{ inputs.core_ref }}", **PINS_GIVEN}:
        say("checks is not given the wrapper_ref and core_ref of the run and the three mains `published` pinned")
    gate = jobs["gate"].get("with") or {}
    if gate.get("build_run_id") != "${{ needs.published.outputs.build_run_id }}" or gate.get("release_tag") != "${{ inputs.release_tag }}" or gate.get("seal_tag") != "${{ inputs.release_tag }}" \
            or gate.get("base_tag") != "${{ needs.published.outputs.base_tag }}" or gate.get("core_ref") != "${{ inputs.core_ref }}" or gate.get("wrapper_ref") != "${{ inputs.wrapper_ref }}" \
            or any(gate.get(name) != value for name, value in PINS_GIVEN.items()):
        say("gate is not given the found build, the release as its seal and as release_tag, the base from `published`, the core and wrapper of the run and the three mains `published` pinned")
    judge = jobs["hook-tests-judge"].get("with") or {}
    if judge.get("gtests") != "true" or judge.get("gtest_filter") != "${{ needs.published.outputs.gtest_filter }}" or judge.get("reuse_run_id") != "${{ needs.published.outputs.build_run_id }}" \
            or judge.get("core_ref") != "${{ inputs.core_ref }}" or judge.get("wrapper_commit") != "${{ inputs.wrapper_ref }}" or judge.get("series_ref") != "${{ needs.published.outputs.series_commit }}" \
            or any(judge.get(name) != value for name, value in PINS_GIVEN.items()):
        say("hook-tests-judge is not given the gtests of the build run (reuse_run_id), its filter, the core and wrapper of the run, the series commit of the seal and the three mains `published` pinned")
    # 4. the graph
    for name in JOBS[1:]:
        if "published" not in ancestors(jobs, name):
            say("%s does not wait for `published`: it would run after its refusal" % name)
    verdict = jobs["verdict"]
    needs = verdict.get("needs")
    needs = [needs] if isinstance(needs, str) else list(needs or [])
    if sorted(needs) != sorted(JOBS[:-1]) or str(verdict.get("if", "")).strip() != "always()":
        say("verdict does not wait for every other job and run always()")
    steps = verdict.get("steps") or []
    if not steps or "toJSON(needs)" not in str((steps[0].get("env") or {}).get("RESULTS", "")) or "success" not in str(steps[0].get("run", "")) or "sys.exit" not in str(steps[0].get("run", "")):
        say("the first step of verdict is not the check that every needed job is success")
    plan = [s for s in steps if "published_gate.py plan" in str(s.get("run", ""))]
    keep = [s for s in steps if str(s.get("uses", "")).startswith("actions/upload-artifact") and not upload_rule.is_second_attempt(s)]
    if len(plan) != 1 or steps.index(plan[0]) == 0 or len(keep) != 1 or steps.index(keep[0]) < steps.index(plan[0]) or keep[0].get("with") != {
            "name": "release-plan", "path": "release-plan.json", "if-no-files-found": "error", "retention-days": 90} or "if" in plan[0] or "if" in keep[0] \
            or upload_rule.pair_problems_of(steps, keep[0]) or steps[-2] is not keep[0]:
        say("verdict does not write the record `release-plan` (release-plan.json, 90 days) after its check, binding, with plan and upload")
    for name, job in jobs.items():
        if name != "verdict" and "release-plan" in str(job):
            say("%s writes or names the record: only the verdict does" % name)
    # 5. pins and permissions
    for name, job in jobs.items():
        for step in job.get("steps") or []:
            uses = str(step.get("uses", ""))
            if uses and not SHA_PIN.search(uses + " "):
                say("%s: %s is not pinned by a commit" % (name, uses))
        if job.get("uses") and not str(job["uses"]).startswith("./.github/workflows/"):
            say("%s calls %s, which is not a workflow of this repository" % (name, job["uses"]))
    return found


def test_the_workflow_is_the_proof_as_designed():
    assert problems(load("published-gate.yml"), load("release.yml")) == []


def test_every_job_that_release_yml_runs_after_a_reused_build_has_its_job_or_its_reason_and_the_list_is_read_from_release_yml():
    release = load("release.yml")
    reuse = reuse_path(release)
    assert set(MAPPED) <= set(reuse) and set(reuse) == set(MAPPED) | set(EXEMPT), reuse
    assert all(len(reason) > 30 for reason in EXEMPT.values())
    ours = load("published-gate.yml")["jobs"]
    assert all(target in ours for target in MAPPED.values())


def test_the_check_is_red_on_a_copy_that_lacks_each_condition():
    release, real = load("release.yml"), load("published-gate.yml")

    def red(edit, want):
        doc = copy.deepcopy(real)
        edit(doc)
        found = problems(doc, release)
        assert any(want in line for line in found), (want, found)

    red(lambda d: d[True].update({"push": {"branches": ["main"]}}) if True in d else d["on"].update({"push": {}}), "triggers")
    red(lambda d: on_of(d)["workflow_dispatch"]["inputs"].update({"extra": {"type": "string", "required": False}}), "inputs")
    red(lambda d: on_of(d)["workflow_dispatch"]["inputs"]["core_ref"].update({"required": False}), "inputs")
    red(lambda d: d["jobs"]["published"]["steps"].pop(0), "refusal")
    red(lambda d: d["jobs"]["published"]["steps"][0].update({"if": "github.ref == 'refs/heads/main'"}), "refusal")
    red(lambda d: d["jobs"].pop("junit-py"), "jobs")
    red(lambda d: d["jobs"]["checks"].update({"uses": "./.github/workflows/gate.yml"}), "calls")
    red(lambda d: d["jobs"]["gate"]["with"].pop("release_tag"), "gate is not given")
    red(lambda d: d["jobs"]["gate"].pop("needs"), "does not wait for `published`")
    red(lambda d: d["jobs"]["hook-tests-judge"]["with"].pop("series_ref"), "hook-tests-judge is not given")
    # the three mains are pinned once, in `published`, and every call is given them: a call without one, a pin step that is gone or does not bind, an output that is gone
    red(lambda d: d["jobs"]["checks"]["with"].pop("core_main"), "checks is not given")
    red(lambda d: d["jobs"]["gate"]["with"].pop("series_main"), "gate is not given")
    red(lambda d: d["jobs"]["hook-tests-judge"]["with"].update({"wrapper_main": "main"}), "hook-tests-judge is not given")
    red(lambda d: d["jobs"]["published"]["steps"].pop(2), "pin the three mains")
    red(lambda d: d["jobs"]["published"]["steps"][2].update({"continue-on-error": True}), "pin the three mains")
    red(lambda d: d["jobs"]["published"]["outputs"].pop("wrapper_main"), "outputs of `published`")
    red(lambda d: d["jobs"]["verdict"].update({"needs": ["published", "checks"]}), "verdict does not wait")
    red(lambda d: d["jobs"]["verdict"].update({"if": "success()"}), "verdict does not wait")
    red(lambda d: d["jobs"]["verdict"]["steps"][0].update({"run": "echo fine"}), "first step of verdict")
    red(lambda d: d["jobs"]["verdict"]["steps"][-2]["with"].update({"retention-days": 14}), "release-plan")
    red(lambda d: d["jobs"]["verdict"]["steps"].pop(), "release-plan")   # no second attempt of the record's upload
    red(lambda d: d["jobs"]["junit-py"]["steps"].pop(), "steps of release.yml")
    red(lambda d: d["jobs"]["checks"].update({"permissions": {"contents": "write"}}), "permissions")
    red(lambda d: d["jobs"]["published"]["steps"][1].update({"uses": "actions/checkout@v4"}), "not pinned")
    # a job that release.yml starts to run in a reused build, and a mapped job that it stops running
    grown = copy.deepcopy(release)
    grown["jobs"]["new-after-the-build"] = {"needs": "plan", "if": "needs.plan.outputs.reuse_run_id != ''", "runs-on": "ubuntu-24.04", "steps": []}
    assert any("new-after-the-build" in line for line in problems(real, grown))
    shrunk = copy.deepcopy(release)
    shrunk["jobs"]["junit-py"]["if"] = "false"
    assert any("junit-py" in line for line in problems(real, shrunk))


def published_only_steps(name: str) -> list:
    """(job, step) of every step of the file that runs only in the published mode: its `if` is `inputs.release_tag != ''`."""
    return [(job, step) for job, body in (load(name).get("jobs") or {}).items() for step in body.get("steps") or [] if "inputs.release_tag != ''" in str(step.get("if", ""))]


def test_no_step_of_the_published_mode_downloads_a_release_with_gh():
    seen = 0
    for name in ("xpcshell.yml", "gate.yml"):
        found = published_only_steps(name)
        assert found, "%s has no published-mode step: the test reads nothing" % name
        seen += len(found)
        for job, step in found:
            assert "gh release download" not in str(step.get("run", "")), \
                "%s, job %s, step %r reads a release asset with `gh release download`: no digest is checked. Use published_gate.py (fetch or seal)" % (name, job, step.get("name"))
    assert seen >= 8, seen


def test_the_step_that_takes_the_seal_of_the_release_is_published_gate_seal_and_binary_series_reads_what_it_took():
    sealed = [step for job, step in published_only_steps("xpcshell.yml") if step.get("id") == "sealed"]
    assert len(sealed) == 1, "the step `sealed` of xpcshell.yml is not found once: %d" % len(sealed)
    run = str(sealed[0].get("run", ""))
    assert "published_gate.py seal" in run, "the seal of the release is not taken by published_gate.py seal: %s" % run
    assert '--repo "$GITHUB_REPOSITORY" --release-tag "$RELEASE_TAG"' in run, run
    assert ".series-main/platform/ci/src/scripts/ci/published_gate.py" in run, "published_gate.py of main is not the one that runs: %s" % run
    taken, read = re.search(r"published_gate\.py seal .*--dir (\S+)", run), re.search(r"binary_series\.py seal --dir (\S+)", run)
    assert taken and read and taken.group(1) == read.group(1), "binary_series.py does not read the folder that published_gate.py filled: %s" % run
    assert run.index("published_gate.py seal") < run.index("binary_series.py seal"), run
    assert sealed[0].get("shell") == "bash" and "set -e" in run, "the step does not stop at the first red: %s" % run


def test_published_runs_in_15_minutes_and_says_why_at_its_line():
    lines = (WORKFLOWS / "published-gate.yml").read_text(encoding="utf-8").splitlines()
    at = [i for i, line in enumerate(lines) if line.strip() == "timeout-minutes: 15"]
    assert load("published-gate.yml")["jobs"]["published"]["timeout-minutes"] == 15 and at, "the job `published` has not 15 minutes"
    comment = " ".join(line.strip() for line in lines[max(0, at[0] - 6):at[0]] if line.strip().startswith("#"))
    for number in ("989", "302", "266", "568", "3.83 GB", "23 s", "13 MB/s", "295 s", "7 minutes", "15", "65 s", "180 s", "249 s", "11 minutes"):
        assert number in comment, "the comment above timeout-minutes of `published` does not give %r: %s" % (number, comment)


def cases() -> list:
    return py_junit.cases_of(globals(), "published gate workflow: ")


if __name__ == "__main__":
    bad = [c for c in cases() if not c[1]]
    for c in cases():
        print(("ok   " if c[1] else "RED  ") + c[0])
    sys.exit(1 if bad else 0)
