#!/usr/bin/env python3
"""Every script that DECIDES a verdict runs from main's checkout, never from the judged commit.

A branch that edits the script that judges it would judge itself. The rule, for every workflow under .github/workflows and every script of the REGISTRY below:

  1. a `run:` that invokes the script (after the variables of the job's env and of the step itself are expanded) goes through the path of main's checkout
     (`.series-main/...`); for a script with a list of judging subcommands, only those calls are held (a fetcher or a resolver may stay on the judged checkout);
  2. the job has a checkout of this repository, into `.series-main`, at the commit of main this run pinned once (`ref: ${{ inputs.series_main }}`, or
     `ref: ${{ needs.<job>.outputs.series_main }}`; never `ref: main`, a name that moves between two jobs of a run), a sparse one holding the folder of the script, before the first call.
     The one exception is a workflow of ONE job (release-closed.yml, started by a release event): it reads main once, so there is no second read to disagree with, and `ref: main` stands;
  3. a main without the script is a red, never a fallback: before the first call a step tests for the script (`! -f`) and ends with `exit 1`.

    python3 scripts/ci/test_judges_read_from_main.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"

MAIN_CHECKOUT = ".series-main"
CI_DIR = MAIN_CHECKOUT + "/platform/ci/src/scripts/ci/"

#: script name -> (the folder of main's checkout that holds it, the subcommands that judge or measure; None = every call is held)
REGISTRY = {
    "ab_package.py": (CI_DIR, None),
    "xpcshell_run.py": (CI_DIR, frozenset({"check", "verify-asset", "run", "prefs", "prefs-compare", "prefs-stale", "prefs-summary"})),
    "hook_tests_judge.py": (MAIN_CHECKOUT + "/tools/", None),
    "hooks_list.py": (MAIN_CHECKOUT + "/tools/", frozenset({"wrapper-refs"})),
}

#: The ref of a checkout of main: the commit the run pinned once (an input of the workflow, or an output of the job that pinned it), never the name `main`.
PINNED_SERIES_MAIN = re.compile(r"\$\{\{\s*(?:inputs\.series_main|needs\.[\w-]+\.outputs\.series_main)\s*\}\}")
_VAR = re.compile(r"\$\{?([A-Za-z_][A-Za-z0-9_]*)\}?")
_ASSIGN = re.compile(r"^\s*([A-Za-z_][A-Za-z0-9_]*)=(\S+)", re.M)


def expand(text: str, env: dict) -> str:
    """The text with `$NAME` and `${NAME}` replaced by what the job's env, the step's env or an assignment in the text itself says (three rounds)."""
    names = {k: str(v) for k, v in env.items()}
    for key, value in _ASSIGN.findall(text):
        names[key] = value.strip("\"'")
    for _ in range(3):
        text = _VAR.sub(lambda m: names.get(m.group(1), m.group(0)), text)
    return text


def _code(run: str) -> str:
    return "\n".join(ln for ln in run.splitlines() if not ln.lstrip().startswith("#"))


def calls(run: str, env: dict) -> list:
    """[(script, path as written, subcommand or None)] of every `python <path-to-a-registered-script> [subcommand]` of a run."""
    text = expand(_code(run), env)
    found = []
    for script in REGISTRY:
        pattern = r"(?:^|[\s;&|(])python3?\s+(?:-\S+\s+)*[\"']?([^\s\"']*%s)[\"']?(?:[ \t]+([A-Za-z][\w-]*))?" % re.escape(script)
        for m in re.finditer(pattern, text, re.M):
            found.append((script, m.group(1).removeprefix("./"), m.group(2)))
    return found


def judge_calls(run: str, env: dict) -> list:
    """The calls that are held: every call of a script with no list, the calls of the listed subcommands of the others."""
    out = []
    for script, path, sub in calls(run, env):
        subs = REGISTRY[script][1]
        if subs is None or sub in subs:
            out.append((script, path, sub))
    return out


def _strings(mapping) -> dict:
    return {k: v for k, v in (mapping or {}).items() if isinstance(v, str)}


def _one_read(doc: dict) -> bool:
    """A workflow that may check main out by its name: it has exactly one job and is not called by another workflow (no `workflow_call`), so nothing else in its run reads another main."""
    on = doc.get(True) or doc.get("on") or {}
    called = "workflow_call" in on if isinstance(on, dict) else on == "workflow_call" or (isinstance(on, list) and "workflow_call" in on)
    return len(doc.get("jobs") or {}) == 1 and not called


def violations(doc: dict, label: str) -> list:
    """Why the workflow `doc` (parsed YAML) breaks the rule; empty when it holds."""
    why = []
    for job_id, job in (doc.get("jobs") or {}).items():
        steps = job.get("steps") or []
        job_env = _strings(job.get("env"))
        first = {}  # script -> index of the first step that holds a call of it
        for i, step in enumerate(steps):
            env = {**job_env, **_strings(step.get("env"))}
            for script, path, sub in judge_calls(str(step.get("run", "")), env):
                where = "%s: job %s, step %r: %s%s" % (label, job_id, step.get("name", i), script, " " + sub if sub else "")
                main_dir = REGISTRY[script][0]
                if not path.startswith(main_dir):
                    why.append("%s runs from %s, not from main's checkout (%s)" % (where, path, main_dir))
                first.setdefault(script, i)
        for script, at in first.items():
            main_dir = REGISTRY[script][0]
            folder = main_dir[len(MAIN_CHECKOUT) + 1:].rstrip("/")
            checkouts = [
                (i, s) for i, s in enumerate(steps)
                if str(s.get("uses", "")).startswith("actions/checkout") and (s.get("with") or {}).get("path") == MAIN_CHECKOUT]
            good = [
                i for i, s in checkouts
                if (PINNED_SERIES_MAIN.fullmatch(str(s["with"].get("ref"))) or (str(s["with"].get("ref")) == "main" and _one_read(doc)))
                and "github.repository" in str(s["with"].get("repository", ""))
                and (not s["with"].get("sparse-checkout") or folder in str(s["with"]["sparse-checkout"]))]
            if not good or min(good) >= at:
                why.append("%s: job %s calls %s with no checkout of this repository at the pinned main (`ref: ${{ inputs.series_main }}` or `${{ needs.<job>.outputs.series_main }}`) into %s (sparse: %s) before the call"
                           % (label, job_id, script, MAIN_CHECKOUT, folder))
            guarded = False
            for i, s in enumerate(steps[:at + 1]):
                text = expand(_code(str(s.get("run", ""))), {**job_env, **_strings(s.get("env"))})
                if re.search(r"(?:!\s*-f\s+[\"']?%s%s|-f\s+[\"']?%s%s[\"']?\s*\]\s*\|\|)" % (re.escape(main_dir), re.escape(script), re.escape(main_dir), re.escape(script)), text) \
                        and re.search(r"\bexit 1\b", text):
                    guarded = True
            if not guarded:
                why.append("%s: job %s calls %s but no step before the call is red when main has no %s%s (a `! -f` test and `exit 1`): a missing judge must never fall back"
                           % (label, job_id, script, main_dir, script))
    return why


def _load(text: str) -> dict:
    import yaml

    return yaml.safe_load(text)


def _real() -> dict:
    return {p.name: _load(p.read_text(encoding="utf-8")) for p in sorted(WORKFLOWS.glob("*.yml"))}


# ------------------------------------------------------------------------------------------------ synthetic workflows: the rule must catch these

GOOD = """
jobs:
  j:
    runs-on: ubuntu-24.04
    env:
      AB: .series-main/platform/ci/src/scripts/ci/ab_package.py
    steps:
      - uses: actions/checkout@v4
        with: { repository: "${{ github.repository }}", ref: "${{ github.sha }}", path: engine-series }
      - uses: actions/checkout@v4
        with: { repository: "${{ github.repository }}", ref: "${{ needs.mains.outputs.series_main }}", path: .series-main, sparse-checkout: platform/ci/src/scripts/ci }
      - name: guard
        run: |
          if [ ! -f "$AB" ]; then echo "no judge on main"; exit 1; fi
      - name: judge
        run: |
          python "$AB" seal-check published
          python "$AB" list a.tgz --out a.json
"""

BRANCH_COPY = GOOD.replace("AB: .series-main/platform/ci/src/scripts/ci/ab_package.py", "AB: engine-series/platform/ci/src/scripts/ci/ab_package.py")
INLINE_BRANCH_COPY = GOOD.replace('python "$AB" list a.tgz --out a.json', "python engine-series/platform/ci/src/scripts/ci/ab_package.py list a.tgz --out a.json")
NO_MAIN_CHECKOUT = GOOD.replace('path: .series-main', "path: elsewhere")
CHECKOUT_OF_THE_BRANCH = GOOD.replace('ref: "${{ needs.mains.outputs.series_main }}", path: .series-main', 'ref: "${{ github.sha }}", path: .series-main')
ONE_JOB_AT_THE_NAME_MAIN = GOOD.replace('ref: "${{ needs.mains.outputs.series_main }}", path: .series-main', "ref: main, path: .series-main")
ONE_CALLED_JOB_AT_THE_NAME_MAIN = "on:\n  workflow_call:\n" + ONE_JOB_AT_THE_NAME_MAIN
TWO_JOBS_AT_THE_NAME_MAIN = ONE_JOB_AT_THE_NAME_MAIN + "  other:\n    runs-on: ubuntu-24.04\n    steps:\n      - run: echo another job\n"
CHECKOUT_AT_THE_INPUT_MAIN = GOOD.replace('ref: "${{ needs.mains.outputs.series_main }}", path: .series-main', 'ref: "${{ inputs.series_main }}", path: .series-main')
CHECKOUT_AT_ANOTHER_PIN = GOOD.replace('ref: "${{ needs.mains.outputs.series_main }}", path: .series-main', 'ref: "${{ needs.mains.outputs.core_main }}", path: .series-main')
NO_GUARD = GOOD.replace('if [ ! -f "$AB" ]; then echo "no judge on main"; exit 1; fi', "echo hello")
GUARD_WITHOUT_EXIT = GOOD.replace('if [ ! -f "$AB" ]; then echo "no judge on main"; exit 1; fi', 'if [ ! -f "$AB" ]; then echo "no judge on main"; fi')
FALLBACK = GOOD.replace('python "$AB" list a.tgz --out a.json', 'if [ -f "$AB" ]; then python "$AB" list a.tgz; else python engine-series/platform/ci/src/scripts/ci/ab_package.py list a.tgz; fi')
SPARSE_WRONG_FOLDER = GOOD.replace("sparse-checkout: platform/ci/src/scripts/ci", "sparse-checkout: tools")
XP = """
jobs:
  j:
    runs-on: ubuntu-24.04
    env:
      PREFS_PY: .series-main/platform/ci/src/scripts/ci/xpcshell_run.py
    steps:
      - uses: actions/checkout@v4
        with: { repository: "${{ github.repository }}", ref: "${{ needs.mains.outputs.series_main }}", path: .series-main, sparse-checkout: platform/ci/src/scripts/ci }
      - run: |
          [ ! -f "$PREFS_PY" ] && exit 1
      - run: python engine-ci/platform/ci/src/scripts/ci/xpcshell_run.py fetch --series s --lock l --into x
      - run: python "$PREFS_PY" prefs-compare a.json b.json
"""
XP_RUN_FROM_CI = XP + "      - run: python engine-ci/platform/ci/src/scripts/ci/xpcshell_run.py run --binary b\n"
XP_CHECK_FROM_CI = XP + "      - run: python engine-ci/platform/ci/src/scripts/ci/xpcshell_run.py check --series s\n"
XP_VERIFY_FROM_SERIES = XP + "      - run: python engine-series/platform/ci/src/scripts/ci/xpcshell_run.py verify-asset --dir art --leg l\n"
XP_ENV_FROM_BRANCH = XP.replace("PREFS_PY: .series-main/", "PREFS_PY: engine-series/")
HOOK_FROM_SERIES = """
jobs:
  j:
    steps:
      - run: python3 .series/tools/hook_tests_judge.py --series .series
"""
WRAPPER_REFS_FROM_SERIES = """
jobs:
  j:
    steps:
      - run: python3 .series/tools/hooks_list.py wrapper-refs --wrapper .wrapper --root .series
"""


def _catches(text: str) -> bool:
    return bool(violations(_load(text), "synthetic"))


# ------------------------------------------------------------------------------------------------ the cases


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # the real workflows
    real = _real()
    why = [w for name, doc in real.items() for w in violations(doc, name)]
    add("every judge of the registry (ab_package.py, xpcshell_run.py's check/verify-asset/run/prefs/prefs-compare/prefs-summary, hook_tests_judge.py, hooks_list.py wrapper-refs) runs from "
        "main's checkout, in every workflow, with a checkout at ref main and a guard that is red when main lacks it%s" % ("" if not why else ": " + " | ".join(why)), not why)
    seen = {s: 0 for s in REGISTRY}
    for doc in real.values():
        for job in (doc.get("jobs") or {}).values():
            for step in job.get("steps") or []:
                for script, _path, _sub in judge_calls(str(step.get("run", "")), {**_strings(job.get("env")), **_strings(step.get("env"))}):
                    seen[script] += 1
    add("the registry is not empty: every registered judge is called by at least one workflow (%s)" % ", ".join("%s %d" % kv for kv in sorted(seen.items())), all(seen.values()))
    for script in REGISTRY:
        add("registry: %s is a script of the repository's CI, or of the series' tools" % script,
            (HERE / script).is_file() or REGISTRY[script][0].startswith(MAIN_CHECKOUT + "/tools/"))
    add("the judging subcommands of xpcshell_run.py are the ones its parser has", all(
        ('sub.add_parser("%s")' % s) in (HERE / "xpcshell_run.py").read_text(encoding="utf-8") for s in REGISTRY["xpcshell_run.py"][1]))

    # the rule catches what it exists for
    add("synthetic: a compliant job (the judge from .series-main, a checkout at ref main, a guard) is green", not _catches(GOOD))
    add("synthetic: ab_package.py called from engine-series/ (an env variable) is red", _catches(BRANCH_COPY))
    add("synthetic: ab_package.py called from engine-series/ (written in the run) is red", _catches(INLINE_BRANCH_COPY))
    add("synthetic: no checkout at ref main into .series-main is red", _catches(NO_MAIN_CHECKOUT))
    add("synthetic: a .series-main checkout of the judged commit instead of main is red", _catches(CHECKOUT_OF_THE_BRANCH))
    add("synthetic: a .series-main checkout at `ref: main`, the name that moves between two jobs of a run, is red", _catches(TWO_JOBS_AT_THE_NAME_MAIN))
    add("synthetic: a workflow of one job that no other workflow calls (it reads main once) may check main out by its name", not _catches(ONE_JOB_AT_THE_NAME_MAIN))
    add("synthetic: a workflow of one job that is a `workflow_call` (it runs inside a bigger run, like hook-tests-judge.yml) checking .series-main out at `ref: main` is red", _catches(ONE_CALLED_JOB_AT_THE_NAME_MAIN))
    add("synthetic: a .series-main checkout at the series' pin given to the workflow as an input (`inputs.series_main`) is green", not _catches(CHECKOUT_AT_THE_INPUT_MAIN))
    add("synthetic: a .series-main checkout at another repository's pin (core_main) is red", _catches(CHECKOUT_AT_ANOTHER_PIN))
    add("synthetic: a sparse checkout of main that does not hold the folder of the script is red", _catches(SPARSE_WRONG_FOLDER))
    add("synthetic: no step that tests for the judge on main is red", _catches(NO_GUARD))
    add("synthetic: a test for the judge that does not end in `exit 1` is red", _catches(GUARD_WITHOUT_EXIT))
    add("synthetic: a fallback to the branch's copy when main lacks the judge is red", _catches(FALLBACK))
    add("synthetic: xpcshell_run.py fetch from the judged checkout, the other calls from main, is green", not _catches(XP))
    add("synthetic: xpcshell_run.py run from the judged checkout is red", _catches(XP_RUN_FROM_CI))
    add("synthetic: xpcshell_run.py check from the judged checkout is red", _catches(XP_CHECK_FROM_CI))
    add("synthetic: xpcshell_run.py verify-asset from engine-series is red", _catches(XP_VERIFY_FROM_SERIES))
    add("synthetic: PREFS_PY pointing at engine-series is red", _catches(XP_ENV_FROM_BRANCH))
    add("synthetic: hook_tests_judge.py from .series (the judged commit) is red", _catches(HOOK_FROM_SERIES))
    add("synthetic: hooks_list.py wrapper-refs from .series (the judged commit) is red", _catches(WRAPPER_REFS_FROM_SERIES))
    return out


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


def test_judges_read_from_main():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


if __name__ == "__main__":
    sys.exit(main())
