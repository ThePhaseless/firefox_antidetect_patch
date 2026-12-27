#!/usr/bin/env python3
"""The mains a run reads, pinned once: the commit of `main` of the series, of the core and of the wrapper, each as a full 40-hex sha.

A run that reads `main` of a repository when each job starts reads two commits when `main` moves between two jobs (run 49747734753: two jobs read two core
registries). So the FIRST job of a run pins the three mains with this script, and every job, in every workflow the run calls, reads from those shas and never
from the name `main`:

    main_pins.py --series <owner/repo>                                         resolve each main once (git ls-remote), print the three
    main_pins.py --series <owner/repo> --series-main S --core-main C --wrapper-main W
                                                                               a run that was handed its pins: check them, print them as given

It prints exactly three lines, which a workflow appends to $GITHUB_OUTPUT:

    series_main=<40 lower-case hex>
    core_main=<40 lower-case hex>
    wrapper_main=<40 lower-case hex>

The series is `--series` (the repository the workflow runs in, `${{ github.repository }}`), the core is oss-invisible/core, the wrapper is oss-invisible/playwright.
The three given pins are all given or none: a partial set, a sha that is not 40 lower-case hex (short, upper-case, a name), or an answer of `git ls-remote` that is
not exactly one line `<sha><TAB>refs/heads/main` is refused, with no line printed. Exit codes: 0 green, 1 a refusal (the line starts with FAIL and says where,
what it saw, what it expected, how to fix), 2 a lookup that could not be made (git failed). The runner of `git ls-remote` is injected (`ls_remote`), so the tests
never reach the network.
"""
from __future__ import annotations

import argparse
import re
import subprocess
import sys
from typing import Callable

import git_network

CORE_REPOSITORY = "oss-invisible/core"
WRAPPER_REPOSITORY = "oss-invisible/playwright"
BRANCH = "refs/heads/main"
FULL_SHA = re.compile(r"[0-9a-f]{40}")
REPOSITORY = re.compile(r"[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+")
#: The three pins, in the order they are printed: (the name printed, the option that hands it over).
NAMES = ("series_main", "core_main", "wrapper_main")
#: The runner of `git ls-remote`: (repository, ref patterns) -> its stdout. Injected, so the tests never reach the network.
LsRemote = Callable[..., str]


class Refusal(Exception):
    """The pins do not hold: where, what was seen, what was expected, and the next thing to do (the form of published_gate.py)."""

    def __init__(self, where: str, saw: str, expected: str, fix: str):
        super().__init__("FAIL %s: saw %s, expected %s. Fix: %s" % (where, saw, expected, fix))


class LookupFailed(Exception):
    """`git ls-remote` could not be run or answered an error: not a refusal of a value, a read that could not be made (never a pass)."""


def git_ls_remote(repository: str, *refs: str) -> str:
    """`git ls-remote https://github.com/<repository> <refs>`: the stdout; a git that fails is a LookupFailed."""
    try:
        done = git_network.run(["git", "ls-remote", "https://github.com/%s" % repository, *refs], capture_output=True, text=True)
    except subprocess.CalledProcessError as exc:
        raise LookupFailed("git ls-remote of %s failed: %s" % (repository, (exc.stderr or "").strip() or exc.returncode)) from None
    except subprocess.TimeoutExpired as exc:
        raise LookupFailed("git ls-remote of %s failed: %s" % (repository, exc)) from None
    return done.stdout


def check_sha(name: str, value: str) -> str:
    """`value` when it is a full lower-case 40-hex sha; a Refusal when it is a short one, an upper-case one or anything else."""
    if not isinstance(value, str) or not FULL_SHA.fullmatch(value):
        raise Refusal("the pin %s" % name, repr(value), "a full 40-hex lower-case sha",
                      "give the commit of main as git prints it (a short sha, an upper-case one or a name is not a pin), or give none of the three and let the script resolve them")
    return value


def resolve_main(repository: str, ls_remote: LsRemote) -> str:
    """The commit `refs/heads/main` of `repository` names, from ONE answer of `git ls-remote`: exactly one line `<40-hex sha><TAB>refs/heads/main`."""
    try:
        listed = ls_remote(repository, BRANCH)
    except (LookupFailed, Refusal):
        raise
    except Exception as exc:  # a runner's own failure is a read that could not be made, never a guess
        raise LookupFailed("git ls-remote of %s failed: %s" % (repository, exc)) from None
    lines = [line for line in listed.splitlines() if line.strip()]
    parts = lines[0].split("\t") if len(lines) == 1 else []
    if len(lines) != 1 or len(parts) != 2 or parts[1].strip() != BRANCH:
        raise Refusal("git ls-remote %s %s" % (repository, BRANCH), "%d line(s): %r" % (len(lines), lines[:3]),
                      "exactly one line `<sha><TAB>%s`" % BRANCH,
                      "check that %s has a branch main (the answer of ls-remote is read whole, never a guess)" % repository)
    return check_sha("%s main (the answer of git ls-remote)" % repository, parts[0].strip())


def pins(series: str, given: dict, ls_remote: LsRemote = git_ls_remote) -> dict:
    """{series_main, core_main, wrapper_main}: the three `given` (a dict of name -> sha, all three or none) checked and passed through with no lookup, or each
    main resolved once by `ls_remote`."""
    if not isinstance(series, str) or not REPOSITORY.fullmatch(series):
        raise Refusal("--series", repr(series), "owner/repository", "give the repository the workflow runs in (${{ github.repository }})")
    given = {name: value for name, value in given.items() if value is not None}
    unknown = sorted(set(given) - set(NAMES))
    if unknown:
        raise Refusal("the pins given", repr(unknown), "only %s" % ", ".join(NAMES), "name the series, the core and the wrapper")
    if given and len(given) != len(NAMES):
        missing = [name for name in NAMES if name not in given]
        raise Refusal("the pins given", "%d of 3 (missing %s)" % (len(given), ", ".join(missing)), "all three or none",
                      "a run pins its three mains in one place: give series_main, core_main and wrapper_main together, or none of them")
    if given:
        return {name: check_sha(name, given[name]) for name in NAMES}
    repositories = {"series_main": series, "core_main": CORE_REPOSITORY, "wrapper_main": WRAPPER_REPOSITORY}
    return {name: resolve_main(repositories[name], ls_remote) for name in NAMES}


def main(argv=None, ls_remote: LsRemote = git_ls_remote) -> int:
    parser = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    parser.add_argument("--series", required=True, help="owner/repository of the series (the repository the workflow runs in)")
    parser.add_argument("--series-main")
    parser.add_argument("--core-main")
    parser.add_argument("--wrapper-main")
    a = parser.parse_args(argv)
    try:
        found = pins(a.series, {"series_main": a.series_main, "core_main": a.core_main, "wrapper_main": a.wrapper_main}, ls_remote)
    except Refusal as refusal:
        print(refusal, file=sys.stderr)
        return 1
    except LookupFailed as error:
        print("FAIL could not read the mains (%s). Fix: run it again; a read that cannot be made is never a pass" % error, file=sys.stderr)
        return 2
    for name in NAMES:
        print("%s=%s" % (name, found[name]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
