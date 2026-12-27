#!/usr/bin/env python3
r"""Every `actions/upload-artifact` step of the workflows is tried a second time when its first attempt fails.

The defect (run 49951965644, job `context.sink` of `wrapper-e2e` on Windows): the tests of the job were 36/36 green, and the step "Keep the result" failed in
`actions/upload-artifact` with ECONNRESET ("Failed to CreateArtifact"). One network blip on the artifact service turned a green verdict red, and the only
way out was to run the whole leg again. The upload step had a single attempt and nothing to catch its failure.

The rule, for every upload step of every `*.yml` in the workflows folder (derived by glob, never a hand list):

  1. the FIRST attempt has an `id` unique in its job and `continue-on-error: true` (its own failure does not fail the job);
  2. the step RIGHT AFTER it is the SECOND attempt: the same `uses:` pin, the same `with:` plus `overwrite: true` (a first attempt that created part
     of the artifact must not make the second one fail on the name), the name `<first name> (second attempt)`, the condition
     `<the first attempt's if> && steps.<id>.outcome == 'failure'`, and NO `continue-on-error` (its failure fails the job: a real failure is still red);
  3. nothing else differs between the two (a `timeout-minutes`, an `env`, a `working-directory` is the same on both).

The original `if:` of the first attempt is not touched by the rule (it says when the artifact is wanted). The second attempt runs exactly when the first
attempt ran and failed, so its condition is the first attempt's, written the same (`${{ }}` and spaces aside), then `&& steps.<id>.outcome == 'failure'`:
a first attempt with no `if:` has GitHub's default, `success()`, and one with an `||` outside parentheses is put in parentheses (`&&` binds before `||`).
A job whose every step carries a gate (gtest-cross: `needs.plan.outputs.gtests == 'true'`, test_ci.py) keeps it on the second attempt too.

A step that is neither such a first attempt nor such a second attempt is a failure here, named by file, job and step.

    python3 scripts/ci/test_every_upload_is_tried_a_second_time.py
"""
from __future__ import annotations

import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
WORKFLOWS = ROOT / ".github" / "workflows"
SECOND = " (second attempt)"
# keys that the second attempt is allowed (and required) to have different from the first
OWN_KEYS = {"name", "if", "id", "continue-on-error", "with"}


def _is_upload(step) -> bool:
    return isinstance(step, dict) and "upload-artifact" in str(step.get("uses", ""))


def _norm(expr) -> str:
    """The condition without the `${{ }}` wrapper and with single spaces, so that `always() && steps.x.outcome == 'failure'` is one thing however it is written."""
    text = str(expr).strip()
    m = re.match(r"^\$\{\{(.*)\}\}$", text, re.S)
    return " ".join((m.group(1) if m else text).split())


def _condition(expr) -> str:
    """The first attempt's condition as the left side of `&& steps.<id>.outcome == 'failure'`: normalized, GitHub's default `success()` when there is none,
    and in parentheses when it has an `||` outside parentheses and quotes (`a || b && c` is `a || (b && c)`)."""
    text = _norm(expr) if expr is not None else ""
    if not text:
        return "success()"
    depth, quoted, i = 0, False, 0
    while i < len(text):
        ch = text[i]
        if ch == "'":
            quoted = not quoted
        elif not quoted and ch in "()":
            depth += 1 if ch == "(" else -1
        elif not quoted and depth == 0 and text.startswith("||", i):
            return "(%s)" % text
        i += 1
    return text


def want_if(first: dict):
    """The `if` the second attempt of `first` must have (None when `first` has no usable `id`)."""
    sid = first.get("id")
    return "%s && steps.%s.outcome == 'failure'" % (_condition(first.get("if")), sid) if isinstance(sid, str) and sid else None


def _label(index: int, step: dict) -> str:
    return "step #%d `%s`" % (index + 1, step.get("name") or step.get("uses"))


def pair_problems(job: dict, index: int) -> list:
    """What is wrong with the upload at `index`, taken as a first attempt (the second is the next step). One sentence per problem, no location."""
    steps = job["steps"]
    first = steps[index]
    out = []
    sid = first.get("id")
    if not isinstance(sid, str) or not sid:
        out.append("it has no `id`, so nothing can say that it failed")
    elif sum(1 for s in steps if isinstance(s, dict) and s.get("id") == sid) != 1:
        out.append("its `id` `%s` is not unique in the job" % sid)
    if first.get("continue-on-error") is not True:
        out.append("it has no `continue-on-error: true`, so a failure of the upload fails the job at the first blip (the second attempt carries the error)")
    nxt = steps[index + 1] if index + 1 < len(steps) else None
    claims = _is_upload(nxt) and (str(nxt.get("name", "")).endswith(SECOND) or (isinstance(sid, str) and "steps.%s.outcome" % sid in str(nxt.get("if", ""))))
    if not claims:
        out.append("the step right after it is not its second attempt (an `actions/upload-artifact` step named `%s%s`)" % (first.get("name") or "<the first name>", SECOND))
        return out
    want = want_if(first)
    if want is None or _norm(nxt.get("if", "")) != want:
        out.append("the second attempt's `if` is `%s`, not `%s` (the first attempt's `if`, then `&& steps.<id>.outcome == 'failure'`)" % (nxt.get("if"), want))
    if "continue-on-error" in nxt:
        out.append("the second attempt has `continue-on-error`: its failure must fail the job")
    if nxt.get("uses") != first.get("uses"):
        out.append("the second attempt's `uses` is `%s`, not the first attempt's pin `%s`" % (nxt.get("uses"), first.get("uses")))
    want_with = dict(first.get("with") or {})
    want_with["overwrite"] = True
    if (nxt.get("with") or {}) != want_with:
        out.append("the second attempt's `with` is not the first attempt's plus `overwrite: true` (it is %r, expected %r)" % (nxt.get("with"), want_with))
    if first.get("name"):
        if nxt.get("name") != str(first["name"]) + SECOND:
            out.append("the second attempt's name is %r, not %r" % (nxt.get("name"), str(first["name"]) + SECOND))
    elif not str(nxt.get("name", "")).endswith(SECOND):
        out.append("the second attempt's name does not end with %r" % SECOND)
    other = {k for k in set(first) | set(nxt) if k not in OWN_KEYS and first.get(k) != nxt.get(k)}
    if other:
        out.append("the two attempts differ in %s (only name, if, id, continue-on-error and `with.overwrite` may differ)" % ", ".join("`%s`" % k for k in sorted(other)))
    return out


def is_second_attempt(step) -> bool:
    """True for the second attempt of an upload (an upload whose name ends with ` (second attempt)`)."""
    return _is_upload(step) and str(step.get("name", "")).endswith(SECOND)


def pair_problems_of(steps: list, first: dict) -> list:
    """What is wrong with the pair whose first attempt is the step object `first` of `steps` (empty = it is followed, right after, by a correct second attempt).

    The other tests of scripts/ci that name an upload step ask this about the first attempt they found, so that the second attempt is judged by one function."""
    for i, step in enumerate(steps):
        if step is first:
            return pair_problems({"steps": steps}, i)
    return ["the step is not in the list of steps"]


def second_attempt_of(steps: list, first: dict):
    """The step right after `first` when it is a correct second attempt of it, else None."""
    for i, step in enumerate(steps):
        if step is first:
            return steps[i + 1] if not pair_problems({"steps": steps}, i) else None
    return None


def problems(name: str, doc: dict) -> list:
    """One line per upload step of the workflow `doc` that is neither a first attempt followed by its second attempt, nor such a second attempt."""
    out = []
    for job_id, job in (doc.get("jobs") or {}).items():
        steps = (job or {}).get("steps") or []
        consumed = set()
        for i, step in enumerate(steps):
            if not _is_upload(step) or i in consumed:
                continue
            where = "%s: job `%s`, %s" % (name, job_id, _label(i, step))
            if str(step.get("name", "")).endswith(SECOND) or "steps." in str(step.get("if", "")) and ".outcome" in str(step.get("if", "")):
                out.append("%s: a second attempt that is not right after its first attempt. Fix: put it as the very next step after the first attempt "
                           "(an upload step with `id` and `continue-on-error: true`)." % where)
                continue
            found = pair_problems({"steps": steps}, i)
            nxt = steps[i + 1] if i + 1 < len(steps) else None
            if _is_upload(nxt) and isinstance(step.get("id"), str) and "steps.%s.outcome" % step["id"] in str(nxt.get("if", "")):
                consumed.add(i + 1)  # its second attempt is judged with it, not a second time as an orphan
            if found:
                out.append("%s: is an upload with one attempt only: %s. Fix: the first attempt gets `id: <unique>` and `continue-on-error: true`, "
                           "and the next step is the same upload with `overwrite: true`, named `<name>%s`, `if: <the first attempt's if> && steps.<id>.outcome == 'failure'`, "
                           "and no `continue-on-error` (see this file's docstring)." % (where, "; ".join(found), SECOND))
    return out


def workflow_docs(folder: Path = WORKFLOWS) -> list:
    """(file name, parsed workflow) for every `*.yml` of the folder."""
    import yaml

    return [(p.name, yaml.safe_load(p.read_text(encoding="utf-8"))) for p in sorted(folder.glob("*.yml"))]


def upload_count(folder: Path = WORKFLOWS) -> int:
    return sum(1 for _, doc in workflow_docs(folder) for job in (doc.get("jobs") or {}).values() for s in (job or {}).get("steps") or [] if _is_upload(s))


def _doc(*steps) -> dict:
    return {"jobs": {"j": {"runs-on": "ubuntu-24.04", "steps": list(steps)}}}


PIN = "actions/upload-artifact@0000000000000000000000000000000000000000 # v4"
WITH = {"name": "a", "path": "p", "retention-days": 14}


def _first(**kw) -> dict:
    return dict({"name": "Keep it", "if": "always()", "uses": PIN, "id": "up", "continue-on-error": True, "with": dict(WITH)}, **kw)


def _second(**kw) -> dict:
    return dict({"name": "Keep it" + SECOND, "if": "always() && steps.up.outcome == 'failure'", "uses": PIN, "with": dict(WITH, overwrite=True)}, **kw)


def cases() -> list:
    out = []

    def add(name, ok):
        out.append((name, bool(ok)))

    for name, doc in workflow_docs():
        found = problems(name, doc)
        add("uploads: %s - every upload step has its second attempt%s" % (name, "" if not found else ":\n    " + "\n    ".join(found)), not found)
    seen = upload_count()
    add("uploads: the check sees the upload steps it is meant to judge (%d found)%s" % (seen, "" if seen >= 40 else ": too few"), seen >= 40)
    gate = dict(workflow_docs())["gate.yml"]
    keep = [s for s in gate["jobs"]["wrapper-e2e"]["steps"] if s.get("name") == "Keep the result"]
    add("uploads: the step `Keep the result` of gate.yml (run 49951965644) is seen", len(keep) == 1)
    # A check that has only ever said fine is not known to say anything else.
    add("uploads: a lone upload (the old shape) is refused", len(problems("x.yml", _doc({"name": "Keep it", "if": "always()", "uses": PIN, "with": dict(WITH)}))) == 1)
    add("uploads: a first attempt and its second attempt are accepted", problems("x.yml", _doc(_first(), _second())) == [])
    add("uploads: a first attempt without continue-on-error is refused", len(problems("x.yml", _doc(_first(**{"continue-on-error": False}), _second()))) == 1)
    add("uploads: a second attempt with continue-on-error is refused", len(problems("x.yml", _doc(_first(), _second(**{"continue-on-error": True})))) == 1)
    add("uploads: a second attempt without overwrite is refused", len(problems("x.yml", _doc(_first(), _second(**{"with": dict(WITH)})))) == 1)
    add("uploads: a second attempt that reads another id is refused", problems("x.yml", _doc(_first(), _second(**{"if": "always() && steps.other.outcome == 'failure'"}))))
    add("uploads: a second attempt with another pin is refused", len(problems("x.yml", _doc(_first(), _second(uses="actions/upload-artifact@1111111111111111111111111111111111111111 # v4")))) == 1)
    add("uploads: a second attempt that is not the next step is refused", len(problems("x.yml", _doc(_first(), {"run": "true"}, _second()))) == 2)
    add("uploads: a first attempt with no id is refused", problems("x.yml", _doc({k: v for k, v in _first().items() if k != "id"}, _second())))
    add("uploads: two uploads with the same id are refused", len(problems("x.yml", _doc(_first(), _second(), _first(), _second()))) == 2)
    add("uploads: a second attempt with another timeout is refused", len(problems("x.yml", _doc(_first(), _second(**{"timeout-minutes": 3})))) == 1)
    # The second attempt's condition is the first attempt's plus the outcome: a job whose steps carry a gate (gtest-cross, test_ci.py) keeps it on both.
    gated = "always() && needs.plan.outputs.gtests == 'true'"
    add("uploads: in a job with a gate, a second attempt with the first attempt's gate and the outcome is accepted",
        problems("x.yml", _doc(_first(**{"if": gated}), _second(**{"if": gated + " && steps.up.outcome == 'failure'"}))) == [])
    add("uploads: in a job with a gate, a second attempt without the first attempt's gate is refused",
        len(problems("x.yml", _doc(_first(**{"if": gated}), _second(**{"if": "always() && steps.up.outcome == 'failure'"})))) == 1)
    add("uploads: the old shape, in a job with no gate (a first attempt with `always()`), is still accepted",
        problems("x.yml", _doc(_first(**{"if": "always()"}), _second(**{"if": "always() && steps.up.outcome == 'failure'"}))) == [])
    add("uploads: a first attempt with no `if` (GitHub's default) has a second attempt with `success()` and the outcome",
        problems("x.yml", _doc({k: v for k, v in _first().items() if k != "if"}, _second(**{"if": "success() && steps.up.outcome == 'failure'"}))) == [])
    add("uploads: a first attempt with an `||` outside parentheses has its condition in parentheses on the second attempt (without them it reads `a || (b && outcome)`)",
        problems("x.yml", _doc(_first(**{"if": "failure() || cancelled()"}), _second(**{"if": "(failure() || cancelled()) && steps.up.outcome == 'failure'"}))) == []
        and len(problems("x.yml", _doc(_first(**{"if": "failure() || cancelled()"}), _second(**{"if": "failure() || cancelled() && steps.up.outcome == 'failure'"})))) == 1)
    return out


def test_every_upload_of_the_workflows_is_tried_a_second_time():
    msgs = [m for name, doc in workflow_docs() for m in problems(name, doc)]
    assert not msgs, "\n" + "\n".join(msgs)


def test_the_check_sees_the_uploads_and_refuses_the_old_shape():
    bad = [name for name, ok in cases() if not ok and "every upload step has its second attempt" not in name]
    assert not bad, bad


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
