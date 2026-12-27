"""mirror-01: a block of our code that is Mozilla's, line for line, is a declared mirror.

tools/copies.py reads what a comment SAYS; a copy whose comment says nothing passes it. This reads the code: every run of WINDOW
significant lines of a file of ours (tests and vendored code left out) that stands, in the same order, in a file of Mozilla's the folder
hooks or names, is red unless a row of tools/mirror-ledger.json pins it (our file, that Mozilla file, and the first matched line inside
the pinned region) or a row of tools/copy-idioms.json says why it is no copy. tools/mirrors.py then keeps the pinned region honest.

The idiom list is short, keyed by the hash of the block's lines, and only goes down: a row that matches no block is red, and a row
main does not have is red (`added_idioms`).

Needs the Mozilla tree at the tag, so it is check 19 of tools/prebuild.py, not of `engine.py check`.
"""
from __future__ import annotations

import hashlib
import json
import re
from pathlib import Path

import copies
from failure import fail

RULE = "mirror-01-copied-mozilla-glue"
IDIOMS_FILE = "tools/copy-idioms.json"
WINDOW = 4                       # significant lines in a row
MIN_LINE = 12                    # a shorter line (a brace, `break;`) says nothing about who wrote it
SKIPPED = ("#include", "*", "/*", "namespace", "}", "using ", "return;", "public:", "private:")
CODE = (".cpp", ".cc", ".c", ".h", ".mm", ".rs", ".js", ".mjs")
VENDORED = re.compile(r"(?:^|/)(?:third_party|ffvpx)/")
NAMED = re.compile(r"\b([A-Za-z0-9_]+\.(?:cpp|h|rs|sys\.mjs|js|c))\b")
ADVICE = ("remove the copy (call Mozilla's function, or move the hook to where the value is born); if it has to stay, mark it "
          "STEALTH-MIRROR(<id>) and pin its region in tools/mirror-ledger.json (docs/decisions/mirror-01); if it is no copy but how the "
          "API is used, add its row to " + IDIOMS_FILE + " with the reason")


def significant(text: str) -> list:
    """[(line number, the line without its // comment and with one space between words)] of the lines that can tell a copy."""
    out = []
    for number, line in enumerate(text.split("\n"), 1):
        line = re.sub(r"\s+", " ", re.sub(r"(?<![:\"'])//.*$", "", line).strip())
        if len(line) >= MIN_LINE and not line.startswith(SKIPPED):
            out.append((number, line))
    return out


def windows(text: str):
    """(position in the significant lines, first line, last line, the joined lines) of every window."""
    lines = significant(text)
    for k in range(len(lines) - WINDOW + 1):
        part = lines[k:k + WINDOW]
        yield k, part[0][0], part[-1][0], "\n".join(x for _, x in part)


def candidates(root: Path, folder: str, sources: dict, by_name: dict) -> set:
    """The files of Mozilla's a folder is held against: those its hooks are in and those its files name (a name of at most 3 files)."""
    hooks = root / folder / "HOOKS.json"
    found = {h["file"] for h in (json.loads(hooks.read_text(encoding="utf-8")) if hooks.is_file() else [])}
    for text in sources.values():
        for name in set(NAMED.findall(text)):
            if "Stealth" not in name and 1 <= len(by_name.get(name, ())) <= 3:
                found.update(by_name[name])
    return {p for p in found if p.endswith(CODE)}


def pinned(rows: list, ours: str, theirs: str, line: int) -> bool:
    """A ledger row of our file pins a region of `theirs` that holds `line`."""
    for row in rows:
        files = row["ours"].get("files") or [row["ours"].get("file")]
        if row["mozilla"]["file"] == theirs and any(ours.endswith("/" + f) for f in files):
            for region in row["lines_at_tag"].split(","):       # a data row pins more than one
                first, _, last = region.partition("-")
                if int(first) <= line <= int(last or first):
                    return True
    return False


def blocks(root: Path, folders: list, tag, rows: list):
    """Every block of ours that is Mozilla's and no mirror pins: (our path, first line, last line, their path, their line, hash)."""
    by_name: dict = {}
    for path in tag.all_paths():
        by_name.setdefault(path.rsplit("/", 1)[-1], []).append(path)
    index: dict = {}
    for folder in folders:
        sources = {name: p.read_text(encoding="utf-8", errors="replace") for name, p in copies.our_sources(root, [folder])
                   if name.endswith(CODE) and not VENDORED.search(name)}
        if not sources:
            continue
        theirs: dict = {}
        for path in sorted(candidates(root, folder, sources, by_name)):
            if path not in index:
                data = tag.read_bytes(path)
                index[path] = {}
                for _, first, _, key in windows(data.decode("utf-8", "replace") if data is not None else ""):
                    index[path].setdefault(key, []).append(first)
            for key, lines in index[path].items():
                theirs.setdefault(key, []).extend((path, line) for line in lines)
        for name, text in sorted(sources.items()):
            run = None                   # [position of the last window, first line, last line, their path, their line, lines]
            for k, first, last, key in windows(text):
                matches = theirs.get(key)
                if not matches or any(pinned(rows, name, path, line) for path, line in matches):
                    continue
                if run and k == run[0] + 1:
                    run[0], run[2] = k, last
                    run[5].append(key.rsplit("\n", 1)[-1])
                    continue
                if run:
                    yield name, run[1], run[2], run[3], run[4], _hash(run[5])
                run = [k, first, last, matches[0][0], matches[0][1], key.split("\n")]
            if run:
                yield name, run[1], run[2], run[3], run[4], _hash(run[5])


def _hash(lines: list) -> str:
    return hashlib.sha256("\n".join(lines).encode("utf-8")).hexdigest()[:12]


def load_idioms(root: Path) -> list:
    path = Path(root) / IDIOMS_FILE
    return json.loads(path.read_text(encoding="utf-8")) if path.is_file() else []


def added_idioms(rows: list, main_rows: list | None) -> list:
    """The rows main does not have: the list only goes down. None: main has no list yet."""
    if main_rows is None:
        return []
    known = {(r["ours"], r["sha"]) for r in main_rows}
    return [fail(IDIOMS_FILE, "%s (block %s) is not a row of main's list" % (r["ours"], r["sha"]), ADVICE, RULE)
            for r in rows if (r["ours"], r["sha"]) not in known]


def problems(root: Path, folders: list, tag, rows: list, idioms: list) -> list:
    """The FAILs: a block that is Mozilla's and declared nowhere, a row of the idiom list without a reason or without its block."""
    root = Path(root)
    out, used = [], set()
    listed = {(r["ours"], r["sha"]): r for r in idioms}
    for ours, first, last, theirs, line, sha in blocks(root, folders, tag, rows):
        if (ours, sha) in listed:
            used.add((ours, sha))
            continue
        out.append(fail("%s:%d" % (ours, first), "lines %d-%d (block %s) are those of %s:%d" % (first, last, sha, theirs, line), ADVICE, RULE))
    for key, row in listed.items():
        if not str(row.get("why", "")).strip():
            out.append(fail(IDIOMS_FILE, "the row %s %s gives no reason" % key, "write why the block is no copy in `why`", RULE))
        if key not in used:
            out.append(fail(IDIOMS_FILE, "no block of %s has the hash %s any more" % key, "remove the row: the list only goes down", RULE))
    return out
