#!/usr/bin/env python3
"""The mains a run reads are pinned once (scripts/ci/main_pins.py), and every job reads the pins, never the name `main`.

A run that reads `main` of a repository when each job starts reads two commits when main moves between two jobs (run 49747734753: two jobs read two registries of
the core). The first job of a run pins the commit of main of the series, of the core and of the wrapper (`series_main`, `core_main`, `wrapper_main`, 40 lower-case hex),
and every job of every workflow the run calls reads from those commits. Held here in three parts:

  1. the script: it resolves each main ONCE with `git ls-remote <repo> refs/heads/main`, passes three given pins through with no lookup, and refuses a partial set, a
     sha that is not 40 lower-case hex, and an answer that is not exactly one line `<sha><TAB>refs/heads/main` (the runner of ls-remote is injected: no network);
  2. the flow: every call of a workflow that declares the three pins as `workflow_call` inputs hands all three over, from the caller's own inputs or from the outputs of a
     job the call needs, and that job outputs them;
  3. the pin steps: every step that pins the mains runs main_pins.py under bash with pipefail, in the nine places that start a run.

That no workflow reads `main` by its name is held in one place, the series' tools/tests/test_one_main_per_run.py, and not here.

    python3 scripts/ci/test_main_pins.py
"""
from __future__ import annotations

import contextlib
import io
import re
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(HERE.parent))
ROOT = HERE.parents[1]
WORKFLOWS = ROOT / ".github" / "workflows"

import main_pins  # noqa: E402

SERIES, CORE, WRAPPER = "o/series", main_pins.CORE_REPOSITORY, main_pins.WRAPPER_REPOSITORY
SHA_S, SHA_C, SHA_W = "a" * 40, "b" * 40, "c" * 40
PINS = ("series_main", "core_main", "wrapper_main")
LINES = "series_main=%s\ncore_main=%s\nwrapper_main=%s\n" % (SHA_S, SHA_C, SHA_W)

class FakeLsRemote:
    """The runner of `git ls-remote` without a network: the answer of each repository, and the calls it was asked."""

    def __init__(self, answers):
        self.answers, self.calls = answers, []

    def __call__(self, repository, *refs):
        self.calls.append((repository, refs))
        answer = self.answers[repository]
        if isinstance(answer, Exception):
            raise answer
        return answer


def good(series=SERIES):
    return FakeLsRemote({series: "%s\trefs/heads/main\n" % SHA_S, CORE: "%s\trefs/heads/main\n" % SHA_C, WRAPPER: "%s\trefs/heads/main\n" % SHA_W})


def run(argv, ls_remote):
    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = main_pins.main(argv, ls_remote)
    return code, out.getvalue(), err.getvalue()


def refused(call, *needles):
    """The call exits non-zero with a FAIL line (where, saw, expected, Fix) that holds each of `needles`, and prints no pin."""
    code, out, err = call
    return code != 0 and out == "" and err.startswith("FAIL ") and "Fix:" in err and all(n in err for n in needles)


def _load(name):
    import yaml
    return yaml.safe_load((WORKFLOWS / name).read_text(encoding="utf-8"))


def _on(doc):
    return doc.get(True) or doc.get("on") or {}


def _needs(job):
    needs = job.get("needs") or []
    return [needs] if isinstance(needs, str) else list(needs)


def declared_pins(doc) -> set:
    """The pins a workflow declares as inputs of its workflow_call."""
    return set(PINS) & set(((_on(doc).get("workflow_call") or {}).get("inputs")) or {})


def own_inputs(doc) -> set:
    """The inputs the workflow itself has (workflow_call and workflow_dispatch)."""
    on = _on(doc)
    return set(((on.get("workflow_call") or {}).get("inputs")) or {}) | set(((on.get("workflow_dispatch") or {}).get("inputs")) or {})


def flow_problems(docs: dict) -> list:
    """Why the calls of `docs` (file name -> parsed workflow) do not hand over the pins; empty when every call of a workflow that declares them gives all three, each from an
    input of the caller that is declared, or from `needs.<job>.outputs.<pin>` of a job the call needs that outputs it."""
    why = []
    for name, doc in docs.items():
        for job_id, job in (doc.get("jobs") or {}).items():
            uses = str(job.get("uses", ""))
            if not uses.startswith("./.github/workflows/"):
                continue
            callee = Path(uses).name
            if callee not in docs or not declared_pins(docs[callee]):
                continue
            where = "%s, job %s, calls %s" % (name, job_id, callee)
            if declared_pins(docs[callee]) != set(PINS):
                why.append("%s: it declares %s, not the three pins" % (where, sorted(declared_pins(docs[callee]))))
            given = job.get("with") or {}
            for pin in PINS:
                value = str(given.get(pin, "")).strip()
                from_input = re.fullmatch(r"\$\{\{\s*inputs\.%s\s*\}\}" % pin, value)
                from_job = re.fullmatch(r"\$\{\{\s*needs\.([\w-]+)\.outputs\.%s\s*\}\}" % pin, value)
                if from_input:
                    if pin not in own_inputs(doc):
                        why.append("%s: %s is handed over from inputs.%s, which %s does not have" % (where, pin, pin, name))
                elif from_job:
                    pinner = from_job.group(1)
                    if pinner not in _needs(job):
                        why.append("%s: %s is read from the outputs of %s, which the call does not need" % (where, pin, pinner))
                    elif pin not in ((doc["jobs"].get(pinner) or {}).get("outputs") or {}):
                        why.append("%s: %s is read from the outputs of %s, which has no such output" % (where, pin, pinner))
                else:
                    why.append("%s: %s is %r, not `${{ inputs.%s }}` or `${{ needs.<job>.outputs.%s }}`" % (where, pin, value or "not handed over", pin, pin))
    return why


def _real() -> dict:
    return {p.name: _load(p.name) for p in sorted(WORKFLOWS.glob("*.yml"))}


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    # ------------------------------------------------------------------------------------------------ the script
    fake = good()
    code, printed, err = run(["--series", SERIES], fake)
    add("main_pins: with no pin given it resolves the three mains from git ls-remote of each repository (the series, the core, the wrapper), each asked once for refs/heads/main",
        code == 0 and err == "" and printed == LINES and sorted(fake.calls) == sorted([(SERIES, ("refs/heads/main",)), (CORE, ("refs/heads/main",)), (WRAPPER, ("refs/heads/main",))]))
    add("main_pins: it prints exactly three lines, series_main, core_main, wrapper_main, each `<name>=<40 lower-case hex>`",
        re.fullmatch(r"series_main=[0-9a-f]{40}\ncore_main=[0-9a-f]{40}\nwrapper_main=[0-9a-f]{40}\n", printed) is not None)
    nowhere = FakeLsRemote({})  # a lookup would be a KeyError: the pins are given
    code, printed, err = run(["--series", SERIES, "--series-main", SHA_S, "--core-main", SHA_C, "--wrapper-main", SHA_W], nowhere)
    add("main_pins: three given pins are passed through as given with no lookup", code == 0 and printed == LINES and nowhere.calls == [] and err == "")
    other = ("d" * 40, "e" * 40, "f" * 40)
    code, printed, _ = run(["--series", SERIES, "--series-main", other[0], "--core-main", other[1], "--wrapper-main", other[2]], nowhere)
    add("main_pins: the given pins are the ones printed, whatever main is now", code == 0 and printed == "series_main=%s\ncore_main=%s\nwrapper_main=%s\n" % other)
    flags = ("--series-main", "--core-main", "--wrapper-main")
    values = (SHA_S, SHA_C, SHA_W)
    partial = [[f for pair in zip(flags, values) if pair[0] in keep for f in pair] for keep in ({flags[0]}, {flags[1]}, {flags[2]}, {flags[0], flags[1]}, {flags[1], flags[2]}, {flags[0], flags[2]})]
    add("main_pins: a partial set (one or two of the three) is refused, each combination, with nothing printed and no lookup",
        all(refused(run(["--series", SERIES, *args], nowhere), "all three or none") for args in partial) and nowhere.calls == [])
    bad_shas = {"short": "abc1234", "39 hex": "a" * 39, "41 hex": "a" * 41, "upper-case": "A" * 40, "mixed case": "a" * 39 + "F", "a name": "main", "origin/main": "origin/main", "empty": "", "not hex": "g" * 40}
    add("main_pins: a given pin that is not 40 lower-case hex (short, 39, 41, upper-case, mixed, a name, empty, not hex) is refused, whichever of the three it is",
        all(refused(run(["--series", SERIES, "--series-main", bad if which == 0 else SHA_S, "--core-main", bad if which == 1 else SHA_C,
                         "--wrapper-main", bad if which == 2 else SHA_W], nowhere), "40-hex") for bad in bad_shas.values() for which in range(3)))
    for label, answer in (("empty", ""), ("a blank line", "\n"), ("two lines", "%s\trefs/heads/main\n%s\trefs/heads/main-2\n" % (SHA_C, SHA_W)),
                          ("two lines of the same ref", "%s\trefs/heads/main\n%s\trefs/heads/main\n" % (SHA_C, SHA_W)), ("another ref", "%s\trefs/heads/dev\n" % SHA_C),
                          ("no tab", "%s refs/heads/main\n" % SHA_C), ("a short sha", "abc1234\trefs/heads/main\n"), ("an upper-case sha", "%s\trefs/heads/main\n" % ("C" * 40)),
                          ("a tag", "%s\trefs/tags/main\n" % SHA_C)):
        for which, repo in enumerate((SERIES, CORE, WRAPPER)):
            answers = {SERIES: "%s\trefs/heads/main\n" % SHA_S, CORE: "%s\trefs/heads/main\n" % SHA_C, WRAPPER: "%s\trefs/heads/main\n" % SHA_W}
            answers[repo] = answer
            add("main_pins: an ls-remote answer of %s for %s is refused, with a FAIL line and nothing printed" % (label, ("the series", "the core", "the wrapper")[which]),
                refused(run(["--series", SERIES], FakeLsRemote(answers)), repo))
    code, printed, err = run(["--series", SERIES], FakeLsRemote({SERIES: main_pins.LookupFailed("git ls-remote of %s failed: no route" % SERIES), CORE: "", WRAPPER: ""}))
    add("main_pins: a git that fails is exit 2 (a read that could not be made), never a pass and never a pin", code == 2 and printed == "" and err.startswith("FAIL could not read the mains"))
    code, printed, err = run(["--series", SERIES], FakeLsRemote({SERIES: OSError("git is not there"), CORE: "", WRAPPER: ""}))
    add("main_pins: a runner that raises is exit 2 too", code == 2 and printed == "" and err.startswith("FAIL could not read the mains"))
    add("main_pins: the series must be owner/repository", refused(run(["--series", "series"], good("series")), "owner/repository"))
    add("main_pins: the repositories are the core and the wrapper release_plan.py names",
        (main_pins.CORE_REPOSITORY, main_pins.WRAPPER_REPOSITORY) == (_release_plan().CORE_REPOSITORY, _release_plan().WRAPPER_REPOSITORY))

    # ------------------------------------------------------------------------------------------------ the flow
    docs = _real()
    why = flow_problems(docs)
    add("flow: every call of a workflow that declares the pins hands over all three, from the caller's inputs or from the outputs of a job it needs%s" % ("" if not why else ": " + " | ".join(why)), not why)
    callees = sorted(n for n, d in docs.items() if declared_pins(d))
    add("flow: the workflows that declare the pins are the ones that read a main, and each declares all three (%s)" % ", ".join(callees),
        callees == ["checks.yml", "gate.yml", "hook-tests-judge.yml", "official-suite.yml", "package-ab.yml", "publish.yml", "xpcshell.yml"] and all(declared_pins(docs[n]) == set(PINS) for n in callees))
    add("flow: every call of one of them is found (the pins are handed over somewhere, the check reads something)",
        sum(1 for d in docs.values() for j in (d.get("jobs") or {}).values() if Path(str(j.get("uses", ""))).name in callees) >= 12)
    # the flow check is red on a copy that breaks each condition
    import copy
    base = {"caller.yml": {"on": {"workflow_dispatch": {"inputs": {}}}, "jobs": {
        "mains": {"runs-on": "u", "outputs": {p: "${{ steps.s.outputs.%s }}" % p for p in PINS}, "steps": []},
        "gate": {"needs": "mains", "uses": "./.github/workflows/callee.yml", "with": {p: "${{ needs.mains.outputs.%s }}" % p for p in PINS}}}},
        "callee.yml": {"on": {"workflow_call": {"inputs": {p: {"type": "string", "required": True} for p in PINS}}}, "jobs": {"j": {"runs-on": "u", "steps": []}}}}

    def red(edit):
        d = copy.deepcopy(base)
        edit(d)
        return bool(flow_problems(d))

    add("flow: a synthetic call that hands over the three from the job it needs is green", not flow_problems(base))
    add("flow: a call that does not hand one pin over is red (each of the three)", all(red(lambda d, p=p: d["caller.yml"]["jobs"]["gate"]["with"].pop(p)) for p in PINS))
    add("flow: a call that hands over a name instead of a pin is red", red(lambda d: d["caller.yml"]["jobs"]["gate"]["with"].update({"core_main": "main"})))
    add("flow: a call that hands over another pin than the one it names is red", red(lambda d: d["caller.yml"]["jobs"]["gate"]["with"].update({"core_main": "${{ needs.mains.outputs.series_main }}"})))
    add("flow: a pin read from a job the call does not need is red", red(lambda d: d["caller.yml"]["jobs"]["gate"].update({"needs": []})))
    add("flow: a pin read from a job that does not output it is red", red(lambda d: d["caller.yml"]["jobs"]["mains"]["outputs"].pop("wrapper_main")))
    add("flow: a pin read from an input the caller does not have is red", red(lambda d: d["caller.yml"]["jobs"]["gate"]["with"].update({"series_main": "${{ inputs.series_main }}"})))
    add("flow: a pin read from an input the caller has is green", not red(lambda d: (d["caller.yml"]["on"]["workflow_dispatch"]["inputs"].update({"series_main": {}}),
                                                                                     d["caller.yml"]["jobs"]["gate"]["with"].update({"series_main": "${{ inputs.series_main }}"}))))
    add("flow: a callee that declares only two of the pins is red", red(lambda d: d["callee.yml"]["on"]["workflow_call"]["inputs"].pop("core_main")))

    # ------------------------------------------------------------------------------------------------ the pin steps
    add("text: every step that pins the mains runs main_pins.py with the repository of the series (--series \"$GITHUB_REPOSITORY\"), in the nine places that start a run (checks, release, "
        "published-gate, gate-only, republish, verify-assets, xpcshell, package-ab, release-closed)",
        all('--series "$GITHUB_REPOSITORY"' in step_run for step_run in _pin_runs(docs)) and len(_pin_runs(docs)) == 9)
    add("text: a step that pins the mains runs under bash with pipefail (`shell: bash`), so a main_pins.py that fails fails the step and not only the `tee` after it",
        all(step.get("shell") == "bash" and "|" in str(step.get("run")) and ("tee -a \"$GITHUB_OUTPUT\"" in str(step.get("run")))
            for doc in docs.values() for job in (doc.get("jobs") or {}).values() for step in job.get("steps") or [] if "main_pins.py" in str(step.get("run", ""))))
    return out


def _pin_runs(docs: dict) -> list:
    return [str(step.get("run")) for doc in docs.values() for job in (doc.get("jobs") or {}).values() for step in job.get("steps") or [] if "main_pins.py" in str(step.get("run", ""))]


def _release_plan():
    import release_plan
    return release_plan


def main() -> int:
    failures = 0
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
        failures += not ok
    print("%d/%d cases as expected" % (len(found) - failures, len(found)))
    return 1 if failures else 0


def test_main_pins():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


if __name__ == "__main__":
    sys.exit(main())
