"""repo-08 (docs/decisions/repo-08-no-unread-file-no-outside-reference.md): a document the series cites is a file the repository has.

A citation of a file that is not there sends the reader nowhere. This test finds every citation of a document of this repository in
the places where the series keeps its own words, and fails for each one that does not resolve, as `FAIL where: what. Fix: fix. Rule:
path` (tools/failure.py), one per site.

Scope, what is read:
  * every HOOKS.json of the series, every string field the export does not generate (the generated fields `file`, `function`, `kind`,
    `form`, `line` and `removed` carry Mozilla's own text and the hook lines the series adds to it, and are the export's);
  * every tools/*.py, whole file (code, docstrings, comments and the messages it prints: a message is read by the person who is told
    what to do);
  * every tools/tests/*.py, comments and docstrings only (the strings of a test are its data: a file name a fixture invents is not
    a citation).
What is a citation:
  * a name ending in `.md`, with or without directories (`FEATURE.md`, `docs/STRUCTURE.md`, `<folder>/FEATURE.md`);
  * a path that starts with `docs/` or `tools/` and ends in a file name with an extension (`tools/engine.py`);
  * in a HOOKS.json field only, an upper-case document name without its extension (two or more upper-case words joined by hyphens,
    as `NAME-OF-A-DOCUMENT`): it cites that name plus `.md`.
How a citation resolves: a path with a directory is the path from the root of the repository (a template prefix such as `<folder>/`,
`%s/` or `{name}/` matches any directory); a name without a directory resolves when a file of that name exists in the repository (the
citing folder, the root, `docs/`, a series folder, a file of ours under a folder's `src/`: it names a kind of file, as the FEATURE.md
of every folder).
Out of scope: Mozilla's own files (`dom/...`, `gfx/...`: a `.cpp`, `.h`, `.idl` or `.mjs` of Mozilla's tree is not a document of this
repository), anything that starts with `/`, `~`, a drive or a URL scheme, and the names a test or a message builds at run time.
The allow-list (ALLOWED) has a row only for a real case, with its reason.

    python -m pytest tools/tests/test_cited_files_exist.py
"""
import ast
import io
import json
import re
import sys
import tokenize
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
from failure import fail  # noqa: E402

ROOT = TOOLS.parent
RULE = "repo-08-no-unread-file-no-outside-reference"
GENERATED = {"file", "function", "kind", "form", "line", "removed"}      # fields of a HOOKS.json entry that the export writes
ALLOWED = {         # {(citing file, cited name): reason}; a row needs a real case
    ("tools/engine.py", "tools/inventory.json"): "the series check that refuses the retired legacy file names it: the file must not exist",
    ("tools/hook_contract.py", "STEALTH_X.md"): "a placeholder in the example of the shape of a link line (G64), not a citation of a file",
    ("tools/tests/test_no_seconds_in_tests.py", "tools/not_a_test.py"): "a file the test plants in its own temporary tree, to show a tool is out of the scan: not a citation",
}
SKIP_DIRS = {".git", "node_modules", "__pycache__"}

TEMPLATE = r"(?:<[A-Za-z_ -]+>|%s|%\([a-z_]+\)s|\{[A-Za-z_]*\})/"
PATH = re.compile(r"(?<![A-Za-z0-9_.\-/\\~:%<{>])(?P<tpl>" + TEMPLATE + r")?"
                  r"(?P<path>(?:[A-Za-z0-9_.\-]+/)*[A-Za-z0-9_.\-]*[A-Za-z0-9_\-]\.(?P<ext>[A-Za-z]{1,6}))\b")
BARE_UPPER = re.compile(r"(?<![A-Za-z0-9_.\-/])(?P<name>[A-Z]{2,}(?:-[A-Z]{2,})+)(?![A-Za-z0-9_\-]|\.[A-Za-z])")


def files_of(root):
    """Every file under `root`, as paths relative to it (a walk of the tree: the same set on a clone and on a worktree)."""
    return {p.relative_to(root).as_posix() for p in root.rglob("*")
            if p.is_file() and not (set(p.relative_to(root).parts) & SKIP_DIRS)}


def is_citation(path, ext):
    return ext == "md" or ((path.startswith("docs/") or path.startswith("tools/")) and "/" in path)


def resolves(path, tpl, folder, files):
    """Is the cited `path` a file of the repository (`files`), seen from the citing `folder` (relative to the root, "" for the root)?"""
    path = path[2:] if path.startswith("./") else path
    if tpl:
        return any(f == path or f.endswith("/" + path) for f in files)
    if path in files:
        return True
    if "/" in path:
        return bool(folder) and folder + "/" + path in files
    return any(f == path or f.endswith("/" + path) for f in files)      # a bare name is a kind of file (FEATURE.md of each folder)


def citations(text):
    """(cited name, template prefix, path) of every citation in one line of text."""
    for m in PATH.finditer(text):
        path, ext = m.group("path"), m.group("ext")
        if is_citation(path, ext):
            yield (m.group("tpl") or "") + path, m.group("tpl"), path


def hand_strings(entry, prefix=""):
    """(field, text) of every string of a HOOKS.json entry that the export does not generate."""
    for key, value in entry.items():
        if key in GENERATED:
            continue
        if isinstance(value, str):
            yield prefix + key, value
        elif isinstance(value, dict):
            yield from hand_strings(value, prefix + key + "/")
        elif isinstance(value, list):
            for i, item in enumerate(value):
                if isinstance(item, str):
                    yield "%s%s[%d]" % (prefix, key, i), item
                elif isinstance(item, dict):
                    yield from hand_strings(item, "%s%s[%d]/" % (prefix, key, i))


def python_text_lines(path, whole):
    """(line number, text) of the lines to read in a Python file: all of them, or only its comments and docstrings."""
    source = path.read_text(encoding="utf-8")
    lines = source.split("\n")
    if whole:
        return list(enumerate(lines, 1))
    wanted = set()
    for tok in tokenize.generate_tokens(io.StringIO(source).readline):
        if tok.type == tokenize.COMMENT:
            wanted.add(tok.start[0])
    for node in ast.walk(ast.parse(source)):
        if isinstance(node, (ast.Module, ast.FunctionDef, ast.AsyncFunctionDef, ast.ClassDef)) and node.body:
            first = node.body[0]
            if isinstance(first, ast.Expr) and isinstance(first.value, ast.Constant) and isinstance(first.value.value, str):
                wanted.update(range(first.lineno, first.end_lineno + 1))
    return [(n, lines[n - 1]) for n in sorted(wanted)]


def dead_citations(root=ROOT):
    """One Failure per citation of a document the repository does not have, over the whole scope (see the docstring)."""
    files = files_of(root)
    found = []
    fix = "cite a file that exists (its path from the repository root), or drop the citation"
    for hooks in sorted(root.rglob("HOOKS.json")):
        if set(hooks.relative_to(root).parts) & SKIP_DIRS:
            continue
        rel = hooks.relative_to(root).as_posix()
        folder = hooks.parent.relative_to(root).as_posix()
        for i, entry in enumerate(json.loads(hooks.read_text(encoding="utf-8"))):
            for field, text in hand_strings(entry):
                where = "%s entry %d (%s) field `%s`" % (rel, i, entry.get("function", "?"), field)
                for name, tpl, path in citations(text):
                    if (rel, name) not in ALLOWED and not resolves(path, tpl, folder, files):
                        found.append(fail(where, "it cites %s, which the repository does not have" % name, fix, RULE))
                for m in BARE_UPPER.finditer(text):
                    name = m.group("name")
                    if (rel, name) not in ALLOWED and not resolves(name + ".md", None, folder, files):
                        found.append(fail(where, "it cites %s, a document the repository does not have (no %s.md)" % (name, name),
                                          fix + "; the record of an approval is the `pm` field of the entry and rule G35 "
                                          "(tools/hook_contract.py)", RULE))
    sources = sorted((root / "tools").glob("*.py")) + sorted((root / "tools" / "tests").glob("test_*.py"))
    for path in sources:
        rel = path.relative_to(root).as_posix()
        for number, text in python_text_lines(path, whole=path.parent == root / "tools"):
            for name, tpl, p in citations(text):
                if (rel, name) not in ALLOWED and not resolves(p, tpl, "tools", files):
                    found.append(fail("%s:%d" % (rel, number), "it cites %s, which the repository does not have" % name, fix, RULE))
    return found


def test_every_cited_document_exists():
    problems = dead_citations()
    assert not problems, "\n" + "\n".join(problems)


def test_the_check_sees_a_dead_citation(tmp_path):
    """Red case: a HOOKS.json field and a comment that cite a missing document are found; existing ones and strings of a test are not."""
    folder = tmp_path / "a" / "b"
    folder.mkdir(parents=True)
    (folder / "FEATURE.md").write_text("x\n", encoding="utf-8")
    entry = {"file": "dom/x.cpp", "function": "f", "kind": "k", "form": "f", "line": "see GONE.md", "test": "t",
             "why": "G35, approved in NOT-HERE (see FEATURE.md)", "exception": "see GONE-TOO.md and docs/nothing.md"}
    (folder / "HOOKS.json").write_text(json.dumps([entry]), encoding="utf-8")
    (tmp_path / "tools" / "tests").mkdir(parents=True)
    (tmp_path / "tools" / "tests" / "test_x.py").write_text('# cites MISSING.md\nx = "FIXTURE.md"\n', encoding="utf-8")
    text = "\n".join(dead_citations(tmp_path))
    for gone in ("NOT-HERE", "GONE-TOO.md", "docs/nothing.md", "MISSING.md"):
        assert gone in text, (gone, text)
    for fine in ("FIXTURE.md", "cites GONE.md", "cites FEATURE.md"):
        assert fine not in text, (fine, text)
    assert text.count("FAIL ") == 4, text


def test_every_allow_list_row_is_still_a_citation():
    """A row whose citation is gone is dropped: the list holds only what is read today."""
    stale = [row for row in ALLOWED if row[1] not in (ROOT / row[0]).read_text(encoding="utf-8")]
    assert not stale, "stale rows of ALLOWED: %s" % stale
