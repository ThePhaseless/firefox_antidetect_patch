"""repo-06: the list of every gtest suite the series defines, written from the series (`python tools/engine.py gtest-list --write`, and the export).

tools/gtest-suites.json lists the suites, sorted, one record each:

    {"suite": "StealthGLMultisample", "windows_only": false, "linux_only": false}

and, for a suite built on both platforms in which some test is built on one only, the two optional keys that name those tests (their names without the suite,
sorted, a name in one list only, a key only when its list is not empty):

    {"suite": "StealthWebGPUInstanceEnv", "windows_only": false, "linux_only": false, "windows_only_tests": ["TheHostsVariablesDoNotReachTheInstance"]}

`windows_only_tests` are the tests no Linux leg has, `linux_only_tests` the tests no Windows leg has. They come from `built_platforms`, over every test of
the series (not only the ones a HOOKS.json names), and gtest_run.py serves them as its NOT_ON_TESTS: no table is written by hand.

A suite is ours when one of its tests is written by the series: a TEST, TEST_F or TEST_P in a file under a SERIES folder's src/ (a file the series
adds), or in a line a folder's hooks.patch adds to a Mozilla file. No name prefix is looked at. The list does not depend on the HOOKS.json files.

`windows_only` is true when none of the suite's tests is built on Linux, `linux_only` when none is built on Windows. A test is built on a platform
unless one of these keeps it out; a condition this file cannot read keeps the test on both platforms:

  * the preprocessor: the test sits between `#ifdef XP_WIN` (or `#if defined(XP_LINUX) && ...`) and its `#endif`, in the file of ours that holds it;
  * the moz.build that lists the file: it is under `if CONFIG["OS_TARGET"] == "WINNT":` (or OS_ARCH, or MOZ_WIDGET_TOOLKIT, `==` or `!=`, with its
    `elif` and `else` branches), in a moz.build, a `*.mozbuild` or a `*.build` of ours under src/ or in the lines a hooks.patch adds to a Mozilla moz.build;
  * the directories above it: the moz.build of each parent lists the directory in a DIRS or TEST_DIRS, and that line is under a platform condition
    of its own (toolkit/xre/moz.build builds dllservices, hence its gtests, on Windows only). Those moz.build files are Mozilla's: they are read from
    the tree the series writes (`tree`, a reader of the Firefox source at UPSTREAM.json's exported_tree, see `git_tree`). Without a tree only the
    first two are read, and `problems` then accepts a record that is narrower than they say: a suite or a test it marks as built on fewer platforms.

A folder may hold a CLOSED.json instead of its src/ files (tools/closed.py): its `gtest_suites` rows are the suites of a directory whose files are
private, derived from them by `closed_rows` when the directory was pinned. `suites` lists those rows, so the file keeps a suite whose sources are
closed. `problems` derives them again from the directory of every entry it is given (`closed_dirs`), and trusts the pinned rows of the others,
saying once per entry that it did not verify them.

    built_platforms(root, tree) -> dict       (suite, name) -> the platforms that build the test, the one formula `suites` applies
    suites(root, tree)    -> list[dict]       the records, from the series at `root`, with `windows_only_tests` and `linux_only_tests` where a suite needs them
    render(rows)          -> str              the bytes of the file
    write(root, tree)     -> str              writes tools/gtest-suites.json, returns one line saying what it holds
    closed_rows(dest, directory) -> list[dict] the rows of the suites the files of a closed directory define, as if they were src/<dest> of a folder
    problems(root, tree, closed_dirs) -> list[Failure]
                                              what `check` reports: a suite defined in the source and missing from the file, a suite the file lists
                                              that no source defines, a platform or a one-platform test list the sources contradict, a record that is
                                              not of the shape above, a file that is not what `write` writes, pinned rows that differ from the rows of
                                              the closed directory given in `closed_dirs`
    git_tree(source, tree) -> reader | None   `read(path)` is the text of `path` in `tree` of the Firefox repository at `source`, None if it has none
"""
from __future__ import annotations

import json
import posixpath
import re
import shutil
import subprocess
import sys
import tempfile
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import closed  # noqa: E402
import export_paths  # noqa: E402
import hooks_list  # noqa: E402
from failure import fail  # noqa: E402

RULE = "repo-06-what-a-tool-can-write-a-tool-writes"
FILE = export_paths.GTEST_SUITES
PLATFORMS = ("windows", "linux")
WRITE = "python tools/engine.py gtest-list --write"

# What the two platforms define (1) and do not (0); a macro that is in neither table is unknown, and unknown keeps a test on both.
DEFINED = {
    "windows": {"XP_WIN": 1, "_WIN32": 1, "WIN32": 1},
    "linux": {"XP_LINUX": 1, "XP_UNIX": 1, "__linux__": 1, "MOZ_WIDGET_GTK": 1, "__x86_64__": 1},
}
UNDEFINED = {
    "windows": {"XP_LINUX", "XP_UNIX", "__linux__", "MOZ_WIDGET_GTK", "ANDROID", "XP_MACOSX", "XP_DARWIN", "XP_IOS"},
    "linux": {"XP_WIN", "_WIN32", "WIN32", "ANDROID", "XP_MACOSX", "XP_DARWIN", "XP_IOS"},
}
CONFIG_VALUES = {   # moz.build: CONFIG key -> value per platform
    "OS_TARGET": {"windows": "WINNT", "linux": "Linux"},
    "OS_ARCH": {"windows": "WINNT", "linux": "Linux"},
    "MOZ_WIDGET_TOOLKIT": {"windows": "windows", "linux": "gtk"},
}
CONFIG_IF = re.compile(r"""^(?:el)?if\s+CONFIG\[["'](\w+)["']\]\s*(==|!=)\s*["']([^"']*)["']\s*:""")
BRANCH = re.compile(r"^(if|elif|else)\b")
DIRS_STATEMENT = re.compile(r"^\s*\w*DIRS\s*\+?=")
TOKEN = re.compile(r"\s*(defined|&&|\|\||!|\(|\)|[A-Za-z_]\w*|\d+)")
COMMENT = re.compile(r"//[^\n]*|/\*.*?\*/", re.S)
BUILD_FILES = ("moz.build", "*.mozbuild", "*.build")      # the build files of ours under src/: moz.build, and the files a moz.build includes
PATCH_FILE = re.compile(r"^diff --git a/(\S+) b/")
#: The header of a hunk, and the line at column 0 git names after it (the context of the hunk).
HUNK = re.compile(r"^@@ -\d+(?:,\d+)? \+\d+(?:,\d+)? @@ ?(.*)$")
CLOSED_TEST = "*"       # the test name of a suite a CLOSED.json lists: its tests are not read here, only the suite and its platforms
CLOSED_FOLDER = "closed"
ROW_KEYS = {"suite", "windows_only", "linux_only"}
#: The platform that builds a test and no other -> the key of the record that lists it. The tests of the other platform's list are the ones this one lacks.
ONLY_KEYS = {"windows": "windows_only_tests", "linux": "linux_only_tests"}


def _not(v):
    return None if v is None else not v


def _and(a, b):
    return False if a is False or b is False else (None if a is None or b is None else True)


def _or(a, b):
    return True if a is True or b is True else (None if a is None or b is None else False)


def evaluate(condition: str, platform: str):
    """True, False or None (cannot say) for the condition of an #if on `platform`: defined(X), defined X, a bare macro, numbers, !, && and ||,
    parentheses. Anything else (a comparison, a function-like macro) is None."""
    text = re.sub(r"/\*.*?\*/|//.*", "", condition).strip()
    tokens, pos = [], 0
    while pos < len(text):
        m = TOKEN.match(text, pos)
        if not m:
            return None
        tokens.append(m.group(1))
        pos = m.end()
    i = 0

    def macro(name):
        if name in DEFINED[platform]:
            return True
        return False if name in UNDEFINED[platform] else None

    def primary():
        nonlocal i
        if i >= len(tokens):
            raise ValueError
        tok = tokens[i]
        i += 1
        if tok == "!":
            return _not(primary())
        if tok == "(":
            v = disjunction()
            if i >= len(tokens) or tokens[i] != ")":
                raise ValueError
            i += 1
            return v
        if tok == "defined":
            paren = i < len(tokens) and tokens[i] == "("
            i += paren
            if i >= len(tokens):
                raise ValueError
            name = tokens[i]
            i += 1
            if paren:
                if i >= len(tokens) or tokens[i] != ")":
                    raise ValueError
                i += 1
            return macro(name)
        if tok.isdigit():
            return int(tok) != 0
        if tok in ("&&", "||", ")"):
            raise ValueError
        v = macro(tok)         # a bare macro: defined to 1 or not at all
        return v

    def conjunction():
        nonlocal i
        v = primary()
        while i < len(tokens) and tokens[i] == "&&":
            i += 1
            v = _and(v, primary())
        return v

    def disjunction():
        nonlocal i
        v = conjunction()
        while i < len(tokens) and tokens[i] == "||":
            i += 1
            v = _or(v, conjunction())
        return v

    try:
        v = disjunction()
    except ValueError:
        return None
    return v if i == len(tokens) else None


def guarded_lines(text: str) -> list:
    """For every line of a C++ file, the set of platforms that compile it: the #if stack read with `evaluate`, the line numbers 0-based."""
    lines = text.splitlines()
    stack, out, k = [], [], 0
    while k < len(lines):
        line = lines[k]
        directive = line.strip()
        if directive.startswith("#"):
            while directive.endswith("\\") and k + 1 < len(lines):      # a continued directive is one line
                k += 1
                directive = directive[:-1] + " " + lines[k].strip()
            m = re.match(r"#\s*(ifdef|ifndef|if|elif|else|endif)\b(.*)", directive)
        else:
            m = None
        if m:
            word, rest = m.group(1), m.group(2).strip()
            if word in ("if", "ifdef", "ifndef"):
                values = {}
                for p in PLATFORMS:
                    if word == "if":
                        v = evaluate(rest, p)
                    else:
                        v = evaluate("defined(%s)" % rest.split()[0] if rest.split() else "", p)
                        v = _not(v) if word == "ifndef" else v
                    values[p] = v
                stack.append({"now": dict(values), "true": {p: values[p] is True for p in PLATFORMS},
                              "maybe": {p: values[p] is None for p in PLATFORMS}})
            elif word == "elif" and stack:
                frame = stack[-1]
                for p in PLATFORMS:
                    v = evaluate(rest, p)
                    now = False if frame["true"][p] else (_and(None, v) if frame["maybe"][p] else v)
                    frame["now"][p] = now
                    frame["true"][p] = frame["true"][p] or now is True
                    frame["maybe"][p] = frame["maybe"][p] or now is None
            elif word == "else" and stack:
                frame = stack[-1]
                for p in PLATFORMS:
                    frame["now"][p] = False if frame["true"][p] else (None if frame["maybe"][p] else True)
            elif word == "endif" and stack:
                stack.pop()
        out.append({p for p in PLATFORMS if all(f["now"][p] is not False for f in stack)})
        k += 1
        while len(out) < k:                  # the lines a continued directive swallowed
            out.append(out[-1])
    return out


def blank_comments(text: str) -> str:
    """The text with every comment blanked and every line kept, so that a TEST( in a comment is no test and a line number still counts."""
    return COMMENT.sub(lambda m: re.sub(r"[^\n]", " ", m.group(0)), text)


def _indent(line: str) -> int:
    return len(line) - len(line.lstrip())


def _condition(header: str) -> dict:
    """Per platform, True / False / None (cannot say) for the condition of an `if` or `elif` header line of a moz.build."""
    m = CONFIG_IF.match(header)
    if not m or m.group(1) not in CONFIG_VALUES:
        return {p: None for p in PLATFORMS}
    key, op, value = m.groups()
    return {p: (CONFIG_VALUES[key][p] == value) == (op == "==") for p in PLATFORMS}


def _branch_allows(lines: list, j: int) -> set:
    """The platforms for which the block opened by the `if`, `elif` or `else` header on line `j` is taken: its own condition is not False, and no
    earlier branch of the same chain is True."""
    header = lines[j].strip()
    own = {p: None for p in PLATFORMS} if header.startswith("else") else _condition(header)
    taken_before = {p: False for p in PLATFORMS}
    if not header.startswith("if"):
        level = _indent(lines[j])
        for k in range(j - 1, -1, -1):
            line = lines[k]
            if not line.strip() or line.lstrip().startswith("#") or _indent(line) > level:
                continue
            if _indent(line) < level:
                break
            head = line.strip()
            if not BRANCH.match(head):
                break
            if not head.startswith("else"):
                before = _condition(head)
                for p in PLATFORMS:
                    taken_before[p] = taken_before[p] or before[p] is True
            if head.startswith("if"):
                break
    return {p for p in PLATFORMS if own[p] is not False and not taken_before[p]}


def build_listings(root: Path) -> dict:
    """File name (as moz.build writes it) -> list of sets of platforms: one per place a moz.build lists it, read from the moz.build, *.mozbuild
    and *.build files of ours under src/ and from the lines a hooks.patch adds to a Mozilla moz.build (its context lines come with them)."""
    texts = []
    for folder in hooks_list.series_names(root):
        d = Path(root) / folder
        src = d / "src"
        if src.is_dir():
            found = {p for pattern in BUILD_FILES for p in src.rglob(pattern) if p.is_file()}
            texts += [p.read_text(encoding="utf-8", errors="replace") for p in sorted(found)]
        patch = d / "hooks.patch"
        if patch.is_file():
            # One text per HUNK, never one per file: the lines between two hunks are not in the patch, so a line of the second hunk read after the
            # first one's would sit in a block that does not hold it (in widget/tests/gtest/moz.build the Windows-only test under
            # `if CONFIG["OS_ARCH"] == "WINNT":` came after the first hunk's `if CONFIG["MOZ_WIDGET_TOOLKIT"] == "cocoa":` and was built on no
            # platform, so its suite was listed for both). A hunk starts with what git names after its `@@`: the last line at column 0 before it,
            # which is the statement that opens the block an indented first line of the hunk sits in.
            moz, current = False, None
            for line in patch.read_text(encoding="utf-8", errors="replace").splitlines():
                m = PATCH_FILE.match(line)
                if m:
                    moz, current = m.group(1).endswith("moz.build"), None
                    continue
                hunk = HUNK.match(line)
                if hunk:
                    current = None
                    if moz:
                        current = [hunk.group(1)] if hunk.group(1).strip() else []
                        texts.append(current)
                elif current is not None and line[:1] in (" ", "+"):
                    current.append(line[1:])
    listings = {}
    for text in texts:
        lines = text if isinstance(text, list) else text.splitlines()
        for n, line in enumerate(lines):
            for name in re.findall(r"""["']([\w.\-]+\.(?:cpp|cc|cxx))["']""", line):
                listings.setdefault(name, []).append(_moz_platforms(lines, n))
    return listings


def _moz_platforms(lines: list, n: int) -> set:
    """The platforms whose `if CONFIG[...]` blocks (the enclosing ones, by indentation, each with its `elif` and `else` branches) keep line `n` of a moz.build."""
    allowed = set(PLATFORMS)
    need = _indent(lines[n])
    for j in range(n - 1, -1, -1):
        if need == 0:
            break
        line = lines[j]
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        indent = _indent(line)
        if indent < need:
            need = indent
            if BRANCH.match(line.strip()):
                allowed &= _branch_allows(lines, j)
    return allowed


def _lists_dir(lines: list, n: int) -> bool:
    """Line `n` of a moz.build is in a DIRS, TEST_DIRS (or any `*DIRS`) statement: the statement's own line, or the list it opens."""
    if DIRS_STATEMENT.match(lines[n]):
        return True
    need = _indent(lines[n])
    for j in range(n - 1, -1, -1):
        line = lines[j]
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if _indent(line) < need:
            return bool(DIRS_STATEMENT.match(line)) and line.rstrip().endswith("[")
    return False


def _listed_by_toolkit(lines: list, name: str):
    """widget/moz.build lists the directory of each toolkit as `DIRS += [toolkit]`: the platforms whose toolkit is `name` when such a statement
    lists it, None when `name` is no toolkit or the file has no such statement."""
    built = {p for p, toolkit in CONFIG_VALUES["MOZ_WIDGET_TOOLKIT"].items() if toolkit == name}
    if not built or 'toolkit = CONFIG["MOZ_WIDGET_TOOLKIT"]' not in "\n".join(lines):
        return None
    places = [n for n, line in enumerate(lines) if re.search(r"\[\s*toolkit\s*\]", line) and _lists_dir(lines, n)]
    return built & set().union(*[_moz_platforms(lines, n) for n in places]) if places else None


def git_tree(source, tree: str):
    """A reader over `tree` (a tree id) of the Firefox repository at `source`: read(path) is the text of the file, None when the tree has none.
    None when `source` does not hold the tree. Read only: `git show`."""
    def run(*args):
        return subprocess.run(["git", "-C", str(source), *args], capture_output=True)

    if not tree or run("cat-file", "-e", "%s^{tree}" % tree).returncode != 0:
        return None
    cache = {}

    def read(path: str):
        if path not in cache:
            done = run("show", "%s:%s" % (tree, path))
            cache[path] = done.stdout.decode("utf-8", errors="replace") if done.returncode == 0 else None
        return cache[path]
    return read


def _listed_in(read, directory: str, filename: str):
    """The platforms of the places the moz.build of `directory` lists `filename` (their union), None when it does not list it."""
    text = read(posixpath.join(directory, "moz.build"))
    if text is None:
        return None
    lines = text.splitlines()
    found = [_moz_platforms(lines, n) for n, line in enumerate(lines) if re.search(r"""["']%s["']""" % re.escape(filename), line)]
    return set().union(*found) if found else None


def directory_platforms(read, directory: str) -> set:
    """The platforms that build `directory`: from the directory up to the root, the nearest moz.build above that lists it in a DIRS or TEST_DIRS
    keeps it under its own platform conditions, and so on up. A directory no moz.build above lists is not restricted."""
    allowed = set(PLATFORMS)
    here = directory
    while here:
        parts = here.split("/")
        hit = None
        for cut in range(len(parts) - 1, -1, -1):
            above, name = "/".join(parts[:cut]), "/".join(parts[cut:])
            text = read(posixpath.join(above, "moz.build"))
            if text is None:
                continue
            lines = text.splitlines()
            places = [n for n, line in enumerate(lines)
                      if re.search(r"""["']/?(?:%s)["']""" % re.escape(name if above else here), line) and _lists_dir(lines, n)]
            if places:
                hit = (above, set().union(*[_moz_platforms(lines, n) for n in places]))
                break
            built = _listed_by_toolkit(lines, name)
            if built is not None:
                hit = (above, built)
                break
        if hit is None:
            here = posixpath.dirname(here)       # not listed from above: the directory may be listed one level up
            continue
        allowed &= hit[1]
        here = hit[0]
    return allowed


def definitions(root: Path) -> dict:
    """(suite, name) -> list of (file name, platforms that compile the test, directory, path in the series): every TEST, TEST_F and TEST_P the series
    writes, in a file under a folder's src/ and in the lines a folder's hooks.patch adds to a Mozilla file. The directory is the Mozilla path of the file.
    A suite a CLOSED.json lists is one entry (suite, CLOSED_TEST) with no file name, the platforms of its row and the dest as directory."""
    root = Path(root)
    found = {}
    for entry in closed.entries(root):
        for row in entry["gtest_suites"]:
            found.setdefault((row["suite"], CLOSED_TEST), []).append(("", _where(row), entry["dest"], "%s/%s" % (entry["folder"], closed.NAME)))
    for folder in hooks_list.series_names(root):
        src = root / folder / "src"
        if src.is_dir():
            for p in sorted(src.rglob("*")):
                if p.suffix in hooks_list.GTEST_SUFFIXES and p.is_file():
                    text = p.read_text(encoding="utf-8", errors="replace")
                    if "TEST" not in text:
                        continue
                    active = guarded_lines(text)
                    directory = posixpath.dirname(p.relative_to(src).as_posix())
                    for m in hooks_list.GTEST_RE.finditer(blank_comments(text)):
                        line = text.count("\n", 0, m.start())
                        found.setdefault((m.group(1), m.group(2)), []).append(
                            (p.name, active[line] if line < len(active) else set(PLATFORMS), directory, p.relative_to(root).as_posix()))
        patch = root / folder / "hooks.patch"
        if patch.is_file():
            for path, text in _added_text(patch.read_text(encoding="utf-8", errors="replace")).items():
                if posixpath.splitext(path)[1] in hooks_list.GTEST_SUFFIXES and "TEST" in text:
                    for m in hooks_list.GTEST_RE.finditer(blank_comments(text)):
                        found.setdefault((m.group(1), m.group(2)), []).append(
                            (posixpath.basename(path), set(PLATFORMS), posixpath.dirname(path), "%s/hooks.patch" % folder))
    return found


def _added_text(patch: str) -> dict:
    """Mozilla path -> the lines a patch adds to it, joined: the `+` lines of its hunks."""
    out, current, in_hunk = {}, None, False
    for line in patch.splitlines():
        m = PATCH_FILE.match(line)
        if m:
            current, in_hunk = out.setdefault(m.group(1), []), False
        elif line.startswith("@@"):
            in_hunk = True
        elif current is not None and in_hunk and line.startswith("+"):
            current.append(line[1:])
    return {path: "\n".join(lines) for path, lines in out.items()}


def built_platforms(root: Path, tree=None) -> dict:
    """(suite, name) -> the set of platforms ("windows", "linux") that build the test: the formula `suites` applies to every place that defines it,
    `compiled & keeps(filename, directory)` (the #if of the file, the moz.build that lists it and, with `tree`, the moz.build files above). A suite a
    CLOSED.json lists is the key (suite, CLOSED_TEST). `tree` is a reader of the Firefox tree the series writes (`git_tree`); without it the moz.build
    files above a directory are not seen."""
    root = Path(root)
    defined, listings = definitions(root), build_listings(root)
    memo = {}

    def keeps(filename, directory):
        if (filename, directory) not in memo:
            kept = set().union(*listings[filename]) if filename in listings else set(PLATFORMS)
            if tree is not None and filename:
                own = _listed_in(tree, directory, filename)
                kept &= own if own is not None else set(PLATFORMS)
                kept &= directory_platforms(tree, directory)
            memo[(filename, directory)] = kept
        return memo[(filename, directory)]

    built = {}
    for key, places in defined.items():
        for filename, compiled, directory, _ in places:
            built.setdefault(key, set()).update(compiled & keeps(filename, directory))
    return built


def suites(root: Path, tree=None) -> list:
    """The records of tools/gtest-suites.json: one per suite the series defines, sorted by suite name, each on the platforms where some test of it
    is built (`built_platforms`). A suite built on both platforms lists, under `windows_only_tests` and `linux_only_tests`, the tests built on one
    of them only (from the same `built_platforms`, over every test of the series; a suite a CLOSED.json lists has none: its tests are not read here).
    `tree` is a reader of the Firefox tree the series writes (`git_tree`); without it the moz.build files above a directory are not seen."""
    built = {}                    # suite -> platforms where some test of it is built
    only = {platform: {} for platform in PLATFORMS}      # platform -> suite -> the tests built on that platform and no other
    for (suite, name), platforms in built_platforms(root, tree).items():
        built.setdefault(suite, set()).update(platforms)
        if name != CLOSED_TEST and len(platforms) == 1:
            only[next(iter(platforms))].setdefault(suite, set()).add(name)
    rows = []
    for suite in sorted(built):
        row = {"suite": suite, "windows_only": built[suite] == {"windows"}, "linux_only": built[suite] == {"linux"}}
        if not row["windows_only"] and not row["linux_only"]:
            for platform in PLATFORMS:
                if only[platform].get(suite):
                    row[ONLY_KEYS[platform]] = sorted(only[platform][suite])
        rows.append(row)
    return rows


def closed_rows(dest: str, directory) -> list:
    """The records of the suites the files of `directory` define, read as the files of `dest` in a folder's src/: what a CLOSED.json pins as
    `gtest_suites`. The moz.build files above `dest` are not seen (no tree), as in `suites` without one."""
    with tempfile.TemporaryDirectory() as tmp:
        root = Path(tmp)
        for rel in closed.files_of_dir(directory):
            target = root / CLOSED_FOLDER / "src" / dest / rel
            target.parent.mkdir(parents=True, exist_ok=True)
            shutil.copyfile(Path(directory) / rel, target)
        (root / "SERIES").write_text(CLOSED_FOLDER + "\n", encoding="utf-8")
        return suites(root)


def render(rows: list) -> str:
    return json.dumps(rows, indent=1, ensure_ascii=False) + "\n"


def write(root: Path, tree=None) -> str:
    rows = suites(root, tree)
    path = Path(root) / FILE
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(render(rows).encode("utf-8"))
    return "%s: %d suites (%d windows only, %d linux only), %d tests built on one platform in a suite of both" % (
        FILE, len(rows), sum(r["windows_only"] for r in rows), sum(r["linux_only"] for r in rows), sum(len(r.get(k, ())) for r in rows for k in ONLY_KEYS.values()))


def _where(row: dict) -> set:
    return {"windows"} if row["windows_only"] else {"linux"} if row["linux_only"] else set(PLATFORMS)


def _shaped(row) -> bool:
    """A record of the file: the three keys, and the lists of the tests built on one platform only as the rule says (sorted, no duplicate, a name in one
    list only, the lists only in a suite on both platforms, never empty)."""
    if not isinstance(row, dict) or not ROW_KEYS <= set(row) or not set(row) <= ROW_KEYS | set(ONLY_KEYS.values()):
        return False
    if not isinstance(row["suite"], str) or not all(isinstance(row[k], bool) for k in ("windows_only", "linux_only")):
        return False
    lists = [row[k] for k in ONLY_KEYS.values() if k in row]
    if lists and (row["windows_only"] or row["linux_only"]):
        return False
    for names in lists:
        if not (isinstance(names, list) and names and all(isinstance(n, str) and n for n in names) and names == sorted(set(names))):
            return False
    return not (len(lists) == 2 and set(lists[0]) & set(lists[1]))


def _tests_wrong(have: dict, want: dict, tests: dict, exact: bool) -> str:
    """What is wrong with the one-platform test lists of a record of a suite built on both platforms, "" when nothing is. `want` is the record derived
    from the sources, `tests` its test -> platforms. With the tree (`exact`) the lists are the derived ones. Without it a test may be listed as built on
    fewer platforms than the sources say, never on more: a listed test must be built on its platform and defined in the suite, and a test the sources
    build on one platform only cannot be left out of the lists (the record would say both)."""
    if exact:
        return "; ".join("%s lists %s, the sources say %s" % (key, have.get(key, []), want.get(key, [])) for key in ONLY_KEYS.values() if have.get(key, []) != want.get(key, []))
    unknown = {platform: sorted(n for n in have.get(ONLY_KEYS[platform], ()) if platform not in tests.get(n, ())) for platform in PLATFORMS}
    listed = {n for key in ONLY_KEYS.values() for n in have.get(key, ())}
    unlisted = sorted(n for n, platforms in tests.items() if n != CLOSED_TEST and len(platforms) == 1 and n not in listed)
    return "; ".join(
        ["%s lists %s, which the sources do not build on %s" % (ONLY_KEYS[platform], names, platform) for platform, names in unknown.items() if names]
        + (["%s are built on one platform only and no list of the record names them" % unlisted] if unlisted else []))


def _name(platforms: set) -> str:
    return "windows only" if platforms == {"windows"} else "linux only" if platforms == {"linux"} else "both platforms"


def _closed_problems(root: Path, closed_dirs: dict | None) -> list:
    """The pinned rows of every CLOSED.json against the rows derived again from its directory in `closed_dirs` (dest -> directory). An entry
    with no directory is not verified: its line is printed once and its rows are trusted."""
    found = []
    for entry in closed.entries(root):
        directory = (closed_dirs or {}).get(entry["dest"])
        if directory is None:
            print(closed.not_verified(entry["dest"]))
            continue
        derived = closed_rows(entry["dest"], directory)
        if derived != entry["gtest_suites"]:
            pinned = {r["suite"]: _where(r) for r in entry["gtest_suites"]}
            now = {r["suite"]: _where(r) for r in derived}
            wrong = sorted(s for s in set(pinned) | set(now) if pinned.get(s) != now.get(s))
            what = ", ".join("%s (pinned %s, files %s)" % (s, _name(pinned[s]) if s in pinned else "absent", _name(now[s]) if s in now else "absent")
                             for s in wrong) or "the rows are not in the order or the form the derivation writes"
            found.append(fail("%s/%s" % (entry["folder"], closed.NAME),
                              "its gtest_suites differ from the suites the files of %s in %s define: %s" % (entry["dest"], directory, what),
                              "do not edit it: write it again with `%s`" % closed.pin_command(entry["folder"], entry["dest"], entry["repo"], entry["path"]),
                              RULE))
    return found


def problems(root: Path, tree=None, closed_dirs: dict | None = None) -> list:
    """The file is there and holds every suite the series defines, no other, each on the platform moz.build builds it on. With `tree` it is exactly
    what `write` writes; without, a record may be narrower than the files of the series say (the moz.build files above are not seen), not wider.
    `closed_dirs` (dest -> directory of the files) derives the rows of those closed directories again and reports any difference from the pinned
    ones; a closed directory it does not hold is not verified and the line saying so is printed."""
    root = Path(root)
    path = root / FILE
    again = "run `%s` (it needs the Firefox source: --source, or FIREFOX_SOURCE)" % WRITE
    if not path.is_file():
        return [fail(FILE, "it does not exist", "write it: " + again, RULE)]
    raw = path.read_bytes()
    try:
        rows = json.loads(raw.decode("utf-8"))
        shaped = isinstance(rows, list) and all(_shaped(r) for r in rows)
    except ValueError:
        shaped = False
    if not shaped:
        return [fail(FILE, "it is not a list of {suite, windows_only, linux_only} records, each with at most the sorted lists windows_only_tests and linux_only_tests "
                           "(a name in one list only, a list only in a suite on both platforms, and only when it is not empty)", "do not edit it: " + again, RULE)]
    rows_now = suites(root, tree)
    expected = {r["suite"]: r for r in rows_now}
    where = {}
    for (suite, _), places in sorted(definitions(root).items()):
        where.setdefault(suite, places[0][3])
    listed = {r["suite"]: r for r in rows}
    built_tests = {}
    for (suite, name), platforms in built_platforms(root, tree).items():
        built_tests.setdefault(suite, {})[name] = platforms
    found = _closed_problems(root, closed_dirs)
    for suite in sorted(set(expected) - set(listed)):
        found.append(fail(FILE, "the suite %s is defined in %s and is not in the file" % (suite, where[suite]), again, RULE))
    for suite in sorted(set(listed) - set(expected)):
        found.append(fail(FILE, "it lists the suite %s, which no file or hooks.patch of the series defines" % suite, again, RULE))
    for suite in sorted(set(expected) & set(listed)):
        have, want = _where(listed[suite]), _where(expected[suite])
        wrong = have != want if tree is not None else not have <= want
        if wrong:
            found.append(fail(FILE, "the suite %s (%s) is marked %s and moz.build builds it on %s" % (suite, where[suite], _name(have), _name(want)),
                              "do not edit it: " + again, RULE))
            continue
        what = _tests_wrong(listed[suite], expected[suite], built_tests.get(suite, {}), tree is not None) if have == set(PLATFORMS) else ""
        if what:
            found.append(fail(FILE, "the suite %s (%s): %s" % (suite, where[suite], what), "do not edit it: " + again, RULE))
    if not found and raw != render(rows).encode("utf-8"):
        found.append(fail(FILE, "it is not laid out as `gtest-list --write` writes it (sorted, one record per suite, indent 1)", "do not edit it: " + again, RULE))
    if not found and tree is not None and rows != rows_now:
        found.append(fail(FILE, "it is not what `gtest-list --write` writes from the series", "do not edit it: " + again, RULE))
    return found
