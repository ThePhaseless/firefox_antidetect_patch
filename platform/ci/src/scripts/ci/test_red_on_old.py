#!/usr/bin/env python3
"""kind=red-on-old of release.yml: a never-merged `latitude/*-red-on-old` branch is built and ONLY the gtests a regression row names are run, to prove them red
on the old code. Nothing of this kind can publish. The plan's refusals and release-plan.json are scripts/test_release_plan.py's; this file holds:

  1. the graph: which jobs run for red-on-old (the plan, the node, the builds, the gtests, the watch, the stop, the report and the verdict) and which never do
     (the checks, the guard, junit-py, the gate, the reuse gate, the hook tests judge, the publish), with release.yml's own `if:` and `needs:` evaluated
     (gh_expr.py), for every result of the build and of the gtests; the other kinds keep their graph;
  2. gtest_run.py --red-is-data: a red test is the result, a run that proved nothing is red;
  3. the verdict (red_on_old_verdict.py): green when the run ended and each leg produced its gtest reports WHATEVER they say, red on a build that failed, a lost
     node, a leg without reports; never green on a missing report;
  4. the wiring: the flag, the plan's artifact, the verdict's inputs.

    python3 scripts/ci/test_red_on_old.py
"""
from __future__ import annotations

import collections
import contextlib
import io
import json
import sys
import tempfile
import xml.etree.ElementTree as ET
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))

import gh_expr as e  # noqa: E402

WORKFLOWS = ROOT / ".github" / "workflows"

#: The `if:` of each job that has one for this kind, as release.yml writes them (a folded `>-` reads as one line). Other tests that pin a job's condition import these.
CHECKS_IF = "needs.plan.outputs.kind != 'red-on-old'"
STILL_HEAD_IF = "inputs.kind != 'red-on-old'"
NODE_IF = ("!cancelled() && needs.plan.result == 'success' && (needs.checks.result == 'success' && needs.still-head.result == 'success' "
           "|| needs.plan.outputs.kind == 'red-on-old' && needs.checks.result == 'skipped' && needs.still-head.result == 'skipped') "
           "&& needs.plan.outputs.attempt == github.run_attempt && needs.plan.outputs.reuse_run_id == ''")
BUILD_IF = ("!cancelled() && needs.plan.result == 'success' && needs.node.result == 'success' && needs.py-deps-build-core.result == 'success' "
            "&& needs.py-deps-build-mach.result == 'success' && needs.py-deps-build-lavapipe.result == 'success'")
GTEST_CROSS_IF = "!cancelled() && needs.plan.result == 'success' && needs.build.result == 'success'"
GTEST_LINUX_IF = "!cancelled() && needs.plan.result == 'success' && needs.build.result == 'success' && needs.linux-deps-gtest.result == 'success'"
GATE_IF = "needs.plan.outputs.stop_after != 'objects' && needs.plan.outputs.kind != 'red-on-old'"

#: What runs for red-on-old, when the legs outlast the first watch (so that watch-2 runs too), and what never does.
RUNS = ["plan", "node", "py-deps-build-core", "py-deps-build-mach", "py-deps-build-lavapipe", "build", "linux-deps-gtest", "gtest-cross", "gtest-linux",
        "watch-1", "watch-2", "stop-node", "cache-trim", "report", "red-on-old-verdict"]
NEVER = ["checks", "still-head", "junit-py", "gate", "gate-reuse", "hook-tests-judge", "hook-tests-judge-reuse", "wrapper-refs", "supersede", "publish"]
#: The workflows a job of the forbidden kind calls.
NEVER_CALLS = ("checks.yml", "gate.yml", "hook-tests-judge.yml", "publish.yml")


def load(name):
    import yaml

    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def graph(jobs, kind, forced=None, watch_1="continue", cancelled=False):
    """What each job of release.yml ends as for a run of `kind` whose plan is green and whose other jobs go green if their `if:` lets them, unless `forced`."""
    outputs = {"plan": {"kind": kind, "attempt": "1", "reuse_run_id": "", "gtests": "true", "gtest_filter": "StealthA.*", "stop_after": "", "node_label": "latitude-7-1"},
               "watch-1": {"verdict": watch_1}, "watch-2": {"verdict": "done"}}
    context = {"github": {"run_attempt": "1", "run_id": "7", "event": {"inputs": {"kind": kind}}}, "inputs": {"kind": kind},
               "runner": {"environment": "self-hosted"}}
    got = e.jobs_after(jobs, dict({"plan": "success"}, **(forced or {})), context, outputs, cancelled)
    return collections.defaultdict(lambda: "absent", got)   # a job the workflow lacks is "absent", a FAIL of the case that reads it and no crash


def graph_cases() -> list:
    jobs = load("release.yml")["jobs"]
    out = []
    ran = lambda got: [j for j in jobs if got[j] == "success"]   # noqa: E731

    green = graph(jobs, "red-on-old")
    out.append(("graph: red-on-old runs exactly the plan, the node, the py-deps jobs the build needs, the build, the gtest jobs and their packages, the watch, the stop, "
                "the cache trim, the report and the verdict (%s)" % ", ".join(RUNS),
                ran(green) == [j for j in jobs if j in RUNS] and sorted(ran(green)) == sorted(RUNS)))
    out.append(("graph: red-on-old runs no checks (so none of checks.yml's rules), no guard, no junit-py, no gate, no reuse gate, no hook tests judge and no publish",
                all(green[j] == "skipped" for j in NEVER)
                and all(green[j] == "skipped" for j, body in jobs.items() if str(body.get("uses", "")).rsplit("/", 1)[-1] in NEVER_CALLS)
                and "rules" in load("checks.yml")["jobs"] and jobs["checks"]["uses"] == "./.github/workflows/checks.yml"))
    out.append(("graph: the jobs that call checks.yml, gate.yml, hook-tests-judge.yml and publish.yml are all in the list of what never runs",
                sorted(j for j, body in jobs.items() if str(body.get("uses", "")).rsplit("/", 1)[-1] in NEVER_CALLS) == sorted(j for j in NEVER if "uses" in jobs[j])))
    only = graph(jobs, "red-on-old", watch_1="done")
    out.append(("graph: a first watch that is done leaves no second one: 15 jobs of the workflow run (16 with watch-2), 2 builds, the py-deps and packages jobs holding one each",
                [j for j in RUNS if only[j] == "success"] == [j for j in RUNS if j != "watch-2"] and len(RUNS) == 15))

    # nothing of this kind can publish: whatever the results of the build, the gtests, the gate and the judge, and a cancel
    never_published, seen = True, 0
    for build in ("success", "failure", "cancelled", "skipped"):
        for gtest in ("success", "failure", "cancelled", "skipped"):
            for cancelled in (False, True):
                got = graph(jobs, "red-on-old", {"build": build, "gtest-cross": gtest, "gtest-linux": gtest, "gate": "success", "hook-tests-judge": "success"}, cancelled=cancelled)
                seen += 1
                never_published = never_published and got["publish"] != "success" and all(got[j] != "success" for j in ("checks", "still-head", "gate-reuse", "hook-tests-judge-reuse"))
    out.append(("graph: no publish job and no release step can run for red-on-old, with the build, both gtests, the gate and the judge each ended any way and with a cancel (%d runs)" % seen,
                never_published and seen == 32))
    out.append(("graph: the publish asks for kind == 'release' and no other kind: it is unreachable for red-on-old by its own condition",
                "needs.plan.outputs.kind == 'release'" in str(jobs["publish"]["if"]) and "red-on-old" not in str(jobs["publish"]["if"])))
    for build in ("failure", "cancelled", "skipped"):
        got = graph(jobs, "red-on-old", {"build": build})
        out.append(("graph: a build that ended %s: the gtests, the gate and the publish do not run; the verdict does (it says red)" % build,
                    got["gtest-cross"] == "skipped" and got["gtest-linux"] == "skipped" and got["gate"] == "skipped" and got["publish"] == "skipped"
                    and got["red-on-old-verdict"] == "success" and got["stop-node"] == "success"))
    lost = graph(jobs, "red-on-old", {"node": "failure"})
    out.append(("graph: a node that failed: no build, and the stop and the verdict still run", lost["build"] == "skipped" and lost["stop-node"] == "success" and lost["red-on-old-verdict"] == "success"))

    # the other kinds keep their graph, and the verdict is none of theirs
    for kind in ("candidate", "release"):
        got = graph(jobs, kind)
        out.append(("graph: kind=%s: the checks, the guard, the node, the builds, the gtests and the gate run, and the verdict does not" % kind,
                    all(got[j] == "success" for j in ("checks", "still-head", "node", "build", "gtest-cross", "gtest-linux", "gate", "junit-py", "hook-tests-judge"))
                    and got["red-on-old-verdict"] == "skipped" and got["publish"] == ("success" if kind == "release" else "skipped")))
    for failing in ("checks", "still-head"):
        got = graph(jobs, "candidate", {failing: "failure"})
        out.append(("graph: kind=candidate: a %s that failed turns no node on, builds nothing and gates nothing (what success() asked of every ancestor)" % failing,
                    all(got[j] == "skipped" for j in ("node", "build", "gtest-cross", "gtest-linux", "gate", "publish"))))
    gone = graph(jobs, "candidate", {"checks": "skipped"})
    out.append(("graph: kind=candidate: a skipped `checks` is no green: no node (only red-on-old accepts it)", gone["node"] == "skipped" and gone["build"] == "skipped"))
    return out


def wiring_cases() -> list:
    doc = load("release.yml")
    jobs = doc["jobs"]
    out = []
    out.append(("wiring: kind has the option red-on-old (and the two it had), and the plan's own command line takes the commit and writes release-plan.json",
                doc[True]["workflow_dispatch"]["inputs"]["kind"]["options"] == ["candidate", "release", "red-on-old"]
                and doc[True]["workflow_dispatch"]["inputs"]["kind"]["default"] == "candidate"))
    plan_step = next(s for s in jobs["plan"]["steps"] if s.get("id") == "plan")
    out.append(("wiring: the plan step hands release_plan.py the commit of the series it built, the run id and the path of release-plan.json",
                '--series-commit "$(git -C .series rev-parse HEAD)"' in plan_step["run"] and '--run-id "$RUN_ID"' in plan_step["run"]
                and plan_step["env"].get("RUN_ID") == "${{ github.run_id }}" and "--plan-json release-plan.json" in plan_step["run"]))
    names = [s.get("name") for s in jobs["plan"]["steps"]]
    upload = next((s for s in jobs["plan"]["steps"] if s.get("name") == "Keep the record of the plan (release-plan.json)"), {})
    out.append(("wiring: the plan keeps release-plan.json as the artifact release-plan, for every kind (a red-on-old run included), after the step that decides the reuse, failing if the file is not there",
                upload.get("uses", "").startswith("actions/upload-artifact@") and upload.get("with", {}).get("name") == "release-plan"
                and upload.get("with", {}).get("path") == "release-plan.json" and upload.get("with", {}).get("if-no-files-found") == "error"
                and "if" not in upload and "continue-on-error" not in upload
                and upload.get("name") in names and names.index(upload["name"]) == names.index("A green run built this tree already (a push to main only)") + 1))
    out.append(("wiring: each job's condition is the one the graph tests hold it to",
                jobs["checks"].get("if") == CHECKS_IF and jobs["still-head"].get("if") == STILL_HEAD_IF and jobs["node"].get("if") == NODE_IF and jobs["build"].get("if") == BUILD_IF
                and all(jobs["py-deps-build-" + n].get("if") == NODE_IF for n in ("core", "mach", "lavapipe"))
                and jobs["gtest-cross"].get("if") == GTEST_CROSS_IF and jobs["gtest-linux"].get("if") == GTEST_LINUX_IF and jobs["gate"].get("if") == GATE_IF
                and jobs["junit-py"].get("if") == "always() && inputs.kind != 'red-on-old'" and "needs.plan.outputs.kind != 'red-on-old'" in jobs["hook-tests-judge"].get("if", "")))
    out.append(("wiring: the needs are unchanged (the other tests pin them): the node waits for the plan, the checks and the guard, the gtests for the build",
                jobs["node"]["needs"] == ["plan", "checks", "still-head"] and jobs["gtest-cross"]["needs"] == ["plan", "build"]
                and jobs["gtest-linux"]["needs"] == ["plan", "build", "linux-deps-gtest"]))
    for job, leg, flagged in (("gtest-cross", "win-x86_64", "python .series/platform/ci/src/scripts/ci/gtest_run.py --root gtest-run --reports gtest-reports $RED_FLAG"),
                              ("gtest-linux", "linux-x86_64", "gtest_run.py --root gtest-run --reports gtest-reports --cores gtest-cores $RED_FLAG")):
        step = next(s for s in jobs[job]["steps"] if s.get("name") == "Engine gtests (gtests=true only)")
        keep = next(s for s in jobs[job]["steps"] if s.get("name") == "What each suite did")
        expression = step.get("env", {}).get("RED_FLAG", "").strip()[3:-2].strip() or "'absent'"
        out.append(("wiring: %s runs gtest_run.py with --red-is-data for red-on-old and without it for every other kind, binds like any test step (no continue-on-error), and keeps the "
                    "artifact gtest-reports-%s whatever the tests said" % (job, leg),
                    flagged in step["run"] and "continue-on-error" not in step and "|| true" not in step["run"]
                    and e.evaluate(expression, {"needs": {"plan": {"outputs": {"kind": "red-on-old"}}}}) == "--red-is-data"
                    and all(e.evaluate(expression, {"needs": {"plan": {"outputs": {"kind": k}}}}) == "" for k in ("candidate", "release"))
                    and keep["with"]["name"] == "gtest-reports-" + leg and keep["if"] == "always() && needs.plan.outputs.gtests == 'true'"))
    verdict = jobs.get("red-on-old-verdict", {})
    step = next((s for s in verdict.get("steps", []) if s.get("name") == "The verdict"), {})
    download = next((s for s in verdict.get("steps", []) if str(s.get("uses", "")).startswith("actions/download-artifact@")), {})
    script = step.get("run", "")
    out.append(("wiring: the verdict job is after the build, both gtests, the node, both watches and the stop; it runs always for kind red-on-old and for no other; it reads the artifacts "
                "gtest-reports-* and hands the script the results of the jobs it judges, the watches' verdicts and nothing else; its step binds",
                {"plan", "node", "build", "gtest-cross", "gtest-linux", "watch-1", "watch-2", "stop-node"} <= set(verdict.get("needs", []))
                and verdict.get("if") == "always() && needs.plan.result == 'success' && needs.plan.outputs.kind == 'red-on-old'"
                and download.get("with") == {"pattern": "gtest-reports-*", "path": "gtest-reports"}
                and "red_on_old_verdict.py --reports gtest-reports" in script and (HERE / "red_on_old_verdict.py").is_file() and "continue-on-error" not in step
                and "|| true" not in script and step.get("shell") == "bash"
                and step.get("env") == {"BUILD": "${{ needs.build.result }}", "GTEST_WIN": "${{ needs.gtest-cross.result }}", "GTEST_LINUX": "${{ needs.gtest-linux.result }}",
                                    "NODE": "${{ needs.node.result }}", "WATCH_1": "${{ needs.watch-1.outputs.verdict }}", "WATCH_2": "${{ needs.watch-2.outputs.verdict }}"}
                and '--build "$BUILD"' in script and '--gtest-win "$GTEST_WIN"' in script and '--gtest-linux "$GTEST_LINUX"' in script and '--node "$NODE"' in script
                and '--watch "$WATCH_1" "$WATCH_2"' in script))
    uploads = [s for s in verdict.get("steps", []) if str(s.get("uses", "")).startswith("actions/upload-artifact@")]
    wanted = ["junitpart-gtest-red-on-old-win-x86_64", "junitpart-gtest-red-on-old-linux-x86_64"]
    out.append(("wiring: the verdict job's steps upload one junit artifact per leg, named junitpart-gtest-red-on-old-<leg> (the registry prover reads names that start with junit- or junitpart-; a part, as the judge reads junit-* by kind and a junit-gtest... would be a problem), "
                "after the verdict step and whatever it said (always)",
                [u.get("with", {}).get("name") for u in uploads] == wanted and all(n.startswith("junitpart-") for n in wanted)
                and all(u.get("if") == "always()" and u["with"].get("path") == "junit/" + u["with"]["name"] for u in uploads)
                and [s.get("name") for s in verdict.get("steps", [])].index("The verdict") < [s.get("name") for s in verdict.get("steps", [])].index(uploads[0]["name"])
                and "--junit-out junit --judge .series-main/tools/hook_tests_judge.py " in script
                and any(s.get("with", {}).get("ref") == "main" and s["with"].get("path") == ".series-main" and s["with"].get("sparse-checkout") == "tools"
                        for s in verdict.get("steps", []) if str(s.get("uses", "")).startswith("actions/checkout@"))))
    return out


def report(tests=2, failures=0):
    return json.dumps({"tests": tests, "failures": failures, "disabled": 0, "errors": 0, "testsuites": []})


def reports_dir(root: Path, win=("StealthA.json",), linux=("StealthA.json",), failures=1) -> Path:
    for leg, files in (("win-x86_64", win), ("linux-x86_64", linux)):
        for name in files:
            folder = root / ("gtest-reports-" + leg)
            folder.mkdir(parents=True, exist_ok=True)
            (folder / name).write_text(report(failures=failures), encoding="utf-8")
    return root


def verdict_cases() -> list:
    import red_on_old_verdict as v

    out = []
    ok = {"win-x86_64": "success", "linux-x86_64": "success"}
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        red = reports_dir(base / "red", failures=3)
        green, line = v.judge(red, "success", ok, "success", ["done", ""])
        out.append(("verdict: green with red gtests: both legs have reports that say 3 failures each (a red gtest is the point)",
                    green and line.startswith("red-on-old verdict: green") and "win-x86_64: 1 suites, 2 tests, 3 failed" in line and "linux-x86_64: 1 suites, 2 tests, 3 failed" in line))
        clean = reports_dir(base / "clean", failures=0)
        out.append(("verdict: green with green gtests too: it does not read the tests", v.judge(clean, "success", ok, "success", ["done", ""])[0]))
        one = reports_dir(base / "one", linux=(), failures=3)
        green, line = v.judge(one, "success", ok, "success", ["done", ""])
        out.append(("verdict: red when the Linux leg produced no report (its artifact is missing), though the Windows one has them: %s" % line, not green and "linux-x86_64: no gtest report" in line))
        green, line = v.judge(base / "nothing", "success", ok, "success", ["done", ""])
        out.append(("verdict: red when no leg produced a report: never green on a missing junit", not green and line.count("no gtest report") == 2))
        empty = base / "empty"
        for leg in ("win-x86_64", "linux-x86_64"):
            (empty / ("gtest-reports-" + leg)).mkdir(parents=True)
            (empty / ("gtest-reports-" + leg) / "StealthA.backtrace.txt").write_text("frame", encoding="utf-8")
            (empty / ("gtest-reports-" + leg) / "broken.json").write_text("{", encoding="utf-8")
            (empty / ("gtest-reports-" + leg) / "other.json").write_text("[1]", encoding="utf-8")
        out.append(("verdict: red when a leg's artifact holds only a backtrace, a JSON that is no gtest report and a file that is no JSON", not v.judge(empty, "success", ok, "success", ["done", ""])[0]))
        for what, args in (("a build that failed", ("failure", ok, "success", ["done", ""])), ("a build that was cancelled", ("cancelled", ok, "success", ["done", ""])),
                           ("a build that never started", ("skipped", ok, "success", ["done", ""])),
                           ("a node job that failed", ("success", ok, "failure", ["done", ""])),
                           ("a lost node (the first watch says lost)", ("success", ok, "success", ["lost", ""])),
                           ("a lost node (the second watch says failed)", ("success", ok, "success", ["continue", "failed"])),
                           ("a gtest job that ended failure (nothing was proved, whatever the reports)", ("success", {"win-x86_64": "failure", "linux-x86_64": "success"}, "success", ["done", ""])),
                           ("a gtest job that was cancelled", ("success", {"win-x86_64": "success", "linux-x86_64": "cancelled"}, "success", ["done", ""])),
                           ("a gtest job that never ran", ("success", {"win-x86_64": "skipped", "linux-x86_64": "skipped"}, "success", ["done", ""])),
                           ("no result at all", ("", {}, "", []))):
            got = v.judge(red, *args)
            out.append(("verdict: red for %s, even with reports on both legs" % what, not got[0] and got[1].startswith("red-on-old verdict: red")))
        out.append(("verdict: a watch that says done or continue, or none, is no loss", v.judge(red, "success", ok, "success", ["continue", "done"])[0] and v.judge(red, "success", ok, "success", [])[0]))

        def cli(root, build="success", node="success", watch=("done", ""), win="success", linux="success"):
            said = io.StringIO()
            with contextlib.redirect_stdout(said):
                code = v.main(["--reports", str(root), "--build", build, "--gtest-win", win, "--gtest-linux", linux, "--node", node, "--watch", *watch])
            return code, said.getvalue()

        code, said = cli(red)
        out.append(("verdict: the command line prints the one summary line and exits 0 for green: %s" % said.strip(),
                    code == 0 and said.count("\n") == 1 and said.startswith("red-on-old verdict: green (")))
        code, said = cli(one)
        out.append(("verdict: the command line exits 1 for red, with the one line naming the missing report", code == 1 and said.count("\n") == 1 and "no gtest report" in said))
        out.append(("verdict: the command line exits 1 for a build that failed, with an empty second watch passed as an argument", cli(red, build="failure")[0] == 1))
    return out


GTEST_JSON = {"tests": 3, "failures": 1, "disabled": 1, "errors": 0, "testsuites": [
    {"name": "StealthA", "tests": 3, "failures": 1, "testsuite": [
        {"name": "Passes", "classname": "StealthA", "status": "RUN", "result": "COMPLETED", "time": "0.002s"},
        {"name": "Fails", "classname": "StealthA", "status": "RUN", "result": "COMPLETED", "time": "0.010s",
         "failures": [{"failure": "x.cpp:12\nExpected equality of these values:\n  1\n  2", "type": ""}]},
        {"name": "DISABLED_Later", "classname": "StealthA", "status": "NOTRUN", "result": "SUPPRESSED", "time": "0s"}]}]}


#: The named hook tests judge's reader of a gtest case (tools/hook_tests_judge.py, main's), as a file the verdict loads: the contract this test stands on is `gtest_outcome(case)`
#: and `PASSED`; the real file is the series' and is not in this tree, so the cases below hold what the verdict does with the answers, not the judge's own cases.
JUDGE_SOURCE = '''PASSED = "passed"


def gtest_outcome(case):
    if case.get("failures"):
        return "failed"
    result = str(case.get("result", "")).upper()
    status = str(case.get("status", "")).upper()
    if result == "SKIPPED":
        return "skipped"
    if status != "RUN" or result in ("SUPPRESSED", "NOTRUN"):
        return "not run (disabled or filtered out)"
    return PASSED if result in ("COMPLETED", "") else result.lower()
'''


def junit_cases() -> list:
    import red_on_old_verdict as v

    out = []
    with tempfile.TemporaryDirectory() as judge_dir:
        judge_file = Path(judge_dir) / "hook_tests_judge.py"
        judge_file.write_text(JUDGE_SOURCE, encoding="utf-8")
        judge = v.load_judge(judge_file)
        out += junit_cases_with(v, judge, judge_file)
    return out


def junit_cases_with(v, judge, judge_file) -> list:
    out = []
    root = ET.fromstring(v.junit_of([GTEST_JSON], "linux-x86_64", judge))
    cases = {(c.get("classname"), c.get("name")): c for c in root.iter("testcase")}
    failed = cases.get(("StealthA", "Fails"))
    out.append(("junit: a report with a failed and a passed test gives their testcases (classname = suite, name = test), the failed one with a <failure> that carries gtest's message, "
                "the passed one with none",
                sorted(n for _, n in cases) == ["DISABLED_Later", "Fails", "Passes"] and failed is not None
                and [f.get("message") for f in failed.findall("failure")] == ["x.cpp:12"] and "Expected equality of these values:" in failed.find("failure").text
                and list(cases[("StealthA", "Passes")]) == []))
    out.append(("junit: a disabled test is a <skipped> and no <failure>", [c.tag for c in cases[("StealthA", "DISABLED_Later")]] == ["skipped"]))
    out.append(("junit: a suite that left no report gives no case, and a leg with no report no file",
                list(ET.fromstring(v.junit_of([], "win-x86_64", judge)).iter("testcase")) == []))
    seen = []
    spy = type("Spy", (), {"PASSED": "passed", "gtest_outcome": staticmethod(lambda case: seen.append(case["name"]) or "failed")})
    spied = ET.fromstring(v.junit_of([GTEST_JSON], "linux-x86_64", spy))
    source = (HERE / "red_on_old_verdict.py").read_text(encoding="utf-8")
    out.append(("junit: the one reader decides: every case is classified by the judge's gtest_outcome (a judge that says failed for all makes every case a <failure>), and the verdict "
                "keeps no reading of its own (no gtest_outcome, no SUPPRESSED, no NOTRUN in it)",
                seen == ["Passes", "Fails", "DISABLED_Later"] and len(spied.findall(".//failure")) == 3
                and "def gtest_outcome" not in source and "SUPPRESSED" not in source and "NOTRUN" not in source))
    with tempfile.TemporaryDirectory() as tmp:
        empty = Path(tmp) / "no_judge.py"
        empty.write_text("X = 1\n", encoding="utf-8")
        refused = []
        for bad in (empty, Path(tmp) / "missing.py"):
            try:
                v.load_judge(bad)
            except (AttributeError, OSError) as exc:
                refused.append(type(exc).__name__)
        out.append(("junit: a file that is not the judge, or no file, is refused (no junit made another way)", len(refused) == 2))
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        (base / "gtest-reports-win-x86_64").mkdir()
        (base / "gtest-reports-win-x86_64" / "StealthA.json").write_text(json.dumps(GTEST_JSON), encoding="utf-8")
        written = v.write_junit(base, base / "out", judge)
        names = [p.parent.name for p in written]
        # the verdict is red (the Linux leg has no report) and the Windows junit is still written, by the command line
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            code = v.main(["--reports", str(base), "--build", "success", "--gtest-win", "success", "--gtest-linux", "success", "--node", "success", "--junit-out",
                           str(base / "cli"), "--judge", str(judge_file), "--watch", "done", ""])
        out.append(("junit: one file per leg that has reports, in a folder named like its artifact (junitpart-gtest-red-on-old-<leg>), written whatever the verdict (red here: one leg has none)",
                    names == ["junitpart-gtest-red-on-old-win-x86_64"] and all(n.startswith("junitpart-") for n in names) and code == 1
                    and (base / "cli" / "junitpart-gtest-red-on-old-win-x86_64" / "gtest.xml").is_file()
                    and not (base / "cli" / "junitpart-gtest-red-on-old-linux-x86_64").exists()))
        said = io.StringIO()
        with contextlib.redirect_stdout(said):
            no_judge = v.main(["--reports", str(base), "--build", "success", "--gtest-win", "success", "--gtest-linux", "success", "--node", "success",
                               "--junit-out", str(base / "cli2"), "--watch", "done", ""])
        out.append(("junit: with --junit-out and no judge the command line says so and exits 1, though the verdict is green (a junit nobody can read is no proof)",
                    no_judge == 1 and "ERROR: the junit" in said.getvalue() and not (base / "cli2").exists()))
        text = (base / "out" / "junitpart-gtest-red-on-old-win-x86_64" / "gtest.xml").read_text(encoding="utf-8")
        out.append(("junit: the file is XML a prover can read: %s" % next(l.strip() for l in text.splitlines() if 'name="Fails"' in l),
                    text.startswith("<?xml") and 'classname="StealthA" name="Fails"' in text))
    return out


class FakeChild:
    """subprocess.Popen as gtest_run.py meets it: what the suite's process does is data."""
    plan = {}

    def __init__(self, args, cwd=None, env=None, preexec_fn=None):
        self.env, self.pid = env, 4242

    def wait(self):
        status, failures, writes = self.plan["status"], self.plan.get("failures", 0), self.plan.get("report", True)
        if writes:
            Path(self.env["GTEST_OUTPUT"][5:]).write_text(json.dumps({"tests": 2, "failures": failures, "disabled": 0, "errors": 0, "testsuites": []}), encoding="utf-8")
        return status


def gtest_run_cases() -> list:
    import gtest_run
    import gtest_suites

    SUITES_FILE = Path(__file__).resolve().parent / "testdata" / "gtest-suites.json"   # the series' tools/gtest-suites.json, a fixture of its shape
    SUITES = gtest_suites.load(SUITES_FILE)
    out = []

    def run(plan, flag, listing="StealthA.\n  One\n  Two\n", suites_filter="StealthA.*"):
        FakeChild.plan = plan
        real = (gtest_run.subprocess.run, gtest_run.subprocess.Popen)
        gtest_run.subprocess.run = lambda *a, **k: type("Done", (), {"returncode": 0, "stdout": listing, "stderr": ""})()
        gtest_run.subprocess.Popen = FakeChild
        said = []
        try:
            with tempfile.TemporaryDirectory() as tmp:
                code = gtest_run.run(Path(tmp), suites_filter, Path(tmp) / "reports", out=said.append, gtest_suites=SUITES, **({"red_is_data": True} if flag else {}))
        except TypeError as exc:   # run() lacks the option
            code = "TypeError: %s" % exc
        finally:
            gtest_run.subprocess.run, gtest_run.subprocess.Popen = real
        return code, said

    out.append(("gtest_run: a failed test is a red job without the flag (3: the suite's own exit) and the result with it (0)",
                run({"status": 3, "failures": 1}, False)[0] == 3 and run({"status": 3, "failures": 1}, True)[0] == 0))
    out.append(("gtest_run: a test that failed under a suite that exits 0 is red without the flag (1) and the result with it (0)",
                run({"status": 0, "failures": 2}, False)[0] == 1 and run({"status": 0, "failures": 2}, True)[0] == 0))
    out.append(("gtest_run: a suite that dies on a signal and leaves no report is red with the flag too: it proved nothing a report can show",
                run({"status": -11, "report": False}, True)[0] == 1))
    out.append(("gtest_run: a suite that dies on a signal after its report is the result with the flag", run({"status": -11, "failures": 1}, True)[0] == 0))
    code, said = run({"status": 0}, True, listing="")
    out.append(("gtest_run: no test that ran is red with the flag: the filter proved nothing", code == 1 and any("no gtest ran" in l for l in said)))
    code, said = run({"status": 0}, True, listing="StealthA.\n  One\n", suites_filter="StealthA.*:StealthB.*")
    out.append(("gtest_run: a suite the filter names that is not there is red with the flag", code == 1 and any("not there" in l for l in said)))
    import known_defects
    seen, real, real_judge, real_parser = [], gtest_run.run, known_defects.load_judge, known_defects.import_crash_record
    gtest_run.run = lambda *a, **k: seen.append(k.get("red_is_data")) or 0
    known_defects.load_judge = lambda *a, **k: None   # main() is closed without the core's matcher and parser; this case is about the flag
    known_defects.import_crash_record = lambda *a, **k: None
    try:
        gtest_run.main(["--root", "x", "--red-is-data", "--gtest-suites", str(SUITES_FILE)])
        gtest_run.main(["--root", "x", "--gtest-suites", str(SUITES_FILE)])
    finally:
        gtest_run.run, known_defects.load_judge, known_defects.import_crash_record = real, real_judge, real_parser
    out.append(("gtest_run: --red-is-data is a command-line option, off by default", seen == [True, False]))
    return out


def cases() -> list:
    out = []
    for group in (graph_cases, wiring_cases, verdict_cases, junit_cases, gtest_run_cases):
        try:
            out += group()
        except (Exception, SystemExit) as exc:   # a workflow or a script that lacks what the cases read is a FAIL that names it, not a crash of the caller
            out.append(("%s: stopped on %s: %s" % (group.__name__, type(exc).__name__, exc), False))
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
