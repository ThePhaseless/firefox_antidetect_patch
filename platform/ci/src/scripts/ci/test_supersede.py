#!/usr/bin/env python3
"""A newer candidate replaces the older ones: no verdict from the old run, no test job held, and the cache of a leg that is compiling kept (ci-71 item 5).

The rule (a project decision, CLAUDE.md): a new push cancels the old proof. The decision on top of it (the pm's, "b"): the old run gives NO verdict at once and every
job that is not a compile leg is cancelled at once; only the compile legs go on, until they fail or reach the link, then they save their cache and stop. No timer: the
wait is on the legs' own state. GitHub's mechanics for it, since a `concurrency` group cancels a whole run and a cancelled run saves no cache:

  * release.yml has no `concurrency`. The newer candidate's job `supersede` (scripts/ci/supersede.py) cancels the older candidate runs of its branch that hold no
    compile that is not saved yet, and leaves the others, whose legs are compiling;
  * a leg that compiled stops at `Build - the link` when a newer commit is the head of its branch, after its cache is saved, by failing that step (which ends
    the link); the run then gives no verdict, because the gate, the gtests and the judges need the build to succeed.

    python3 scripts/ci/test_supersede.py
"""
from __future__ import annotations

import os
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

import supersede  # noqa: E402


def load(name: str) -> dict:
    import yaml
    return yaml.safe_load((ROOT / ".github" / "workflows" / name).read_text(encoding="utf-8"))


def leg(compile_state=None, save_state=None, status="in_progress", name="build-linux-x86_64"):
    """A job of a compile leg, with the state of its step `Build` and of the step that saves its compile cache (None: not listed yet)."""
    steps = [{"name": "The source tree", "status": "completed"}]
    if compile_state:
        steps.append({"name": supersede.COMPILE_STEP, "status": compile_state})
    if save_state:
        steps.append({"name": supersede.SAVE_STEP, "status": save_state})
    return {"name": name, "status": status, "steps": steps}


def run(id_, event="push", title="candidate on main (push)", branch="main"):
    return {"id": id_, "event": event, "display_title": title, "head_branch": branch}


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # --- when a leg holds a compile that is nowhere else ------------------------------------------------------------------------------------------------
    add("supersede: a leg that is compiling holds it", supersede.holds_compile(leg("in_progress")))
    add("supersede: a leg whose compile ended and whose cache is not saved yet holds it (a cancel now loses every object of the leg)", supersede.holds_compile(leg("completed", "queued"))
        and supersede.holds_compile(leg("completed", "in_progress")))
    add("supersede: a leg whose cache is saved holds nothing: its link is the only thing a cancel costs", not supersede.holds_compile(leg("completed", "completed")))
    add("supersede: a leg that has not started to compile holds nothing (nothing to lose, hours to save)", not supersede.holds_compile(leg("queued", "queued"))
        and not supersede.holds_compile(leg(None, None)))
    add("supersede: a job that is over, and a job that is no compile leg, hold nothing",
        not supersede.holds_compile(leg("completed", "queued", status="completed")) and not supersede.holds_compile({"name": "checks", "status": "in_progress", "steps": []}))

    # --- which runs, and what is done to each ------------------------------------------------------------------------------------------------------------
    jobs = {
        10: [leg("in_progress"), leg("in_progress", name="build-win-x86_64")],                     # compiling
        11: [leg("completed", "completed"), leg("completed", "completed", name="build-win-x86_64")],  # past the save: the link, then the gate
        12: [],                                                                                    # still in the checks
        13: [leg("completed", "queued"), leg("completed", "completed", name="build-win-x86_64")],  # one leg saving
        20: [leg("in_progress")],                                                                  # newer than the run that asks
        21: [leg("in_progress")],
    }
    runs = [run(10), run(11, "schedule", "candidate on main (schedule)"), run(12), run(13, "workflow_dispatch", "candidate (by hand)"),
            run(9, "workflow_dispatch", "release (by hand)"), run(8, branch="latitude/x"), run(20), run(5, "pull_request", "a pull request")]
    chosen = supersede.decide(runs, lambda id_: jobs.get(id_, [leg("in_progress")]), 15, "refs/heads/main")
    verdicts = {r: what for r, what, _ in chosen}
    add("supersede: older candidates of the branch only: a release by hand, another branch, a newer run and a pull request are not touched (%s)" % verdicts,
        set(verdicts) == {10, 11, 12, 13})
    add("supersede: a run whose legs are compiling is left alone; the others are cancelled now: a run in its checks, one past the save of every leg (its link, its gate and its tests), "
        "and one leg saving (kept)", verdicts == {10: "keep", 11: "cancel", 12: "cancel", 13: "keep"})
    add("supersede: it says why, by leg", all(why for _, _, why in chosen) and "build-linux-x86_64 and build-win-x86_64" in chosen[0][2])

    # --- the command, on a fake API ----------------------------------------------------------------------------------------------------------------------
    asked, cancelled = [], []

    def api(*args):
        path = args[-1]
        asked.append(path)
        if "/jobs" in path:
            return {"jobs": jobs.get(int(path.split("/runs/")[1].split("/")[0]), [])}
        status = path.split("status=")[1].split("&")[0]
        return {"workflow_runs": runs if status == "in_progress" else []}
    said = []
    import io
    import contextlib
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = supersede.main(["--repository", "o/r", "--run-id", "15", "--ref", "refs/heads/main"], api=api, cancel=cancelled.append)
    add("supersede: the command cancels the runs it chose, one request each, and nothing else; it exits 0 (%s)" % cancelled, code == 0 and sorted(cancelled) == [11, 12]
        and any("status=in_progress" in a for a in asked) and any("status=queued" in a for a in asked))

    def down(*args):
        raise RuntimeError("the API is down")
    buffer = io.StringIO()
    with contextlib.redirect_stdout(buffer):
        code = supersede.main(["--repository", "o/r", "--run-id", "15", "--ref", "refs/heads/main"], api=down, cancel=cancelled.append)
    add("supersede: a list it cannot read fails nothing (a guard that cannot see is not a reason to stop a build): a warning, the older run goes on, exit 0",
        code == 0 and "::warning::" in buffer.getvalue())

    # --- the workflow --------------------------------------------------------------------------------------------------------------------------------------
    doc = load("release.yml")
    jobs_of = doc["jobs"]
    job = jobs_of["supersede"]
    step = next(s for s in job["steps"] if "supersede.py" in s.get("run", ""))
    add("release.yml: no `concurrency` (a group would cancel the whole older run, a run whose legs are compiling would lose their cache)", "concurrency" not in doc)
    add("release.yml: the job `supersede` runs for a candidate only (not a release, not a red-on-old run), with `actions: write` and nothing else, needs nothing and nothing needs it, and its step carries the run, the ref and the token",
        job["if"] == "inputs.kind != 'release' && inputs.kind != 'red-on-old'" and job["permissions"] == {"actions": "write", "contents": "read"} and "needs" not in job
        # `verdict` needs every job of the run (it judges them all, and runs always()): it waits for no result of `supersede` to start the others.
        and not any("supersede" in str(j.get("needs", "")) for n, j in jobs_of.items() if n != "verdict")
        and '--run-id "$GITHUB_RUN_ID" --ref "$REF"' in step["run"] and step["env"]["REF"] == "${{ github.ref }}" and step["env"]["GH_TOKEN"] == "${{ github.token }}"
        and "continue-on-error" not in step and "|| true" not in step["run"])
    title = doc["run-name"]
    add("release.yml: the title of a run says what it is (`candidate...` for a candidate, `<kind> (by hand)` for a dispatch): supersede.py replaces the candidates only",
        "format('{0} (by hand)', inputs.kind)" in title and "candidate on {0} ({1})" in title)
    build = jobs_of["build"]["steps"]
    names = [s.get("name") for s in build]
    link = next(s for s in build if s.get("name") == "Build - the link")
    save = names.index(supersede.SAVE_STEP)
    add("release.yml: the compile cache of a leg is saved BEFORE the link, and `Build - the link` is the boundary: the leg stops there when a newer commit is the head, "
        "by failing the step (the step after it, `a cancel or a failure ends what runs beside the steps`, ends the link)",
        save < names.index("Build - the link") and names.index(supersede.COMPILE_STEP) < save
        and link["run"].index("still_head.py") < link["run"].index("background.py wait build") and 'if [ "$CODE" = 1 ]; then' in link["run"] and "exit 1" in link["run"]
        and "superseded" in link["run"] and "$GITHUB_STEP_SUMMARY" in link["run"]
        and link["env"] == {"EVENT": "${{ github.event_name }}", "REF": "${{ github.ref }}", "SHA": "${{ github.sha }}", "KIND": "${{ inputs.kind }}"}
        and "failure()" in build[names.index("Build - the link") + 1]["if"] and "background.py stop" in build[names.index("Build - the link") + 1]["run"])
    cache = build[save]
    add("release.yml: the save of the cache runs after a compile that failed or succeeded, never on a cancel (`!cancelled()`): so the legs are never cancelled while they compile",
        "!cancelled()" in cache["if"] and "steps.build.outcome == 'success'" in cache["if"] and "steps.build.outcome == 'failure'" in cache["if"])
    verdicts_needing_build = {n: str(jobs_of[n].get("if", "")) + str(jobs_of[n].get("needs", "")) for n in ("gate", "hook-tests-judge", "publish")}
    add("release.yml: a superseded run gives no verdict: the gate needs the build, and the judge and the publish are only for a build that succeeded",
        "build" in jobs_of["gate"]["needs"] and "needs.build.result == 'success'" in verdicts_needing_build["hook-tests-judge"]
        and "needs.build.result == 'success'" in verdicts_needing_build["publish"])
    guard = jobs_of["still-head"]
    add("release.yml: the guard before the node stays: a run that started in the seconds before the newer one is cancelled before it turns a node on",
        guard["permissions"] == {"actions": "write", "contents": "read"} and "still_head.py" in str(guard["steps"][-1].get("run", "")))

    # --- the boundary of a leg, as bash runs it ------------------------------------------------------------------------------------------------------
    if sys.platform.startswith("linux"):
        add("release.yml: the boundary of a leg, as bash runs it", boundary_runs(link["run"]))
    return out


def boundary_runs(script: str) -> bool:
    """`Build - the link` with a still_head.py that answers what it is told and a background.py that records what it was asked."""
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        (base / "scripts" / "ci").mkdir(parents=True)
        (base / "scripts" / "ci" / "still_head.py").write_text("import os, sys\nprint('head ' + ' '.join(sys.argv[1:]))\nsys.exit(int(os.environ['HEAD_ANSWER']))\n", encoding="utf-8")
        (base / "scripts" / "ci" / "background.py").write_text("import sys\nopen('asked', 'a').write(' '.join(sys.argv[1:]) + '\\n')\n", encoding="utf-8")
        (base / "scripts" / "ci" / "__main__.py").write_text("", encoding="utf-8")
        env = dict(os.environ, EVENT="push", REF="refs/heads/main", SHA="a" * 40, KIND="", GITHUB_REPOSITORY="o/r", GITHUB_STEP_SUMMARY=str(base / "summary"), HOME=str(base))
        pgo = base / "pgo"
        pgo.mkdir()
        (pgo / "merged.profdata").write_bytes(b"p")
        results = {}
        for answer in ("0", "1", "2"):
            done = subprocess.run(["bash", "-e", "-c", script.replace("python3 scripts/ci input-watch", "echo input-watch").replace("${{ needs.plan.outputs.gtests }}", "false")], cwd=base, env=dict(env, HEAD_ANSWER=answer), capture_output=True, text=True)
            results[answer] = (done.returncode, done.stdout, (base / "asked").read_text(encoding="utf-8") if (base / "asked").is_file() else "")
            (base / "asked").unlink(missing_ok=True)
        summary = (base / "summary").read_text(encoding="utf-8") if (base / "summary").is_file() else ""
    return (results["0"][0] == 0 and "wait build" in results["0"][2]
            and results["1"][0] == 1 and "::error::superseded" in results["1"][1] and results["1"][2] == "" and "superseded: this leg stopped before the link" in summary
            and results["2"][0] == 0 and "wait build" in results["2"][2])


def main() -> int:
    found = cases()
    failures = 0
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
