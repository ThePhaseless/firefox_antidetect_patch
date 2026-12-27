"""Every name a FEATURE.md puts between backticks and that is ours is in the series.

A FEATURE.md is edited by hand, so a rename in the source leaves its text pointing at a function or a file that is gone, and a port
reads it as the map of what to redo. `engine.py check` reads each backticked span of each FEATURE.md and takes two kinds of name from it:
  * a symbol of ours: a word with `Stealth` in it (`StealthDeclaredFrameMargin`, `mStealthBundleOnly`);
  * a file of ours: a path or a name ending in .cpp, .h, .rs, .js or .mjs whose name holds `Stealth` (`widget/StealthDeclaredFrame.{h,cpp}`).
It must exist in what the series carries: the files under `*/src/` and the lines a hooks.patch adds (for a file, also the path a hooks.patch
changes). A name followed by `*` is a family (`StealthWindowGeometry.*` is read as `StealthWindowGeometry`, `Stealth*` as nothing).

It also reads the rest of each document: a line that says the document is not written (TODO, "to be written", "not done", the stub the export
makes), a `.md` the repository does not have, and a test of a gtest suite of ours that the suite does not define. The files and test names that
only the wrapper has are read by `hooks_list.py wrapper-refs`, which has a wrapper checkout.

Not checked: a name of Mozilla's (no `Stealth` in it). `check` has no source tree to look in, and a list of Mozilla's names copied here
would go stale at every port.
"""
import posixpath
import re
from pathlib import Path

from failure import fail

RULE = "repo-08-no-unread-file-no-outside-reference"
SPAN = re.compile(r"`([^`\n]+)`")
FILE = re.compile(r"(?<![\w./{},-])((?:[\w.-]+/)*[\w.-]+?\.(?:\{[\w,]+\}|cpp|mjs|js|h|rs))(?![\w{])")
SYMBOL = re.compile(r"(?<![\w-])(?:\w*Stealth\w+|\w+Stealth)(?![\w*])")
WORD = re.compile(r"\w+")          # one linear pass: a pattern with Stealth in the middle backtracks on the long runs of a data file
EXPORTED = ("mozilla/", "ipc/", "../", "./")
EXTENSIONS = {"cpp", "h", "rs", "js", "mjs"}
UNWRITTEN = re.compile(r"\bTODO\b|\bTBD\b|\bto be written\b|\bnot done\b|\bnot yet written\b", re.I)
DOCUMENT = re.compile(r"(?<![\w.<%{/\\-])((?:[\w.-]+/)*[\w-][\w.-]*\.md)(?!\w)")
GTEST_NAME = re.compile(r"(?<![\w.])([A-Z]\w+)\.([A-Z]\w+)(\*?)(?![\w.(])")
GTEST_DEFINITION = re.compile(r"\bTEST(?:_F|_P)?\(\s*(\w+),\s*(\w+)\)")


def expand(path: str) -> list:
    """`a/B.{h,cpp}` -> [a/B.h, a/B.cpp]; a path without braces is itself."""
    m = re.search(r"\{([\w,]+)\}", path)
    if not m:
        return [path]
    return [path[:m.start()] + part + path[m.end():] for part in m.group(1).split(",")]


def ours(text: str) -> list:
    """The words of `text` with `Stealth` in them."""
    if "Stealth" not in text:
        return []
    return [word for word in WORD.findall(text) if "Stealth" in word]


def carried(root: Path, folders: list) -> tuple:
    """(paths of the files the series carries or changes, the Stealth words of their names, their text and the lines a patch adds)."""
    paths, words = set(), set()
    for folder in folders:
        src = Path(root) / folder / "src"
        for p in src.rglob("*") if src.is_dir() else []:
            if p.is_file() and "__pycache__" not in p.parts:
                paths.add(p.relative_to(src).as_posix())
                words.update(ours(p.read_bytes().decode("utf-8", "replace")))
        patch = Path(root) / folder / "hooks.patch"
        if patch.is_file():
            for line in patch.read_bytes().decode("utf-8", "replace").split("\n"):
                if line.startswith("+++ b/"):
                    paths.add(line[6:].strip())
                elif line.startswith("+"):
                    words.update(ours(line))
    for path in paths:
        words.update(ours(path))
    return paths, words


def missing(text: str, paths: set, words: set):
    """(line number, name) of every name of ours in the backticks of `text` that the series does not carry."""
    for number, line in enumerate(text.split("\n"), 1):
        for span in SPAN.findall(line):
            for m in FILE.finditer(span):
                for path in expand(m.group(1)):
                    name = path.rsplit("/", 1)[-1]
                    if path.startswith(EXPORTED):       # the name an #include writes (EXPORTS), not the place of the file
                        path = name
                    if "Stealth" in name and name.rsplit(".", 1)[-1] in EXTENSIONS and not any(p == path or p.endswith("/" + path) for p in paths):
                        yield number, path
            for symbol in SYMBOL.findall(FILE.sub(" ", span)):
                if symbol not in words:
                    yield number, symbol


def gtests(root: Path, folders: list) -> set:
    """`Suite.Name` of every gtest of the series."""
    found = set()
    for folder in folders:
        for p in [p for pattern in ("*.cpp", "*.h") for p in (Path(root) / folder / "src").rglob(pattern)]:
            found.update("%s.%s" % m for m in GTEST_DEFINITION.findall(p.read_bytes().decode("utf-8", "replace")))
    return found


def documents(root: Path) -> list:
    """The paths of the .md files of the repository, and of those a folder's MANIFEST.json says its changes make in Mozilla's tree."""
    found = [p.relative_to(root).as_posix() for p in Path(root).rglob("*.md") if ".git" not in p.relative_to(root).parts]
    for manifest in Path(root).rglob("MANIFEST.json"):
        found += re.findall(r'"([^"]+\.md)"\s*:', manifest.read_text(encoding="utf-8", errors="replace"))
    return found


def unfinished(text: str, folder: str, docs: list, tests: set):
    """(line number, what, fix) of every line of a FEATURE.md that is not written, or cites a document or a gtest the series does not have."""
    suites = {t.partition(".")[0] for t in tests}
    for number, line in enumerate(text.split("\n"), 1):
        m = UNWRITTEN.search(line)
        if m:
            yield (number, "it says %r: the document is not written" % m.group(0),
                   "write what the folder does now and the test that proves it; a limit is stated as a limit, with its test")
        for name in DOCUMENT.findall(line):
            near = posixpath.normpath(folder + "/" + name)
            path = posixpath.normpath(name)
            if not any(d in (path, near) or d.endswith("/" + path) for d in docs):
                yield number, "it cites %s, which the repository does not have" % name, "cite a file that exists, by its path from the root, or drop it"
        for suite, name, star in GTEST_NAME.findall(line):
            full = suite + "." + name
            if suite in suites and full not in tests and not (star and any(t.startswith(full) for t in tests)):
                yield number, "it names the gtest %s.%s, which the suite does not define" % (suite, name), "write the name the test has now"


def problems(root: Path, folders: list) -> list:
    """The FAILs for every FEATURE.md of the folders of the series."""
    paths, words = carried(root, folders)
    docs, tests = documents(root), gtests(root, folders)
    out = []
    for folder in folders:
        doc = Path(root) / folder / "FEATURE.md"
        if not doc.is_file():
            continue
        text = doc.read_text(encoding="utf-8")
        for number, what, fix in unfinished(text, folder, docs, tests):
            out.append(fail("%s/FEATURE.md:%d" % (folder, number), what, fix, RULE))
        for number, name in missing(text, paths, words):
            out.append(fail("%s/FEATURE.md:%d" % (folder, number), "it names `%s`, and no file or added line of the series has it" % name,
                            "write the name the source has now (look in the folder's src/ and hooks.patch), or remove the sentence about code that is gone", RULE))
    return out
