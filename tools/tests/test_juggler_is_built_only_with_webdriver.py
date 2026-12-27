"""hook-01 (docs/decisions/hook-01-own-code-first.md): a build file of the series names juggler/ only under `if CONFIG["ENABLE_WEBDRIVER"]:`.

Firefox builds juggler/ only with WebDriver: toolkit/toolkit.mozbuild has `DIRS += ["/juggler"]` inside `if CONFIG["ENABLE_WEBDRIVER"]:`. A build
with `--disable-webdriver` has no juggler/ directory, so a line of a build file that names a path under /juggler, or that compiles a test of
Juggler, breaks that build when it is not under the same condition. The rule is hook-01's: juggler/ is our own code, registered by one line
(rung 2) under that condition, and what compiles against it outside juggler/ follows the registration.

The defect: netwerk/test/gtest/stealth.build compiled TestJugglerBodyTee.cpp and added `LOCAL_INCLUDES += ["/juggler/bodytee"]` with no condition.
A build with `--disable-webdriver` did not find juggler/bodytee.

What is read (series at ROOT, the folders of SERIES):
  * the build files under <folder>/src/: moz.build, *.mozbuild and *.build, except those whose Mozilla path starts with juggler/ (they are read
    only where juggler/ is built);
  * the hunks of each <folder>/hooks.patch on a Mozilla file with one of those names, one text per hunk: the text git names after the second `@@`
    first (the line at column 0 that opens the block the hunk starts in), then the context lines and the added lines.
What is red: a line that, out of a comment, holds a string that
  * is a path under /juggler: "/juggler", "/juggler/...", or the same after a `!`; or
  * is the file name of a test of Juggler: a .cpp or .cc of the series outside src/juggler/ that `#include`s (comments left out) a header of
    juggler/, that is the name of a .h under a <folder>/src/juggler/, or <name>.h of an .idl there. The base name of the include is compared;
    the base name of the string is the test.
and that is not inside `if CONFIG["ENABLE_WEBDRIVER"]:` (single quotes allowed, spaces normalized). Inside is read going up by indentation, as
gtest_list does: one of the lines that open the blocks holding the line is that `if`. An `else:` or `elif` of the same chain is not inside, and a
string of a multi-line list (`SOURCES += [` at column 0, the string indented) is inside nothing.
What is not seen: a .build file that a moz.build already inside the condition includes. The line that names juggler/ goes under the condition in
the file that names it all the same, so the file reads right on its own.

    python -m pytest -q tools/tests/test_juggler_is_built_only_with_webdriver.py
"""
import fnmatch
import posixpath
import re
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import gtest_list  # noqa: E402
import hooks_list  # noqa: E402
from failure import fail  # noqa: E402

ROOT = TOOLS.parent
RULE = "hook-01-own-code-first"
CONDITION = 'if CONFIG["ENABLE_WEBDRIVER"]:'
EXPORT = "python tools/engine.py export --source <source> --head <branch>"
JUGGLER = "juggler/"
JUGGLER_PATH = re.compile(r"^!?/juggler(?:/.*)?$")
STRING_OR_COMMENT = re.compile(r"""("[^"\n]*"|'[^'\n]*')|#.*""")
STRING = re.compile(r""""([^"\n]*)"|'([^'\n]*)'""")
WEBDRIVER_IF = re.compile(r"""^if CONFIG\[["']ENABLE_WEBDRIVER["']\]:$""")
INCLUDE = re.compile(r"""^[ \t]*#[ \t]*include[ \t]*[<"]([^>"\n]+)[>"]""", re.M)
CPP_SUFFIXES = (".cpp", ".cc")


def _is_build_file(name: str) -> bool:
    return any(fnmatch.fnmatch(posixpath.basename(name), pattern) for pattern in gtest_list.BUILD_FILES)


def _code(line: str) -> str:
    """The line without its `#` comment (a `#` inside a string stays)."""
    return STRING_OR_COMMENT.sub(lambda m: m.group(1) or "", line)


def _inside_webdriver(lines: list, n: int) -> bool:
    """Going up by indentation from line `n`: one of the lines that open the blocks holding it is `if CONFIG["ENABLE_WEBDRIVER"]:`."""
    need = gtest_list._indent(lines[n])
    for j in range(n - 1, -1, -1):
        if need == 0:
            return False
        line = lines[j]
        if not line.strip() or line.lstrip().startswith("#"):
            continue
        if gtest_list._indent(line) < need:
            need = gtest_list._indent(line)
            if WEBDRIVER_IF.match(re.sub(r"\s+", " ", _code(line).strip())):
                return True
    return False


def _juggler_headers(root: Path) -> set:
    """The names of the headers of juggler/: a .h under a <folder>/src/juggler/, and <name>.h of an .idl there."""
    names = set()
    for folder in hooks_list.series_names(root):
        base = root / folder / "src" / "juggler"
        if base.is_dir():
            for p in base.rglob("*"):
                if p.is_file() and p.suffix == ".h":
                    names.add(p.name)
                elif p.is_file() and p.suffix == ".idl":
                    names.add(p.stem + ".h")
    return names


def _juggler_tests(root: Path) -> dict:
    """File name -> the header of juggler/ it includes, for each .cpp or .cc of the series outside src/juggler/ that includes one."""
    headers, found = _juggler_headers(root), {}
    for folder in hooks_list.series_names(root):
        src = root / folder / "src"
        if not src.is_dir():
            continue
        for p in sorted(src.rglob("*")):
            if p.suffix in CPP_SUFFIXES and p.is_file() and not p.relative_to(src).as_posix().startswith(JUGGLER):
                text = gtest_list.blank_comments(p.read_text(encoding="utf-8", errors="replace"))
                for include in INCLUDE.findall(text):
                    if posixpath.basename(include) in headers:
                        found.setdefault(p.name, posixpath.basename(include))
    return found


def _units(root: Path) -> list:
    """(where(number), entries) per build file and per hunk: entries is a list of (line number to print, text), where(number) says where that line is."""
    units = []
    for folder in hooks_list.series_names(root):
        src = root / folder / "src"
        if src.is_dir():
            for p in sorted(src.rglob("*")):
                rel = p.relative_to(src).as_posix()
                if p.is_file() and _is_build_file(rel) and not rel.startswith(JUGGLER):
                    lines = p.read_text(encoding="utf-8", errors="replace").splitlines()
                    units.append(((lambda number, f=folder, r=rel: "%s/src/%s:%d" % (f, r, number)), [(i + 1, t) for i, t in enumerate(lines)]))
        patch = root / folder / "hooks.patch"
        if patch.is_file():
            moz, entries = None, None
            for number, line in enumerate(patch.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
                m = gtest_list.PATCH_FILE.match(line)
                if m:
                    path = m.group(1)
                    moz = path if _is_build_file(path) and not path.startswith(JUGGLER) else None
                    entries = None
                    continue
                hunk = gtest_list.HUNK.match(line)
                if hunk:
                    entries = None
                    if moz:
                        entries = [(number, hunk.group(1))]
                        units.append(((lambda number, f=folder, p=moz: "%s/hooks.patch:%d (%s)" % (f, number, p)), entries))
                elif entries is not None and line[:1] in (" ", "+", ""):
                    entries.append((number, line[1:]))
    return units


def problems(root: Path) -> list:
    """One failure per line that names juggler/ (a path or a test of Juggler) outside `if CONFIG["ENABLE_WEBDRIVER"]:`."""
    root = Path(root)
    tests, found = _juggler_tests(root), []
    for where, entries in _units(root):
        lines = [text for _, text in entries]
        for n, (number, text) in enumerate(entries):
            code = _code(text)
            for m in STRING.finditer(code):
                string = m.group(1) if m.group(1) is not None else m.group(2)
                if JUGGLER_PATH.match(string):
                    what = "the path %s" % string
                elif posixpath.basename(string) in tests:
                    what = "%s, a test of Juggler (it includes %s)" % (string, tests[posixpath.basename(string)])
                else:
                    continue
                if _inside_webdriver(lines, n):
                    continue
                found.append(fail(where(number), "%s is named outside `%s`: juggler/ is built only under that condition (toolkit/toolkit.mozbuild), "
                                  "so a build with --disable-webdriver does not find it" % (what, CONDITION),
                                  "move the line into a block `%s` in the Firefox source and export again (`%s`)" % (CONDITION, EXPORT), RULE))
    return found


# --------------------------------------------------------------------------------------------------------------------------- the series today
def test_every_build_file_of_the_series_names_juggler_only_under_webdriver():
    found = problems(ROOT)
    assert not found, "\n".join(map(str, found))


# --------------------------------------------------------------------------------------------------------------------------- a made-up series
HEADER = "juggler/bodytee/nsJugglerBodyTee.h"
TEST_CPP = '#include "nsJugglerBodyTee.h"\nTEST(S, N) {}\n'
GATE = "netwerk/test/gtest/stealth.build"


def make(tmp_path, files, patch=None):
    """A series with one folder `a`: `files` maps a path under its src/ to its text, `patch` is its hooks.patch. Returns the root."""
    root = tmp_path / "series"
    for rel, text in files.items():
        target = root / "a" / "src" / rel
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_text(text, encoding="utf-8")
    if patch is not None:
        (root / "a").mkdir(parents=True, exist_ok=True)
        (root / "a" / "hooks.patch").write_text(patch, encoding="utf-8")
    (root / "SERIES").write_text("a\n", encoding="utf-8")
    return root


def hunk(header, *added, context=()):
    """A hooks.patch with one hunk on toolkit/toolkit.mozbuild: its text after the second `@@` is `header`."""
    body = ["diff --git a/toolkit/toolkit.mozbuild b/toolkit/toolkit.mozbuild", "--- a/toolkit/toolkit.mozbuild", "+++ b/toolkit/toolkit.mozbuild",
            "@@ -150,3 +150,%d @@ %s" % (3 + len(added), header)]
    body += [" " + c for c in context] + ["+" + a for a in added]
    return "\n".join(body) + "\n"


def test_a_local_include_of_juggler_at_level_zero_is_red_and_says_where_and_the_rule(tmp_path):
    root = make(tmp_path, {GATE: '# a gtest\nLOCAL_INCLUDES += ["/juggler/x"]\n'})
    found = problems(root)
    assert len(found) == 1 and "a/src/%s:2" % GATE in str(found[0]) and RULE in str(found[0]), found
    assert "/juggler/x" in str(found[0]) and "ENABLE_WEBDRIVER" in str(found[0]) and "engine.py export" in str(found[0]), found


def test_the_same_line_inside_the_webdriver_condition_is_green(tmp_path):
    root = make(tmp_path, {GATE: 'if CONFIG["ENABLE_WEBDRIVER"]:\n    LOCAL_INCLUDES += ["/juggler/x"]\n'})
    assert problems(root) == []
    root = make(tmp_path / "single", {GATE: "if  CONFIG['ENABLE_WEBDRIVER']:\n    LOCAL_INCLUDES += ['!/juggler/x']\n"})
    assert problems(root) == []


def test_a_line_in_the_else_of_the_webdriver_condition_is_red(tmp_path):
    root = make(tmp_path, {GATE: 'if CONFIG["ENABLE_WEBDRIVER"]:\n    X = 1\nelse:\n    LOCAL_INCLUDES += ["/juggler/x"]\n'})
    found = problems(root)
    assert len(found) == 1 and "a/src/%s:4" % GATE in str(found[0]), found


def test_a_line_in_a_block_inside_the_webdriver_condition_is_green(tmp_path):
    root = make(tmp_path, {GATE: 'if CONFIG["ENABLE_WEBDRIVER"]:\n    if CONFIG["OS_TARGET"] == "WINNT":\n        DIRS += ["/juggler"]\n'})
    assert problems(root) == []


def test_a_line_in_a_block_of_another_condition_is_red(tmp_path):
    root = make(tmp_path, {GATE: 'if CONFIG["OS_TARGET"] == "WINNT":\n    DIRS += ["/juggler"]\n'})
    assert len(problems(root)) == 1


def test_a_multi_line_list_at_level_zero_is_red_and_inside_the_condition_is_green(tmp_path):
    root = make(tmp_path, {GATE: 'LOCAL_INCLUDES += [\n    "/juggler/x",\n]\n'})
    assert len(problems(root)) == 1
    root = make(tmp_path / "in", {GATE: 'if CONFIG["ENABLE_WEBDRIVER"]:\n    LOCAL_INCLUDES += [\n        "/juggler/x",\n    ]\n'})
    assert problems(root) == []


def test_a_test_of_juggler_in_a_list_at_level_zero_is_red_and_another_test_of_the_list_is_not(tmp_path):
    files = {HEADER: "", "netwerk/test/gtest/TestJ.cpp": TEST_CPP, "netwerk/test/gtest/TestOther.cpp": "TEST(S, M) {}\n",
             GATE: 'SOURCES += [\n    "TestJ.cpp",\n    "TestOther.cpp",\n]\n'}
    found = problems(make(tmp_path, files))
    assert len(found) == 1 and "TestJ.cpp" in str(found[0]) and "a/src/%s:2" % GATE in str(found[0]) and "nsJugglerBodyTee.h" in str(found[0]), found


def test_a_test_that_includes_the_header_of_an_idl_of_juggler_is_red_at_level_zero_and_green_inside_the_condition(tmp_path):
    files = {"juggler/bodytee/nsIJugglerBodyTee.idl": "", "netwerk/test/gtest/TestI.cpp": '#include "nsIJugglerBodyTee.h"\n',
             GATE: 'SOURCES += ["TestI.cpp"]\n'}
    assert len(problems(make(tmp_path, files))) == 1
    files[GATE] = 'if CONFIG["ENABLE_WEBDRIVER"]:\n    SOURCES += ["TestI.cpp"]\n'
    assert problems(make(tmp_path / "in", files)) == []


def test_an_include_in_a_comment_makes_no_test_of_juggler(tmp_path):
    files = {HEADER: "", "netwerk/test/gtest/TestC.cpp": '// #include "nsJugglerBodyTee.h"\n/* #include "nsJugglerBodyTee.h" */\n',
             GATE: 'SOURCES += ["TestC.cpp"]\n'}
    assert problems(make(tmp_path, files)) == []


def test_a_hunk_under_the_webdriver_header_is_green_and_under_another_header_is_red(tmp_path):
    green = hunk('if CONFIG["ENABLE_WEBDRIVER"]:', '    DIRS += ["/juggler"]', context=['    DIRS += ["/remote"]'])
    assert problems(make(tmp_path, {}, green)) == []
    red = hunk('if CONFIG["MOZ_SOMETHING"]:', '    DIRS += ["/juggler"]', context=['    DIRS += ["/remote"]'])
    found = problems(make(tmp_path / "red", {}, red))
    assert len(found) == 1 and "a/hooks.patch:6 (toolkit/toolkit.mozbuild)" in str(found[0]) and RULE in str(found[0]), found


def test_a_hunk_with_no_header_that_names_juggler_at_level_zero_is_red(tmp_path):
    found = problems(make(tmp_path, {}, hunk("", 'DIRS += ["/juggler"]')))
    assert len(found) == 1 and "a/hooks.patch:5 (toolkit/toolkit.mozbuild)" in str(found[0]), found


def test_a_hunk_on_a_file_that_is_not_a_build_file_is_not_read(tmp_path):
    patch = hunk("", 'DIRS += ["/juggler"]').replace("toolkit.mozbuild", "toolkit.cpp")
    assert problems(make(tmp_path, {}, patch)) == []


def test_a_build_file_under_src_juggler_that_names_juggler_at_level_zero_is_green(tmp_path):
    assert problems(make(tmp_path, {"juggler/moz.build": 'LOCAL_INCLUDES += ["/juggler/x"]\n'})) == []


def test_a_comment_that_names_juggler_is_ignored(tmp_path):
    files = {GATE: '# LOCAL_INCLUDES += ["/juggler/x"]\nX = 1  # DIRS += ["/juggler"]\n', "moz.build": 'X = "a # b"  # "/juggler/x"\n'}
    assert problems(make(tmp_path, files)) == []
