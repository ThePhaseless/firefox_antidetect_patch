#!/usr/bin/env python3
"""release.yml's build and release path, with its expressions evaluated (gh_expr.py).

  1. a red or cancelled gtest stops the gate and the publish; gtests=false does not;
  2. the Linux gtests run as `mach gtest` ran them on the green candidate;
  3. lavapipe's job count is the build's;
  4. the key of the sccache binary names the runner's system and architecture;
  5. what a cancel, a failure and a build that never started do to the cache's saves;
  6. a re-run of failed jobs says plainly what it cannot do, and a full re-run works;
  7. only the sccache server logs, and only the names leave the leg;
  8. xz's threads, the linker's huge pages and threads, materialize's index;
  9. on the leg, what needs no result runs beside what takes long, and its failure still
     fails the leg: background.py with real processes, the steps' order from the file.

    python3 scripts/ci/test_release_path.py
"""
from __future__ import annotations

import itertools
import json
import os
import re
import shlex
import shutil
import stat
import subprocess
import sys
import tempfile
import time
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import background  # noqa: E402
import gh_expr as e  # noqa: E402
import gtest_run  # noqa: E402
import gtest_suites  # noqa: E402
import legs  # noqa: E402
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402
import linker_shim  # noqa: E402
import py_junit  # noqa: E402
import test_red_on_old as red_on_old  # noqa: E402

ROOT = HERE.parent.parent
WORKFLOW = ROOT / ".github" / "workflows" / "release.yml"
# The series' tools/gtest-suites.json as the series writes it (a fixture of the same shape), and the filter the plan builds from it: no list of suites is written here.
SUITES_FILE = HERE / "testdata" / "gtest-suites.json"
SUITES = gtest_suites.load(SUITES_FILE)
FILTER = gtest_suites.default_filter(SUITES)
GTEST_JOBS = ("gtest-linux", "gtest-cross")
COMPILE_ONLY_IF = "needs.plan.outputs.stop_after == ''"
# The steps of a build leg that come after the objects, and are for the browser's build and its package: a compile-only run (stop_after=objects) runs none.
AFTER_THE_OBJECTS = ("Build", "WebGPU's Vulkan driver (linux-x86_64) - done", "Package + validate", "Upload build artifact", "Build configuration",
                     "Upload build configuration", "Crash symbols (never shipped)", "The crash symbols describe the shipped binaries",
                     "Upload crash symbols")
# Of those, the ones that build the browser up to the link of its binaries and libraries: a run with stop_after=link runs them, and none of the others.
UP_TO_THE_LINK = ("Build", "WebGPU's Vulkan driver (linux-x86_64) - done")
AFTER_THE_LINK = tuple(n for n in AFTER_THE_OBJECTS if n not in UP_TO_THE_LINK)
OBJECTS_STEP = "Our objects first - every directory the series touches, compile only"
# configure's files, for which options exist; the ones the tree has at the plan's stage too.
CONFIGURE_FILES = ("moz.configure", "toolkit/moz.configure", "js/moz.configure", "browser/moz.configure", "build/moz.configure/*.configure")


def context(gtests="true", attempt="1", gtest_filter=FILTER, leg="linux-x86_64", stop_after=""):
    # The gtests and the filter come from the plan's outputs (an automatic run has no
    # inputs); `inputs` stays for what only a run by hand carries.
    return {"github": {"event": {"inputs": {"gtest_filter": gtest_filter}}, "run_attempt": attempt, "run_id": "7"},
            "inputs": {"gtest_filter": gtest_filter}, "runner": {"os": "Linux", "arch": "X64"},
            "needs": {"plan": {"outputs": {"gtests": gtests, "gtest_filter": gtest_filter, "stop_after": stop_after}}},
            "matrix": {"leg": leg, "family": "win" if leg.startswith("win") else "linux"}}


def outcome(jobs, forced, gtests="true", kind="release", cancelled=False, attempt="1", stop_after=""):
    outputs = {"plan": {"kind": kind, "gtests": gtests, "gtest_filter": FILTER, "stop_after": stop_after}}
    base = {"plan": "success", "build": "success"}
    return e.jobs_after(jobs, dict(base, **forced), context(gtests, attempt, stop_after=stop_after), outputs, cancelled)


def group_expressions() -> list:
    ev = e.evaluate
    return [("expressions: '' is falsy, so `cond && '' || 'x'` is x whatever cond is",
             ev("true && '' || 'x'", {}) == "x" and ev("false && '' || 'x'", {}) == "x"),
            ("expressions: && and || give an operand, == ignores case, a missing value is null",
             ev("'a' && 'b'", {}) == "b" and ev("'' || 'b'", {}) == "b" and ev("'ABC' == 'abc'", {}) is True
             and ev("a.b == null", {}) is True and ev("!a.b", {}) is True),
            ("expressions: a boolean is not the string 'true'", ev("a == 'true'", {"a": True}) is False),
            ("expressions: a job without a status function has the implicit success()",
             e.condition("x == 1") == "success() && (x == 1)" and e.condition("always() && x") == "always() && x"
             and e.condition(None) == "success()")]


def every_step_runs(steps: list, ctx: dict) -> bool:
    """Every step of a gtest job runs under `ctx`, but the second attempt of an upload (test_every_upload_is_tried_a_second_time.py): that one runs when the first attempt
    failed (`steps.<id>.outcome == 'failure'`), not when it succeeded, and its first attempt is followed by it."""
    for step in steps:
        if not upload_rule.is_second_attempt(step):
            if not e.step_runs(step, ctx) or (str(step.get("uses", "")).startswith("actions/upload-artifact@") and upload_rule.pair_problems_of(steps, step)):
                return False
            continue
        found = re.search(r"steps\.(\w+)\.outcome", str(step.get("if", "")))
        if not found:
            return False
        for outcome_, runs in (("failure", True), ("success", False), ("skipped", False)):
            if e.step_runs(step, dict(ctx, steps={found.group(1): {"outcome": outcome_}})) is not runs:
                return False
    return True


def group_gate(doc) -> list:
    jobs = doc["jobs"]
    out = []
    green = outcome(jobs, {})
    out.append(("gate: all green, the gate and the publish run", green["gate"] == "success" and green["publish"] == "success"))
    for job in GTEST_JOBS:
        for result in ("failure", "cancelled"):
            got = outcome(jobs, {job: result})
            out.append(("gate: %s %s stops the publish and not the gate (two verdicts, each of its own)" % (job, result),
                        got["gate"] == "success" and got["publish"] == "skipped"))
    off = outcome(jobs, {}, gtests="false")
    out.append(("gate: gtests=false stops neither", off["gate"] == "success" and off["publish"] == "success"))
    out.append(("gate: gtests=false runs no gtest step, and the jobs are there for the gate to need",
                all(off[j] == "success" and not any(e.step_runs(s, context("false")) for s in jobs[j]["steps"]) for j in GTEST_JOBS)))
    out.append(("gate: gtests=true runs every gtest step", all(every_step_runs(jobs[j]["steps"], context("true")) for j in GTEST_JOBS)))
    out.append(("gate: no gtest job can skip by itself: a skip reaches every job below it (actions/runner#2205); its one `if` asks for nothing but the results of its needs (the build green, "
                "as success() asked of every ancestor: a red-on-old run skips the guard)",
                jobs["gtest-cross"].get("if") == red_on_old.GTEST_CROSS_IF and jobs["gtest-linux"].get("if") == red_on_old.GTEST_LINUX_IF
                and all("continue-on-error" not in jobs[j] for j in GTEST_JOBS)))
    broken = outcome(jobs, {"build": "failure"})
    out.append(("gate: a failed build stops the gtests, the gate and the publish",
                broken["gtest-linux"] == "skipped" and broken["gate"] == "skipped" and broken["publish"] == "skipped"))
    red_gate = outcome(jobs, {"gate": "failure"})
    out.append(("gate: a red gate stops the publish", red_gate["publish"] == "skipped"))
    out.append(("gate: the graph: the gate needs the build and no gtest job, the publish needs the gate and both gtest jobs, each gtest job "
                "needs the plan and the build (gtest-linux also the job that holds its Ubuntu packages)",
                "build" in jobs["gate"]["needs"] and not any(j in jobs["gate"]["needs"] for j in GTEST_JOBS)
                and "gate" in jobs["publish"]["needs"] and all(j in jobs["publish"]["needs"] for j in GTEST_JOBS)
                and jobs["gtest-cross"]["needs"] == ["plan", "build"] and jobs["gtest-linux"]["needs"] == ["plan", "build", "linux-deps-gtest"]))
    red_gate_green_gtests = outcome(jobs, {"gate": "failure"})
    out.append(("gate: a red gate leaves the gtests as they are (two verdicts: the run is red if either is)",
                red_gate_green_gtests["gtest-linux"] == "success" and red_gate_green_gtests["gtest-cross"] == "success"))
    out.append(("gate: neither has an `if` that would run it past what it needs (no status function on the gate, whose only conditions are a compile-only run's and kind=red-on-old's; the publish names the result of each of its needs)",
                jobs["gate"].get("if") in (None, COMPILE_ONLY_IF, red_on_old.GATE_IF) and not e.STATUS.search(str(jobs["gate"].get("if", "")))
                and all(("needs.%s.result == 'success'" % j) in str(jobs["publish"].get("if", "")) for j in ["plan", "build", "gate", *GTEST_JOBS, "hook-tests-judge"])))
    out += group_compile_only(doc)
    candidate = outcome(jobs, {}, kind="candidate")
    out.append(("gate: a candidate gates and publishes nothing", candidate["gate"] == "success" and candidate["publish"] == "skipped"))
    return out


def fake_firefox(path: Path, fail_suite="", record=None):
    """As much of `firefox -unittest` as gtest_run.py meets."""
    path.write_text("""#!/usr/bin/env python3
import json, os, sys
env = os.environ
if "--gtest_list_tests" in sys.argv:
    wanted = env["GTEST_FILTER"]
    print("*** You are running in headless mode.")
    for suite in env.get("FAKE_SUITES", "").split():
        print(suite + ".")
        print("  One")
    sys.exit(0)
with open(%r, "a") as f:
    f.write(json.dumps({"argv": sys.argv[1:], "cwd": os.getcwd(), "env": dict(env)}) + "\\n")
suite = env["GTEST_FILTER"]
if env.get("FAKE_HANG_BEFORE") and suite.startswith(env["FAKE_HANG_BEFORE"]):
    open(env["FAKE_EVENT"], "w").close()  # says "I am hung now" to whoever waits for this suite, then stays until a signal
    import signal
    signal.pause()
print("fake: in " + suite, flush=True)
with open(env["GTEST_OUTPUT"][5:], "w") as f:
    json.dump({"tests": 1, "failures": 0, "disabled": 0, "errors": 0, "testsuites": []}, f)
if env.get("FAKE_HANG_AFTER") and suite.startswith(env["FAKE_HANG_AFTER"]):
    open(env["FAKE_EVENT"], "w").close()  # says "I am hung now" to whoever waits for this suite, then stays until a signal
    import signal
    signal.pause()
if env.get("FAKE_CRASH") and suite.startswith(env["FAKE_CRASH"]):
    import signal
    if env.get("FAKE_CORES"):
        open(os.path.join(env["FAKE_CORES"], "core.Fake." + str(os.getpid()) + ".1796087906"), "w").write("core")
    os.kill(os.getpid(), signal.SIGSEGV)
sys.exit(3 if env.get("FAKE_FAIL") and suite.startswith(env["FAKE_FAIL"]) else 0)
""" % str(record), encoding="utf-8", newline="\n")
    path.chmod(path.stat().st_mode | stat.S_IEXEC)


# The wait of a hung suite in hung_run, with no time: the fake firefox opens the fifo when it has stopped for good, and only then does the wait that
# was given a limit say the limit is passed, once. Every other wait is Popen's own, without a time. A runner that waits for a hung suite without a
# limit never ends, and the job's own limit makes that red.
HUNG_POPEN = """
import subprocess, sys
sys.path.insert(0, %r)
import gtest_run


class HungPopen(subprocess.Popen):
    def __init__(self, args, *rest, **kwargs):
        environment = kwargs.get("env") or {}
        suite = environment.get("GTEST_FILTER", "")
        self.hung = any(environment.get(k) and suite.startswith(environment[k]) for k in ("FAKE_HANG_BEFORE", "FAKE_HANG_AFTER"))
        super().__init__(args, *rest, **kwargs)

    def wait(self, timeout=None):
        if self.hung and timeout is not None:
            self.hung = False
            with open(self.event) as event:
                event.read()
            raise subprocess.TimeoutExpired(self.args, timeout)
        return super().wait()


HungPopen.event = %r
gtest_run.SUITE_TIMEOUT = 2  # only the number the line about the hung suite says: no wait here uses it
gtest_run.subprocess.Popen = HungPopen
sys.exit(gtest_run.run(gtest_run.Path(%r), "Suite*", gtest_suites=[], red_is_data=%r))
"""


def hung_run(red_is_data=False, **hang):
    """gtest_run.run on two suites, on a tree of its own with the fake firefox, in a process of its own (HUNG_POPEN). SuiteA's process is the one that
    `hang` stops. A runner that declares no limit fails here, before it is started: it would never end. Returns (its exit status, what it printed, in
    order)."""
    assert hasattr(gtest_run, "SUITE_TIMEOUT"), "gtest_run has no limit for a suite: one that never exits would hold the job"
    with tempfile.TemporaryDirectory() as temporary:
        root = Path(temporary) / "run"
        (root / "bin").mkdir(parents=True)
        fake_firefox(root / "bin" / "firefox", record=Path(temporary) / "calls.jsonl")
        event = str(Path(temporary) / "hung")
        os.mkfifo(event)
        code = HUNG_POPEN % (str(Path(__file__).resolve().parent), event, str(root), red_is_data)
        env = dict(os.environ, FAKE_SUITES="SuiteA SuiteB", FAKE_FAIL="", FAKE_EVENT=event, **hang)
        env.pop("PYTHONUNBUFFERED", None)
        done = subprocess.run([sys.executable, "-c", code], env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, check=False)
        return done.returncode, done.stdout.splitlines()


# The cases of a suite that never ends (POSIX: the fake firefox is a script). Each is a function, so that the registry names it and `prove` runs it on
# the fix's parent; cases() runs the same ones.
def test_a_suite_that_never_exits_is_red_and_the_next_suite_still_runs():
    if os.name != "posix":
        return
    code, said = hung_run(FAKE_HANG_AFTER="Suite*-SuiteB")
    assert code == 1, (code, said)
    assert "SuiteA: did not end in 2 s (its report is written: the exit hangs)" in said, said
    assert "SuiteB: running" in said and any("Ran 2 test(s)" in line for line in said), said


def test_each_line_of_gtest_run_leaves_at_once():
    if os.name != "posix":
        return
    _, said = hung_run(FAKE_HANG_AFTER="Suite*-SuiteB")
    assert "SuiteA: running" in said and "fake: in Suite*-SuiteB.*" in said, said
    assert said.index("SuiteA: running") < said.index("fake: in Suite*-SuiteB.*"), said


def test_a_suite_that_hangs_with_no_report_is_red_and_the_next_suite_still_runs():
    if os.name != "posix":
        return
    code, said = hung_run(FAKE_HANG_BEFORE="Suite*-SuiteB")
    assert code == 1, (code, said)
    assert "SuiteA: did not end in 2 s (no report: it had not finished its tests)" in said, said
    assert "SuiteA: left no report" in said and "SuiteB: running" in said, said


def test_with_red_is_data_a_hung_suite_is_red_only_without_its_report():
    if os.name != "posix":
        return
    code, said = hung_run(red_is_data=True, FAKE_HANG_AFTER="Suite*-SuiteB")
    assert code == 0, (code, said)
    assert "SuiteA: did not end in 2 s (its report is written: the exit hangs)" in said, said
    code, said = hung_run(red_is_data=True, FAKE_HANG_BEFORE="Suite*-SuiteB")
    assert code == 1, (code, said)


HUNG_SUITE_TESTS = ("test_a_suite_that_never_exits_is_red_and_the_next_suite_still_runs", "test_each_line_of_gtest_run_leaves_at_once",
                    "test_a_suite_that_hangs_with_no_report_is_red_and_the_next_suite_still_runs",
                    "test_with_red_is_data_a_hung_suite_is_red_only_without_its_report")


def group_compile_only(doc) -> list:
    """stop_after=objects: the leg compiles the touched directories' objects and stops; the gate and the publish do not run; a whole run is unchanged."""
    jobs = doc["jobs"]
    steps = {st.get("name"): st for st in jobs["build"]["steps"]}
    order = [st.get("name") for st in jobs["build"]["steps"]]
    out = []
    objects = outcome(jobs, {}, gtests="false", kind="candidate", stop_after="objects")
    out.append(("compile-only: the gate and the publish are skipped, the gtest jobs are green with no step run",
                objects["gate"] == "skipped" and objects["publish"] == "skipped"
                and all(objects[j] == "success" for j in GTEST_JOBS)))
    whole = outcome(jobs, {}, gtests="false", kind="candidate")
    out.append(("compile-only: a run that does not stop gates as before", whole["gate"] == "success"))
    on = context("false", stop_after="objects")
    off = context("false")
    out.append(("compile-only: the objects step runs on every leg, in a compile-only run and in a whole one",
                OBJECTS_STEP in steps and e.step_runs(steps[OBJECTS_STEP], on) and e.step_runs(steps[OBJECTS_STEP], off)
                and e.step_runs(steps[OBJECTS_STEP], context("false", leg="win-x86_64"))))
    out.append(("compile-only: it comes before the browser's build and nothing in the leg compiles before it",
                OBJECTS_STEP in order and order.index(OBJECTS_STEP) < order.index("Build")
                and order.index("The CI's .mozconfig, in layers") < order.index(OBJECTS_STEP)))
    out.append(("compile-only: every step of the browser's build and package is off with stop_after=objects, and on without it",
                all(n in steps and not e.step_runs(steps[n], on) for n in AFTER_THE_OBJECTS)
                and all(n + upload_rule.SECOND in steps and not e.step_runs(steps[n + upload_rule.SECOND], dict(on, steps={steps[n]["id"]: {"outcome": "skipped"}}))
                        for n in AFTER_THE_OBJECTS if n.startswith("Upload "))   # the second attempt of an upload that was skipped is skipped with it
                and all(e.step_runs(steps[n], context("false", leg="linux-x86_64")) for n in ("Build", "Package + validate", "Upload build artifact"))))
    linked = outcome(jobs, {}, gtests="false", kind="candidate", stop_after="link")
    out.append(("link-only: the gate and the publish are skipped, the gtest jobs are green with no step run",
                linked["gate"] == "skipped" and linked["publish"] == "skipped" and linked["hook-tests-judge"] == "skipped"
                and all(linked[j] == "success" for j in GTEST_JOBS)))
    link = context("false", stop_after="link")
    after_build = {"steps": {"build": {"outcome": "success"}}}
    out.append(("link-only: the objects step, the build and its link run, and lavapipe's wait; no step of the package does",
                all(e.step_runs(steps[n], link) for n in (OBJECTS_STEP,) + UP_TO_THE_LINK)
                and e.step_runs(steps["Build - the link"], dict(link, **after_build))
                and not any(e.step_runs(steps[n], link) for n in AFTER_THE_LINK)))
    out.append(("link-only: the objects step is strict, as in a compile-only run",
                e.evaluate("needs.plan.outputs.stop_after != '' && '--strict' || ''", link) == "--strict"
                and e.evaluate("needs.plan.outputs.stop_after == ''", link) is False))
    step = steps[OBJECTS_STEP]
    strict = "${{ needs.plan.outputs.stop_after != '' && '--strict' || '' }}"
    out.append(("compile-only: the objects step fails the leg only with stop_after=objects (--strict), and in a whole candidate neither its exit nor a crash stops the leg",
                "scripts/ci objects" in step["run"] and "$STRICT" in step["run"] and step["env"]["STRICT"] == strict
                and step["continue-on-error"] == "${{ needs.plan.outputs.stop_after == '' }}"
                and e.evaluate("needs.plan.outputs.stop_after != '' && '--strict' || ''", on) == "--strict"
                and e.evaluate("needs.plan.outputs.stop_after != '' && '--strict' || ''", off) == ""
                and e.evaluate("needs.plan.outputs.stop_after == ''", on) is False
                and e.evaluate("needs.plan.outputs.stop_after == ''", off) is True))
    out.append(("compile-only: the compile cache is saved after the objects step even when the build never ran",
                "steps.objects.outcome == 'success'" in steps["Compile cache - save this leg's"]["if"]
                and "steps.objects.outcome == 'failure'" in steps["Compile cache - save this leg's"]["if"]))
    plan_run = next(st["run"] for st in jobs["plan"]["steps"] if st.get("id") == "plan")
    plan_env = next(st["env"] for st in jobs["plan"]["steps"] if st.get("id") == "plan")
    out.append(("compile-only: the input reaches the plan, and the plan's output reaches the legs and the gate (nothing re-launches a run with it any more)",
                plan_env.get("STOP_AFTER") == "${{ inputs.stop_after }}" and '--stop-after "$STOP_AFTER"' in plan_run
                and jobs["plan"]["outputs"].get("stop_after") == "${{ steps.plan.outputs.stop_after }}"))
    inputs = doc[True]["workflow_dispatch"]["inputs"]
    out.append(("compile-only: stop_after is an input, empty by default",
                inputs["stop_after"]["default"] == "" and inputs["stop_after"]["type"] == "string"))
    import yaml

    called = yaml.safe_load((WORKFLOW.parent / "checks.yml").read_text(encoding="utf-8"))
    texts = [st for st in called["jobs"]["tree"]["steps"] if "stealth_check_sources.py" in st.get("run", "")]
    out.append(("checks: build/stealth_check_sources.py and build/stealth_check_build_files.py run on the materialized tree, in the job the publish waits for (the legs run beside it)",
                len(texts) == 1 and "build/stealth_check_build_files.py" in texts[0]["run"] and "continue-on-error" not in texts[0]
                and "build" not in jobs["checks"].get("needs", []) and "checks" not in jobs["py-deps-build-core"]["needs"] and "checks" in jobs["publish"]["needs"]
                and jobs["checks"]["uses"] == "./.github/workflows/checks.yml"))
    return out


def group_gtest(doc) -> list:
    jobs = doc["jobs"]
    out = []
    inputs = doc[True]["workflow_dispatch"]["inputs"]
    # The default filter is nobody's text: the input is empty, and the plan builds the filter from the series' tools/gtest-suites.json (a run that names none runs every suite
    # of it: scripts/release_plan.py, tested by scripts/test_release_plan.py). The three places that held the list by hand (this input, the plan, the tests) hold none.
    out.append(("gtests: the workflow has no list of suites of its own: the input gtest_filter is empty by default, and its description names the series' file",
                inputs["gtest_filter"]["default"] == "" and "tools/gtest-suites.json" in inputs["gtest_filter"]["description"]
                and not re.search(r"Stealth\w+\.\*:Stealth\w+\.\*", WORKFLOW.read_text(encoding="utf-8"))))
    sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
    import release_plan
    plan_run = next(st["run"] for st in jobs["plan"]["steps"] if st.get("id") == "plan")
    out.append(("gtests: the plan has no default list (release_plan.DEFAULT_GTEST_FILTER is gone) and is handed the series' file at the series' commit",
                not hasattr(release_plan, "DEFAULT_GTEST_FILTER") and '--gtest-suites .series/tools/gtest-suites.json' in plan_run
                and any(st.get("with", {}).get("path") == ".series" and "actions/checkout" in st.get("uses", "")
                        for st in itertools.takewhile(lambda s: s.get("id") != "plan", jobs["plan"]["steps"]))))
    import yaml
    republish = next(st["run"] for st in yaml.safe_load((WORKFLOW.parent / "republish.yml").read_text(encoding="utf-8"))["jobs"]["plan"]["steps"]
                     if st.get("id") == "plan")
    out.append(("gtests: republish.yml's plan is handed the same file", "--gtest-suites .series/tools/gtest-suites.json" in republish))
    for job in GTEST_JOBS:
        run_step = next(st for st in jobs[job]["steps"] if st.get("name") == "Engine gtests (gtests=true only)")
        out.append(("gtests: %s hands gtest_run.py the series' tools/gtest-suites.json, the one list of which suite is on which platform" % job,
                    "--gtest-suites .series/tools/gtest-suites.json" in run_step["run"]))
    # three readers: the two gtest jobs and the step that records the filter in `source-commit` for the reuse
    # (a run that reuses these bytes must have run the gtests it would run: scripts/ci/reuse_run.py). None of them falls back on `*`.
    values = []
    build_steps = {s.get("name", ""): s for s in jobs["build"]["steps"]}
    for job, steps in (("gtest-cross", jobs["gtest-cross"]["steps"]), ("gtest-linux", jobs["gtest-linux"]["steps"]),
                       ("build", jobs["build"]["steps"])):
        for s in steps:
            for key, value in s.get("env", {}).items():
                if key.startswith("GTEST_FILTER"):
                    values.append((job, str(value)))
    out.append(("gtests: an empty filter never turns into *: no job falls back on its own (%d read it)" % len(values),
                len(values) == 3 and all(e.render(v, context(gtest_filter="")) == "" for _, v in values)
                and all(e.render(v, context()) == FILTER for _, v in values)))
    linux = jobs["gtest-linux"]
    steps = {s.get("name", ""): s for s in linux["steps"]}
    run = steps["Engine gtests (gtests=true only)"]["run"]
    out.append(("gtests: Linux has the old step's limit, 180, which held the link too", linux["timeout-minutes"] == 180))
    for job, leg in (("gtest-linux", "linux-x86_64"), ("gtest-cross", "win-x86_64")):
        reports = next((s for s in jobs[job]["steps"] if s.get("name") == "What each suite did"), {})
        out.append(("gtests: %s keeps each suite's report as an artifact, also when it is red" % job,
                    reports.get("with", {}).get("name") == "gtest-reports-%s" % leg and "always()" in reports.get("if", "")
                    and not upload_rule.pair_problems_of(jobs[job]["steps"], reports)
                    and any("--reports gtest-reports" in s.get("run", "") and "gtest_run.py" in s.get("run", "") for s in jobs[job]["steps"])))
    window = {s.get("name", ""): s for s in jobs["gtest-cross"]["steps"]}
    out.append(("gtests: Windows runs gtest_run.py, from the series' copy", "gtest_run.py --root gtest-run" in window["Engine gtests (gtests=true only)"]["run"]
                and "actions/checkout" in window["The series (this repository, this commit)"]["uses"]))
    script = re.search(r"\.series/platform/ci/src/scripts/ci/(\S+)", run)
    out.append(("gtests: Linux runs gtest_run.py under a display, from the series' copy, which needs no tree",
                'xvfb-run -a -s "-screen 0 1280x1024x24 -noreset" python3 ' in run and script and (HERE / script.group(1)).is_file()
                and "actions/checkout" in steps["The series (this repository, this commit)"]["uses"]))
    names = list(steps)
    display = steps["A display"]["run"]
    deps = jobs.get("linux-deps-gtest", {})
    fetched = steps.get("The Linux packages (the run's linux-deps-gtest job, no mirror)", {})
    out.append(("gtests: Linux reads no mirror: its packages come from the run's linux-deps-gtest repository (xvfb and gdb), by name with --no-download, after a download of that "
                "artifact and before the gtests; no apt line of its own, no timeouts file to protect one",
                deps.get("uses") == "./.github/workflows/linux-deps.yml" and deps.get("with") == {"name": "gtest", "packages": "xvfb gdb libavcodec60"} and "needs" not in deps and "if" not in deps
                and str(fetched.get("uses", "")).startswith("actions/download-artifact") and fetched["with"] == {"name": "${{ needs.linux-deps-gtest.outputs.artifact }}", "path": "/tmp/linux-deps"}
                and "apt - network timeouts and retries" not in steps
                and [l.strip() for l in display.splitlines() if "apt-get" in l] == ["sudo apt-get $APT update",
                                                                                  "sudo apt-get $APT install -y --no-download --no-install-recommends $(cat /tmp/linux-deps/roots.txt)"]
                and steps["A display"]["timeout-minutes"] == 20
                and names.index("The Linux packages (the run's linux-deps-gtest job, no mirror)") < names.index("A display") < names.index("Engine gtests (gtests=true only)")))
    with tempfile.TemporaryDirectory() as tmp:
        tree = Path(tmp)
        (tree / "obj-rel" / "dist" / "bin").mkdir(parents=True)
        (tree / "obj-rel" / "dist" / "bin" / "firefox").write_text("x")
        make = build_steps["The leg - its gtest binaries, for a job on GitHub's runners"]["run"].splitlines()
        lines = [l for l in make if l.strip() and "phase gtest" not in l and not l.strip().startswith("#")]
        done = subprocess.run(["bash", "-ec", "\n".join(lines)], cwd=tree, capture_output=True, text=True)
        listed = subprocess.run(["tar", "-tf", str(tree / "gtest-bin.tar")], capture_output=True, text=True).stdout.split()
        out.append(("gtests: the leg's tar holds bin and the directory mach ran them from, also when that is empty (%s)" % done.stderr[:80],
                    done.returncode == 0 and "bin/firefox" in listed and "gtest/" in listed))

        root = tree / "run"
        (root / "bin").mkdir(parents=True)
        record = tree / "calls.jsonl"
        fake_firefox(root / "bin" / "firefox", record=record)

        def go(gtest_filter, suites="SuiteA SuiteB", fail=""):
            record.write_text("")
            old = dict(os.environ)
            os.environ.update(FAKE_SUITES=suites, FAKE_FAIL=fail)
            said = []
            try:
                code = gtest_run.run(root, gtest_filter, out=said.append, gtest_suites=SUITES)
            finally:
                os.environ.clear()
                os.environ.update(old)
            return code, [json.loads(l) for l in record.read_text().splitlines()], said

        code, calls, said = go("Suite*")
        env = calls[0]["env"] if calls else {}
        out.append(("gtests: one process per suite, one after the other, as mach's -unittest and no more",
                    code == 0 and len(calls) == 2 and all(c["argv"] == ["-unittest"] for c in calls)))
        bin_dir = str(root / "bin")
        out.append(("gtests: what mach sets: MOZ_XRE_DIR, MOZ_GMP_PATH, MOZ_RUN_GTEST, PYTHON, MOZ_WEBRENDER=0, MOZ_ENABLE_INC_ORIGIN_INIT=0",
                    env.get("MOZ_XRE_DIR") == bin_dir and env.get("MOZ_RUN_GTEST") == "True" and env.get("MOZ_WEBRENDER") == "0"
                    and env.get("MOZ_ENABLE_INC_ORIGIN_INIT") == "0" and env.get("PYTHON") == sys.executable
                    and env.get("MOZ_GMP_PATH") == os.pathsep.join(os.path.join(bin_dir, p, "1.0") for p in ("gmp-fake", "gmp-fakeopenh264"))))
        out.append(("gtests: from the directory mach runs them from", all(c["cwd"] == str(root / "gtest") for c in calls)))
        out.append(("gtests: each process has the filter narrowed to its suite", [c["env"]["GTEST_FILTER"] for c in calls]
                    == ["Suite*-SuiteB.*", "Suite*-SuiteA.*"]))
        out.append(("gtests: what ran is said", any("Ran 2 test(s) from 2 test suite(s)" in l for l in said)))
        code, calls, said = go("Suite*", fail="Suite*-SuiteA")
        out.append(("gtests: a red suite is a red job, and the others still ran", code == 3 and len(calls) == 2))
        code, calls, said = go("Nothing*", suites="")
        out.append(("gtests: a filter that matches nothing is red, not a pass", code != 0 and not calls))
        out.append(("gtests: an empty filter is refused", go("")[0] != 0))
        code, calls, said = go("SuiteA.*:SuiteB.*:Gone.*")
        out.append(("gtests: a suite the filter names and that is not there is red, naming it, and the others ran",
                    code != 0 and len(calls) == 2 and any("Gone" in l for l in said)))
        out.append(("gtests: a pattern is not a name", go("SuiteA.*:Gone*")[0] == 0))
        out.append(("gtests: a name in the negative part is not asked for", go("SuiteA.*:SuiteB.*-Gone.*")[0] == 0))
        out.append(("gtests: a suite of the other platform only is no loss here, of this one it is",
                    go("SuiteA.*:StealthWebGPUAdapter.*")[0] == 0 and go("SuiteA.*:StealthWebGPUBundledVulkan.*")[0] != 0))
        # the platform of each suite is the series' list's: StealthBundleFTFace is Linux-only (a Windows leg that named it said "the filter names suites that are
        # not there"), StealthBundleDWrite Windows-only; a suite the list marks is not asked for on the other leg, one it does not is
        code, calls, said = go("SuiteA.*:StealthBundleDWrite.*")
        out.append(("gtests: Linux: the Windows-only suite of the series' list (StealthBundleDWrite) is no loss", code == 0))
        code, calls, said = go("SuiteA.*:StealthBundleFTFace.*")
        out.append(("gtests: Linux: the Linux-only suite of the series' list (StealthBundleFTFace) that is not there is the error, named",
                    code != 0 and any("StealthBundleFTFace" in l for l in said)))
        out.append(("gtests: Linux: the Linux-only suite is there and run", go("SuiteA.*:StealthBundleFTFace.*", suites="SuiteA StealthBundleFTFace")[0] == 0))
        grown = SUITES + [{"suite": "StealthANewWindowsSuite", "windows_only": True, "linux_only": False}]

        def go_with(rows, gtest_filter):
            old = dict(os.environ)
            os.environ.update(FAKE_SUITES="SuiteA", FAKE_FAIL="")
            said = []
            try:
                return gtest_run.run(root, gtest_filter, out=said.append, gtest_suites=rows), said
            finally:
                os.environ.clear()
                os.environ.update(old)
        out.append(("gtests: a suite added to the series' list as Windows-only is no loss on Linux with no other change; without it in the list it is the error",
                    go_with(grown, "SuiteA.*:StealthANewWindowsSuite.*")[0] == 0 and go_with(SUITES, "SuiteA.*:StealthANewWindowsSuite.*")[0] != 0))
        code, said = go_with(None, "SuiteA.*")
        out.append(("gtests: with no list of the series' suites the run is red, saying so", code != 0 and any("gtest-suites.json" in l for l in said)))
        kept = tree / "kept"

        def go_kept():
            old = dict(os.environ)
            os.environ.update(FAKE_SUITES="SuiteA SuiteB/x", FAKE_FAIL="")
            try:
                return gtest_run.run(root, "Suite*", reports=kept, out=lambda _: None, gtest_suites=SUITES)
            finally:
                os.environ.clear()
                os.environ.update(old)
        code = go_kept()
        out.append(("gtests: each suite's report stays where it was asked to", code == 0 and sorted(p.name for p in kept.iterdir()) == ["SuiteA.json", "SuiteB_x.json"]))
        # StealthSessionUdpProxy runs with the log of the SOCKS UDP layer and of the resolver, one file per process, kept in
        # the reports; the other suites run without MOZ_LOG (a test red on one platform whose cause the sources do not say
        # needs what the process said).
        logged_kept = tree / "logged-kept"
        record.write_text("")
        old = dict(os.environ)
        os.environ.update(FAKE_SUITES="StealthSessionUdpProxy SuiteB", FAKE_FAIL="")
        try:
            logged_code = gtest_run.run(root, "*", reports=logged_kept, out=lambda _: None, gtest_suites=SUITES)
        finally:
            os.environ.clear()
            os.environ.update(old)
        logged_calls = {c["env"]["GTEST_FILTER"].split(".")[0]: c["env"] for c in (json.loads(l) for l in record.read_text().splitlines())}
        udp = logged_calls.get("StealthSessionUdpProxy", {})
        out.append(("gtests: StealthSessionUdpProxy runs with MOZ_LOG sync,SOCKS-UDP:5,nsHostResolver:5, a file per process (%PID) in the reports",
                    logged_code == 0 and udp.get("MOZ_LOG") == "sync,SOCKS-UDP:5,nsHostResolver:5"
                    and udp.get("MOZ_LOG_FILE") == str(logged_kept / "StealthSessionUdpProxy.moz-log" / "moz-%PID.log")
                    and (logged_kept / "StealthSessionUdpProxy.moz-log").is_dir()))
        out.append(("gtests: the other suites run without MOZ_LOG", "MOZ_LOG" not in logged_calls.get("SuiteB", {"MOZ_LOG": 1})
                    and "MOZ_LOG_FILE" not in logged_calls.get("SuiteB", {"MOZ_LOG_FILE": 1})))
        # StealthWindowsVersion proves that the process reads the declaration its launcher gave it: its leg declares the version the core gives to
        # seed 3; StealthWindowGeometry has it too (its fullscreen tests go through StealthAssertDeclarationsComplete, which on Windows asks for
        # the declared version); no other suite has the variable.
        version_kept = tree / "version-kept"
        record.write_text("")
        old = dict(os.environ)
        os.environ.pop("STEALTHFOX_WINDOWS_VERSION", None)
        os.environ.update(FAKE_SUITES="StealthWindowsVersion StealthWindowGeometry SuiteB", FAKE_FAIL="")
        try:
            version_code = gtest_run.run(root, "*", reports=version_kept, out=lambda _: None, gtest_suites=SUITES)
        finally:
            os.environ.clear()
            os.environ.update(old)
        version_calls = {c["env"]["GTEST_FILTER"].split(".")[0]: c["env"] for c in (json.loads(l) for l in record.read_text().splitlines())}
        out.append(("gtests: StealthWindowsVersion and StealthWindowGeometry run with STEALTHFOX_WINDOWS_VERSION=10.0.26200.9711, and no other suite has the variable",
                    version_code == 0 and version_calls.get("StealthWindowsVersion", {}).get("STEALTHFOX_WINDOWS_VERSION") == "10.0.26200.9711"
                    and version_calls.get("StealthWindowGeometry", {}).get("STEALTHFOX_WINDOWS_VERSION") == "10.0.26200.9711"
                    and "STEALTHFOX_WINDOWS_VERSION" not in version_calls.get("SuiteB", {"STEALTHFOX_WINDOWS_VERSION": 1})))
        # A suite that dies on a signal: named, and its core read into the log and the reports
        # (candidate 42473169415 said "exited -11" and nothing else).
        cores, crash_kept = tree / "cores", tree / "crash-kept"
        cores.mkdir()
        gdb = tree / "fake-gdb"
        gdb.write_text("#!/bin/sh\necho 'Thread 1 (LWP 7):'\necho '#0  crashed_here () at Fake.cpp:7'\necho args: $*\n",
                       encoding="utf-8", newline="\n")
        gdb.chmod(gdb.stat().st_mode | stat.S_IEXEC)

        def go_crash(with_cores):
            old = dict(os.environ)
            os.environ.update(FAKE_SUITES="SuiteA SuiteB", FAKE_FAIL="", FAKE_CRASH="Suite*-SuiteB",
                              FAKE_CORES=str(cores) if with_cores else "")
            said = []
            try:
                code = gtest_run.run(root, "Suite*", reports=crash_kept, out=said.append,
                                     cores=cores if with_cores else None, debugger=str(gdb), gtest_suites=SUITES)
            finally:
                os.environ.clear()
                os.environ.update(old)
            return code, said
        if sys.platform.startswith("linux"):
            code, said = go_crash(True)
            trace = crash_kept / "SuiteA.backtrace.txt"
            out.append(("gtests: a suite killed by a signal is red and named (SIGSEGV), its core read: every thread in the log and in the reports, the core dropped, the next suite still ran",
                        code != 0 and "SuiteA: exited -11 (SIGSEGV)" in said
                        and "SuiteA: #0  crashed_here () at Fake.cpp:7" in said
                        and trace.is_file() and "crashed_here" in trace.read_text()
                        and "thread apply all bt 40" in trace.read_text() and str(root / "bin" / "firefox") in trace.read_text()
                        and not list(cores.iterdir()) and "SuiteB: running" in said))
            code, said = go_crash(False)
            out.append(("gtests: without --cores the signal is still named, and nothing is looked for",
                        code != 0 and "SuiteA: exited -11 (SIGSEGV)" in said and not any("crashed_here" in l for l in said)))
        else:
            print("skip  gtests: a suite killed by a signal: Linux only")
        out.append(("gtests: the signal's name, also for one Python has no name for",
                    gtest_run.signal_name(-11) == "SIGSEGV" and gtest_run.signal_name(-200) == "signal 200"))
        cores_run = steps["Engine gtests (gtests=true only)"]["run"]
        out.append(("gtests: Linux installs gdb with the display, points core_pattern at the job, and hands gtest_run the directory",
                    deps.get("with", {}).get("packages") == "xvfb gdb libavcodec60" and "$(cat /tmp/linux-deps/roots.txt)" in display
                    and cores_run.index("mkdir -p gtest-cores") < cores_run.index('kernel.core_pattern="$PWD/gtest-cores/core.%e.%p.%t"')
                    < cores_run.index("--cores gtest-cores")))
        (root / "bin" / "firefox").rename(root / "bin" / "firefox.exe")
        code, calls, said = go("SuiteA.*:SuiteB.*")
        out.append(("gtests: Windows: firefox.exe with the arguments the green candidate gave it, the launcher waits",
                    code == 0 and len(calls) == 2 and all(c["argv"] == ["-unittest", "--gtest_death_test_style=threadsafe", "--wait-for-browser"] for c in calls)
                    and calls[0]["env"].get("MOZ_GMP_PATH", "").count("gmp-fake") == 2 and all(c["cwd"] == str(root / "gtest") for c in calls)))
        out.append(("gtests: Windows: the suite only Linux has is no loss, one Windows has is",
                    go("SuiteA.*:StealthWebGPUBundledVulkan.*")[0] == 0 and go("SuiteA.*:StealthWebGPUAdapter.*")[0] != 0))
        out.append(("gtests: Windows: the real case, StealthBundleFTFace (Linux-only in the series' list) is no loss; StealthBundleDWrite (Windows-only) that is not there is the error",
                    go("SuiteA.*:StealthBundleFTFace.*")[0] == 0 and go("SuiteA.*:StealthBundleDWrite.*")[0] != 0))
    suites_py = ROOT / "testing" / "gtest" / "suites.py"
    if suites_py.is_file():
        spec = {}
        exec(compile(suites_py.read_text(encoding="utf-8"), str(suites_py), "exec"), spec)
        names = ["A", "B", "C/D"]
        made = list(spec["suite_filters"](names))
        # Mozilla's leaves a ":" on the last suite's list, and an empty pattern matches nothing.
        same = all(f.create(flt).rstrip(":") == gtest_run.only_suite(flt, names, f.suite)
                   for f in made for flt in ("*", "A*:B*", "A*-A.x", FILTER))
        regex = "SuiteA.\n  One\nC/D.  # TypeParam = int\n  Two\nnoise\n"
        out.append(("gtests: the same filters and suite names as Mozilla's testing/gtest/suites.py",
                    same and gtest_run.suite_names(regex) == ["SuiteA", "C/D"]))
    return out


def lavapipe_jobs(run: str):
    words = shlex.split(run.splitlines()[0] if "lavapipe_build.py" in run.splitlines()[0] else
                        next(l for l in run.splitlines() if "lavapipe_build.py" in l))
    at = words.index("scripts/ci/lavapipe_build.py")
    rest = words[at:]
    return rest[rest.index("--jobs") + 1] if "--jobs" in rest else None


def group_build_steps(doc) -> list:
    jobs = doc["jobs"]
    steps = {s.get("name", ""): s for s in jobs["build"]["steps"]}
    names = list(steps)
    out = []
    out.append(("lavapipe: the build's job count, one source: CI_PARALLEL, and 4 where the build's is 4",
                lavapipe_jobs(steps["WebGPU's Vulkan driver (linux-x86_64) - build"]["run"]) == "${CI_PARALLEL:-4}"
                and "CI_PARALLEL=$PARALLEL" in steps["The leg - compile jobs from its limits"]["run"]))
    key = steps["Compile cache - the sccache binary, if built before"]["with"]["key"]
    rendered = [e.render(key, context(leg=leg)) for leg in ("linux-x86_64", "win-x86_64")]
    out.append(("sccache binary: the key names the runner's system and architecture, its image and the pinned version, the same on every leg (%s)" % rendered[0],
                rendered[0] == rendered[1] and rendered[0].startswith("sccache-bin-Linux-X64-ubuntu-24.04-v") and "-node" not in rendered[0]))

    save = steps["Compile cache - save this leg's"]
    tools = steps["Toolchains - save"]
    worth = steps["Compile cache - is this leg's upload worth it"]

    def ctx(outcome_, worth_="true", hit=""):
        c = context()
        c["needs"] = {"plan": {"outputs": {"compile_cache": "disk"}}}
        c["steps"] = {"build": {"outcome": outcome_, "outputs": {"compiled": "true"}}, "cache-worth": {"outputs": {"save": worth_}},
                      "toolchains": {"outputs": {"cache-hit": hit}}}
        return c
    out.append(("cancel: no save starts: GitHub cuts the job 5:00 after it, and the upload takes 15",
                not e.step_runs(save, ctx("cancelled"), cancelled=True) and not e.step_runs(save, ctx("success"), cancelled=True)
                and not e.step_runs(tools, ctx("success"), cancelled=True) and not e.step_runs(worth, ctx("success"), cancelled=True)))
    out.append(("cancel: a failed build still saves, and a green one, if worth it",
                e.step_runs(save, ctx("failure"), failed=True) and e.step_runs(save, ctx("success"))
                and e.step_runs(worth, ctx("failure"), failed=True) and not e.step_runs(save, ctx("success", "false"))))
    out.append(("cancel: a build that never started saves nothing", not e.step_runs(save, ctx("skipped"), failed=True)))
    a, b = [e.render(save["with"]["key"], dict(context(attempt=n), github=dict(context(attempt=n)["github"], run_attempt=n))) for n in ("1", "2")]
    out.append(("cache key: another attempt another key: a second save on one key is refused and the step stays green", a != b))
    restore = steps["Compile cache - restore this leg's last one"]
    out.append(("cache key: and the entry a run saves is the one its restore names, read by the leg's prefix",
                restore["with"]["key"] == save["with"]["key"] and a.startswith(e.render(restore["with"]["restore-keys"], context()))))
    text = WORKFLOW.read_text(encoding="utf-8")
    out.append(("cancel: the file no longer promises a save on a cancel", "they are the ones the cache is for" in text and "or was cancelled" not in text))
    out.append(("worth: the newest entry is what the next run restores", e.step_runs(worth, ctx("success"))))
    out.append(("worth: it reads the disk against what the restore brought, and the snapshot comes before the build",
                "--dir" in worth["run"] and "$RUNNER_TEMP/sccache-restored.json" in worth["run"]
                and "$RUNNER_TEMP/sccache-restored.json" in steps["Compile cache - what this build starts from"]["run"]
                and names.index("Compile cache - what this build starts from") < names.index("Build")))
    start = steps["Compile cache - what this build starts from"]["run"]
    heat = steps["Compile cache - cold or warm, from its hits"]
    out.append(("heat: a restored entry does not read as warm; the summary says cold or warm from the hits, after the stats",
                "starts from" not in start and "cache_rules.py heat" in heat["run"] and "GITHUB_STEP_SUMMARY" in heat["run"]
                and names.index("Compile cache - the build used the pinned sccache") < names.index("Compile cache - cold or warm, from its hits")))

    runs_on = jobs["build"]["runs-on"]
    got = []
    for leg in legs.LEGS:
        for attempt in ("1", "2"):
            c = context(attempt=attempt, leg=leg.leg)
            c["matrix"] = {"runner": leg.runner, "leg": leg.leg}
            got.append(e.render(runs_on, c) == leg.runner)
    out.append(("rerun: a leg's runs-on is its own runner, the matrix's and nothing else, in the first attempt, in a re-run of failed jobs and in a full re-run: the platform gives each a machine",
                runs_on == "${{ matrix.runner }}" and len(got) == 2 * len(legs.LEGS) and all(got)))
    refused = outcome(jobs, {"build": "failure"}, attempt="2")
    out.append(("rerun: no job refuses a re-run: a re-run of failed jobs runs the same graph as the first attempt, so the build's failure is the only red",
                refused["build"] == "failure"
                and not any(("run_attempt" in str(j.get("if", ""))) or ("attempt" in str(j.get("if", ""))) for j in jobs.values())))
    out.append(("rerun: the file no longer promises a rerun of the fallen leg alone", "ricompila la sola gamba" not in text and "refuses the job at once" not in text))

    disk = steps["Compile cache - sccache keeps it on the runner's disk"]["run"]
    server = steps["Compile cache - the leg's server, which alone logs"]
    others = json.dumps(jobs["build"].get("env", {})) + json.dumps([s.get("env", {}) for s in jobs["build"]["steps"] if s.get("name") != "Build"])
    build_log = (steps["Build"].get("env") or {}).get("SCCACHE_LOG", "")
    # The clients compile here (SCCACHE_CLIENT_SIDE without MOZ_AUTOMATION), so the names of
    # the misses can only come from them: the Build step alone, the one module that says hit
    # or miss, on the leg; never all of sccache's debug in the build's output.
    out.append(("sccache log: the clients get the hit-or-miss lines alone, in the Build step alone, and no step SCCACHE_ERROR_LOG",
                "SCCACHE_LOG" not in disk and "SCCACHE_ERROR_LOG" not in disk and "SCCACHE_LOG" not in others
                and "SCCACHE_ERROR_LOG" not in others and "sccache::compiler::compiler=debug" in build_log and "matrix" not in build_log
                and "'debug'" not in build_log))
    words = shlex.split(server["run"])
    out.append(("sccache log: the server alone, started with them, by the pinned path, whenever the compile cache is on",
                words[:2] == ["SCCACHE_LOG=debug", 'SCCACHE_ERROR_LOG=$RUNNER_TEMP/sccache-debug.log'] and words[2:] == ["$SCCACHE_PATH", "--start-server"]
                and server["if"] == "needs.plan.outputs.compile_cache == 'disk'"))
    out.append(("sccache log: after the restore, which its index reads, and before anything compiles",
                names.index("Compile cache - restore again if the first brought nothing") < names.index("Compile cache - the leg's server, which alone logs") < names.index("Build")))
    misses = steps["Compile cache - which objects missed, by name"]["run"]
    events = steps["Upload this leg's events"]["with"]["path"]
    out.append(("sccache log: only the names leave the leg", "$RUNNER_TEMP/sccache-debug.log" in misses and "Cache miss in" in misses
                and "sccache-misses.txt" in events and "sccache-debug" not in events))

    package = steps["Package + validate"]["env"]["XZ_OPT"]
    value = e.render(package, context())
    out.append(("xz: threads and blocks they can share, on every leg: the leg has a machine of its own", "-T16" in value and "--block-size=32MiB" in value
                and e.render(package, context(leg="win-x86_64")) == value))
    scripts = (HERE / "package_linux.sh").read_text(encoding="utf-8") + (HERE / "package_win.sh").read_text(encoding="utf-8")
    out.append(("xz: nothing the legs ship is the tar.xz: its own tar.gz of dist/firefox", "tar.xz" not in scripts and "-czf" in scripts and "out/$ASSET" in scripts))
    if shutil.which("xz"):
        with tempfile.TemporaryDirectory() as tmp:
            data = Path(tmp) / "in"
            data.write_bytes(os.urandom(1 << 20) * 64)
            env = dict(os.environ, XZ_OPT=value)
            # With PGO, as toolkit/moz.configure asks and python/mozbuild/mozbuild/action/package.py says it.
            done = subprocess.run(["xz", "--compress", "--stdout", "-9", "--extreme", "-vv", str(data)], env=env, capture_output=True)
            back = subprocess.run(["xz", "--decompress", "--stdout"], input=done.stdout, capture_output=True)
            mib = re.search(r"([\d,]+) MiB of memory", done.stderr.decode())
            used = int(mib.group(1).replace(",", "")) if mib else None
            threads = re.search(r"Using up to (\d+) threads", done.stderr.decode())
            out.append(("xz: its own count at -9e keeps the 16 threads, under the limit and the machine's free memory (%s MiB), and the bytes come back" % used,
                        back.stdout == data.read_bytes() and used is not None and used <= 16384 and threads and threads.group(1) == "16"))

    shim = steps["The leg - its linker asks for huge pages"]
    linux_ctx, win_ctx = context(leg="linux-x86_64"), context(leg="win-x86_64")
    out.append(("huge pages: the stand-in on the Linux leg only, before anything links",
                e.step_runs(shim, linux_ctx) and not e.step_runs(shim, win_ctx)
                and names.index("The leg - its linker asks for huge pages") < names.index("Build")))
    tunable = steps["Build"]["env"]["GLIBC_TUNABLES"]
    out.append(("huge pages: in the build's environment on Windows only: Linux's has it from its stand-in",
                e.render(tunable, win_ctx) == "glibc.malloc.hugetlb=1" and e.render(tunable, linux_ctx) == ""))
    gathered = set(jobs["build"].get("env", {}))
    for s in jobs["build"]["steps"]:
        gathered |= set(s.get("env", {}))
        gathered |= set(re.findall(r'echo "([A-Z][A-Z0-9_]+)=', s.get("run", "")))
    with tempfile.TemporaryDirectory() as shim_dir:
        sink = sys.stderr
        sys.stderr = open(os.devnull, "w", encoding="utf-8")
        try:
            said_env = {line.split("=", 1)[0] for line in linker_shim.write(Path(shim_dir), Path("/x"))}
        finally:
            sys.stderr.close()
            sys.stderr = sink
    out.append(("huge pages: LINKER is set nowhere: not by a step, not by the stand-in, not in a job's environment",
                said_env == {"COMPILER_PATH"} and "LINKER" not in gathered and not re.search(r"\bLINKER=", text)))
    gathered |= said_env | {"CI_PARALLEL"}
    found_options = set()
    files = 0
    for pattern in CONFIGURE_FILES:
        for path in ROOT.glob(pattern):
            files += 1
            found_options |= set(re.findall(r'env="([A-Z0-9_]+)"', path.read_text(encoding="utf-8")))
    reach = sorted(gathered & found_options)
    out.append(("options: every variable the build job sets is checked against configure's %d files: none is an option, so none reaches about:buildconfig (%s)" % (files, reach),
                files >= 5 and "LINKER" in found_options and not reach))
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        clang_bin = tmp / "clang" / "bin"
        clang_bin.mkdir(parents=True)
        for name in ("ld.lld", "lld-link"):
            real = clang_bin / name
            real.write_text('#!/bin/sh\necho "$GLIBC_TUNABLES $0 $*"\n', encoding="utf-8", newline="\n")
            real.chmod(0o755)
        sink = sys.stderr
        sys.stderr = open(os.devnull, "w", encoding="utf-8")
        try:
            linux = linker_shim.write(tmp / "a", clang_bin, threads=48)
        finally:
            sys.stderr.close()
            sys.stderr = sink
        env = {k: v for k, v in os.environ.items() if k != "GLIBC_TUNABLES"}
        said = subprocess.run([str(tmp / "a" / "ld.lld"), "-o", "libxul.so", "a b"], env=env, capture_output=True, text=True).stdout.strip()
        other = subprocess.run([str(tmp / "a" / "ld.lld"), "-o", "../../dist/bin/libmozsandbox.so", "a"], env=env, capture_output=True, text=True).stdout.strip()
        out.append(("huge pages: Linux's through COMPILER_PATH, the real linker gets the arguments and the tunable, and keeps its name",
                    linux == ["COMPILER_PATH=%s" % (tmp / "a")]
                    and said == "glibc.malloc.hugetlb=1 %s --threads=48 --time-trace --disable-verify --lto-partitions=12 -o libxul.so a b" % (clang_bin / "ld.lld")))
        out.append(("lld's threads: ld.lld caps itself at 16 when not asked, so it is asked, first, so a later flag would still win",
                    said.split()[2] == "--threads=48"))
        out.append(("the link's own times: --time-trace (libxul.so.time-trace), to tell LTO's optimiser from its code generation, "
                    "and the events artifact keeps the file",
                    said.split()[3] == "--time-trace"
                    and "obj-rel/dist/bin/libxul.so.time-trace" in str(steps["Upload this leg's events"]["with"]["path"])
                    and "**" not in str(steps["Upload this leg's events"]["with"]["path"])))
        # The trace of candidate 41912498170: 320 s of serial optimisation, then 428 s of code
        # generation on one thread. The rule is partitions: as many as the threads of
        # the L3 group the link is pinned to, on both legs, and never through configure.
        # Not on Windows: there the split broke small executables, then xul.dll itself, an SEH
        # filter split from its function (llvm.localrecover, candidates 41989284692 and
        # 41993534158). Nothing in the workflow asks lld-link for partitions.
        text = WORKFLOW.read_text(encoding="utf-8")
        out.append(("lto partitions: 12 on libxul's ld.lld, with the verifier off; never on Windows, whose SEH filters they break; none in the mozconfig",
                    said.split()[5] == "--lto-partitions=12" and said.split()[4] == "--disable-verify" and linker_shim.LTO_PARTITIONS == 12
                    and "lldltopartitions" not in text and "_LINK_" not in text and "lld-link-shim" not in text
                    and "partitions" not in (HERE / "mozconfig.py").read_text(encoding="utf-8")))

    material = next(s for s in jobs["build"]["steps"] if "engine.py materialize" in s.get("run", ""))
    out.append(("source tree: each leg fetches and applies its own series on its own machine: nothing is shared between legs (no --shared, no folder of a node)",
                "--shared" not in material["run"] and "/srv/" not in json.dumps(jobs["build"])))
    pairs = {material["env"]["GIT_CONFIG_KEY_%d" % i]: material["env"]["GIT_CONFIG_VALUE_%d" % i]
             for i in range(int(material["env"]["GIT_CONFIG_COUNT"]))}
    position = [s.get("name", "") for s in jobs["build"]["steps"]]
    started = position.index(material["name"])
    waited = position.index("The source tree - materialized")
    between = jobs["build"]["steps"][started + 1:waited]
    out.append(("materialize: on every leg only what needs no tree runs beside it, the compile cache's restores, and it is waited for before anything reads the tree",
                len(between) == 2 and all("actions/cache/restore" in s.get("uses", "") and "hashFiles" not in json.dumps(s) for s in between)
                and "background.py start materialize" in material["run"]
                and "if" not in steps["The source tree - materialized"] and "background.py wait materialize" in steps["The source tree - materialized"]["run"]
                and (HERE / "background.py").is_file()))
    out.append(("materialize: only the index's form and the checkout's workers are configured",
                pairs == {"core.splitIndex": "true", "checkout.workers": "0"}))
    with tempfile.TemporaryDirectory() as tmp:
        repo = Path(tmp) / "r"
        repo.mkdir()

        def tree_with(extra):
            shutil.rmtree(repo / ".git", ignore_errors=True)
            base = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / "index"), GIT_AUTHOR_NAME="a", GIT_AUTHOR_EMAIL="a@a",
                        GIT_COMMITTER_NAME="a", GIT_COMMITTER_EMAIL="a@a", **extra)
            if os.path.exists(base["GIT_INDEX_FILE"]):
                os.unlink(base["GIT_INDEX_FILE"])

            def git(*args, data=None):
                return subprocess.run(["git", "-C", str(repo), *args], env=base, input=data, capture_output=True, check=True).stdout.decode().strip()
            git("init", "-q")
            for i in range(30):
                sha = git("hash-object", "-w", "--stdin", data=b"file %d\n" % i)
                git("update-index", "--add", "--cacheinfo", "100644,%s,d/f%d" % (sha, i))
            return git("write-tree")
        out.append(("materialize: the same tree with and without it, on this git", tree_with({}) == tree_with(material["env"])))
    return out


def group_beside(doc) -> list:
    jobs = doc["jobs"]
    steps = {s.get("name", ""): s for s in jobs["build"]["steps"]}
    names = list(steps)
    at = names.index
    out = []
    save, worth = steps["Compile cache - save this leg's"], steps["Compile cache - is this leg's upload worth it"]
    tools, end = steps["Toolchains - save"], steps["Build - the link"]
    for step, name in ((worth, "worth"), (save, "the save"), (tools, "the toolchains' save")):
        out.append(("beside the link: %s has a limit under the link's time, and past it the job goes on" % name,
                    0 < step.get("timeout-minutes", 0) <= 35 and step.get("continue-on-error") is True))
    keep = steps["The leg - keep them"]
    out.append(("gtests: the upload of the leg's gtest binaries has a limit", 0 < keep.get("timeout-minutes", 0) <= 60))
    start, done = steps["WebGPU's Vulkan driver (linux-x86_64) - build"], steps["WebGPU's Vulkan driver (linux-x86_64) - done"]
    gate = "Compile cache - the build used the pinned sccache"
    out.append(("beside the link: the saves come between the compiles and the link's end, the statistics' gate after it",
                at("Build") < at(worth["name"]) < at(save["name"]) < at(tools["name"]) < at(end["name"]) < at(gate)))
    out.append(("beside the link: a failed save never costs the link: nothing there can fail the job, and the link's step runs regardless",
                all(s.get("continue-on-error") is True for s in (worth, save, tools))))
    c = context()
    c["steps"] = {"build": {"outcome": "success", "outputs": {"compiled": "false"}}, "toolchains": {"outputs": {"cache-hit": ""}}, "cache-worth": {"outputs": {"save": "true"}}}
    c["needs"] = {"plan": {"outputs": {"compile_cache": "disk"}}}
    out.append(("beside the link: its step waits on every leg, after a failure, and not on a cancel",
                e.step_runs(end, c, failed=True) and not e.step_runs(end, c, cancelled=True)
                and e.step_runs(end, dict(c, matrix={"leg": "win-x86_64", "family": "win"}), failed=True)))
    out.append(("beside the link: toolchains saved only once they have compiled the whole build",
                not e.step_runs(tools, c) and e.step_runs(tools, dict(c, steps=dict(c["steps"], build={"outcome": "success", "outputs": {"compiled": "true"}})))))
    stop = steps["The leg - a cancel or a failure ends what runs beside the steps"]
    after_build = [s for s in jobs["build"]["steps"][at("Build") + 1:at(stop["name"])]]
    cancel_ctx = dict(c, steps=dict(c["steps"], build={"outcome": "cancelled", "outputs": {"compiled": "true"}}))
    out.append(("cancel: nothing runs between the Build step and the stop, so it comes at once, and the 5:00 cut cannot reach it",
                not any(e.step_runs(s, cancel_ctx, cancelled=True) for s in after_build) and stop.get("timeout-minutes", 1) <= 2))
    out.append(("beside the link: a cancel or a failure ends the work beside the steps, a green job does not",
                e.step_runs(stop, c, cancelled=True) and e.step_runs(stop, c, failed=True) and not e.step_runs(stop, c)
                and at("Build - the link") < at(stop["name"]) < at(gate)))
    build = steps["Build"]["run"]
    out.append(("the build: in the background on every leg (the saves and the link run beside it), the input checked in the Build step and again at the link",
                "background.py start build" in build and "background.py until-compiled build" in build
                and "--verify --strict" in end["run"] and "background.py wait build" in end["run"]
                and build.count("./mach build --keep-going") == 2 and build.count("input-watch") == 1 and "input-watch" in end["run"]))
    out.append(("gtests: the tier is built beside the browser's link (after the compiles, only when asked), waited for before the package, stopped on a cancel",
                build.index("background.py until-compiled build") < build.index("background.py start gtest -- python3 scripts/ci phase gtest -- ./mach build --keep-going recurse_gtest")
                and 'if [ "${{ needs.plan.outputs.gtests }}" = "true" ]; then' in build
                and 'if [ "${{ needs.plan.outputs.gtests }}" = "true" ]; then python3 scripts/ci/background.py wait gtest; fi' in end["run"]
                and "background.py stop build lavapipe gtest" in stop["run"] and at("Build - the link") < at("Package + validate")
                and at("Package + validate") < at("The leg - its gtest binaries, for a job on GitHub's runners")))
    words = shlex.split(start["run"].replace("\\\n", " "))
    out.append(("lavapipe: starts when the compiles are over and libxul links, at nice 19, as a phase whose log is kept",
                at("Build") < at("WebGPU's Vulkan driver (linux-x86_64) - its inputs") < at("WebGPU's Vulkan driver (linux-x86_64) - built before") < at(start["name"])
                and at(start["name"]) < at(end["name"]) and words[words.index("--nice") + 1] == "19"
                and words[words.index("--") + 1:words.index("--") + 5] == ["python3", "scripts/ci", "phase", "lavapipe"]))
    def lava(compiled, leg="linux-x86_64"):
        l = dict(c, matrix={"leg": leg})
        l["steps"] = dict(c["steps"], build={"outcome": "success", "outputs": {"compiled": compiled}})
        return l
    out.append(("lavapipe: a build that stops before the link does not start it; only on the Linux leg",
                e.step_runs(start, lava("true")) and not e.step_runs(start, lava("false")) and not e.step_runs(start, lava("true", "win-x86_64"))))
    out.append(("lavapipe: no configure of its own for its toolchain any more: by then the build has fetched it", "The toolchains, when their entry had none" not in steps))
    out.append(("lavapipe: a failure fails the leg: its wait has no way around it, and it comes before the package",
                done["run"].splitlines()[0] == "python3 scripts/ci/background.py wait lavapipe" and "continue-on-error" not in done
                and done["id"] == "lavapipe" and at(end["name"]) < at(done["name"]) < at("Package + validate")
                and done["run"].index("wait lavapipe") < done["run"].index("cp ")))
    out.append(("lavapipe: only the Linux leg, the one that ships it", "linux-x86_64" in start["if"]))
    upload = steps["Upload the logs of a failed build"]["with"]["path"]
    out.append(("lavapipe: its log is where the logs of a failed build are uploaded from", "logs/" in upload))

    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        old = os.environ.get("BG_DIR")
        os.environ["BG_DIR"] = str(tmp / "bg")
        script = str(HERE / "background.py")

        def bg(*args):
            return subprocess.run([sys.executable, "-B", script, *args], capture_output=True, text=True, cwd=tmp)
        try:
            bg("start", "red", "--", "bash", "-c", "echo one; echo two; exit 7")
            said = bg("wait", "red")
            out.append(("background: its exit code and its output reach the step that waits", said.returncode == 7 and "one\ntwo\n" in said.stdout))
            bg("start", "n", "--nice", "19", "--", "bash", "-c", "nice")
            out.append(("background: the nice it was given", "19" in bg("wait", "n").stdout))
            bg("start", "green", "--", "bash", "-c", "echo first")
            first = bg("until-compiled", "green")
            second = bg("wait", "green")
            out.append(("background: until-compiled shows what it read, wait only the rest, and the code is still there", first.stdout.count("first") == 1
                        and second.stdout.count("first") == 0 and second.returncode == 0))
            out_file = tmp / "output"
            bg("start", "fail", "--", "bash", "-c", "exit 3")
            env = dict(os.environ, GITHUB_OUTPUT=str(out_file))
            done_ = subprocess.run([sys.executable, "-B", script, "until-compiled", "fail"], env=env, capture_output=True, text=True, cwd=tmp)
            out.append(("background: until-compiled exits 0, says compiled=false, and the failure waits for its step",
                        done_.returncode == 0 and out_file.read_text() == "compiled=false\n" and bg("wait", "fail").returncode == 3))
            child_file = tmp / "child"
            # As mozprocess runs make: a process group of its own, which killpg would miss.
            grouped = tmp / "grouped.py"
            grouped.write_text("import os, sys, time\nos.setpgid(0, 0)\nopen(sys.argv[1], 'w').write(str(os.getpid()))\ntime.sleep(120)\n", encoding="utf-8")
            bg("start", "long", "--", "bash", "-c", "python3 %s %s & wait" % (grouped, child_file))
            for _ in range(100):
                if child_file.exists() and child_file.read_text():
                    break
                time.sleep(0.05)
            child = int(child_file.read_text())
            group_differs = os.getpgid(child) == child
            bg("stop", "long", "nothing")
            gone = not Path("/proc/%d" % child).exists() or Path("/proc/%d/stat" % child).read_text().rsplit(")", 1)[1].split()[0] == "Z"
            out.append(("background: stop ends what runs in a process group of its own, a name with nothing behind it is no error, and its wait is not green",
                        group_differs and gone and bg("wait", "long").returncode != 0))
            (tmp / "bg" / "stale.pid").write_text(str(os.getpid()))
            bg("stop", "stale")
            out.append(("background: a pid file that outlived its process kills nothing: this test is still here", True))
            bg("start", "says", "--", "bash", "-c", 'echo "went wrong" >> "$GITHUB_STEP_SUMMARY"; exit 2')
            summary = tmp / "summary"
            env = dict(os.environ, GITHUB_STEP_SUMMARY=str(summary))
            done_ = subprocess.run([sys.executable, "-B", script, "wait", "says"], env=env, capture_output=True, text=True, cwd=tmp)
            out.append(("background: what it writes for the summary reaches the summary of the step that waits",
                        done_.returncode == 2 and summary.read_text() == "went wrong\n"))
        finally:
            if old is None:
                os.environ.pop("BG_DIR", None)
            else:
                os.environ["BG_DIR"] = old
        old_dir = os.environ.get("BG_DIR")
        os.environ["BG_DIR"] = str(tmp / "bg2")
        try:
            (tmp / "bg2").mkdir()
            (tmp / "bg2" / "dead.pid").write_text("999999")
            (tmp / "bg2" / "dead.out").write_text("")
            sink = sys.stdout
            sys.stdout = open(os.devnull, "w", encoding="utf-8")
            try:
                code = background.wait("dead", poll=0)
            finally:
                sys.stdout.close()
                sys.stdout = sink
            out.append(("background: gone with no exit code is a failure", code == 1))
            (tmp / "bg2" / "s.pid").write_text(str(os.getpid()))
            (tmp / "bg2" / "s.out").write_text("")
            clock_at = [0.0]

            def run_states(states):
                it = iter(states)

                def state():
                    clock_at[0] += 10
                    return next(it)
                sink = sys.stdout
                sys.stdout = open(os.devnull, "w", encoding="utf-8")
                try:
                    return background.until_compiled("s", poll=0, quiet_s=30, limit_s=100, state=state, clock=lambda: clock_at[0])
                finally:
                    sys.stdout.close()
                    sys.stdout = sink
            import signal as _signal
            keep = _signal.getsignal(_signal.SIGINT), _signal.getsignal(_signal.SIGTERM)
            seq = [(False, True)] * 3 + [(True, True)] * 2 + [(True, False)] * 4
            got = run_states(iter(seq))
            out.append(("until-compiled: compiling, then linking with compiles beside it, then quiet for its time: complete", got is True and clock_at[0] == 10 * len(seq)))
            clock_at[0] = 0.0
            seq = [(True, True)] * 11
            out.append(("until-compiled: a compile that never ends beside the link: the link is reason enough past the limit", run_states(iter(seq)) is True and clock_at[0] == 110))
            clock_at[0] = 0.0
            seq = [(True, False)] * 2 + [(True, True)] + [(True, False)] * 4
            out.append(("until-compiled: a compile in the quiet starts the quiet again", run_states(iter(seq)) is True and clock_at[0] == 70))
            _signal.signal(_signal.SIGINT, keep[0])
            _signal.signal(_signal.SIGTERM, keep[1])
        finally:
            if old_dir is None:
                os.environ.pop("BG_DIR", None)
            else:
                os.environ["BG_DIR"] = old_dir
        proc = tmp / "proc"

        def entry(pid, comm, cmd, nice=0):
            d = proc / str(pid)
            d.mkdir(parents=True)
            (d / "stat").write_text("%d (%s) S 1 1 1 0 -1 0 0 0 0 0 1 1 0 0 20 %d 1 0 1 1 1" % (pid, comm, nice))
            (d / "cmdline").write_bytes(cmd.replace(" ", "\0").encode())
        entry(1, "clang++", "clang++ -o libxul.so -shared a.o")
        entry(2, "ld.lld", "ld.lld --threads=48 -o libxul.so a.o")
        out.append(("compile state: libxul's link, and its waiting driver is not a compiler", background.compile_state(proc) == (True, False)))
        entry(3, "clang++", "clang++ -o b.o -c b.cpp")
        out.append(("compile state: a compile beside it is", background.compile_state(proc) == (True, True)))
        shutil.rmtree(proc)
        entry(4, "ld.lld", "ld.lld -o libxul_broken_buildid.so a.o")
        entry(5, "rustc", "rustc --crate-name x")
        out.append(("compile state: a stub is not libxul's link, and rustc compiles", background.compile_state(proc) == (False, True)))
        shutil.rmtree(proc)
        entry(6, "ld.lld", "ld.lld -o libxul.so a.o")
        entry(7, "clang++", "clang++ -o b.o -c b.cpp", nice=19)
        out.append(("compile state: a compiler at nice 19, lavapipe's, holds no save back", background.compile_state(proc) == (True, False)))
        shutil.rmtree(proc)
        entry(8, "lld-link", "lld-link -NOLOGO -DLL -OUT:../../../dist/bin/xul.dll a.obj")
        entry(9, "clang-cl", "clang-cl -Fob.obj -c b.cpp")
        out.append(("compile state: the Windows leg's link and compiles, in their own spellings", background.compile_state(proc) == (True, True)))
        out.append(("compile state: the quiet before a save is twice the longest silence seen between compiles, 50 s on Windows", background.QUIET_S >= 100))
    return out


def stage_case(differ: bool, prove: bool):
    """stage_package.sh with a make that stages a tree and a mach whose package stages
    it again, the same or one byte apart: (exit code, what it said, what ran)."""
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        ran = tmp / "ran"
        make = tmp / "make"
        make.write_text('#!/bin/bash\necho "make $*" >> "%s"\nd="$2/dist/firefox"; mkdir -p "$d/sub"\n'
                        'printf "one" > "$d/firefox"; printf "two" > "$d/sub/omni.ja"; ln -sfn firefox "$d/link"\n' % ran,
                        encoding="utf-8", newline="\n")
        mach = tmp / "mach"
        mach.write_text('#!/bin/bash\necho "mach $*" >> "%s"\n%s\n'
                        % (ran, 'printf "TWO" > "%s/dist/firefox/sub/omni.ja"' % (tmp / "obj") if differ else "true"),
                        encoding="utf-8", newline="\n")
        for f in (make, mach):
            f.chmod(0o755)
        env = dict(os.environ, CI_OBJDIR=str(tmp / "obj"), CI_MAKE=str(make), CI_MACH=str(mach),
                   CI_PACKAGE_PROVE="1" if prove else "")
        done = subprocess.run(["bash", str(HERE / "stage_package.sh")], env=env, capture_output=True, text=True, timeout=60)
        return done.returncode, done.stdout + done.stderr, ran.read_text(encoding="utf-8").splitlines() if ran.exists() else []


def group_stage_package(doc) -> list:
    """Both legs ship their own archive of dist/firefox. `mach package` staged it and then
    made archives nobody ships: on Windows a zip (32 s) and the installer's 7z on one
    core (89 s), on Linux a tar.xz (candidate 41892772401). stage_package.sh stages the
    tree only, and proves once that the tree is the same."""
    out = []
    scripts = {name: (HERE / name).read_text(encoding="utf-8") for name in ("package_linux.sh", "package_win.sh")}
    out.append(("package: both legs stage dist/firefox only, through stage_package.sh, and run no mach package themselves",
                all("bash scripts/ci/stage_package.sh" in s and "\n./mach package\n" not in s for s in scripts.values())))
    # The artifact quota filled on 04/11 (81 GB, ~950 MB a candidate) and every new run
    # failed at its first upload: a candidate's symbols (~400 MB) are kept 2 days.
    symbols = next(s for s in doc["jobs"]["build"]["steps"] if s.get("name") == "Upload crash symbols")
    out.append(("artifacts: a candidate's crash symbols are kept 2 days, a release's 30 (publish.yml publishes them as release assets, from this run)",
                str(symbols["with"]["retention-days"]).replace(" ", "") == "${{needs.plan.outputs.kind=='release'&&30||2}}"))
    if not sys.platform.startswith("linux"):
        print("skip  stage_package.sh: bash, Linux only")
        return out
    code, said, ran = stage_case(differ=False, prove=False)
    ok = code == 0 and ran == ["make -C %s stage-package" % ran[0].split()[2]] if ran else False
    out.append(("package: it runs stage-package in the objdir, and nothing else" + ("" if ok else " (%s)" % ran), ok))
    code, said, ran = stage_case(differ=False, prove=True)
    out.append(("package: the proof runs mach package after it and passes on the same tree, file for file and link for link",
                code == 0 and [r.split()[0] for r in ran] == ["make", "mach"] and "proved" in said and "3 entries" in said))
    code, said, ran = stage_case(differ=True, prove=True)
    out.append(("package: one byte apart, the proof fails, and says which file",
                code != 0 and "omni.ja" in said and "differs" in said))
    return out


def group_gate_workflow(doc) -> list:
    """gate.yml and the plan step, from run 43134774602: every gate job red for a cause of the scaffolding."""
    import yaml
    gate = yaml.safe_load((ROOT / ".github" / "workflows" / "gate.yml").read_text(encoding="utf-8"))
    out = []
    steps = gate["jobs"]["gate"]["steps"]
    names = [s.get("name", "") for s in steps]
    core = next(i for i, n in enumerate(names) if n.startswith("The core under test"))
    drive = next(i for i, n in enumerate(names) if n.startswith("DRIVE GATE"))
    out.append(("gate: the core under test and the seal of the binary come before the drive gate (the engine waits for a decision "
                "only the core's launch sends)", core < drive))
    out.append(("gate: the drive gate runs under the seal of the binary and the switches of the core",
                "INVISIBLE_SEAL_FILE" in steps[drive]["run"] and "INVISIBLE_CORE_AUTOFIX=off" in steps[drive]["run"]
                and "INVISIBLE_CORE_PIN=allow" in steps[drive]["run"]))
    out.append(("gate: the guards reuse that seal instead of making another",
                "seal --binary" not in next(s for s in steps if s.get("name", "").startswith("Cloak"))["run"]))
    verdict = next(s for s in gate["jobs"]["wrapper-e2e"]["steps"] if s.get("name", "").startswith("Verdict"))["run"]
    out.append(("gate: a main without a list is declared WITH the path of the list (the judge refuses the flag alone)",
                "MAIN=(--main-required wrapper-main/ci/required-suites.json --main-has-no-list)" in verdict
                and "MAIN=(--main-has-no-list)" not in verdict))
    plan_steps = {s.get("name", ""): s for s in doc["jobs"]["plan"]["steps"]}
    last = plan_steps.get("The last published release", {})
    out.append(("plan: a candidate is numbered from the tags (the last published firefox-N), and the plan step is given it",
                "git ls-remote --tags" in last.get("run", "") and "refs/tags/firefox-*" in last.get("run", "")
                and "--last-release" in plan_steps["Plan"]["run"]
                and "steps.last_release.outputs.last_release" in plan_steps["Plan"]["env"]["LAST_RELEASE"]))
    return out


def group_sources(doc) -> list:
    """Sources that broke a build leg before, read as text (the compiler is the judge, but only after a node and 2 minutes)."""
    # run 43143685921, build-win: <in6addr.h> defines `_S6_un` as `u`, so `pr_s6_addr` (= _S6_un._S6_u8) names a member of
    # PRIPv6Addr that does not exist once winsock is included; the bytes of an address are read through a cast.
    out = []
    for relative in (("netwerk", "socket", "nsSOCKSUDPIOLayer.cpp"),
                     ("dom", "media", "webrtc", "transport", "test", "gtest", "TestStealthDeclaredNetwork.cpp")):
        text = ROOT.joinpath(*relative).read_text(encoding="utf-8")
        code = [line for line in text.splitlines() if not line.lstrip().startswith("//")]
        out.append(("sources: %s reads the bytes of an IPv6 address without the pr_s6_addr macros (winsock redefines _S6_un)"
                    % relative[-1], not any("pr_s6_addr" in line for line in code)))
    layer = ROOT.joinpath("netwerk", "socket", "nsSOCKSUDPIOLayer.cpp").read_text(encoding="utf-8")
    out.append(("sources: nsSOCKSUDPIOLayer.cpp does not include <ws2tcpip.h> (it pulls <in6addr.h> and its macros over the unified file)",
                "#  include <ws2tcpip.h>" not in layer and "#include <ws2tcpip.h>" not in layer))
    return out


def cases() -> list:
    try:
        import yaml
    except ImportError:
        return [("release path: the workflow can be read (PyYAML is missing)", False)]
    doc = yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))
    out = []
    for group, args in ((group_expressions, ()), (group_gate, (doc,)), (group_gtest, (doc,)), (group_build_steps, (doc,)), (group_beside, (doc,)),
                        (group_stage_package, (doc,)), (group_gate_workflow, (doc,)), (group_sources, (doc,))):
        try:
            out += group(*args)
        except Exception as exc:
            out.append(("%s: stopped on %s: %s" % (group.__name__, type(exc).__name__, exc), False))
    if os.name == "posix":
        out += py_junit.cases_of({name: globals()[name] for name in HUNG_SUITE_TESTS}, "gtests: ")
    else:
        print("skip  gtests: a suite that never ends: POSIX only")
    return out


def main() -> int:
    got = cases()
    failures = 0
    for name, ok in got:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(got) - failures, len(got)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
