"""port-09: the port to the next Firefox release, run dry on every pull request and candidate.

tools/next-tag.json pins the release (tag and commit) and lists the folders that conflict with it. `python tools/engine.py port-dry
--source <dir>` fills <dir> (a bare partial clone of Mozilla's, made when it is not there) with the two tags and the files the series
patches, runs `port` from mozilla_tag of UPSTREAM.json to the pinned tag and compares the folders it cannot merge with the list:
a folder that conflicts and is not listed is red, a listed one that merges is red too. The tag moves only by a commit that edits the file.
"""
from __future__ import annotations

import json
import re
import subprocess
import time
from pathlib import Path

import backport_replay
import churn
import folders
import range_diff
from failure import fail

NEXT_TAG = "tools/next-tag.json"
DECISION = "port-09-the-next-port-runs-dry"
BRANCH = "port-dry"


def load(root: Path) -> dict:
    return json.loads((Path(root) / NEXT_TAG).read_text(encoding="utf-8"))


def render(data: dict) -> str:
    return json.dumps(data, indent=2) + "\n"


def differences(listed: list, found: list) -> list:
    """The FAILs of the folders `found` in conflict against the folders `listed` in the file."""
    out = []
    for folder in sorted(set(found) - set(listed)):
        out.append(fail("%s" % folder, "it conflicts with the next release and %s does not list it" % NEXT_TAG,
                        "move the hook to lines Mozilla did not change between the two releases, or to a form that survives the change "
                        "(run `python tools/engine.py port-dry --source <dir>` to see the files)", DECISION))
    for folder in sorted(set(listed) - set(found)):
        out.append(fail("%s" % folder, "%s lists it and it merges cleanly now" % NEXT_TAG, "take it out of the list", DECISION))
    return out


def grown(data: dict, main: dict | None) -> list:
    """With the tag of main, the list only shrinks: a folder added to it is red. A new tag starts a new list."""
    if main is None or main.get("tag") != data.get("tag"):
        return []
    return [fail("%s: %s" % (NEXT_TAG, folder), "main does not list it for %s: the list only shrinks while the tag stays" % data["tag"],
                 "take it out and fix the folder instead", DECISION) for folder in sorted(set(data["folders"]) - set(main["folders"]))]


def version(tag: str) -> tuple:
    """(160, 0, 1) of FIREFOX_160_0_1_RELEASE, to say which of two releases is older."""
    found = re.fullmatch(r"FIREFOX_(\d+(?:_\d+)*)(?:esr)?_RELEASE", tag)
    if found is None:
        raise churn.ChurnError(fail("%s: %s" % (NEXT_TAG, tag), "it is not the name of a Firefox release tag",
                                    "write FIREFOX_<n>_<n>..._RELEASE", DECISION))
    return tuple(int(part) for part in found.group(1).split("_"))


def older(data: dict, base: str, main: dict | None) -> list:
    """A pinned tag older than the base of the series, or than the one main pins, is red: it would empty the list without one folder being fixed."""
    against = [(base, "the series is on")] + ([(main["tag"], "main pins")] if main else [])
    return [fail("%s: %s" % (NEXT_TAG, data["tag"]), "it is older than %s, the release %s" % (tag, who),
                 "pin a release newer than that one", DECISION) for tag, who in against if version(data["tag"]) < version(tag)][:1]


def main_file(root: Path) -> dict | None:
    done = subprocess.run(["git", "-C", str(root), "show", "origin/main:%s" % NEXT_TAG], capture_output=True)
    return json.loads(done.stdout) if done.returncode == 0 else None


def files_of(source: Path, tag: str, paths: set) -> list:
    """`paths` of the tag, a directory among them as every file under it."""
    done = subprocess.run(["git", "-C", str(source), "ls-tree", "-r", "-z", "--name-only", tag, "--", *sorted(paths)], capture_output=True, check=True)
    return sorted(set(paths) | set(done.stdout.decode().split("\0")) - {""})


def prepare(root: Path, source: Path, base: str, data: dict, say=print) -> None:
    """The two tags, one commit deep, each the commit recorded for it, and the files the series patches at both."""
    url = churn.mozilla_repository(root)
    wanted = {base: churn.recorded(churn.load_committed(Path(root) / "tools" / "churn.json")).get(base), data["tag"]: data["commit"]}
    churn.partial_clone(source, url)
    patched = set(range_diff.Series(root, "series").patched())
    for folder in backport_replay.backport_folders(Path(root)):
        patched |= backport_replay.replay_paths(folder)
    for tag, commit in wanted.items():
        began = time.monotonic()
        if churn.commit_of(source, tag) is None:
            churn.fetch_tag(source, tag, url, say)
        got = churn.commit_of(source, tag)
        if commit is not None and got != commit:
            raise churn.ChurnError(fail("%s of %s" % (tag, url), "it is %s, and the commit recorded is %s" % (got, commit),
                                        "read what Mozilla did to the tag, then write its commit in %s (or in tools/churn.json)" % NEXT_TAG, DECISION))
        churn.fetch_blobs(source, [tag], files_of(source, tag, patched), say)
        say("%s: ready in %.0f s" % (tag, time.monotonic() - began))


def run(root: Path, source: Path, base: str, port, write: bool = False, say=print) -> int:
    """`port` is engine.port. 0 when the folders in conflict are the listed ones; `write` puts the ones found in the file instead."""
    began = time.monotonic()
    data = load(root)
    main = main_file(root)
    for problem in older(data, base, main):
        say(str(problem))
        return 1
    prepare(root, source, base, data, say)
    found = []
    port(source, base, data["tag"], BRANCH, True, by_hand_out=found)
    say("port-dry: %d folders in conflict with %s, in %.0f s: %s" % (len(found), data["tag"], time.monotonic() - began, ", ".join(sorted(found)) or "none"))
    if write:
        data["folders"] = sorted(found)
        (Path(root) / NEXT_TAG).write_text(render(data), encoding="utf-8", newline="\n")
        say("wrote %s" % NEXT_TAG)
    problems = differences(data["folders"], found) + grown(data, main)
    for problem in problems:
        say(str(problem))
    return 1 if problems else 0
