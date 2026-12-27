"""`engine.py numbers`: what the series carries in Mozilla's code, against the previous release (the highest tag `firefox-N`).

One line per number, `name: now (tag: then, difference)`. They are the work of the next port: fewer hooks, fewer lines, fewer files and
fewer exceptions are less to replay; a `deferred` anchor has a quieter place to move to, an `only-place` one has none. Read from the
hooks.patch and HOOKS.json of the folders of SERIES: of the working tree for now, of the tag for then.
"""
import json
import re
import subprocess
from pathlib import Path

NUMBERS = ("hooks", "lines added", "lines removed", "Mozilla files", "exceptions", "anchors deferred", "anchors only-place")
RELEASE = re.compile(r"^firefox-(\d+)$")


def _git(root: Path, *args: str) -> str:
    return subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True).stdout.decode("utf-8", "replace")


def previous_release(root: Path):
    """The highest tag `firefox-N` of the series repository, or None."""
    tags = [(int(m.group(1)), t) for t in _git(root, "tag", "-l", "firefox-*").split() if (m := RELEASE.match(t))]
    return max(tags)[1] if tags else None


def count(read) -> dict:
    """The numbers of one series; `read(path)` is the text of a file of it, None when it has none."""
    totals, files = dict.fromkeys(NUMBERS, 0), set()
    for folder in (read("SERIES") or "").split():
        in_hunk = False
        for line in (read(folder + "/hooks.patch") or "").split("\n"):
            if line.startswith("diff --git "):
                files.add(line.split(" b/", 1)[1].strip())
                in_hunk = False
            elif line.startswith("@@"):
                in_hunk = True
            elif in_hunk and line.startswith(("+", "-")):
                totals["lines added" if line[0] == "+" else "lines removed"] += 1
        for hook in json.loads(read(folder + "/HOOKS.json") or "[]"):
            totals["hooks"] += 1
            totals["exceptions"] += bool(str(hook.get("exception") or "").strip())
            kind = "anchors %s" % (hook.get("quiet_anchor_why") or {}).get("kind")
            if kind in totals:
                totals[kind] += 1
    totals["Mozilla files"] = len(files)
    return totals


def at_tag(root: Path, tag: str) -> dict:
    there = set(_git(root, "ls-tree", "-r", "--name-only", tag).split("\n"))
    return count(lambda path: _git(root, "show", "%s:%s" % (tag, path)) if path in there else None)


def in_tree(root: Path) -> dict:
    return count(lambda path: (Path(root) / path).read_text(encoding="utf-8") if (Path(root) / path).is_file() else None)


def report(root: Path, tag: str) -> list:
    now, then = in_tree(root), at_tag(root, tag)
    return ["%s: %d (%s: %d, %+d)" % (name, now[name], tag, then[name], now[name] - then[name]) for name in NUMBERS]
