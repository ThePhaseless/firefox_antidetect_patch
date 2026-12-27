#!/usr/bin/env python3
"""Every `actions/download-artifact` step of gate.yml has a limit of its own and is tried a second time.

The defect (run 51017816387, job 157510998685): a download took 882 s against a median of 6, the next one never finished, and the job's limit ran out before
a single test started. The step had no limit and one attempt.

The rule, for every download step of gate.yml: the first attempt has `id`, `timeout-minutes` of at most 5 and `continue-on-error: true`; the step right after it
is the same download (same pin, same `with:`), named `<name> (second attempt)`, with the same limit and `<the first attempt's if> && steps.<id>.outcome ==
'failure'`. The second attempt has `continue-on-error` only where the download is optional (OPTIONAL: the next step falls back), so a lost artifact is still red.
Only a transport is tried again, never a test.
"""
from __future__ import annotations

import sys

from test_every_upload_is_tried_a_second_time import SECOND, _condition, _norm, workflow_docs

LIMIT = 5
OPTIONAL = ("The series commit the build recorded",)


def _is_download(step) -> bool:
    return isinstance(step, dict) and "download-artifact" in str(step.get("uses", ""))


def is_second_attempt(step) -> bool:
    """True for the second attempt of a download (the pair is held by problems())."""
    return _is_download(step) and str(step.get("name", "")).endswith(SECOND)


def problems(doc: dict) -> list:
    out = []
    for job_id, job in (doc.get("jobs") or {}).items():
        steps = (job or {}).get("steps") or []
        i = 0
        while i < len(steps):
            first = steps[i]
            if not _is_download(first):
                i += 1
                continue
            where = "job `%s`, step `%s`" % (job_id, first.get("name"))
            nxt = steps[i + 1] if i + 1 < len(steps) else {}
            sid = first.get("id")
            optional = first.get("name") in OPTIONAL
            if not sid or sum(1 for s in steps if s.get("id") == sid) != 1:
                out.append(where + ": no `id` of its own")
            if not (isinstance(first.get("timeout-minutes"), int) and first["timeout-minutes"] <= LIMIT):
                out.append(where + ": no limit of at most %d minutes" % LIMIT)
            if first.get("continue-on-error") is not True:
                out.append(where + ": the first attempt fails the job (no `continue-on-error: true`)")
            if not _is_download(nxt) or nxt.get("name") != str(first.get("name")) + SECOND:
                out.append(where + ": the next step is not its second attempt")
                i += 1
                continue
            if _norm(nxt.get("if", "")) != "%s && steps.%s.outcome == 'failure'" % (_condition(first.get("if")), sid):
                out.append(where + ": the second attempt's `if` is `%s`" % nxt.get("if"))
            if any(nxt.get(k) != first.get(k) for k in ("uses", "with", "timeout-minutes", "env")):
                out.append(where + ": the second attempt is not the same download with the same limit")
            if (nxt.get("continue-on-error") is not True) if optional else ("continue-on-error" in nxt):
                out.append(where + ": `continue-on-error` of the second attempt must be there for an optional download and for no other")
            i += 2
    return out


def _doc(*steps) -> dict:
    return {"jobs": {"j": {"steps": list(steps)}}}


def cases() -> list:
    pin = "actions/download-artifact@0000000000000000000000000000000000000000"
    first = {"name": "Get it", "uses": pin, "id": "d", "timeout-minutes": 5, "continue-on-error": True, "with": {"name": "a"}}
    second = {"name": "Get it" + SECOND, "uses": pin, "timeout-minutes": 5, "if": "success() && steps.d.outcome == 'failure'", "with": {"name": "a"}}
    gate = dict(workflow_docs())["gate.yml"]
    seen = sum(_is_download(s) for job in gate["jobs"].values() for s in job.get("steps") or [])
    return [
        ("gate.yml: every download has its limit and its second attempt: %s" % problems(gate), not problems(gate)),
        ("the check sees the downloads of gate.yml (%d)" % seen, seen >= 28),
        ("a pair is accepted", problems(_doc(first, second)) == []),
        ("a lone download is refused", problems(_doc({"name": "Get it", "uses": pin, "with": {"name": "a"}}))),
        ("a first attempt with no limit is refused", problems(_doc({k: v for k, v in first.items() if k != "timeout-minutes"}, second))),
        ("a limit over %d minutes is refused" % LIMIT, problems(_doc(dict(first, **{"timeout-minutes": 25}), dict(second, **{"timeout-minutes": 25})))),
        ("a second attempt that may fail in silence is refused", problems(_doc(first, dict(second, **{"continue-on-error": True})))),
        ("a second attempt with `continue-on-error` as an expression is refused",
         problems(_doc(first, dict(second, **{"continue-on-error": "${{ always() }}"})))),
        ("a second attempt of another artifact is refused", problems(_doc(first, dict(second, **{"with": {"name": "b"}})))),
    ]


def test_every_download_of_the_gate_has_a_limit_and_a_second_try():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


def main() -> int:
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
    return 0 if all(ok for _, ok in found) else 1


if __name__ == "__main__":
    sys.exit(main())
