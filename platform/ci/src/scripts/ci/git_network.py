#!/usr/bin/env python3
"""One git command that asks the network for something, tried again when it fails.

    python3 scripts/ci/git_network.py git fetch --no-tags --depth=1 origin "+$SHA:refs/remotes/origin/pinned"

A step of a workflow that sends git to the network does it through this script, or in a loop of tries (scripts/ci/test_git_network.py reads the workflows).

Why: a runner loses its network for some seconds now and then ("Could not resolve host: github.com", a wrapper round on 2026-12-22, job 157779384623),
and a command with one try makes the whole round red. What is tried again is the transport of a commit, never a test, so every failure is tried again, whatever
git says about it, and a command that fails every time ends with the exit code of git. `WAITS_S` is how long it waits before each new try.

A command that hangs is a failure too: git gives up a transfer that stands still for 30 s (GIT_HTTP_LOW_SPEED_*, which leaves no lock file behind), and a
command with no answer after `limit_s` is ended.
"""
from __future__ import annotations

import os
import subprocess
import sys
import time

WAITS_S = (5, 15, 30, 60)
TRY_LIMIT_S = 120
STANDS_STILL = {"GIT_HTTP_LOW_SPEED_LIMIT": "1000", "GIT_HTTP_LOW_SPEED_TIME": "30"}


def run(cmd, *, once=subprocess.run, sleep=time.sleep, say=lambda text: print(text, file=sys.stderr, flush=True), limit_s=TRY_LIMIT_S, **kwargs):
    """`once(cmd, check=True)` with as many tries as `WAITS_S` has waits, and one more. The error of the last try is the one that is raised."""
    env = kwargs.pop("env", None)
    kwargs["env"] = {**STANDS_STILL, **(os.environ if env is None else env)}
    for n, wait in enumerate((*WAITS_S, None), start=1):
        try:
            return once(cmd, check=True, timeout=limit_s, **kwargs)
        except (subprocess.CalledProcessError, subprocess.TimeoutExpired) as exc:
            code = getattr(exc, "returncode", None)
            what = "gave no answer in %d s" % limit_s if code is None else "exited %d" % code
            say("%s %s, try %d of %d%s" % (" ".join(cmd[:2]), what, n, len(WAITS_S) + 1, "" if wait is None else ": again in %d s" % wait))
            if wait is None:
                raise
            sleep(wait)


def main(argv=None, **kwargs) -> int:
    cmd = sys.argv[1:] if argv is None else argv
    if cmd[:1] in (["-h"], ["--help"]):
        print(__doc__)
        return 0
    if len(cmd) < 2 or cmd[0] != "git":
        print("usage: git_network.py git <command> [arguments]", file=sys.stderr)
        return 2
    try:
        run(cmd, **kwargs)
    except subprocess.CalledProcessError as exc:
        return exc.returncode
    except subprocess.TimeoutExpired:
        return 124
    return 0


if __name__ == "__main__":
    sys.exit(main())
