#!/usr/bin/env python3
"""A step of a workflow that sends git to the network asks more than once (scripts/ci/git_network.py, or a loop of tries).

The defect: job 157779384623 (2026-12-22) got "Could not resolve host: github.com" for one `git fetch`; the command had one try and the round was red.

The rule, for every line of a workflow that is not a comment: `git fetch|clone|ls-remote|pull` goes through git_network.py, or it is a try of a loop (the line
ends with `&& break`). A `run(...)` of git_network tries again whatever the error, waits longer each time, ends a command that hangs, and a command that never
works ends with git's exit code. Only the transport is tried again, never a test.

main_pins.py and fetch_closed.py import the script: a sparse checkout that names one of them as a file names git_network.py too, or the job dies on the import.
"""
from __future__ import annotations

import re
import subprocess
import sys
from pathlib import Path

import git_network
from test_every_upload_is_tried_a_second_time import workflow_docs

WORKFLOWS = Path(__file__).resolve().parents[2] / ".github" / "workflows"
ASKS = re.compile(r"\bgit\s+(?:-[cC]\s+\S+\s+|--\S+\s+)*(?:fetch|clone|ls-remote|pull)\b")
THROUGH = re.compile(r"git_network\.py\s+$")


def lines(text: str) -> list:
    """(number, command): every line that is not a comment, a line that ends with a backslash joined with the next."""
    out, held, first = [], "", 0
    for number, line in enumerate(text.splitlines(), start=1):
        if not held and line.lstrip().startswith("#"):
            continue
        first = first if held else number
        held += line.strip() + " "
        if line.rstrip().endswith("\\"):
            held = held.rstrip()[:-1]
            continue
        out.append((first, held.strip()))
        held = ""
    return out


def alone(command: str) -> bool:
    if command.endswith("&& break"):
        return False
    return any(not THROUGH.search(command[: found.start()]) for found in ASKS.finditer(command))


IMPORTERS = ("main_pins.py", "fetch_closed.py")


def missing(name: str, doc: dict) -> list:
    """The sparse checkouts of a workflow that hold a script that imports git_network.py and not git_network.py."""
    out = []
    for job_id, job in (doc.get("jobs") or {}).items():
        for step in (job or {}).get("steps") or []:
            named = [line.strip().lstrip("/") for line in str((step.get("with") or {}).get("sparse-checkout", "")).splitlines()]
            folder = {line.rsplit("/", 1)[0] for line in named if line.rsplit("/", 1)[-1] in IMPORTERS}
            out += ["%s: job %s: %s/git_network.py" % (name, job_id, d) for d in sorted(folder) if d + "/git_network.py" not in named]
    return out


def _sparse(*paths) -> dict:
    return {"jobs": {"j": {"steps": [{"with": {"sparse-checkout": "\n".join(paths)}}]}}}


class Git:
    """A `subprocess.run` that answers what the test says, one answer for each try: 0, an exit code, or None for a command that hangs."""

    def __init__(self, *answers):
        self.answers, self.calls, self.waits = list(answers), [], []

    def __call__(self, cmd, *, check, timeout, env):
        self.calls.append((cmd, check, timeout, env))
        answer = self.answers.pop(0)
        if answer is None:
            raise subprocess.TimeoutExpired(cmd, timeout)
        if answer:
            raise subprocess.CalledProcessError(answer, cmd)
        return "done"

    def seams(self):
        return {"once": self, "sleep": self.waits.append, "say": lambda text: None}


FETCH = ["git", "fetch", "origin", "main"]


def _retried() -> bool:
    git = Git(128, None, 1, 0)
    done = git_network.run(FETCH, **git.seams())
    return (done == "done" and len(git.calls) == 4 and git.waits == [5, 15, 30]
            and all(c[0] == FETCH and c[1] is True and c[2] == 120 and c[3]["GIT_HTTP_LOW_SPEED_TIME"] == "30" for c in git.calls))


def _own_env_and_limit() -> bool:
    git = Git(0)
    git_network.run(FETCH, env={"A": "1"}, limit_s=600, **git.seams())
    _, _, timeout, env = git.calls[0]
    return timeout == 600 and env == {"A": "1", **git_network.STANDS_STILL}


def _never_works(answer, code) -> bool:
    git = Git(*[answer] * 5)
    return git_network.main(FETCH, **git.seams()) == code and len(git.calls) == 5 and git.waits == [5, 15, 30, 60]


def cases() -> list:
    found = {path.name: lines(path.read_text(encoding="utf-8")) for path in sorted(WORKFLOWS.glob("*.yml"))}
    asking = {name for name, ls in found.items() for _, command in ls if ASKS.search(command)}
    bad = ["%s:%d: %s" % (name, number, command[:120]) for name, ls in found.items() for number, command in ls if alone(command)]
    lacking = [line for name, doc in workflow_docs() for line in missing(name, doc)]
    return [
        ("every sparse checkout of a script that imports git_network.py holds it: %s" % lacking, not lacking),
        ("a sparse checkout without it is refused", missing("w", _sparse("ci/main_pins.py")) != [] and missing("w", _sparse("ci/main_pins.py", "ci/git_network.py")) == []),
        ("no workflow step sends git to the network with one try: %s" % bad, not bad),
        ("the reader sees the network commands of the workflows", asking >= {"checks.yml", "gate.yml", "package-ab.yml", "release.yml"}),
        ("a command alone is refused", alone("run: git fetch --no-tags origin main")),
        ("a command through the script is accepted", not alone("run: python3 scripts/ci/git_network.py git fetch origin main")),
        ("a try of a loop is accepted", not alone("git -C d fetch origin main && break")),
        ("a command after one through the script is refused", alone("python3 git_network.py git fetch origin main && git clone https://github.com/o/r")),
        ("a failure and a hang are each followed by another try", _retried()),
        ("the caller's environment and limit are kept", _own_env_and_limit()),
        ("a command that never works ends with git's exit code", _never_works(128, 128)),
        ("a command that always hangs ends with 124", _never_works(None, 124)),
    ]


def test_git_asks_the_network_more_than_once():
    bad = [name for name, ok in cases() if not ok]
    assert not bad, bad


def main() -> int:
    found = cases()
    for name, ok in found:
        print(("ok    " if ok else "FAIL  ") + name)
    return 0 if all(ok for _, ok in found) else 1


if __name__ == "__main__":
    sys.exit(main())
