#!/usr/bin/env python3
"""A newer candidate replaces the older ones of its branch: the old run gives no verdict, holds no test job, and keeps what its compile legs have built.

The rule (a project decision) is: a new push cancels the old proof. GitHub's `concurrency` cancels a whole run, and a run whose legs are compiling has hours of
work that only a finished compile puts into the cache (a cancel gives a job 5 minutes, the cache of a leg is saved by the steps after its compile, and a
cancelled run saves none). So release.yml has no `concurrency` for candidates, and the newer run does this, in a job of its own, at its start:

    python3 supersede.py --repository owner/repo --run-id N --ref refs/heads/main

It lists the OTHER candidate runs of release.yml on the same branch that are older than this one and still going (a push, the weekly run, a dispatch of a
candidate: the run's title starts with `candidate`; a release is never touched), and for each one:

  * if one of its compile legs holds a compile that is not saved yet (the job is going and its step `Build` has started and the step that saves the leg's
    compile cache has not ended), it is LEFT ALONE: the legs go on until they fail or reach the link, save their cache, and the leg itself stops there when the head
    of its branch is not its commit (release.yml, `Build - the link`: still_head.py). Nothing here waits, on a timer or otherwise;
  * otherwise (no leg yet, a leg before its compile, every leg past its save, the gate and the tests running) the run is CANCELLED now: it has nothing to keep, and
    its jobs that are not a compile leg stop at once.

The decision is on the legs' own state in GitHub's list of jobs. Exit 0 always but for a bad usage (2): a guard that cannot see must not fail a run (it says so and
the older run goes on, as before). Its cases: scripts/ci/test_supersede.py.
"""
from __future__ import annotations

import argparse
import json
import subprocess
import sys

#: The step of a leg that compiles, and the step that saves the compile cache of the leg: between the two a cancel loses objects that exist nowhere else.
COMPILE_STEP = "Build"
SAVE_STEP = "Compile cache - save this leg's"
#: The jobs that are compile legs: `build-<leg>` (release.yml's job `build`).
LEG_JOBS = "build-"
#: The runs this replaces: what starts a candidate by itself, and a dispatch of a candidate (the title of a run by hand says its kind: release.yml's run-name).
CANDIDATE_EVENTS = ("push", "schedule", "workflow_dispatch")
CANDIDATE_TITLE = "candidate"


def holds_compile(job: dict) -> bool:
    """A leg that has started to compile and has not saved the compile cache yet."""
    if job.get("status") != "in_progress":
        return False
    if not str(job.get("name", "")).startswith(LEG_JOBS):
        return False                       # not a compile leg
    steps = {step.get("name"): step for step in job.get("steps") or []}
    compile_step, save = steps.get(COMPILE_STEP), steps.get(SAVE_STEP)
    if not compile_step or compile_step.get("status") not in ("in_progress", "completed"):
        return False                       # not at its compile yet: nothing to lose
    return not (save and save.get("status") == "completed")


def older_candidates(runs: list, this_run: int, ref: str) -> list:
    """The runs of the same branch that a newer candidate replaces."""
    branch = ref[len("refs/heads/"):] if ref.startswith("refs/heads/") else ref
    return sorted((r for r in runs if int(r["id"]) < this_run and r.get("head_branch") == branch and r.get("event") in CANDIDATE_EVENTS
                   and str(r.get("display_title", "")).startswith(CANDIDATE_TITLE)), key=lambda r: int(r["id"]))


def decide(runs: list, jobs_of, this_run: int, ref: str) -> list:
    """[(run id, "cancel" | "keep", why)] for every older candidate run still going. `jobs_of(run id)` is the run's jobs."""
    out = []
    for run in older_candidates(runs, this_run, ref):
        holding = [job.get("name") for job in jobs_of(run["id"]) if holds_compile(job)]
        if holding:
            out.append((run["id"], "keep", "%s compile and have not saved their cache: they go on to the link, then stop" % " and ".join(holding)))
        else:
            out.append((run["id"], "cancel", "no leg holds a compile that is not saved: nothing to keep"))
    return out


def gh(*args, run=subprocess.run):
    done = run(["gh", "api", *args], capture_output=True, text=True, timeout=120)
    if done.returncode != 0:
        raise RuntimeError("gh api %s: %s" % (" ".join(args), (done.stderr or done.stdout).strip()))
    return json.loads(done.stdout) if done.stdout.strip() else {}


def going_runs(repository: str, api=gh) -> list:
    runs = []
    for status in ("in_progress", "queued"):
        body = api("repos/%s/actions/workflows/release.yml/runs?status=%s&per_page=100" % (repository, status))
        runs += body.get("workflow_runs", [])
    return runs


def main(argv=None, api=gh, cancel=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    for name in ("repository", "run-id", "ref"):
        ap.add_argument("--" + name, required=True)
    a = ap.parse_args(argv)
    cancel = cancel or (lambda run: api("-X", "POST", "repos/%s/actions/runs/%s/cancel" % (a.repository, run)))
    try:
        runs = going_runs(a.repository, api)
        verdicts = decide(runs, lambda run: api("repos/%s/actions/runs/%s/jobs?per_page=100" % (a.repository, run)).get("jobs", []), int(a.run_id), a.ref)
        for run, what, why in verdicts:
            print("run %s: %s: %s" % (run, what, why))
            if what == "cancel":
                cancel(run)
    except Exception as exc:        # nothing unexpected fails the run: the older one goes on, as it would without this guard
        print("::warning::the older runs of %s could not be looked at (%s: %s): they go on" % (a.ref, type(exc).__name__, exc))
        return 0
    if not verdicts:
        print("no older candidate of %s is going" % a.ref)
    return 0


if __name__ == "__main__":
    sys.exit(main())
