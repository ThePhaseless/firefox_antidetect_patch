"""port-10: a folder whose code changes says, in the `## Shape` section of its FEATURE.md, which other shape was counted and why it costs more.

`engine.py check` asks it of every folder of SERIES whose hooks.patch or src/ differs from the compare base (the one of the hook budgets:
origin/main, or SERIES_COMPARE_BASE), once that base has the decision: the change that brings the rule in is not judged by it, and a folder
nobody touches is never asked. The section holds

    chosen: hooks=N files=N removed=N conflicts=N; <other shape>: hooks=N files=N removed=N conflicts=N; why <reason>

with at least one other shape. `hooks`, `files` and `removed` of the chosen shape are counted here from the folder, by the counter of
`engine.py numbers` (tools/portability.py). `conflicts` is compared with tools/next-tag.json, the list the dry port keeps true (1 when it
lists the folder, else 0); without that file it only has to be there. The other shapes are not code, so their numbers are not checked.
"""
import json
import re
import subprocess
from pathlib import Path

import port_dry
import portability
from failure import fail

RULE = "port-10-the-shape-is-argued"
DECISIONS = "docs/decisions/"
HEADING = re.compile(r"^## Shape[ \t]*$(.*?)(?=^#{1,2} |\Z)", re.M | re.S)
NUMBERS = r"hooks=(\d+) files=(\d+) removed=(\d+) conflicts=(\d+)"
CHOSEN = re.compile(r"\bchosen: " + NUMBERS)
OTHER = re.compile(r"; ([^;:]+): " + NUMBERS)
WHY = re.compile(r"\s*; why\b:? *\S")
NAMES = ("hooks", "files", "removed", "conflicts")
FORM = "`chosen: hooks=N files=N removed=N conflicts=N; <other shape>: hooks=N files=N removed=N conflicts=N; why <reason>`"


def _git(root: Path, *args: str) -> list:
    done = subprocess.run(["git", "-C", str(root), *args], check=True, capture_output=True)
    return [name for name in done.stdout.decode("utf-8", "replace").split("\0") if name]


def in_force(root: Path, base: str) -> bool:
    """Whether the compare base already has the decision."""
    return any(p.startswith(DECISIONS + "port-10-") for p in _git(root, "ls-tree", "-z", "--name-only", base, "--", DECISIONS))


def changed(root: Path, folders: list, base: str) -> list:
    """The folders of `folders` whose hooks.patch or src/ differs from `base`, a file git does not track yet included."""
    paths = _git(root, "diff", "-z", "--name-only", "--no-renames", base) + _git(root, "ls-files", "-z", "--others", "--exclude-standard")
    return [f for f in folders if any(p == f + "/hooks.patch" or (p.startswith(f + "/src/") and "__pycache__" not in p) for p in paths)]


def counted(root: Path, folder: str) -> dict:
    """hooks, files, removed (and conflicts, when the dry port's list is there) of the folder alone."""
    def read(path):
        if path == "SERIES":
            return folder
        file = Path(root) / path
        return file.read_text(encoding="utf-8", errors="replace") if file.is_file() else None

    totals = portability.count(read)
    found = {"hooks": totals["hooks"], "files": totals["Mozilla files"], "removed": totals["lines removed"]}
    if (Path(root) / port_dry.NEXT_TAG).is_file():
        found["conflicts"] = int(folder in port_dry.load(root)["folders"])
    return found


def judge(root: Path, folder: str) -> list:
    """The FAILs of the `## Shape` section of one folder."""
    where = folder + "/FEATURE.md"
    doc = Path(root) / folder / "FEATURE.md"
    text = doc.read_text(encoding="utf-8") if doc.is_file() else ""
    section = HEADING.search(text)
    if section is None:
        return [fail(where, "the folder's code changes and the document has no `## Shape` section",
                     "add `## Shape` with %s" % FORM, RULE)]
    body = " ".join(section.group(1).replace("`", " ").split())
    chosen = CHOSEN.search(body)
    if chosen is None:
        return [fail(where, "`## Shape` does not count the chosen shape", "write %s" % FORM, RULE)]
    end, others = chosen.end(), 0
    while other := OTHER.match(body, end):
        end, others = other.end(), others + 1
    if not others:
        return [fail(where, "`## Shape` compares the chosen shape with no other one",
                     "after the chosen numbers add `; <other shape>: hooks=N files=N removed=N conflicts=N`, one for each shape considered", RULE)]
    if not WHY.match(body, end):
        return [fail(where, "`## Shape` does not say why the chosen shape costs less at the next port",
                     "end the line with `; why <reason>`", RULE)]
    written = dict(zip(NAMES, map(int, chosen.groups())))
    wrong = ["%s=%d (it is %d)" % (name, written[name], real) for name, real in counted(root, folder).items() if written[name] != real]
    if wrong:
        return [fail(where, "the chosen shape of `## Shape` says %s" % ", ".join(wrong),
                     "write the numbers of the folder: %s" % " ".join("%s=%d" % (n, v) for n, v in counted(root, folder).items()), RULE)]
    return []


def problems(root: Path, folders: list, base: str) -> list:
    """The FAILs of every folder the change touches; none while `base` does not have the decision."""
    if not in_force(root, base):
        return []
    return [problem for folder in changed(root, folders, base) for problem in judge(root, folder)]
