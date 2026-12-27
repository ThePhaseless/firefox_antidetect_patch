#!/usr/bin/env python3
"""The job that runs the named hook tests judge (.github/workflows/hook-tests-judge.yml, called by release.yml) binds: it comes after the gate and the gtests, the
publish needs it, its judge is MAIN's (`.series-main/tools/hook_tests_judge.py`, the second checkout at ref main) and a main without it fails closed, and the
`checks` job keeps the junit of Juggler's tests that the judge reads. The judge and its own cases are the series' (tools/hook_tests_judge.py,
tools/tests/test_hook_tests_judge.py). The job `wrapper-refs` of release.yml, which resolves every `wrapper:` test a hook names in the wrapper at the plan's
commit in the first minutes, binds here too: after the plan and beside the build, the checker is main's and a main without it fails closed, the wrapper is read
at the plan's wrapper_commit with the job's token, and the publish needs it.

    python3 scripts/ci/test_hook_tests_judge_job.py
"""
from __future__ import annotations

import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]


def cases() -> list:
    import yaml

    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    release = yaml.safe_load((ROOT / ".github" / "workflows" / "release.yml").read_text(encoding="utf-8"))
    jobs = release["jobs"]
    call, reuse = jobs.get("hook-tests-judge", {}), jobs.get("hook-tests-judge-reuse", {})
    wf = yaml.safe_load((ROOT / ".github" / "workflows" / "hook-tests-judge.yml").read_text(encoding="utf-8"))
    job = wf["jobs"]["judge"]
    steps = {s.get("name", ""): s for s in job["steps"]}
    run = next((s["run"] for s in job["steps"] if "hook_tests_judge.py" in s.get("run", "")), "")
    add("hook-tests-judge: the job comes after the plan, the checks, the build, the gate and the gtests of both legs",
        all(n in call.get("needs", []) for n in ("plan", "checks", "build", "gate", "gtest-cross", "gtest-linux")))
    # The junit the judge reads is written by merge jobs of the branch ci/legs-junit: `junit-py` (release.yml; after checks, gate and gate-reuse) and the
    # `junit` jobs of xpcshell.yml and cargo-tests.yml, which the gate calls. The judge waits for `junit-py` and for the gate: this file is valid only with them.
    add("hook-tests-judge: both calls wait for junit-py (and, through the gate, for the xpcshell and cargo junit) before they read the artifacts",
        "junit-py" in call.get("needs", []) and "junit-py" in reuse.get("needs", []) and "gate" in call.get("needs", []) and "gate-reuse" in reuse.get("needs", []))
    if "junit-py" in jobs:  # both branches applied: junit-py is after the checks and both gates, whatever they said, and the junit jobs are in the workflows the gate calls
        wf_dir = ROOT / ".github" / "workflows"
        junit_py = jobs["junit-py"]
        gate_wfs = {n: yaml.safe_load((wf_dir / n).read_text(encoding="utf-8")) for n in ("xpcshell.yml", "cargo-tests.yml") if (wf_dir / n).is_file()}
        add("hook-tests-judge: with ci/legs-junit, junit-py is after the checks, the gate and the reuse gate and runs whatever they said; the xpcshell and cargo "
            "workflows have their merge job `junit`",
            all(n in junit_py.get("needs", []) for n in ("checks", "gate", "gate-reuse")) and str(junit_py.get("if", "")).startswith("always()")
            and set(gate_wfs) == {"xpcshell.yml", "cargo-tests.yml"} and all("junit" in w["jobs"] for w in gate_wfs.values()))
    # junit-py is after the reuse gate, which a run that builds skips: a skipped ancestor skips the publish (actions/runner#2205) unless it names its needs' results
    pub_if = str(jobs["publish"].get("if", ""))
    add("hook-tests-judge: the publish does not rely on the implicit success() (a skipped ancestor, the reuse gate behind junit-py, would skip it): it names the result of each need",
        pub_if.startswith("!cancelled()") and all(("needs.%s.result == 'success'" % n) in pub_if for n in jobs["publish"]["needs"] if n != "plan")
        and "needs.plan.result == 'success'" in pub_if)
    add("hook-tests-judge: it runs whatever the gate and the gtests said (always()), never on a compile-only run or a failed build",
        str(call.get("if", "")).startswith("always()") and "stop_after == ''" in str(call.get("if", "")) and "needs.build.result == 'success'" in str(call.get("if", "")))
    add("hook-tests-judge: the publish needs it, and the reuse gate is NOT among its needs (a skipped ancestor would skip the publish: actions/runner#2205)",
        "hook-tests-judge" in jobs["publish"]["needs"] and "gate-reuse" not in call["needs"] and "hook-tests-judge-reuse" not in jobs["publish"]["needs"])
    add("hook-tests-judge: a run that reused a green build is judged too, after the reuse gate, on the gtest reports of the run it found",
        reuse.get("needs") == ["plan", "checks", "gate-reuse", "junit-py"] and "reuse_run_id != ''" in str(reuse.get("if", ""))
        and reuse["with"]["reuse_run_id"] == "${{ needs.plan.outputs.reuse_run_id }}" and call["with"]["reuse_run_id"] == ""
        and call["uses"] == reuse["uses"] == "./.github/workflows/hook-tests-judge.yml")
    add("hook-tests-judge: both calls hand over the plan's gtests and filter, and ask for read access to actions only",
        all(c["with"]["gtests"] == "${{ needs.plan.outputs.gtests }}" and c["with"]["gtest_filter"] == "${{ needs.plan.outputs.gtest_filter }}"
            and c["permissions"] == {"actions": "read", "contents": "read"} for c in (call, reuse)))
    # THE WRAPPER TESTS THE HOOKS NAME EXIST, checked in the first minutes (the job `wrapper-refs`), not 40 minutes in by the judge above
    refs = jobs.get("wrapper-refs", {})
    ref_steps = refs.get("steps", [])
    ref_run = next((s["run"] for s in ref_steps if "hooks_list.py" in s.get("run", "")), "")
    order = list(jobs)
    add("wrapper-refs: the job comes right after the plan and needs the plan only, so it runs beside the build and waits for no gate, node or build",
        "wrapper-refs" in jobs and refs.get("needs") == "plan" and order.index("wrapper-refs") == order.index("plan") + 1
        and "build" not in str(refs.get("needs")) and str(refs.get("runs-on")) == "ubuntu-24.04" and refs.get("permissions") == {"contents": "read"})
    ref_checkouts = [s["with"] for s in ref_steps if str(s.get("uses", "")).startswith("actions/checkout")]
    ref_main = [w for w in ref_checkouts if w.get("ref") == "${{ needs.plan.outputs.series_main }}"]
    add("wrapper-refs: the checker is main's (a checkout of this repository at main into .series-main, sparse: tools and the decisions its messages cite), the list is the candidate's "
        "(.series, this commit), and the run calls main's tools/hooks_list.py wrapper-refs on the candidate's list, never the candidate's copy",
        len(ref_checkouts) == 3 and len(ref_main) == 1 and ref_main[0].get("repository") == "${{ github.repository }}" and ref_main[0].get("path") == ".series-main"
        and "tools" in str(ref_main[0].get("sparse-checkout")).split() and "docs/decisions" in str(ref_main[0].get("sparse-checkout")).split()
        and any(w.get("path") == ".series" and "ref" not in w and "repository" not in w for w in ref_checkouts)
        and "TOOL=.series-main/tools/hooks_list.py" in ref_run and 'python3 "$TOOL" wrapper-refs' in ref_run and "--root .series" in ref_run
        and ".series/tools/hooks_list.py" not in ref_run.replace(".series-main/tools", ""))
    wrapper = [w for w in ref_checkouts if w.get("path") == ".wrapper"]
    add("wrapper-refs: the wrapper is oss-invisible/playwright at the plan's wrapper_commit (the commit the gate uses), sparse: tests and scripts, and ci and .github/workflows (what its rounds run), read with the job's token and not anonymously",
        len(wrapper) == 1 and wrapper[0].get("repository") == "oss-invisible/playwright" and wrapper[0].get("ref") == "${{ needs.plan.outputs.wrapper_commit }}"
        and str(wrapper[0].get("sparse-checkout")).split() == ["tests", "scripts", "ci", ".github/workflows"] and wrapper[0].get("token") == "${{ github.token }}"
        and "--wrapper .wrapper" in ref_run)
    add("wrapper-refs: a main without the command fails closed (an error and exit 1 before the call, for a missing tool and for a tool that does not know wrapper-refs), and the job is a check that kind=red-on-old does not run",
        '[ ! -f "$TOOL" ]' in ref_run and "grep -q -e 'wrapper-refs' \"$TOOL\"" in ref_run and "::error::" in ref_run and 0 <= ref_run.find("exit 1") < ref_run.find("python3 ")
        and "continue-on-error" not in str(refs) and "|| true" not in ref_run and not any("if" in s for s in ref_steps)
        and refs.get("if") == "needs.plan.outputs.kind != 'red-on-old'")
    add("wrapper-refs: the publish needs it and names its result in its `if` (every verdict the run lists it among the jobs the publish waits for), and it is not among the reuse judge's needs",
        "wrapper-refs" in jobs["publish"]["needs"] and "needs.wrapper-refs.result == 'success'" in pub_if and "wrapper-refs" not in reuse.get("needs", []))
    # (the published mode, series_ref set, has a twin of each of the two checkouts of the series at that commit; the twins are checked here too, and left out of the count of the rest)
    twins = [s for s in job["steps"] if str(s.get("uses", "")).startswith("actions/checkout") and s.get("if") == "inputs.series_ref != ''"]
    checkouts = [s["with"] for s in job["steps"] if str(s.get("uses", "")).startswith("actions/checkout") and s.get("if") != "inputs.series_ref != ''"]
    PINS = {"${{ inputs.series_main }}": ".series-main", "${{ inputs.core_main }}": ".core-main", "${{ inputs.wrapper_main }}": ".wrapper-main"}
    main = [w for w in checkouts if w.get("ref") == "${{ inputs.series_main }}" and w.get("repository") == "${{ github.repository }}"]
    add("hook-tests-judge: the judge is main's (a checkout of this repository at main), the list is the candidate's; the others are the core's and the wrapper's main and the three histories the rows are due in "
        "(the checker of the regression registries and their registries: ci-14)",
        len(checkouts) == 7 and len(main) == 1 and sorted(w.get("path") for w in checkouts if w.get("ref") in PINS) == [".core-main", ".series-main", ".wrapper-main"]
        and all(PINS[w["ref"]] == w["path"] for w in checkouts if w.get("ref") in PINS) and not any(w.get("ref") == "main" for w in checkouts)
        and main[0].get("repository") == "${{ github.repository }}" and main[0].get("path") == ".series-main" and main[0].get("sparse-checkout") == "tools"
        and ".series-main/tools/hook_tests_judge.py" in run and "--series .series " in run
        and sorted((s["with"].get("path"), s["with"].get("ref")) for s in twins) == [(".due/series", "${{ inputs.series_ref }}"), (".series", "${{ inputs.series_ref }}")]
        and all(s["with"].get("fetch-depth") == (0 if s["with"]["path"] == ".due/series" else 1) for s in twins))
    add("hook-tests-judge: a main without the judge fails closed (an error and exit 1), and the candidate's copy never runs in its place",
        '[ ! -f "$JUDGE" ]' in run and "::error::" in run and 0 <= run.find("exit 1") < run.find("python3 ")
        and ".series/tools/hook_tests_judge.py" not in run.replace(".series-main/tools", ""))
    add("hook-tests-judge: it binds (no continue-on-error, no `|| true`, no `if` on its steps)",
        "continue-on-error" not in str(job) and "|| true" not in run
        and all(s.get("if") in (None, "inputs.series_ref == ''", "inputs.series_ref != ''") for s in job["steps"]))
    dl = [s["with"] for s in job["steps"] if str(s.get("uses", "")).startswith("actions/download-artifact")]
    sys.path.insert(0, str(HERE))
    import legs

    reports = [w for w in dl if str(w.get("name", "")).startswith("gtest-reports-")]
    add("hook-tests-judge: it downloads the wrapper results, the gtest reports (of the run a reuse found, else this one), the junit of the run, the core's regression parts, "
        "the series' regression parts (checks.yml, one per system) and the core's e2e parts",
        [w.get("pattern") for w in dl if "pattern" in w] == ["result-*", "junit-*", "junitpart-regressions-core-*", "junitpart-regressions-series-*", "junitpart-core-e2e-*"]
        and len(dl) == 5 + len(reports)
        and all("inputs.reuse_run_id || github.run_id" in str(w.get("run-id", "")) for w in reports) and job.get("permissions", {}).get("actions") == "read")
    add("hook-tests-judge: each gtest report is downloaded by its artifact's name, gtest-reports-<leg> for every leg of the tree, into the folder the judge reads "
        "(a pattern with a run-id saw one page of 100 artifacts: run 45381665911 lost the win report)",
        sorted(w["name"] for w in reports) == sorted("gtest-reports-%s" % l.leg for l in legs.LEGS)
        and all(w.get("path") == "gtest-reports/%s" % w["name"] and "pattern" not in w and w.get("github-token") for w in reports))
    add("hook-tests-judge: the judge is handed the plan's filter and gtests, and the table of platform-only suites of the candidate's gtest_run.py",
        steps["Every named test exists in this run and passed"]["env"] == {"GTESTS": "${{ inputs.gtests }}", "GTEST_FILTER_INPUT": "${{ inputs.gtest_filter }}"}
        and '--gtest-filter "$GTEST_FILTER_INPUT"' in run and '--gtests "$GTESTS"' in run
        and "--gtest-run .series/platform/ci/src/scripts/ci/gtest_run.py" in run)
    tree = yaml.safe_load((ROOT / ".github" / "workflows" / "checks.yml").read_text(encoding="utf-8"))["jobs"]["tree"]["steps"]
    node = next((s for s in tree if s.get("name") == "Juggler's tests without a browser"), {})
    names = [s.get("name") for s in tree]
    keep = next((s for s in tree if s.get("name") == "Keep the junit of Juggler's tests"), {})
    add("checks: Juggler's tests run one file at a time with a junit each at junit-node/<tree path>.xml, and a red file is a red step",
        "juggler/tests/*.test.mjs" in node.get("run", "") and "--test-reporter=junit" in node["run"] and 'junit-node/$f.xml' in node["run"]
        and "|| rc=1" in node["run"] and node["run"].rstrip().endswith('exit "$rc"') and node.get("if") == "${{ !cancelled() && steps.materialize.outcome == 'success' }}"
        and "continue-on-error" not in node)
    import test_every_upload_is_tried_a_second_time as upload_rule

    add("checks: the junit is kept whatever the tests said (always) as junit-node, after the tests, the first attempt the last but one step of the job `tree` of checks.yml "
        "and its second attempt (every upload has one: test_every_upload_is_tried_a_second_time.py) the last step",
        keep.get("if") == "always()" and keep.get("with", {}).get("name") == "junit-node" and keep["with"].get("path") == "junit-node"
        and names.index("Keep the junit of Juggler's tests") > names.index("Juggler's tests without a browser")
        and names[-2:] == ["Keep the junit of Juggler's tests", "Keep the junit of Juggler's tests" + upload_rule.SECOND] and not upload_rule.pair_problems_of(tree, keep))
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
