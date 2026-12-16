#!/usr/bin/env python3
"""Is this run still the head of its branch? The guard that stands in front of the node (release.yml, job `still-head`, after `checks`).

The rule (a project decision) is: a new push cancels the old proof. release.yml has no `concurrency` for candidates (a cancel would drop the compile of a leg that is
still building): the newer run's job `supersede` (supersede.py) cancels the older runs that hold no unsaved compile. This is the other half: a run that started in the
seconds before the newer one, or that the newer one found holding a compile, would turn a server on (an hour paid) for a commit nobody is waiting for. So before the node
is turned on the run asks the repository what the head of its branch is NOW, and if it is not the commit the run builds, the run is cancelled; and a compile leg
asks the same at the link (`Build - the link`), after its compile cache is saved, and stops there.

It judges only what a newer push can replace: a CANDIDATE on a branch (a push, the weekly run, a dispatch of a candidate). It says nothing, and exits 0, for:
  * a RELEASE (kind=release): it builds the commit it was asked for, whatever the branch does after;
  * a ref that is not a branch (a tag).

    python3 scripts/ci/still_head.py --event push --ref refs/heads/main --sha <sha> --kind '' --repository owner/repo

Exit 0: go on. Exit 1: superseded (it says by which commit). Exit 2: the head could not be read; the run goes on (a guard that cannot see is not a reason to stop a build).
"""
from __future__ import annotations

import argparse
import json
import os
import subprocess
import sys
import urllib.request

BRANCH = "refs/heads/"
#: The only branch whose pushes start a run of this workflow (`on.push.branches`). On any other branch a newer push starts nothing, so a run that
#: is cancelled because the branch moved is replaced by nobody (a candidate on a latitude/<name> branch is dispatched by hand).
PUSH_BRANCH = "refs/heads/main"
#: `on.push.paths-ignore`: a push that touches only these runs no candidate.
IGNORED_SUFFIXES = (".md",)
COMPARE_LIMIT = 300      # the compare API lists at most this many files: a list this long is not Markdown only


def applies(event: str, ref: str, kind: str) -> bool:
    """Whether a newer push can replace this run: a candidate on the branch whose pushes start candidates."""
    if kind == "release":
        return False
    return event in ("push", "schedule", "workflow_dispatch") and ref == PUSH_BRANCH


def head_of(repository: str, ref: str, run=subprocess.run) -> str:
    """The commit the branch points at now, as the repository says it (public: no token), or '' if it cannot be read."""
    try:
        done = run(["git", "ls-remote", "https://github.com/%s" % repository, ref], capture_output=True, text=True, timeout=60)
    except (subprocess.SubprocessError, OSError, UnicodeError):    # a hang past the timeout is "could not read", never "superseded"
        return ""
    if done.returncode != 0:
        return ""
    for line in done.stdout.splitlines():
        sha, _, name = line.partition("\t")
        if name.strip() == ref:
            return sha.strip()
    return ""


def changed_files(repository: str, base: str, head: str, run=subprocess.run):
    """The paths that differ between two commits, from the compare API (`gh api`, the run's token); None when they cannot be read."""
    try:
        try:
            done = run(["gh", "api", "repos/%s/compare/%s...%s" % (repository, base, head)], capture_output=True, text=True, timeout=60)
            if done.returncode != 0:
                return None
            text = done.stdout
        except FileNotFoundError:        # a node has no gh: the repository is public, the same answer is one request away
            request = urllib.request.Request("https://api.github.com/repos/%s/compare/%s...%s" % (repository, base, head), headers={"Accept": "application/vnd.github+json"})
            if os.environ.get("GH_TOKEN"):
                request.add_header("Authorization", "Bearer " + os.environ["GH_TOKEN"])
            with urllib.request.urlopen(request, timeout=60) as answer:
                text = answer.read().decode("utf-8")
        document = json.loads(text)
        files = [entry["filename"] for entry in document.get("files", [])]
    except (subprocess.SubprocessError, OSError, UnicodeError, ValueError, KeyError, TypeError):
        return None
    return files if len(files) < COMPARE_LIMIT else files + ["<more than %d files>" % COMPARE_LIMIT]


def judge(event: str, ref: str, sha: str, kind: str, repository: str, head=head_of, changed=changed_files) -> tuple:
    """(exit code, what to say)."""
    if not applies(event, ref, kind):
        return 0, "not judged: a release or a ref whose pushes start no candidate (only main's do) is never replaced by a push"
    now = head(repository, ref)
    if not now:
        return 2, "the head of %s could not be read: the run goes on" % ref
    if now == sha:
        return 0, "still the head of %s (%s)" % (ref, sha[:12])
    # A newer head replaces this run only if the push that made it STARTED a run: one that touches only Markdown (`paths-ignore`) starts none, and
    # cancelling this run for it would leave the head of the branch with no candidate at all.
    files = changed(repository, sha, now)
    if files is None:
        return 2, "the paths between %s and %s could not be read: the run goes on" % (sha[:12], now[:12])
    if files and all(path.lower().endswith(IGNORED_SUFFIXES) for path in files):
        return 0, "%s is now at %s, but what it added since %s is Markdown only and starts no candidate: this run stays" % (ref, now[:12], sha[:12])
    return 1, "superseded: %s is now at %s and this run builds %s" % (ref, now[:12], sha[:12])


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n", 1)[0])
    for name in ("event", "ref", "sha", "kind", "repository"):
        ap.add_argument("--" + name, required=True)
    a = ap.parse_args(argv)
    try:
        code, said = judge(a.event, a.ref, a.sha, a.kind, a.repository)
    except Exception as exc:        # nothing unexpected may read as "superseded" (exit 1 cancels the run): 2 is "go on"
        code, said = 2, "the guard failed (%s: %s): the run goes on" % (type(exc).__name__, exc)
    print(said)
    return code


if __name__ == "__main__":
    sys.exit(main())
