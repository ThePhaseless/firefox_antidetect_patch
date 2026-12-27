#!/usr/bin/env python3
"""The candidate runs every registry of regression tests (ci-14): the core's rows in the gate, the checker over the three registries in the final verdict, and
the series' registry checked on a pull request.

Rule ci-14: a defect that was seen once is closed by a test that failed on the old code, and that test is on a list nobody can shorten (a registry of each repository:
the core's and the wrapper's `ci/regressions.json`, the series' `tools/regressions.json`). The checker is the core's main (`scripts/ci_regressions.py`): the judge and the
lists are main's, never the branch's. Three places hold it:

  1. gate.yml, job `gate` (both systems: the legs linux-x86_64 and win-x86_64, which already have the core installed, so no job is added): the rows of the core's registry
     of MAIN for this system that are DUE in the core under test (the fix commit is an ancestor of it: `git merge-base --is-ancestor` on a clone with the whole history),
     read from the file (no list written here), run with pytest against the core at the commit of the installed wheel, from a folder that has the core at core/ so that every
     node id and every junit classname is core/tests/...: a wrapper test with the same path cannot stand for a core id. A row that the core under test renamed (a row of
     its own registry whose `replaced.old` is the row's test) runs under its new name, by the heir rule of the checker of the core's main (`_valid_heir`), the rule the
     verdict judges it by. Kept as the part `junitpart-regressions-core-<leg>` (a `junit-*` name would be a kind the named hook tests judge refuses);
  2. hook-tests-judge.yml, the job the publish waits for: the checkers of main (the core's `scripts/`, the core's, the wrapper's and the series' registry of main), the run's
     junit in one folder per system, the three histories a row is due in (`--due-in`: the core at core_ref, the wrapper at wrapper_commit, the series at this commit), and
     `ci_regressions.py candidate` once per system over all the registries (the core's with the prefix core/). A registry that main does not have, of any of the three repositories, is red, and so is a checkout, a download or a checker that is missing, and a main whose checker does not know `--due-in` yet;
  3. checks.yml: job `rules`, `ci_regressions.py check` of the series' registry against main's, the checker read from the core's main; and jobs `regressions-prove-linux` and `regressions-prove-windows`, on Linux
     and Windows and never skipped, `ci_regressions.py prove` of core MAIN over tools/regressions.json against origin/main's registry: a row a pull request adds is proved
     red on old by CI (the verdict of the round, the call of checks.yml, requires it).

    python3 scripts/ci/test_regressions_rounds.py
"""
from __future__ import annotations

import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import test_every_upload_is_tried_a_second_time as upload_rule  # noqa: E402

ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"


#: The condition of the steps of the core's rows: a red check before them does not hide the rows, and the job stays red from that check.
RUNS_AFTER_RED = "${{ !cancelled() && steps.gate_python.outcome == 'success' }}"


def load(name: str) -> dict:
    import yaml
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def step_named(job: dict, start: str) -> dict:
    return next((s for s in job["steps"] if str(s.get("name", "")).startswith(start)), {})


def heredoc(run: str, tag: str) -> str:
    """The python of the `<<'PY'` block of a step, as the shell hands it to python."""
    return run.split("<<'%s'\n" % tag, 1)[1].split("\n%s\n" % tag, 1)[0] + "\n"


# A stand-in for the checker of the core's main (scripts/ci_regressions.py), with the two names the gate's step imports and their contract: load_registry gives
# (rows or None, problems); _valid_heir gives (heir, None) for the valid heir of a row of main, (None, reason) for a replacement the rule refuses, (None, None) when the
# row is still there or nothing replaces it. The rule itself is the core's and is tested there; here it is the gate that is tested, on what the rule answers.
STAND_IN_CHECKER = '''import json


def load_registry(path, label=None):
    try:
        data = json.load(open(path, encoding="utf-8"))
    except (OSError, ValueError) as exc:
        return None, ["%s: %s" % (label or path, exc)]
    return [r for r in data if isinstance(r, dict)], []


def _valid_heir(old, rows):
    if any(r.get("test") == old.get("test") for r in rows):
        return None, None
    heir = next((r for r in rows if isinstance(r.get("replaced"), dict) and r["replaced"].get("old") == old.get("test")), None)
    if heir is None:
        return None, None
    same = lambda row: {k: v for k, v in row.items() if k not in ("test", "replaced")}
    if same(old) != same(heir):
        return None, "the row that replaces %s also changed another field" % old.get("test")
    return heir, None
'''


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # ------------------------------------------------------------------------------------------------------------------ 1. the gate
    gate = load("gate.yml")
    job = gate["jobs"]["gate"]
    step = step_named(job, "THE CORE'S REGRESSION TESTS - the rows")
    run = step.get("run", "")
    keep = step_named(job, "THE CORE'S REGRESSION TESTS - keep the junit")
    legs = {row["leg"]: row["kind"] for row in job["strategy"]["matrix"]["include"]}
    add("regressions, gate: the core's rows run in the job `gate`, whose legs are both systems and have the core installed; the only job gate.yml has for them is the wheelhouse of their test environment (py-deps-gate-core)",
        bool(step) and legs == {"linux-x86_64": "linux", "win-x86_64": "win"}
        and sorted(gate["jobs"]) == sorted(["linux-deps-gate", "linux-deps-e2e", "py-deps-gate", "playwright-firefox", "gate", "wrapper-e2e", "wrapper-e2e-complete",
                                            "host-gate", "xpcshell", "cargo-tests", "package-ab", "py-deps-gate-core", "official-suite"]))
    add("regressions, gate: the system of the leg is the leg's own (linux or windows), and the step binds (no continue-on-error, no `|| true`) and runs after a red check before it (`if`: not cancelled, the gate's Python packages installed)",
        step.get("env", {}).get("LEG_OS") == "${{ matrix.kind == 'linux' && 'linux' || 'windows' }}" and step.get("env", {}).get("LEG") == "${{ matrix.leg }}"
        and "continue-on-error" not in step and step.get("if") == RUNS_AFTER_RED and "|| true" not in run and "set -euo pipefail" in run
        and step_named(job, "The Python packages, from the wheelhouse alone").get("id") == "gate_python")
    add("regressions, gate: the ids are read from core MAIN's registry (ci/regressions.json fetched from main of the core), for this system, and no test id is written in the "
        "workflow",
        'git -C "$home/core" show "$CORE_MAIN:ci/regressions.json"' in run and step.get("env", {}).get("CORE_MAIN") == "${{ inputs.core_main }}" and "origin/main" not in run
        and 'os.environ["LEG_OS"]' in run and 'print("core/" + test)' in run and not re.search(r"tests/test_\w+\.py", run) and "::test_" not in run)
    add("regressions, gate: the core is the commit of the wheel the job installed (refs.json of the wheelhouse), fetched by git (no index)",
        '"py-deps", "refs.json"' in run and '["core"]["commit"]' in run and "git clone -q --filter=blob:none --no-checkout https://github.com/oss-invisible/core" in run
        and 'checkout -q "$commit"' in run and "--depth" not in run and "pip install" not in run)
    add("regressions, gate: only the rows that are due run: a fix of the core is due when it is an ancestor of the core under test (git merge-base --is-ancestor, on a clone with the "
        "whole history), a fix that is no commit of the core or an ancestry git cannot read stops the step, and the rows that are not due are printed by name",
        'git("merge-base", "--is-ancestor", fix.group(2), commit)' in run and "is not a commit of the core" in run and "git could not say whether" in run
        and 'print("not due: %s (%s)" % (test, why), file=sys.stderr)' in run)
    add("regressions, gate: pytest runs from a folder that has the core at core/ with the core's settings and that folder as the rootdir, so node ids and junit classnames carry core/ "
        "(the folder is not the wrapper's checkout, whose conftest is not the core's)",
        'cd "$home"' in run and "-c core/pyproject.toml --rootdir ." in run and '"${ids[@]}"' in run and "-o junit_family=xunit2" in run and "-p no:rerunfailures" in run
        and 'home="$RUNNER_TEMP/regressions-core"' in run and "$GITHUB_WORKSPACE" not in run)
    add("regressions, gate: a system with no row runs no pytest (pytest with no argument would run the core's whole suite), and a row that pytest cannot run is a stop",
        'if [ "${#ids[@]}" = 0 ]; then exit 0; fi' in run and run.index('if [ "${#ids[@]}" = 0 ]; then exit 0; fi') < run.index("python -m pytest")
        and "the core's registry has a row that is not a pytest id of the core" in run)
    add("regressions, gate: the junit is kept as the part junitpart-regressions-core-<leg> (a part, not junit-*: the named hook tests judge refuses a junit-* kind it does not know), "
        "whatever pytest said",
        keep.get("if") == "always()" and keep.get("with", {}).get("name") == "junitpart-regressions-core-${{ matrix.leg }}"
        and keep["with"].get("path") == "${{ runner.temp }}/regressions-core/junit" and job["steps"].index(keep) == job["steps"].index(step) + 1)
    # the core's tests run in the core's test environment, not in the gate's: the wrapper's lock (ci/py-lock/gate.txt) has no PyYAML and the core's
    # tests/test_a_release_is_proved_with_the_wrapper_that_ships_with_it.py imports it (candidate 46854589434: collection error, exit 4)
    call = gate["jobs"].get("py-deps-gate-core") or {}
    cw = call.get("with") or {}
    lock = ROOT / "scripts" / "ci" / "locks" / "core-checks.txt"
    need = job.get("needs")
    need = [need] if isinstance(need, str) else list(need or [])
    add("regressions, gate: the core's test environment has its own wheelhouse: py-deps-gate-core calls py-deps.yml with the lock this tree keeps for the core's checks (scripts/ci/locks/core-checks.txt, "
        "which holds pyyaml and responses), Python 3.11, the core at core_ref with its dev extra, Linux and Windows, and the job `gate` needs it",
        call.get("uses") == "./.github/workflows/py-deps.yml" and cw.get("lock") == "scripts/ci/locks/core-checks.txt" and "lock_repository" not in cw and cw.get("python") == "3.11"
        and cw.get("core_ref") == "${{ inputs.core_ref }}" and cw.get("core_extras") == "dev" and "wrapper_ref" not in cw
        and cw.get("name") == "gate-core" and sorted(re.findall(r"[a-z0-9.-]+", cw.get("runners", ""))) == ["ubuntu-24.04", "windows-latest"]
        and lock.is_file() and re.search(r"^pyyaml==", lock.read_text(encoding="utf-8"), re.M | re.I) and re.search(r"^responses==", lock.read_text(encoding="utf-8"), re.M | re.I)
        and "py-deps-gate-core" in need)
    steps = job["steps"]
    env_fetch = step_named(job, "THE CORE'S TEST ENVIRONMENT - the wheelhouse")
    env_venv = step_named(job, "THE CORE'S TEST ENVIRONMENT - the venv")
    venv_run = env_venv.get("run", "")
    pips = [l.strip() for l in venv_run.splitlines() if re.search(r"\bpip3?\s+install\b", l)]
    add("regressions, gate: the core's test environment is a venv of its own, installed from the wheelhouse of py-deps-gate-core and nothing else (the lock with its hashes, then the core's wheel by name, "
        "no index, no dependency), before the step of the rows, and not from the gate's wheelhouse",
        bool(env_fetch) and bool(env_venv) and str(env_fetch.get("uses", "")).startswith("actions/download-artifact")
        and env_fetch["with"]["name"] == "py-deps-gate-core-${{ matrix.kind == 'win' && 'windows' || 'linux' }}" and env_fetch["with"]["path"] == "${{ runner.temp }}/py-deps-core"
        and steps.index(env_fetch) < steps.index(env_venv) < steps.index(step) and env_venv.get("shell") == "bash" and "set -euo pipefail" in venv_run and "-m venv" in venv_run
        and len(pips) == 2
        and pips[0].endswith('-m pip install --quiet --no-index --find-links "$RUNNER_TEMP/py-deps-core" --require-hashes -r "$RUNNER_TEMP/py-deps-core/lock.txt"')
        and pips[1].endswith('-m pip install --quiet --no-index --no-deps --find-links "$RUNNER_TEMP/py-deps-core" invisible_core')
        and all(p.startswith('"$vpy" -m pip') for p in pips) and "continue-on-error" not in env_venv and env_fetch.get("if") == RUNS_AFTER_RED and env_venv.get("if") == RUNS_AFTER_RED and "|| true" not in venv_run)
    # the venv step's own check that the core of the test environment is the core under test, as the step runs it, over two wheelhouses' refs.json
    code = heredoc(venv_run, "PY") if "<<'PY'" in venv_run else ""
    said = {}
    if code:
        try:
            import yaml  # noqa: F401 - the step's python imports it too
        except ImportError:
            code = ""
    if code:
        for case, other in (("same", {"commit": "a" * 40, "sha256": "b" * 64}), ("commit", {"commit": "c" * 40, "sha256": "b" * 64}), ("wheel", {"commit": "a" * 40, "sha256": "d" * 64})):
            with tempfile.TemporaryDirectory() as tmp:
                for folder, row in (("py-deps", {"commit": "a" * 40, "sha256": "b" * 64}), ("py-deps-core", other)):
                    (Path(tmp) / folder).mkdir()
                    (Path(tmp) / folder / "refs.json").write_text(json.dumps({"core": row}), encoding="utf-8")
                done = subprocess.run([sys.executable, "-c", code], capture_output=True, text=True, env=dict(os.environ, RUNNER_TEMP=tmp))
                said[case] = (done.returncode, done.stdout + done.stderr)
    add("regressions, gate: the test environment's core is the core under test: refs.json of the two wheelhouses must name the same commit and the same sha256, or the step stops naming both",
        bool(said) and said["same"][0] == 0 and said["commit"][0] != 0 and said["wheel"][0] != 0
        and "IS NOT THE CORE UNDER TEST" in said["commit"][1] and "IS NOT THE CORE UNDER TEST" in said["wheel"][1])
    # the rows step runs pytest from that venv: its `python` is first on the PATH, whatever the gate's python is, and it checks that it is a venv with PyYAML
    ahead = run.split('home="$RUNNER_TEMP/regressions-core"', 1)[0]
    which = ""
    bash = shutil.which("bash")
    if bash and 'export PATH="$v/Scripts:$v/bin:$PATH"' in ahead:
        with tempfile.TemporaryDirectory() as tmp:
            vbin = Path(tmp) / "core-tests-venv" / ("Scripts" if os.name == "nt" else "bin")
            vbin.mkdir(parents=True)
            (vbin / "python").write_bytes(b"#!/bin/sh\nexit 0\n")
            (vbin / "python").chmod(0o755)  # executable, as a venv's python is: on Linux `command -v` skips a file that is not
            gbin = Path(tmp) / "gate-bin"
            gbin.mkdir()
            (gbin / "python").write_bytes(b"#!/bin/sh\nexit 1\n")
            (gbin / "python").chmod(0o755)
            done = subprocess.run([bash, "-c", ahead.replace("set -euo pipefail", "set -eu") + '\ncommand -v python'], capture_output=True, text=True,
                                  env=dict(os.environ, RUNNER_TEMP=tmp, PATH=str(gbin) + os.pathsep + os.environ["PATH"]))
            which = done.stdout.strip().splitlines()[-1] if done.returncode == 0 and done.stdout.strip() else "exit %s: %s" % (done.returncode, done.stderr)
    add("regressions, gate: the rows step puts the core's test environment first on the PATH (so `python -m pytest` and the python of the step are the venv's) and stops when that python is not a venv with PyYAML",
        "core-tests-venv" in which and "gate-bin" not in which and 'sys.prefix != sys.base_prefix' in run and "import sys, yaml" in run
        and run.index('export PATH="$v/Scripts:$v/bin:$PATH"') < run.index("python -m pytest") and "$GITHUB_WORKSPACE" not in run)
    # the ids, as the step's own python makes them, over a core of two commits (the second adds a test file) and a registry of rows with every kind of fix
    code = heredoc(run, "PY") if "<<'PY'" in run else ""
    seen, notdue, bad = {}, "", {}
    renamed_run, renamed_bad = None, {}
    if code and shutil.which("git"):
        with tempfile.TemporaryDirectory() as tmp:
            core = Path(tmp) / "core"
            core.mkdir()

            def git(*args):
                return subprocess.run(["git", "-C", str(core), "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], capture_output=True, text=True, check=True).stdout.strip()

            git("init", "-q")
            (core / "tests").mkdir()
            (core / "tests" / "test_old.py").write_text("def test_x(): pass\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "old")
            old = git("rev-parse", "HEAD")
            git("checkout", "-q", "-b", "other")
            (core / "tests" / "test_other.py").write_text("def test_x(): pass\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "on another branch: not in the core under test")
            elsewhere = git("rev-parse", "HEAD")
            git("checkout", "-q", "-")
            (core / "tests" / "test_new.py").write_text("def test_x(): pass\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "new")
            new = git("rev-parse", "HEAD")
            git("checkout", "-q", "-b", "later")
            (core / "tests" / "test_later.py").write_text("def test_x(): pass\n", encoding="utf-8")
            git("add", ".")
            git("commit", "-qm", "later")
            later = git("rev-parse", "HEAD")
            git("checkout", "-q", new)

            def row(test, fix, os_=None):
                return dict({"test": test, "fix": fix}, **({"os": os_} if os_ else {}))
            registry = [row("tests/test_old.py::test_x", "oss-invisible/core@" + old, ["linux", "windows"]),
                        row("tests/test_new.py::test_x", "oss-invisible/core@" + new, ["linux"]),
                        row("tests/test_later.py::test_x", "oss-invisible/core@" + later),
                        row("tests/test_win.py::test_x", "oss-invisible/core@" + old, ["windows"]),
                        row("tests/test_old.py::test_y", "oss-invisible/playwright@" + "a" * 40),
                        row("tests/test_gone.py::test_x", "oss-invisible/playwright@" + "b" * 40)]
            reg = Path(tmp) / "regressions.json"
            under = Path(tmp) / "regressions-under-test.json"
            judge = Path(tmp) / "judge"
            judge.mkdir()
            (judge / "ci_regressions.py").write_text(STAND_IN_CHECKER, encoding="utf-8")

            def ids(rows, system="linux", under_rows=None, judge_dir=judge):
                # the registry of the core under test is main's own unless the case says otherwise (a core that renamed nothing)
                reg.write_text(json.dumps(rows), encoding="utf-8")
                under.write_text(json.dumps(rows if under_rows is None else under_rows), encoding="utf-8")
                return subprocess.run([sys.executable, "-c", code, str(reg), str(core), new, str(under), str(judge_dir)], capture_output=True, text=True,
                                      env=dict(os.environ, LEG_OS=system, PYTHONDONTWRITEBYTECODE="1"))
            # A ROW THAT THE CORE UNDER TEST RENAMED (candidate 50440682521, gate-only 50449689692: four rows of main's registry that the core under test had renamed, each
            # declared by a row with `replaced.old`, ran under their old names and were `ERROR: not found`). Main's registry has: a row the core renamed (fix in the core); a row
            # whose fix is elsewhere that the core renamed into a file the core has while its old file is gone (due by the file of its new name); a row the core has neither
            # under its name nor as a `replaced.old` (it runs under its own name, so pytest finds nothing and it is red); a row whose replacement also changed another field
            # (refused by the checker's rule: it runs under its own name, and the step says why).
            def replaced(test, old_row, **other):
                return dict(old_row, test=test, replaced={"old": old_row["test"], "why": "renamed", "pr": "oss-invisible/core#1"}, **other)
            moved = row("tests/test_old.py::test_x", "oss-invisible/core@" + old)
            moved_elsewhere = row("tests/test_gone.py::test_y", "oss-invisible/playwright@" + "d" * 40)
            vanished = row("tests/test_vanished.py::test_x", "oss-invisible/core@" + old)
            refused_row = row("tests/test_old.py::test_z", "oss-invisible/core@" + old)
            heir_rows = [replaced("tests/test_new.py::test_x", moved), replaced("tests/test_new.py::test_y", moved_elsewhere),
                         replaced("tests/test_new.py::test_z", refused_row, defect="another defect")]
            renamed_run = ids([moved, moved_elsewhere, vanished, refused_row], under_rows=heir_rows)
            no_rule = judge.parent / "judge-without-the-rule"
            no_rule.mkdir()
            (no_rule / "ci_regressions.py").write_text(STAND_IN_CHECKER.replace("def _valid_heir(", "def _another_rule("), encoding="utf-8")
            renamed_bad = {"no rule": ids([moved], under_rows=heir_rows, judge_dir=no_rule)}
            renamed_bad["unreadable"] = subprocess.run([sys.executable, "-c", code, str(reg), str(core), new, str(Path(tmp) / "no-such-registry.json"), str(judge)],
                                                       capture_output=True, text=True, env=dict(os.environ, LEG_OS="linux", PYTHONDONTWRITEBYTECODE="1"))
            for system in ("linux", "windows"):
                done = ids(registry, system)
                seen[system] = done.stdout.split() if done.returncode == 0 else None
                if system == "linux":
                    notdue = done.stderr
            bad["unknown"] = ids([row("tests/test_x.py::t", "oss-invisible/core@" + "c" * 40)])
            bad["not pytest"] = ids([dict(row("gtest:Suite.Name", "oss-invisible/core@" + old))])
            bad["no fix"] = ids([{"test": "tests/test_x.py::t"}])
            bad["not in the core"] = ids([row("tests/test_x.py::t", "oss-invisible/core@" + elsewhere)])
            elsewhere_due = bad["not in the core"]
    want_linux = ["core/tests/test_old.py::test_x", "core/tests/test_new.py::test_x", "core/tests/test_old.py::test_y"]
    want_windows = ["core/tests/test_old.py::test_x", "core/tests/test_win.py::test_x", "core/tests/test_old.py::test_y"]
    add("regressions, gate: the ids of a system are the rows whose os holds it (a row with no os holds both) and that are due, each under core/; a row whose fix is a later commit, "
        "or a fix elsewhere with no test file in the core, is named and not run (%s)" % seen,
        seen == {"linux": want_linux, "windows": want_windows}
        and "not due: tests/test_later.py::test_x" in notdue and "not due: tests/test_gone.py::test_x" in notdue and "test_new.py" not in notdue)
    add("regressions, gate: a fix that is no commit of the core, a row that is not a pytest id, a row with no fix, and a fix on a branch the core under test does not contain: each is "
        "either a stop or a row that is not due, never a pass",
        bad.get("unknown") is not None and bad["unknown"].returncode != 0 and "is not a commit of the core" in bad["unknown"].stderr
        and bad["not pytest"].returncode != 0 and "not a pytest id of the core" in bad["not pytest"].stderr
        and bad["no fix"].returncode != 0 and "has no fix commit" in bad["no fix"].stderr
        and bad["not in the core"].returncode == 0 and bad["not in the core"].stdout.strip() == "" and "not due" in bad["not in the core"].stderr)
    said = renamed_run.stderr if renamed_run is not None else ""
    add("regressions, gate: a row that the core under test renamed runs under its new name: the step reads the registry of the core under test and the checker of the core's "
        "main, whose heir rule (`_valid_heir`, the verdict's) gives the row's new name, and says so; a row the core has neither under its name nor as a valid `replaced.old` "
        "runs under its own name (pytest finds nothing: red); a checker without the rule, or a registry of the core under test that cannot be read, stops the step (%s)"
        % (renamed_run.stdout.split() if renamed_run is not None else None),
        'git -C "$home/core" show "$commit:ci/regressions.json" > "$home/regressions-under-test.json"' in run
        and 'git -C "$home/core" show "$CORE_MAIN:scripts/$f"' in run and "for f in ci_regressions.py ci_skips.py" in run
        and renamed_run is not None and renamed_run.returncode == 0
        and renamed_run.stdout.split() == ["core/tests/test_new.py::test_x", "core/tests/test_new.py::test_y", "core/tests/test_vanished.py::test_x", "core/tests/test_old.py::test_z"]
        and "tests/test_old.py::test_x: replaced by tests/test_new.py::test_x in the core under test" in said
        and "tests/test_gone.py::test_y: replaced by tests/test_new.py::test_y in the core under test" in said
        and "tests/test_old.py::test_z: runs under its own name: " in said and "replaced by tests/test_new.py::test_z" not in said and "test_vanished" not in said
        and renamed_bad["no rule"].returncode != 0 and "has no _valid_heir" in renamed_bad["no rule"].stderr and renamed_bad["no rule"].stdout.strip() == ""
        and renamed_bad["unreadable"].returncode != 0 and "the registry of the core under test cannot be read" in renamed_bad["unreadable"].stderr
        and renamed_bad["unreadable"].stdout.strip() == "")

    # ------------------------------------------------------------------------------------------------------------------ 2. the final verdict
    judge = load("hook-tests-judge.yml")["jobs"]["judge"]
    steps = judge["steps"]
    verdict = step_named(judge, "Every regression test of every registry")
    vrun = verdict.get("run", "")
    checkouts = {s["with"].get("path"): s["with"] for s in steps if str(s.get("uses", "")).startswith("actions/checkout")}
    add("regressions, verdict: the checker is the core's MAIN (sparse: its scripts and its registry), the wrapper's registry is its main's, the series' is the judge's main checkout",
        checkouts.get(".core-main", {}).get("repository") == "oss-invisible/core" and checkouts[".core-main"].get("ref") == "${{ inputs.core_main }}"
        and set(checkouts[".core-main"]["sparse-checkout"].split()) == {"scripts/ci_regressions.py", "scripts/ci_skips.py", "ci/regressions.json", "ci/allowed-skips.json", "/tests/"}
        and checkouts.get(".wrapper-main", {}).get("repository") == "oss-invisible/playwright" and checkouts[".wrapper-main"].get("ref") == "${{ inputs.wrapper_main }}"
        and checkouts[".wrapper-main"].get("sparse-checkout") == "ci/regressions.json"
        and checkouts.get(".series-main", {}).get("ref") == "${{ inputs.series_main }}" and ".series-main/tools/regressions.json" in vrun)
    inputs = load("hook-tests-judge.yml")[True]["workflow_call"]["inputs"]
    # (the published mode of published-gate.yml has a twin of the series' checkout, at `inputs.series_ref` - the series commit of the binary - and only with it; the others are this commit's)
    twins = [s["with"] for s in steps if str(s.get("uses", "")).startswith("actions/checkout") and s.get("if") == "inputs.series_ref != ''"]
    due = {w.get("path"): w for w in (s["with"] for s in steps if str(s.get("uses", "")).startswith("actions/checkout") and s.get("if") != "inputs.series_ref != ''")
           if str(w.get("path", "")).startswith(".due/")}
    release = load("release.yml")["jobs"]
    add("regressions, verdict: a row is due in the commit of its repository that the run uses: the core at core_ref, the wrapper at the plan's wrapper_commit, the series at this commit, "
        "each with its whole history (fetch-depth 0, no blobs), and release.yml hands the judge the plan's core_ref and wrapper_commit on both its calls",
        set(due) == {".due/core", ".due/playwright", ".due/series"}
        and due[".due/core"].get("repository") == "oss-invisible/core" and due[".due/core"].get("ref") == "${{ inputs.core_ref }}"
        and due[".due/playwright"].get("repository") == "oss-invisible/playwright" and due[".due/playwright"].get("ref") == "${{ inputs.wrapper_commit }}"
        and "repository" not in due[".due/series"] and "ref" not in due[".due/series"]
        and [(w.get("path"), w.get("ref"), w.get("fetch-depth"), w.get("filter"), w.get("persist-credentials")) for w in twins if str(w.get("path", "")).startswith(".due/")]
        == [(".due/series", "${{ inputs.series_ref }}", 0, "blob:none", False)]
        and all(w.get("fetch-depth") == 0 and w.get("persist-credentials") is False for w in due.values())
        and {"core_ref", "wrapper_commit"} <= set(inputs) and all(inputs[k].get("required") is True for k in ("core_ref", "wrapper_commit"))
        and all(release[n]["with"]["core_ref"] == "${{ needs.plan.outputs.core_ref }}" and release[n]["with"]["wrapper_commit"] == "${{ needs.plan.outputs.wrapper_commit }}"
                for n in ("hook-tests-judge", "hook-tests-judge-reuse")))
    add("regressions, verdict: an ancestry needs commits only, so every due-in clone has the whole history and no blobs (fetch-depth 0, filter blob:none), and the judge job keeps its 10 minutes",
        set(due) == {".due/core", ".due/playwright", ".due/series"} and all(w.get("fetch-depth") == 0 and w.get("filter") == "blob:none" for w in due.values())
        and judge.get("timeout-minutes") == 10)
    add("regressions, verdict: the checker is asked with --due-in for the three repositories, and a main whose checker does not know --due-in is an error before any call (red)",
        "--due-in oss-invisible/core=.due/core --due-in oss-invisible/playwright=.due/playwright --due-in oss-invisible/firefox_antidetect_patch=.due/series" in vrun
        and "grep -q -e '--due-in' \"$checker\"" in vrun and "does not know --due-in yet" in vrun and vrun.index("does not know --due-in yet") < vrun.index('python3 "$checker"')
        and 'candidate "${registries[@]}" "${renames[@]}" "${due[@]}" --junit-dir' in vrun)
    add("regressions, verdict: the checker runs once per system over the three registries (the core's under the prefix core/), from main's checkout, and the job is red if either is",
        'checker=.core-main/scripts/ci_regressions.py' in vrun and "for os in linux windows; do" in vrun
        and 'python3 "$checker" candidate "${registries[@]}" "${renames[@]}" "${due[@]}" --junit-dir "regressions/$os" --os "$os" || rc=1' in vrun and vrun.rstrip().endswith('exit "$rc"')
        and "add oss-invisible/core .core-main/ci/regressions.json =core/ " in vrun and 'add oss-invisible/playwright .wrapper-main/ci/regressions.json "" ' in vrun
        and 'add "$GITHUB_REPOSITORY" .series-main/tools/regressions.json "" ' in vrun and ".series/tools" not in vrun)
    add("regressions, verdict: THE CHECKER IS GIVEN `--renames MAIN=BRANCH` FOR EACH REGISTRY add() ADDED (MAIN is the path of its --registry, BRANCH the same registry in the clone of the commit the run uses: "
        "the core's at core_ref, the wrapper's at wrapper_commit, the series' at this commit), and a main whose checker does not know --renames is an error before any call (red)",
        'renames+=(--renames "$2=$4")' in vrun and vrun.index('registries+=(--registry "$2$3")') < vrun.index('renames+=(--renames "$2=$4")') < vrun.index("has no registry of regression tests")
        and "add oss-invisible/core .core-main/ci/regressions.json =core/ .due/core/ci/regressions.json" in vrun
        and 'add oss-invisible/playwright .wrapper-main/ci/regressions.json "" .due/playwright/ci/regressions.json' in vrun
        and 'add "$GITHUB_REPOSITORY" .series-main/tools/regressions.json "" .due/series/tools/regressions.json' in vrun
        and "grep -q -e '--renames' \"$checker\"" in vrun and "does not know --renames yet" in vrun and vrun.index("does not know --renames yet") < vrun.index('python3 "$checker"'))
    add("regressions, verdict: a checker that main does not have is an error and exit 1; no checkout, download or step of the job is allowed to fail quietly",
        '::error::main of oss-invisible/core has no $needed' in vrun and vrun.index("::error::") < vrun.index('python3 "$checker"')
        and "continue-on-error" not in str(judge) and "|| true" not in vrun and "if" not in verdict
        and not any("continue-on-error" in s or "|| true" in s.get("run", "") for s in steps))
    missing_at = vrun.find("::error::main of $1 has no registry")
    add("regressions, verdict: a registry that main does not have, the core's, the wrapper's or the series', is an error and exit 1, naming the repository and the file, never a warning "
        "or a skip; the early exit for no repository having a registry is gone",
        missing_at >= 0 and '::error::main of $1 has no registry of regression tests ($2): the candidate cannot be judged' in vrun
        and 'registries+=(--registry "$2$3")' in vrun and "::warning::" not in vrun[vrun.index("add() {"):vrun.index("add oss-invisible/core ")]
        and "debt" not in vrun and "not judged" not in vrun and "no repository has a registry" not in vrun and "nothing to judge" not in vrun
        and missing_at < vrun.find("exit 1", missing_at) < vrun.find('python3 "$checker" candidate'))
    downloads = [s["with"] for s in steps if str(s.get("uses", "")).startswith("actions/download-artifact")]
    core_part = next((w for w in downloads if w.get("pattern") == "junitpart-regressions-core-*"), {})
    add("regressions, verdict: it downloads the core's parts of this run (the gate's or the reuse gate's) into regressions-core/, and puts every junit of the run into the folder of "
        "the system it belongs to (the wrapper's legs by the system in the name, the gtest reports, xpcshell and cargo by leg, the core's part, linux only for Juggler's and the series' tests)",
        core_part.get("path") == "regressions-core" and core_part.get("merge-multiple") is True and "run-id" not in core_part
        and 'for d in results/result-*-linux; do cp -R "$d" "regressions/linux/' in vrun and 'for d in results/result-*-windows; do cp -R "$d" "regressions/windows/' in vrun
        and "gtest-reports/gtest-reports-linux-x86_64" in vrun and "gtest-reports/gtest-reports-win-x86_64" in vrun
        and "for kind in xpcshell cargo; do" in vrun and "for kind in node py; do" in vrun
        and "regressions-core/linux-x86_64.xml" in vrun and "regressions-core/win-x86_64.xml" in vrun
        and steps.index(verdict) < steps.index(step_named(judge, "Every named test exists"))
        and steps.index(next(s for s in steps if (s.get("with") or {}).get("pattern") == "junitpart-regressions-core-*")) < steps.index(verdict))
    # the step as bash runs it, on a world of its own, with a checker that says what it was asked
    if sys.platform.startswith("linux"):
        add("regressions, verdict: as bash runs it", verdict_runs(vrun))

    # ------------------------------------------------------------------------------------------------------------------ 3. checks.yml
    rules = load("checks.yml")["jobs"]["rules"]
    core = next((s for s in rules["steps"] if s.get("with", {}).get("path") == ".regressions-judge"), {})
    check = step_named(rules, "The series' registry of regression tests only grows")
    crun = check.get("run", "")
    names = [s.get("name") for s in rules["steps"]]
    add("regressions, checks: the rules job reads the checker from the core's main (sparse: ci_regressions.py and ci_skips.py) and runs `check` on tools/regressions.json against main's, "
        "after the series' own tests",
        core.get("with", {}).get("repository") == "oss-invisible/core" and core["with"].get("ref") == "${{ needs.core-ref.outputs.core_main }}"
        and set(core["with"]["sparse-checkout"].split()) == {"scripts/ci_regressions.py", "scripts/ci_skips.py"}
        and 'python3 "$checker" check --registry tools/regressions.json --main-registry "$main_registry"' in crun
        and 'git show "$SERIES_MAIN:tools/regressions.json"' in crun and check.get("env", {}).get("SERIES_MAIN") == "${{ needs.core-ref.outputs.series_main }}" and "origin/main" not in crun
        and "core-ref" in rules["needs"] and rules["steps"].index(check) > rules["steps"].index(core) > names.index("The repo's tests"))
    add("regressions, checks: a main with no registry is a warning (the checker says `no registry on main yet`), a checker that main does not have, a missing origin/main and a failed "
        "checkout are red",
        "::warning::main of this repository has no tools/regressions.json yet" in crun and '::error::main of oss-invisible/core has no $needed' in crun
        and 'git rev-parse --verify -q "$SERIES_MAIN^{commit}"' in crun and "set -euo pipefail" in crun and "continue-on-error" not in core and "continue-on-error" not in check
        and "|| true" not in crun)
    jobs = load("checks.yml")["jobs"]
    legs = {"linux": ("regressions-prove-linux", "ubuntu-24.04", "/tmp"), "windows": ("regressions-prove-windows", "windows-latest", "D:" + chr(92) + "a" + chr(92) + "_temp")}

    def parts(job):
        psteps = job.get("steps", [])
        pcore = next((s for s in psteps if s.get("with", {}).get("path") == ".regressions-judge"), {})
        pstep = next((s for s in psteps if "ci_regressions.py" in str(s.get("run", "")) and " prove " in str(s.get("run", ""))), {})
        pjudge = next((s for s in psteps if str(s.get("uses", "")).startswith("actions/checkout") and "path" not in s.get("with", {})), {})
        return psteps, pcore, pstep, pstep.get("run", ""), pjudge

    def without_the_first_attempts(job):
        """The job as a dict whose steps lack the one `continue-on-error` that is allowed: the first attempt of an upload whose second attempt is right after it (it has none and fails the job)."""
        steps = job.get("steps") or []
        kept = [{k: v for k, v in s.items() if k != "continue-on-error"} if s.get("uses", "").startswith("actions/upload-artifact") and not upload_rule.is_second_attempt(s)
                and not upload_rule.pair_problems_of(steps, s) else s for s in steps]
        return dict(job, steps=kept)

    def leg_ok(os_name):
        name, label, temp = legs[os_name]
        job = jobs.get(name, {})
        psteps, pcore, pstep, prun, pjudge = parts(job)
        return (job.get("runs-on") == label and "strategy" not in job and "if" not in job and "continue-on-error" not in str(without_the_first_attempts(job)) and "|| true" not in prun
                and job.get("env") == {"TEMP": temp, "TMP": temp}
                and job.get("permissions") == {"actions": "read", "contents": "read"} and pjudge.get("with", {}).get("fetch-depth") == 0 and job.get("needs") == ["py-deps-tools", "core-ref"])

    def prove_ok(os_name):
        name = legs[os_name][0]
        psteps, pcore, pstep, prun, pjudge = parts(jobs.get(name, {}))
        return (pcore.get("with", {}).get("repository") == "oss-invisible/core" and pcore.get("with", {}).get("ref") == "${{ needs.core-ref.outputs.core_main }}"
                and set(pcore.get("with", {}).get("sparse-checkout", "").split()) == {"scripts/ci_regressions.py", "scripts/ci_skips.py"}
                and 'python "$checker" prove --registry tools/regressions.json --main-registry "$d/main-regressions.json" --repo "$GITHUB_REPOSITORY" --root . --os "$PROVE_OS" --junit "$d/prove-$PROVE_OS.xml"' in prun
                and 'git show "$SERIES_MAIN:tools/regressions.json"' in prun and pstep.get("env", {}).get("SERIES_MAIN") == "${{ needs.core-ref.outputs.series_main }}" and "origin/main" not in prun
                and 'git rev-parse --verify -q "$SERIES_MAIN^{commit}"' in prun and "echo '[]' > \"$d/main-regressions.json\"" in prun and 'checker=.regressions-judge/scripts/ci_regressions.py' in prun
                and '::error::main of oss-invisible/core has no $needed' in prun and 'grep -q "def prove(" "$checker"' in prun and "set -euo pipefail" in prun
                and pstep.get("env", {}).get("GH_TOKEN") == "${{ github.token }}" and pstep.get("env", {}).get("PROVE_OS") == os_name
                and any(str(s.get("uses", "")).startswith("actions/upload-artifact") and s.get("if") == "always()" and s.get("with", {}).get("name") == name
                        and not upload_rule.pair_problems_of(psteps, s) for s in psteps)
                and any(s.get("with", {}).get("name") == "py-deps-tools-checks-" + os_name for s in psteps)
                and pcore in psteps and pstep in psteps and psteps.index(pcore) < psteps.index(pstep))

    # the wrapper's own registry tests (tests/test_the_regression_registry_is_checked_in_the_pr_round.py) run core MAIN's checker, which INVISIBLE_CORE_MAIN_CHECKER
    # names; without it every wrapper.unit.all leg is red (candidates 47724309750 and 47731017444)
    wjob = gate["jobs"]["wrapper-e2e"]
    wsteps = wjob["steps"]
    cmain = next((s for s in wsteps if str(s.get("uses", "")).startswith("actions/checkout") and (s.get("with") or {}).get("path") == "core-main"), {})
    cw = cmain.get("with") or {}
    names = step_named(wjob, "The wrapper's tests name the checker of the core's main")
    nrun = names.get("run", "")
    suite = step_named(wjob, "The suite - every listed test runs and passes")
    add("regressions, gate: every leg of the wrapper's suites names core MAIN's checker for the wrapper's registry tests: a sparse checkout of oss-invisible/core at main "
        "(scripts/ci_regressions.py and scripts/ci_skips.py, no credentials), a missing file is an error, and INVISIBLE_CORE_MAIN_CHECKER, its absolute path, is set before the suite runs",
        bool(cmain) and cw.get("repository") == "oss-invisible/core" and cw.get("ref") == "${{ inputs.core_main }}" and cw.get("persist-credentials") is False
        and sorted(str(cw.get("sparse-checkout", "")).split()) == ["scripts/ci_regressions.py", "scripts/ci_skips.py"]
        and "set -euo pipefail" in nrun and "exit 1" in nrun and 'INVISIBLE_CORE_MAIN_CHECKER=' in nrun and '>> "$GITHUB_ENV"' in nrun
        and "core-main/scripts/ci_regressions.py" in nrun and ".resolve()" in nrun and "if" not in names and "continue-on-error" not in names
        and bool(suite) and wsteps.index(cmain) < wsteps.index(names) < wsteps.index(suite))

    # the series' rows at this commit, on each system: the candidate's verdict needs a result of every row on each system its `os` names, with the row's own node id
    # (candidate 47724309750: the Windows rows of tools/tests and every row of platform/ci had none)
    checks_jobs = load("checks.yml")["jobs"]

    def rows_ok(os_name):
        rjob = checks_jobs.get("regressions-prove-" + os_name) or {}
        rsteps = rjob.get("steps") or []
        rstep = step_named(rjob, "The series' rows at this commit, on this system")
        rrun = rstep.get("run", "")
        keep = next((s for s in rsteps if str(s.get("uses", "")).startswith("actions/upload-artifact")
                     and (s.get("with") or {}).get("name") == "junitpart-regressions-series-" + os_name), {})
        return (bool(rstep) and rstep.get("env", {}).get("ROWS_OS") == os_name and rstep.get("if") == "${{ !cancelled() && steps.judge_core.outcome == 'success' }}" and "continue-on-error" not in rstep
                and not upload_rule.pair_problems_of(rsteps, next((s for s in rsteps if (s.get("with") or {}).get("name") == "junitpart-regressions-series-" + os_name), {}))
                and "set -euo pipefail" in rrun and 'json.load(open("tools/regressions.json"' in rrun and 'sys.argv[1] in (row.get("os") or ["linux", "windows"])' in rrun
                and 'python -m pytest "${ids[@]}"' in rrun and '--junitxml "$d/$ROWS_OS.xml"' in rrun and "-p no:rerunfailures" in rrun
                and rrun.index('if [ "${#ids[@]}" = 0 ]') < rrun.index("python -m pytest") and "::test_" not in rrun
                and keep.get("if") == "always()" and (keep.get("with") or {}).get("path") == "${{ runner.temp }}/regressions-series/%s.xml" % os_name
                and rsteps.index(rstep) < rsteps.index(keep))

    add("regressions, checks: each `regressions-prove-*` job also runs, from the series' root, every pytest row of tools/regressions.json at this commit whose `os` holds its system "
        "(the ids read from the file, none written here; no row, no pytest) and keeps the junit as the part junitpart-regressions-series-<os>, whatever pytest said",
        rows_ok("linux") and rows_ok("windows"))
    judge = load("hook-tests-judge.yml")["jobs"]["judge"]
    jsteps = judge["steps"]
    jget = step_named(judge, "The junit of the series' regression rows, one part per system")
    jrun = step_named(judge, "Every regression test of every registry ran in this candidate and passed, on each system").get("run", "")
    add("regressions, judge: the candidate's verdict reads the series' rows of each system: the parts junitpart-regressions-series-* downloaded into one folder, and <os>.xml put in that "
        "system's folder before `ci_regressions.py candidate` runs",
        (jget.get("with") or {}).get("pattern") == "junitpart-regressions-series-*" and (jget.get("with") or {}).get("merge-multiple") is True
        and "cp regressions-series/linux.xml regressions/linux/series-regressions.xml" in jrun
        and "cp regressions-series/windows.xml regressions/windows/series-regressions.xml" in jrun
        and jrun.index("regressions-series/windows.xml") < jrun.index('python3 "$checker" candidate')
        and bool(jget) and jsteps.index(jget) < jsteps.index(step_named(judge, "Every regression test of every registry ran in this candidate and passed, on each system")))

    release = load("release.yml")["jobs"]
    add("regressions, checks: the jobs `regressions-prove-linux` (ubuntu-24.04) and `regressions-prove-windows` (windows-latest) of checks.yml run ALWAYS (no `if`, no continue-on-error, so "
        "the verdict can require `success` and a skip is never a pass), read the Actions API (actions: read, for the gtest rows) and have the whole history, so the fixes are reachable",
        leg_ok("linux") and leg_ok("windows"))
    # the checkout of the series itself is the first one of each job (no `path`): the whole history and no blobs up front, the credentials left as the checkout leaves them (persisted: the
    # parent worktrees of the fixes fetch the blobs they lack, on demand, from the origin). Nothing else of its `with` is given.
    add("regressions, checks: the checkout of each `regressions-prove-*` job has the whole history and no blobs up front (fetch-depth 0, filter blob:none), nothing else, and its credentials stay "
        "persisted for the blobs a parent worktree fetches (the full checkout of the 5.7 GB history was 463 s of the job)",
        all(parts(jobs.get(legs[o][0], {}))[4].get("with") == {"fetch-depth": 0, "filter": "blob:none"}
            and parts(jobs.get(legs[o][0], {}))[4].get("uses", "").startswith("actions/checkout@") for o in legs))
    add("regressions, checks: each `regressions-prove-*` job runs core MAIN's `ci_regressions.py prove` (read as `rules` reads it: sparse checkout of oss-invisible/core at main; a missing checker, "
        "or one with no prove, is an error) over tools/regressions.json against origin/main's registry (`[]` when main has none), for its own system, with gh's token, and keeps the junit",
        prove_ok("linux") and prove_ok("windows"))
    add("regressions, checks: the verdict requires it: the call of checks.yml in release.yml gives `actions: read` and the publish and the hook tests judges (the jobs that publish or judge the "
        "run) need the call's result to be `success`, which a job of checks.yml that is red or skipped by an `if` cannot give",
        release["checks"]["uses"] == "./.github/workflows/checks.yml" and release["checks"].get("permissions") == {"actions": "read", "contents": "read"}
        and all("needs.checks.result == 'success'" in str(release[n].get("if", "")) and "checks" in release[n]["needs"]
                for n in ("publish", "hook-tests-judge", "hook-tests-judge-reuse")))
    return out



# The regression rows of tools/regressions.json name these (pytest from the series' root runs them; test_ci.py runs cases() above):
def _the_case(start: str) -> None:
    found = [(name, ok) for name, ok in cases() if name.startswith(start)]
    assert len(found) == 1 and found[0][1], "the case %r: %r" % (start, found)


def test_the_wrapper_legs_name_the_checker_of_the_cores_main():
    """Candidates 47724309750 and 47731017444: every wrapper.unit.all leg red, INVISIBLE_CORE_MAIN_CHECKER named no file."""
    _the_case("regressions, gate: every leg of the wrapper's suites names core MAIN's checker")


def test_the_series_rows_run_on_each_system_and_reach_the_candidates_verdict():
    """Candidate 47724309750: the series' Windows rows and the rows of platform/ci had no result in the candidate's verdict."""
    _the_case("regressions, checks: each `regressions-prove-*` job also runs")
    _the_case("regressions, judge: the candidate's verdict reads the series' rows of each system")


def test_the_checker_is_given_the_renames_of_each_registry():
    """The checker of main judged each row by its name in main's registry alone: a row that a branch renames or moves was a row without a result, red."""
    _the_case("regressions, verdict: THE CHECKER IS GIVEN `--renames MAIN=BRANCH` FOR EACH REGISTRY add() ADDED")


def test_the_prove_jobs_check_out_the_history_without_blobs():
    """Run 50660613081: the checkout of the whole history of the 5.7 GB series was 463 s of regressions-prove-linux (10.6 min), 11.4 min on Windows; blobs on demand give the same worktrees of the parents."""
    _the_case("regressions, checks: the checkout of each `regressions-prove-*` job has the whole history and no blobs up front")


def test_a_row_the_core_under_test_renamed_runs_under_its_new_name_in_the_gate():
    """Candidate 50440682521 and gate-only 50449689692: the gate ran the core's rows by their names in main's registry alone, and four rows that the core under test had
    renamed (each declared by a row with `replaced.old`) were `ERROR: not found`, so the job `gate` was red on rows the verdict judges by their new names."""
    _the_case("regressions, gate: a row that the core under test renamed runs under its new name")


def verdict_runs(vrun: str) -> bool:
    """The verdict step, as bash runs it, over a workspace with every kind of junit and a stand-in checker that prints its arguments and exits as told."""
    with tempfile.TemporaryDirectory() as tmp:
        base = Path(tmp)
        for folder in ("results/result-wrapper.e2e.a-linux", "results/result-wrapper.e2e.a-windows", "gtest-reports/gtest-reports-linux-x86_64", "gtest-reports/gtest-reports-win-x86_64",
                       "junit/junit-xpcshell/linux-x86_64", "junit/junit-xpcshell/win-x86_64", "junit/junit-cargo/linux-x86_64", "junit/junit-py/package-ab", "junit/junit-node",
                       "regressions-core", ".core-main/scripts", ".core-main/ci", ".series-main/tools"):
            (base / folder).mkdir(parents=True)
        for rel in ("results/result-wrapper.e2e.a-linux/a.linux.xml", "results/result-wrapper.e2e.a-windows/a.windows.xml", "gtest-reports/gtest-reports-linux-x86_64/g.xml",
                    "gtest-reports/gtest-reports-win-x86_64/g.xml", "junit/junit-xpcshell/linux-x86_64/x.xml", "junit/junit-xpcshell/win-x86_64/x.xml",
                    "junit/junit-cargo/linux-x86_64/c.xml", "junit/junit-py/package-ab/p.xml", "junit/junit-node/n.xml", "regressions-core/linux-x86_64.xml",
                    "regressions-core/win-x86_64.xml"):
            (base / rel).write_text("<testsuite/>", encoding="utf-8")
        (base / ".core-main" / "scripts" / "ci_skips.py").write_text("", encoding="utf-8")
        (base / ".core-main" / "scripts" / "ci_regressions.py").write_text(
            "import sys, pathlib  # the options --due-in and --renames are known\nprint('CHECKER ' + ' '.join(sys.argv[1:]))\n"
            "folder = pathlib.Path(sys.argv[sys.argv.index('--junit-dir') + 1])\n"
            "print('FILES ' + ' '.join(sorted(p.relative_to(folder).as_posix() for p in folder.rglob('*.xml'))))\n"
            "sys.exit(int(__import__('os').environ.get('CHECKER_EXIT', '0')))\n", encoding="utf-8")
        (base / ".core-main" / "ci" / "regressions.json").write_text("[]", encoding="utf-8")
        (base / ".series-main" / "tools" / "regressions.json").write_text("[]", encoding="utf-8")
        env = dict(os.environ, GITHUB_REPOSITORY="oss/series", GITHUB_STEP_SUMMARY=str(base / "summary"))

        def go(extra_env=None):
            return subprocess.run(["bash", "-c", vrun], cwd=base, capture_output=True, text=True, env=dict(env, **(extra_env or {})))

        absent = go()          # the wrapper's registry is not on its main: an error that names it, and no verdict
        ok_absent = (absent.returncode == 1 and "CHECKER" not in absent.stdout and "::error::main of oss-invisible/playwright has no registry of regression tests "
                     "(.wrapper-main/ci/regressions.json): the candidate cannot be judged" in absent.stdout)
        (base / ".wrapper-main" / "ci").mkdir(parents=True)
        (base / ".wrapper-main" / "ci" / "regressions.json").write_text("[]", encoding="utf-8")
        first = go()
        lines = first.stdout.splitlines()
        linux = next((l for l in lines if l.startswith("CHECKER") and "--os linux" in l), "")
        windows = next((l for l in lines if l.startswith("CHECKER") and "--os windows" in l), "")
        files = [l for l in lines if l.startswith("FILES")]
        renames = ("--renames .core-main/ci/regressions.json=.due/core/ci/regressions.json --renames .wrapper-main/ci/regressions.json=.due/playwright/ci/regressions.json "
                   "--renames .series-main/tools/regressions.json=.due/series/tools/regressions.json")
        due = "--due-in oss-invisible/core=.due/core --due-in oss-invisible/playwright=.due/playwright --due-in oss-invisible/firefox_antidetect_patch=.due/series"
        ok = (ok_absent and first.returncode == 0
              and "--registry .core-main/ci/regressions.json=core/ --registry .wrapper-main/ci/regressions.json --registry .series-main/tools/regressions.json %s %s --junit-dir regressions/linux" % (renames, due) in linux
              and "--registry .core-main/ci/regressions.json=core/ --registry .wrapper-main/ci/regressions.json --registry .series-main/tools/regressions.json %s %s --junit-dir regressions/windows" % (renames, due) in windows
              and "::warning" not in first.stdout
              and len(files) == 2 and "core-regressions.xml" in files[0] and "core-regressions.xml" in files[1]
              and "junit-py/package-ab/p.xml" in files[0] and "junit-py" not in files[1] and "junit-cargo/c.xml" in files[0] and "junit-cargo" not in files[1]
              and "result-wrapper.e2e.a-linux/a.linux.xml" in files[0] and "result-wrapper.e2e.a-windows/a.windows.xml" in files[1])
        (base / ".series-main" / "tools" / "regressions.json").unlink()      # the series' own registry gone from main: red as well
        series_gone = go()
        ok = ok and series_gone.returncode == 1 and "::error::main of oss/series has no registry of regression tests (.series-main/tools/regressions.json)" in series_gone.stdout
        (base / ".series-main" / "tools" / "regressions.json").write_text("[]", encoding="utf-8")
        red = go({"CHECKER_EXIT": "1"})
        ok = ok and red.returncode == 1 and red.stdout.count("CHECKER") == 2          # both systems are judged, then the job is red
        checker = base / ".core-main" / "scripts" / "ci_regressions.py"
        keep = checker.read_text(encoding="utf-8")
        checker.write_text(keep.replace("--due-in", "--due"), encoding="utf-8")                 # a main that has not the option yet
        old_main = go()
        ok = ok and old_main.returncode == 1 and "does not know --due-in yet" in old_main.stdout and "CHECKER" not in old_main.stdout
        checker.write_text(keep.replace("--renames", "--rename"), encoding="utf-8")             # a main that knows --due-in and has not --renames yet
        no_renames = go()
        ok = ok and no_renames.returncode == 1 and "does not know --renames yet" in no_renames.stdout and "CHECKER" not in no_renames.stdout
        checker.unlink()
        missing = go()
        ok = ok and missing.returncode == 1 and "::error::main of oss-invisible/core has no .core-main/scripts/ci_regressions.py" in missing.stdout
        return ok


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
