#!/usr/bin/env python3
"""The core's own browser tests run on the candidate binary, in the gate, and the verdict judges them.

The core's CI runs its `-m e2e` against the engine its seal names, the one already published; no round ran them on the binary of a candidate, so a change of the engine
that breaks what they assert (the engine's tree ends with its client, no crash reporter, no Run key at sign-in) reached a release unseen. Two places hold it:

  1. gate.yml, job `gate`, both legs (linux-x86_64 under xvfb-run, win-x86_64): next to the core's regression rows, the core at the commit of the wheel the job installed runs
     the e2e tests that are given a binary (the files of its tests/ that name INVPW_BINARY_PATH), with the binary of the leg and the seal it was sealed with, from the core's own
     root (node ids are tests/..., as the rows of the core's list write them). NOTHING IS DESELECTED OR NARROWED: every test collected by `-m e2e` of those files runs; a test that only one
     system can run skips on the other. What the step collected is kept beside the junit, <leg>.collected, in the part `junitpart-core-e2e-<leg>` (a `junit-*` name would be a kind
     the named hook tests judge refuses);
  2. hook-tests-judge.yml, the job the publish waits for: the part of each leg is judged by `ci_skips.py judge` of the core's MAIN with the list of main (`ci/allowed-skips.json`):
     no failure, no rerun, a skip only where a row of the list excuses it on that system, every collected id has a result, and as many passed as were collected less the ids the rows
     excuse. A leg without junit or collection is red.

    python3 scripts/ci/test_core_e2e_in_gate.py
"""
from __future__ import annotations

import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402

ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"
STEP = "THE CORE'S E2E TESTS - the core's browser tests"
KEEP = "THE CORE'S E2E TESTS - keep the junit"
JUDGE_STEP = "The core's e2e tests passed on the candidate binary"

# A stand-in for the core's ci_skips.py with the three things the verdict step uses (read_rows, read_junits, _matches, the matching of main's script: a row names a file, or a node id and
# its parametrized cases), so that the arithmetic and the refusals of the step's own python can be run here, without the core.
FAKE_CI_SKIPS = '''
import json


class Case:
    def __init__(self, nodeid):
        self.nodeid = nodeid


def read_rows(path, root):
    return json.load(open(path, encoding="utf-8")), []


def read_junits(paths, root):
    cases, problems = [], []
    for path in paths:
        try:
            for line in open(path, encoding="utf-8"):
                if line.strip():
                    cases.append(Case(line.strip()))
        except OSError as exc:
            problems.append("FAIL %s: %s" % (path, exc))
    return cases, problems


def _matches(row, case, os_, python):
    if row["os"] is not None and row["os"] != os_:
        return False
    node = row["node"]
    return case.file == node or case.nodeid == node or case.nodeid.startswith(node + "::") or case.nodeid.startswith(node + "[")
'''


def load(name: str) -> dict:
    import yaml
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def step_named(job: dict, start: str) -> dict:
    return next((s for s in job["steps"] if str(s.get("name", "")).startswith(start)), {})


def heredoc(run: str, tag: str) -> str:
    return run.split("<<'%s'\n" % tag, 1)[1].split("\n%s\n" % tag, 1)[0] + "\n"


def run_floor(code: str, rows: list, collected: list, junit: list, os_name: str) -> subprocess.CompletedProcess:
    """The python of the verdict step, run over a fake of the core's ci_skips and a fake `core-e2e/<leg>` part: stdout is the floor it asks for."""
    import json
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        (tmp / ".core-main" / "scripts").mkdir(parents=True)
        (tmp / ".core-main" / "ci").mkdir()
        (tmp / ".core-main" / "scripts" / "ci_skips.py").write_text(FAKE_CI_SKIPS, encoding="utf-8")
        (tmp / ".core-main" / "ci" / "allowed-skips.json").write_text(json.dumps(rows), encoding="utf-8")
        (tmp / "core-e2e").mkdir()
        (tmp / "core-e2e" / "leg.collected").write_text("".join(i + "\n" for i in collected), encoding="utf-8")
        (tmp / "core-e2e" / "leg.xml").write_text("".join(i + "\n" for i in junit), encoding="utf-8")
        script = tmp / "floor.py"
        script.write_text(code, encoding="utf-8")
        return subprocess.run([sys.executable, str(script), "leg", os_name], cwd=tmp, capture_output=True, text=True)


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    gate = load("gate.yml")
    job = gate["jobs"]["gate"]
    step = step_named(job, STEP)
    run = step.get("run", "")
    keep = step_named(job, KEEP)
    regress = step_named(job, "THE CORE'S REGRESSION TESTS - keep the junit")
    legs = {row["leg"]: row["kind"] for row in job["strategy"]["matrix"]["include"]}

    # --------------------------------------------------------------------------------------------------------------------------- the gate
    add("core e2e, gate: the core's e2e tests run in the job `gate`, whose legs are both systems, after the core under test is installed and next to the core's regression rows "
        "(right after the second attempt of the regression rows' upload, which follows the first attempt: test_every_upload_is_tried_a_second_time.py)",
        bool(step) and legs == {"linux-x86_64": "linux", "win-x86_64": "win"}
        and not upload_rule.pair_problems_of(job["steps"], regress)
        and job["steps"].index(step) == job["steps"].index(regress) + 2
        and job["steps"].index(step_named(job, "The core under test (core_ref, from the wheelhouse)")) < job["steps"].index(step))
    add("core e2e, gate: the step binds on EVERY leg (no `if`, no continue-on-error, no `|| true`, `set -euo pipefail`)",
        bool(step) and "if" not in step and "continue-on-error" not in step and "|| true" not in run and "set -euo pipefail" in run and step.get("shell") == "bash")
    add("core e2e, gate: it runs the core's `-m e2e` (the default `not e2e` of its settings is overridden) and no rerun",
        "-m e2e" in run and "-o addopts=" in run and "-p no:rerunfailures" in run and '"${opts[@]}"' in run)
    add("core e2e, gate: the core is the commit of the wheel the job installed (refs.json of the wheelhouse), fetched by git, and run as its own checkout (PYTHONPATH=core/src: the core's "
        "conftest refuses an installed package that is not the checkout's)",
        '"py-deps", "refs.json"' in run and '["core"]["commit"]' in run and 'git -C "$home/core" checkout -q "$commit"' in run
        and "--depth" not in run and "pip install" not in run and 'PYTHONPATH="$home/core/src"' in run)
    add("core e2e, gate: the binary it runs on is the gate's own candidate binary ($FF_EXE, made absolute), given the two ways the core's e2e look for it, with the seal the gate sealed it with",
        'os.path.abspath(sys.argv[1]))\' "$FF_EXE")' in run and 'INVPW_BINARY_PATH="$ff"' in run and 'STEALTHFOX_E2E_BINARY="$ff"' in run
        and "gate.seal.json" in run and 'INVISIBLE_SEAL_FILE="$seal"' in run)
    add("core e2e, gate: the tests are the core's e2e files that are given a binary, found in the core under test by the name INVPW_BINARY_PATH (none is written here), and none found is red",
        "grep -l INVPW_BINARY_PATH tests/test_*.py" in run and 'if [ "${#files[@]}" = 0 ]' in run and "exit 1" in run and "::test_" not in run
        and "tests/test_user_install_e2e" not in run and "test_headless" not in run)
    pytests = [l.strip() for l in run.splitlines() if "python -m pytest" in l]
    add("core e2e, gate: NOTHING IS DESELECTED OR NARROWED: no plugin, no --deselect, no -k, no --ignore, no mark rewritten; the collection and the run take the same options and the same files, "
        "so a test that only one system can run is collected and skips on the other (%s)" % pytests,
        len(pytests) == 2 and all('"${opts[@]}"' in l and '"${files[@]}"' in l for l in pytests) and "--collect-only" in pytests[0] and "--collect-only" not in pytests[1]
        and not any(word in run for word in ("--deselect", "-k ", "--ignore", "pytest_collection_modifyitems", "core_e2e_this_os", "deselect", "-p core_", "skipif", "<<'PY'"))
        and 'opts=(-m e2e -o addopts= -o junit_family=xunit2 -p no:cacheprovider -p no:rerunfailures)' in run)
    add("core e2e, gate: Linux runs under xvfb-run like the other legs, Windows without it, and the run itself (not the collection) carries the prefix",
        'PREFIX=(); [ "$RUNNER_OS" = Linux ] && PREFIX=(xvfb-run -a -s "-screen 0 1280x1024x24 -noreset")' in run and pytests[-1].startswith('"${PREFIX[@]}" python -m pytest') and not pytests[0].startswith('"${PREFIX[@]}"')
        and run.index("--collect-only") < run.index('"${PREFIX[@]}" python -m pytest'))
    add("core e2e, gate: pytest runs from the core's own root (node ids and junit classnames are tests/..., as the rows of the core's list write them), and the junit is written outside the core",
        'cd "$home/core"' in run and 'home="$RUNNER_TEMP/core-e2e"' in run and "--rootdir" not in run and "-c core/" not in run and "core/tests" not in run
        and '--junitxml="$home/junit/$LEG.xml"' in run and "-o junit_family=xunit2" in run and "$GITHUB_WORKSPACE" not in run)
    add("core e2e, gate: what the collection found is kept as <leg>.collected (the node ids, one per line) beside the junit, and an empty selection is red before anything runs",
        '"$home/junit/$LEG.collected"' in run and "ids = [" in run and 'if [ "$n" -lt 1 ]' in run and ".floor" not in run
        and run.index('if [ "$n" -lt 1 ]') < run.index("$LEG.collected") + 400 and run.index('if [ "$n" -lt 1 ]') < run.index('"${PREFIX[@]}" python -m pytest'))
    add("core e2e, gate: the junit and the collection are kept whatever pytest said, as the part junitpart-core-e2e-<leg> (a part, not junit-*: the named hook tests judge refuses a junit-* "
        "kind it does not know), right after the step",
        keep.get("if") == "always()" and keep.get("with", {}).get("name") == "junitpart-core-e2e-${{ matrix.leg }}"
        and keep["with"].get("path") == "${{ runner.temp }}/core-e2e/junit" and job["steps"].index(keep) == job["steps"].index(step) + 1)

    # --------------------------------------------------------------------------------------------------------------------------- the verdict
    judge_yml = load("hook-tests-judge.yml")
    jjob = judge_yml["jobs"]["judge"]
    jsteps = jjob["steps"]
    jstep = step_named(jjob, JUDGE_STEP)
    jrun = jstep.get("run", "")
    download = next((s for s in jsteps if s.get("with", {}).get("pattern") == "junitpart-core-e2e-*"), {})
    core_main = next((s["with"] for s in jsteps if s.get("with", {}).get("path") == ".core-main"), {})
    add("core e2e, verdict: the part of each leg is downloaded into core-e2e (one folder, <leg>.xml and <leg>.collected), of this run, and the core's main holds the skip judge, its list and "
        "the tests the rows name (a row's file has to exist under --root)",
        download.get("with", {}).get("path") == "core-e2e" and download["with"].get("merge-multiple") is True and "run-id" not in download["with"]
        and core_main.get("repository") == "oss-invisible/core" and core_main.get("ref") == "${{ inputs.core_main }}"
        and {"scripts/ci_skips.py", "ci/allowed-skips.json", "/tests/"} <= set(core_main["sparse-checkout"].split())
        and jsteps.index(download) < jsteps.index(jstep))
    add("core e2e, verdict: each leg is judged by ci_skips.py of the core's MAIN with the list of main and the tests of main as the root (the branch's copy never judges), for its own system",
        '.core-main/scripts/ci_skips.py judge --junit "core-e2e/$leg.xml" --allowed .core-main/ci/allowed-skips.json --os "$os" --python 3.11 --min-tests "$floor" --root .core-main' in jrun
        and "linux-x86_64:linux win-x86_64:windows" in jrun and ".series/scripts" not in jrun and "scripts/ci_skips.py" not in jrun.replace(".core-main/scripts/ci_skips.py", "")
        and "--root core-e2e" not in jrun)
    code = heredoc(jrun, "PY") if "<<'PY'" in jrun else ""
    lines = [l.strip() for l in code.splitlines()]
    add("core e2e, verdict: the floor is computed, not read from the part: the ids the gate collected, less those a row of main's list excuses on this system (ci_skips.py's own matching), "
        "and no id may lack a result in the junit",
        "ci_skips._matches(r, Id(i), os_name" in code and "ci_skips.read_rows(" in code and "ci_skips.read_junits(" in code and "print(len(ids) - len(excused))" in code
        and "the gate collected it and the junit has no result for it" in code and ".floor" not in jrun and 'floor="$(python3 - "$leg" "$os" <<\'PY\'' in jrun and bool(lines))
    rows = [{"node": "tests/test_win.py", "os": "windows", "python": None, "reason": "r"},
            {"node": "tests/test_a.py::test_posix", "os": "linux", "python": None, "reason": "r"},
            {"node": "tests/test_a.py::test_p", "os": None, "python": None, "reason": "r"}]
    ids = ["tests/test_a.py::test_one", "tests/test_a.py::test_posix", "tests/test_a.py::test_p[1]", "tests/test_a.py::test_p[2]", "tests/test_win.py::test_x", "tests/test_win.py::test_y"]
    linux = run_floor(code, rows, ids, ids, "linux") if code else None
    windows = run_floor(code, rows, ids, ids, "windows") if code else None
    lost = run_floor(code, rows, ids, ids[:-1], "windows") if code else None
    empty = run_floor(code, rows, [], [], "windows") if code else None
    add("core e2e, verdict: the floor is the collected count less the ids a row excuses on that system (a parametrized id by its test's row, a file by its file's row), each system its own "
        "(here linux %s of %d, windows %s of %d), an id with no result is red, and so is an empty collection" % (linux and linux.stdout.strip(), len(ids), windows and windows.stdout.strip(), len(ids)),
        linux is not None and linux.returncode == 0 and linux.stdout.strip() == "3" and windows.returncode == 0 and windows.stdout.strip() == "2"
        and lost.returncode != 0 and "has no result for it" in lost.stderr and empty.returncode != 0 and "collected no test" in empty.stderr)
    add("core e2e, verdict: a main without the judge, the list or the tests is red (and the branch's copy does not stand in), a leg with no junit or no collection is red and the loop goes on, "
        "and the step ends in the code of the legs",
        '[ ! -e "$needed" ]' in jrun and ".core-main/tests" in jrun and "::error::" in jrun and "does not judge itself" in jrun
        and '[ ! -f "core-e2e/$leg.xml" ] || [ ! -f "core-e2e/$leg.collected" ]' in jrun and "rc=1" in jrun and "continue" in jrun and "|| rc=1" in jrun
        and jrun.rstrip().endswith('exit "$rc"') and "|| true" not in jrun)
    add("core e2e, verdict: the step binds (no `if`, no continue-on-error) and comes before the named hook tests are judged",
        "if" not in jstep and "continue-on-error" not in jstep and jstep.get("shell") == "bash"
        and jsteps.index(jstep) < jsteps.index(step_named(jjob, "Every named test exists in this run and passed")))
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
