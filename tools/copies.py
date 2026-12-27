"""mirror-01: a comment of one of our files that says it copies Mozilla's code carries STEALTH-MIRROR(<id>).

A copy of Mozilla's code is told apart by what its comment says: a phrase of copying ("copied from", "a copy of", "mirrors" ...)
whose object, right after it, is Mozilla's (a source file that is not ours, a `Class::Method` that is not ours, or the word
Mozilla). The other form of copying says that our code redoes
Mozilla's steps ("the way X does", "as X::Y computes", "the same order"), and then Mozilla's name stands anywhere in that
sentence. A comment that says who produces or reads a value ("InvokeDragSessionImpl reads it") is a reference, not a copy. A copy
whose comment only names its original, with none of these words, is not seen: its author marks it. Such a comment
block names STEALTH-MIRROR(<id>), and tools/mirrors.py then asks for the ledger row that pins the
original; or the code is not a copy and the comment says what it is. There is no list of exceptions.

    undeclared(root, folders) -> list of Failure
"""
from __future__ import annotations

import re
from pathlib import Path

from failure import fail

DECISION = "mirror-01-copied-mozilla-glue"
PHRASE = re.compile(r"\b(?:(?:copied|taken|ported|lifted|transcribed|adapted|mirrored)(?: (?:verbatim|line by line|as is))? from|(?:copy|duplicate) of|copies(?=[^.]{0,80}\bline by line\b)|mirror(?:s|ing))\b", re.I)
FOLLOWS = re.compile(r"\bthe way\b(?:::|[^.:;]){0,90}?\b(?:does|do)\b(?!\s+not)|\bthe same (?:order|formula|arithmetic|constants|steps|loop)\b"
                     r"|\bas `?\w+::\w+[^.:;]{0,50}?\b(?:does|do|computes|clamps|rounds)\b(?!\s+not)|\b(?:does|doing|do) the same here\b", re.I)
THEIR_NAME = re.compile(r"\b(?:Mozilla|Firefox)\b")
NEGATED = re.compile(r"\b(?:no|not|never|without)\b[\w ]{0,12}$", re.I)
SOURCE_NAME = re.compile(r"\b[A-Za-z_][\w.-]*\.(?:cpp|cc|c|h|hpp|mm|js|mjs|jsm|rs|idl|webidl)\b")
METHOD = re.compile(r"\b\w+::~?\w+")
MOZILLA = re.compile(r"\bMozilla\b")
COMMENT = re.compile(r"^\s*(?://|/\*|\*|#)")
STRIP = re.compile(r"^\s*(?://+|/\*+|\*+/?|#+)")
LICENCE = re.compile(r"If a copy of the MPL was not distributed.*?MPL/2\.0/?\.?")
# The folders and the names of tests, never a `Test` inside a word: HitTestX.cpp is product code.
TEST_PATH = re.compile(r"(?:^|/)(?:tests?|(?:[\w.]+-)?gtest)/|(?:^|/)(?:test_|Test[A-Z])[^/]*$|\.test\.m?js$")
WINDOW = 80                  # how far after the phrase its object is looked for, up to the end of the sentence
SUFFIXES = {".cpp", ".cc", ".c", ".h", ".hpp", ".mm", ".js", ".mjs", ".jsm", ".rs", ".idl", ".webidl", ".py", ".build"}


def our_sources(root: Path, folders: list) -> list:
    """[(path from the root, Path)] of the files under src/ of the folders, the tests left out."""
    found = []
    for folder in folders:
        base = Path(root) / folder / "src"
        for path in sorted(base.rglob("*")) if base.is_dir() else []:
            name = path.relative_to(root).as_posix()
            if path.is_file() and path.suffix in SUFFIXES and not TEST_PATH.search(name):
                found.append((name, path))
    return found


def comment_blocks(text: str):
    """(first line number, the text of the block on one line) of every run of comment lines."""
    block, start = [], 0
    for number, line in enumerate(text.split("\n") + [""], 1):
        if COMMENT.match(line):
            start = start if block else number
            block.append(STRIP.sub("", line).strip().removesuffix("*/").strip())
        elif block:
            yield start, " ".join(block)
            block = []


def names_mozilla(words: str, ours: set) -> bool:
    """A source file or a `Class::Method` that is not ours stands in the words."""
    return (any(f not in ours and "Stealth" not in f for f in SOURCE_NAME.findall(words))
            or any("Stealth" not in f and not f.startswith(("std::", "mozilla::")) for f in METHOD.findall(words)))


def copy_claim(block: str, ours: set) -> str | None:
    """The words of a comment block that say a piece of Mozilla's code is copied here, or None."""
    block = LICENCE.sub("", block)
    for m in PHRASE.finditer(block):
        if NEGATED.search(block[:m.start()]):
            continue
        after = block[m.end():m.end() + WINDOW].split(". ")[0]
        if names_mozilla(after, ours) or MOZILLA.search(after):
            return (m.group(0) + after).strip()
    for m in FOLLOWS.finditer(block):
        if NEGATED.search(block[:m.start()]):
            continue
        sentence = block[:m.start()].split(". ")[-1] + m.group(0) + block[m.end():].split(". ")[0]
        if names_mozilla(sentence, ours) or THEIR_NAME.search(m.group(0)):
            return sentence[-100:].strip()
    return None


def undeclared(root: Path, folders: list) -> list:
    """The FAILs for every comment of our source files that claims a copy of Mozilla's code and carries no marker."""
    files = our_sources(root, folders)
    ours = {p.name for _, p in files}
    found = []
    for name, path in files:
        for number, block in comment_blocks(path.read_text(encoding="utf-8", errors="replace")):
            claim = None if "STEALTH-MIRROR(" in block else copy_claim(block, ours)
            if claim:
                found.append(fail("%s:%d" % (name, number), "its comment says Mozilla's code is copied here (`%s`) and has no STEALTH-MIRROR marker: "
                                  "nothing tells a port that the original changed" % claim[:100],
                                  "add STEALTH-MIRROR(<id>) to the comment and its row to tools/mirror-ledger.json; if it is no copy, say in the comment what it is",
                                  DECISION))
    return found
