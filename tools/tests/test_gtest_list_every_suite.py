"""repo-06 and ci-07: tools/gtest-suites.json is the ONE list of our gtest suites.

  * it names every suite the series defines (a TEST, TEST_F or TEST_P in a file under a folder's src/, or in a line a hooks.patch adds to a Mozilla
    file), whether or not a hook names it, and `check` is red, naming the suite and `gtest-list --write`, when a suite is missing or has the wrong platform;
  * the platform comes from moz.build: the moz.build that lists the test file, its `if`, `elif` and `else` branches, and the DIRS conditions of the
    moz.build files above the directory (read from the tree the series writes);
  * the readers of the candidate's gtest suites (rule T3 of tools/hooks_list.py, check 7 of tools/prebuild.py, tools/hook_contract.py) read the
    list and no longer parse the `gtest_filter` default of release.yml.

Each is red on the code before the change: the list held only the suites a hook names (13 missing), a moz.build condition above the file was not read
(StealthOwnBinaries was both platforms), and the three readers parsed release.yml.

    python -m pytest -q tools/tests/test_gtest_list_every_suite.py
"""
import inspect
import json
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import engine  # noqa: E402
import gtest_list  # noqa: E402
import hook_contract as hc  # noqa: E402
import hooks_list as hl  # noqa: E402
import prebuild as pb  # noqa: E402

WRITE = "python tools/engine.py gtest-list --write"
BOTH = {"windows", "linux"}


def make_series(tmp_path, files, patch=None):
    """A series with one folder: `files` maps a path under its src/ to the text, `patch` is the text of its hooks.patch."""
    root = tmp_path / "series"
    folder = root / "fingerprint" / "a"
    for path, text in files.items():
        (folder / "src" / path).parent.mkdir(parents=True, exist_ok=True)
        (folder / "src" / path).write_text(text, encoding="utf-8")
    if patch is not None:
        (folder / "hooks.patch").write_text(patch, encoding="utf-8")
    (root / "SERIES").write_text("fingerprint/a\n", encoding="utf-8")
    (root / "tools").mkdir()
    return root


def put(root, rows):
    """Write the list as `gtest-list --write` does, byte for byte."""
    (root / gtest_list.FILE).write_bytes(gtest_list.render(rows).encode("utf-8"))


def by_suite(rows):
    return {r["suite"]: (r["windows_only"], r["linux_only"]) for r in rows}


def tree_of(files):
    """A reader of a fake Firefox tree: path -> text."""
    return lambda path: files.get(path)


# --------------------------------------------------------------------------------------------------------------------------- every suite
def test_a_suite_no_hook_names_is_listed(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\nTEST_F(StealthB, Two) {}\nTEST_P(StealthC, Three) {}\n"})
    assert by_suite(gtest_list.suites(root)) == {"StealthA": (False, False), "StealthB": (False, False), "StealthC": (False, False)}


def test_a_test_in_a_comment_is_no_suite(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "// TEST(StealthGone, One) {}\n/* TEST(StealthAlso, One) {} */\nTEST(StealthA, One) {}\n"})
    assert list(by_suite(gtest_list.suites(root))) == ["StealthA"]


def test_a_test_a_hooks_patch_adds_to_a_mozilla_file_is_ours(tmp_path):
    patch = ("diff --git a/dom/gtest/TestMozilla.cpp b/dom/gtest/TestMozilla.cpp\n--- a/dom/gtest/TestMozilla.cpp\n+++ b/dom/gtest/TestMozilla.cpp\n"
             "@@ -1,2 +1,4 @@\n TEST(MozillaOwn, Old) {}\n+TEST(MozillaAdded, One) {}  // STEALTH-HOOK(fingerprint/a)\n"
             "+// TEST(MozillaComment, One)\n-TEST(MozillaRemoved, One) {}\n")
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\n"}, patch=patch)
    assert list(by_suite(gtest_list.suites(root))) == ["MozillaAdded", "StealthA"]


def test_the_check_is_red_for_a_suite_the_source_defines_and_the_list_lacks(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\n", "dom/TestStealthB.cpp": "TEST(StealthB, One) {}\n"})
    put(root, [{"suite": "StealthA", "windows_only": False, "linux_only": False}])
    found = gtest_list.problems(root)
    assert len(found) == 1 and "StealthB" in found[0] and "StealthA" not in found[0].split("Fix:")[0] and WRITE in found[0], found
    gtest_list.write(root)
    assert gtest_list.problems(root) == []


def test_the_check_is_red_for_a_suite_the_list_has_and_no_source_defines(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\n"})
    rows = [{"suite": "StealthA", "windows_only": False, "linux_only": False}, {"suite": "StealthGone", "windows_only": False, "linux_only": False}]
    put(root, rows)
    found = gtest_list.problems(root)
    assert len(found) == 1 and "StealthGone" in found[0] and WRITE in found[0], found


# --------------------------------------------------------------------------------------------------------------------------- the platform
def test_a_suite_in_a_winnt_block_of_a_moz_build_is_windows_only_and_a_list_that_says_both_is_red(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthW.cpp": "TEST(StealthW, One) {}\n",
                                  "dom/moz.build": 'if CONFIG["OS_TARGET"] == "WINNT":\n    UNIFIED_SOURCES += ["TestStealthW.cpp"]\n'})
    assert by_suite(gtest_list.suites(root)) == {"StealthW": (True, False)}
    put(root, [{"suite": "StealthW", "windows_only": False, "linux_only": False}])
    found = gtest_list.problems(root)
    assert len(found) == 1 and "StealthW" in found[0] and "both platforms" in found[0] and "windows only" in found[0] and WRITE in found[0], found
    gtest_list.write(root)
    assert gtest_list.problems(root) == []


def test_the_elif_and_else_branches_of_a_moz_build_are_read(tmp_path):
    build = ('if CONFIG["OS_TARGET"] == "WINNT":\n    UNIFIED_SOURCES += ["TestStealthW.cpp"]\n'
             'elif CONFIG["MOZ_WIDGET_TOOLKIT"] == "gtk":\n    UNIFIED_SOURCES += ["TestStealthL.cpp"]\n'
             'else:\n    UNIFIED_SOURCES += ["TestStealthNone.cpp"]\n')
    root = make_series(tmp_path, {"dom/TestStealthW.cpp": "TEST(StealthW, One) {}\n", "dom/TestStealthL.cpp": "TEST(StealthL, One) {}\n",
                                  "dom/TestStealthNone.cpp": "TEST(StealthNone, One) {}\n", "dom/moz.build": build})
    assert by_suite(gtest_list.suites(root)) == {"StealthW": (True, False), "StealthL": (False, True), "StealthNone": (False, False)}


#: Two hunks of a hooks.patch on one Mozilla moz.build, as widget/tests/gtest/moz.build's: the first ends in the context of a cocoa block, the second adds
#: a line inside the WINNT block that only its `@@` header names.
TWO_HUNKS = """diff --git a/widget/tests/gtest/moz.build b/widget/tests/gtest/moz.build
--- a/widget/tests/gtest/moz.build
+++ b/widget/tests/gtest/moz.build
@@ -10,6 +10,7 @@ UNIFIED_SOURCES = [
     "TestWidgetTouchEventCtors.cpp",
 ]
+UNIFIED_SOURCES += ["TestStealthBoth.cpp"]  # STEALTH-HOOK(fingerprint/a)
 
 if CONFIG["MOZ_WIDGET_TOOLKIT"] == "cocoa":
     UNIFIED_SOURCES += [
@@ -27,6 +29,7 @@ if CONFIG["OS_ARCH"] == "WINNT":
         "TestWinWindowOcclusionTrackerInteractive.cpp",
     ]
+    UNIFIED_SOURCES += ["TestStealthWinOnly.cpp"]  # STEALTH-HOOK(fingerprint/a)
 
 if CONFIG["MOZ_WIDGET_TOOLKIT"] == "gtk":
     UNIFIED_SOURCES += [
"""


def test_a_line_of_a_second_hunk_is_read_in_its_own_block_and_not_in_the_block_the_first_hunk_ends_in(tmp_path):
    """The first export of the CI line on the 72 listed StealthDeclaredFrameWin for both platforms: the series' hooks.patch adds its test file under the
    WINNT block of widget/tests/gtest/moz.build in a second hunk, and the hunks were read as one text, so the line sat in the first hunk's cocoa block,
    was built on no platform, and the suite was listed for both; the Linux gtest of candidate 47724309750 was red ("the filter names suites that are not
    there: StealthDeclaredFrameWin"). Each hunk is read alone, from the line its `@@` header names."""
    root = make_series(tmp_path, {"widget/tests/gtest/TestStealthBoth.cpp": "TEST(StealthBoth, One) {}\n",
                                  "widget/tests/gtest/TestStealthWinOnly.cpp": "TEST(StealthWinOnly, One) {}\n"}, patch=TWO_HUNKS)
    assert by_suite(gtest_list.suites(root)) == {"StealthBoth": (False, False), "StealthWinOnly": (True, False)}
    tree = tree_of({"widget/tests/gtest/moz.build": ('UNIFIED_SOURCES = [\n]\nUNIFIED_SOURCES += ["TestStealthBoth.cpp"]\n'
                                                    'if CONFIG["MOZ_WIDGET_TOOLKIT"] == "cocoa":\n    UNIFIED_SOURCES += []\n'
                                                    'if CONFIG["OS_ARCH"] == "WINNT":\n    UNIFIED_SOURCES += ["TestStealthWinOnly.cpp"]\n')})
    assert by_suite(gtest_list.suites(root, tree)) == {"StealthBoth": (False, False), "StealthWinOnly": (True, False)}


DIRS_ABOVE = {
    "toolkit/xre/moz.build": ('if CONFIG["MOZ_WIDGET_TOOLKIT"] == "windows":\n    DIRS += [\n        "dllservices",\n    ]\n'
                              'TEST_DIRS += ["test/gtest"]\n'),
    "toolkit/xre/dllservices/moz.build": 'TEST_DIRS += [\n    "tests",\n]\n',
    "toolkit/xre/dllservices/tests/moz.build": 'TEST_DIRS += [\n    "gtest",\n]\n',
    "toolkit/xre/dllservices/tests/gtest/moz.build": 'UNIFIED_SOURCES += ["TestStealthOwn.cpp"]\n',
    "toolkit/xre/test/gtest/moz.build": 'UNIFIED_SOURCES += ["TestStealthPlain.cpp"]\n',
}


def test_a_moz_build_above_the_directory_that_builds_it_on_windows_only_makes_its_suite_windows_only(tmp_path):
    root = make_series(tmp_path, {"toolkit/xre/dllservices/tests/gtest/TestStealthOwn.cpp": "TEST(StealthOwn, One) {}\n",
                                  "toolkit/xre/test/gtest/TestStealthPlain.cpp": "TEST(StealthPlain, One) {}\n"})
    assert by_suite(gtest_list.suites(root)) == {"StealthOwn": (False, False), "StealthPlain": (False, False)}, "the series alone does not see Mozilla's moz.build"
    assert by_suite(gtest_list.suites(root, tree_of(DIRS_ABOVE))) == {"StealthOwn": (True, False), "StealthPlain": (False, False)}


def test_the_directory_of_a_toolkit_listed_through_the_variable_is_built_on_that_platform_only(tmp_path):
    above = ('toolkit = CONFIG["MOZ_WIDGET_TOOLKIT"]\nif toolkit in ("gtk", "windows"):\n    DIRS += [toolkit]\nDIRS += ["tests"]\n')
    tree = tree_of({"widget/moz.build": above, "widget/windows/moz.build": 'TEST_DIRS += ["tests"]\n', "widget/windows/tests/moz.build": 'DIRS = ["gtest"]\n',
                    "widget/windows/tests/gtest/moz.build": 'UNIFIED_SOURCES += ["TestStealthW.cpp"]\n',
                    "widget/gtk/moz.build": 'TEST_DIRS += ["gtest"]\n', "widget/gtk/gtest/moz.build": 'UNIFIED_SOURCES += ["TestStealthG.cpp"]\n',
                    "widget/tests/gtest/moz.build": 'UNIFIED_SOURCES += ["TestStealthB.cpp"]\n'})
    root = make_series(tmp_path, {"widget/windows/tests/gtest/TestStealthW.cpp": "TEST(StealthW, One) {}\n", "widget/gtk/gtest/TestStealthG.cpp": "TEST(StealthG, One) {}\n",
                                  "widget/tests/gtest/TestStealthB.cpp": "TEST(StealthB, One) {}\n"})
    assert by_suite(gtest_list.suites(root, tree)) == {"StealthB": (False, False), "StealthG": (False, True), "StealthW": (True, False)}


def test_the_list_without_the_tree_may_be_narrower_than_the_series_says_and_never_wider(tmp_path):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\n", "dom/TestStealthW.cpp": "TEST(StealthW, One) {}\n",
                                  "dom/moz.build": 'if CONFIG["OS_TARGET"] == "WINNT":\n    UNIFIED_SOURCES += ["TestStealthW.cpp"]\n'
                                                   'UNIFIED_SOURCES += ["TestStealthA.cpp"]\n'})
    narrower = [{"suite": "StealthA", "windows_only": True, "linux_only": False}, {"suite": "StealthW", "windows_only": True, "linux_only": False}]
    put(root, narrower)
    assert gtest_list.problems(root) == [], "a moz.build above the directory may narrow it: the series cannot tell"
    found = gtest_list.problems(root, tree_of({}))
    assert len(found) == 1 and "StealthA" in found[0], "with the tree the platform is exact"
    wider = [{"suite": "StealthA", "windows_only": False, "linux_only": False}, {"suite": "StealthW", "windows_only": False, "linux_only": False}]
    put(root, wider)
    found = gtest_list.problems(root)
    assert len(found) == 1 and "StealthW" in found[0]


# --------------------------------------------------------------------------------------------------------------------------- the tests built on one platform only
WIN = "windows_only_tests"
LIN = "linux_only_tests"
SOURCE = "dom/TestStealthA.cpp"
WIN_ONE = "TEST(StealthA, Both) {}\n#ifdef XP_WIN\nTEST(StealthA, WinOnly) {}\n#endif\n"
GTK_ONE = "TEST(StealthA, Both) {}\n#ifdef MOZ_WIDGET_GTK\nTEST(StealthA, LinuxOnly) {}\n#endif\n"


def row_of(root, tree=None, suite="StealthA"):
    return next(r for r in gtest_list.suites(root, tree) if r["suite"] == suite)


def test_a_test_under_ifdef_xp_win_in_a_suite_of_both_platforms_is_a_windows_only_test(tmp_path):
    row = row_of(make_series(tmp_path, {SOURCE: WIN_ONE}))
    assert row == {"suite": "StealthA", "windows_only": False, "linux_only": False, WIN: ["WinOnly"]}, row


def test_a_test_under_ifdef_gtk_in_a_suite_of_both_platforms_is_a_linux_only_test(tmp_path):
    row = row_of(make_series(tmp_path, {SOURCE: GTK_ONE}))
    assert row == {"suite": "StealthA", "windows_only": False, "linux_only": False, LIN: ["LinuxOnly"]}, row


def test_a_suite_with_a_test_of_each_platform_has_both_lists_sorted(tmp_path):
    cpp = ("TEST(StealthA, Both) {}\n#ifdef XP_WIN\nTEST(StealthA, WinB) {}\nTEST(StealthA, WinA) {}\n#endif\n"
           "#ifdef MOZ_WIDGET_GTK\nTEST_F(StealthA, LinuxOnly) {}\n#endif\n")
    row = row_of(make_series(tmp_path, {SOURCE: cpp}))
    assert row[WIN] == ["WinA", "WinB"] and row[LIN] == ["LinuxOnly"], row
    assert list(row) == ["suite", "windows_only", "linux_only", WIN, LIN], "the order of the keys in the file"


def test_a_condition_that_builds_the_test_on_both_platforms_gives_no_list(tmp_path):
    cpp = "TEST(StealthA, Both) {}\n#if defined(XP_WIN) || (defined(XP_LINUX) && defined(__x86_64__))\nTEST(StealthA, Compound) {}\n#endif\n"
    assert row_of(make_series(tmp_path, {SOURCE: cpp})) == {"suite": "StealthA", "windows_only": False, "linux_only": False}


def test_a_suite_that_is_on_one_platform_only_has_no_list(tmp_path):
    row = row_of(make_series(tmp_path, {SOURCE: "#ifdef XP_WIN\nTEST(StealthA, One) {}\nTEST(StealthA, Two) {}\n#endif\n"}))
    assert row == {"suite": "StealthA", "windows_only": True, "linux_only": False}, row


def test_a_test_of_a_file_a_moz_build_of_the_series_builds_on_one_platform_is_a_list_entry(tmp_path):
    root = make_series(tmp_path, {SOURCE: "TEST(StealthA, Both) {}\n", "dom/TestStealthA2.cpp": "TEST(StealthA, WinOnly) {}\n",
                                  "dom/moz.build": 'UNIFIED_SOURCES += ["TestStealthA.cpp"]\nif CONFIG["OS_TARGET"] == "WINNT":\n    UNIFIED_SOURCES += ["TestStealthA2.cpp"]\n'})
    assert row_of(root)[WIN] == ["WinOnly"] and LIN not in row_of(root)


def test_a_test_in_a_directory_a_moz_build_above_it_builds_on_linux_only_is_a_list_entry_with_the_tree(tmp_path):
    root = make_series(tmp_path, {"widget/gtest/TestStealthBoth.cpp": "TEST(StealthA, Both) {}\n",
                                  "security/sandbox/linux/gtest/TestStealthLinux.cpp": "TEST(StealthA, LinuxOnly) {}\n"})
    assert LIN not in row_of(root), "the series alone does not see Mozilla's moz.build"
    tree = tree_of({"security/sandbox/moz.build": 'if CONFIG["OS_ARCH"] == "Linux":\n    TEST_DIRS += ["linux/gtest"]\n'})
    assert row_of(root, tree) == {"suite": "StealthA", "windows_only": False, "linux_only": False, LIN: ["LinuxOnly"]}


def test_a_moz_build_that_is_not_above_the_directory_gives_no_list(tmp_path):
    root = make_series(tmp_path, {"widget/gtest/TestStealthBoth.cpp": "TEST(StealthA, Both) {}\n",
                                  "security/sandbox/linux/gtest/TestStealthLinux.cpp": "TEST(StealthA, Other) {}\n"})
    tree = tree_of({"widget/moz.build": 'if CONFIG["OS_ARCH"] == "Linux":\n    TEST_DIRS += ["linux/gtest"]\n'})
    assert row_of(root, tree) == {"suite": "StealthA", "windows_only": False, "linux_only": False}


def test_the_lists_are_written_and_the_file_with_them_is_green(tmp_path):
    root = make_series(tmp_path, {SOURCE: WIN_ONE})
    summary = gtest_list.write(root)
    assert "1 tests built on one platform" in summary, summary
    assert json.loads((root / gtest_list.FILE).read_text(encoding="utf-8")) == [{"suite": "StealthA", "windows_only": False, "linux_only": False, WIN: ["WinOnly"]}]
    assert gtest_list.problems(root) == [] and gtest_list.problems(root, tree_of({})) == []


def test_the_check_is_red_for_a_file_that_lacks_the_list_the_sources_need(tmp_path):
    root = make_series(tmp_path, {SOURCE: WIN_ONE})
    put(root, [{"suite": "StealthA", "windows_only": False, "linux_only": False}])
    for tree in (None, tree_of({})):
        found = gtest_list.problems(root, tree)
        assert len(found) == 1 and "StealthA" in found[0] and "WinOnly" in found[0] and WRITE in found[0], (tree, found)


def test_the_check_is_red_for_a_list_that_names_a_test_the_sources_build_on_the_other_platform(tmp_path):
    root = make_series(tmp_path, {SOURCE: WIN_ONE + GTK_ONE.replace("StealthA, Both", "StealthA, Both2")})
    put(root, [{"suite": "StealthA", "windows_only": False, "linux_only": False, WIN: ["LinuxOnly", "WinOnly"]}])
    for tree in (None, tree_of({})):
        found = gtest_list.problems(root, tree)
        assert len(found) == 1 and WIN in found[0] and "LinuxOnly" in found[0] and WRITE in found[0], (tree, found)


def test_the_check_is_red_for_a_list_that_names_a_test_no_source_defines(tmp_path):
    root = make_series(tmp_path, {SOURCE: WIN_ONE})
    put(root, [{"suite": "StealthA", "windows_only": False, "linux_only": False, WIN: ["Gone", "WinOnly"]}])
    for tree in (None, tree_of({})):
        found = gtest_list.problems(root, tree)
        assert len(found) == 1 and "Gone" in found[0] and WRITE in found[0], (tree, found)


def test_without_the_tree_a_test_may_be_listed_on_fewer_platforms_than_the_sources_say_and_with_it_the_list_is_exact(tmp_path):
    """dom/ is built on both platforms as far as the series says, and a moz.build of Mozilla's keeps StealthA.Narrow out of Linux: the list says so."""
    root = make_series(tmp_path, {SOURCE: "TEST(StealthA, Both) {}\nTEST(StealthA, Narrow) {}\n"})
    put(root, [{"suite": "StealthA", "windows_only": False, "linux_only": False, WIN: ["Narrow"]}])
    assert gtest_list.problems(root) == [], "a moz.build above the directory may narrow a test: the series cannot tell"
    found = gtest_list.problems(root, tree_of({}))
    assert len(found) == 1 and WIN in found[0] and "Narrow" in found[0] and WRITE in found[0], found
    tree = tree_of({"moz.build": 'if CONFIG["OS_ARCH"] == "Linux":\n    DIRS += ["dom"]\n'})
    assert gtest_list.problems(root, tree) != [], "with the tree the whole suite is on Linux: the list is wrong"


def test_the_lists_in_the_wrong_shape_are_red(tmp_path):
    root = make_series(tmp_path, {SOURCE: "TEST(StealthA, Both) {}\n#ifdef XP_WIN\nTEST(StealthA, A) {}\nTEST(StealthA, B) {}\n#endif\n"
                                         "#ifdef MOZ_WIDGET_GTK\nTEST(StealthA, C) {}\n#endif\n"})
    base = {"suite": "StealthA", "windows_only": False, "linux_only": False}
    wrong = {"unsorted": {WIN: ["B", "A"], LIN: ["C"]}, "a duplicate": {WIN: ["A", "A", "B"], LIN: ["C"]}, "a name in both lists": {WIN: ["A", "B", "C"], LIN: ["C"]},
             "an empty list": {WIN: ["A", "B"], LIN: []}, "not a list": {WIN: "A", LIN: ["C"]}, "an unknown key": {WIN: ["A", "B"], LIN: ["C"], "tests": ["A"]}}
    for what, extra in wrong.items():
        put(root, [dict(base, **extra)])
        found = gtest_list.problems(root)
        assert len(found) == 1 and "windows_only_tests" in found[0] and WRITE in found[0], (what, found)
    put(root, [dict(base, windows_only=True, **{WIN: ["A", "B"]})])
    assert len(gtest_list.problems(root)) == 1, "the lists are for a suite of both platforms"
    put(root, [dict(base, **{WIN: ["A", "B"], LIN: ["C"]})])
    assert gtest_list.problems(root) == []


def test_git_tree_reads_a_tree_of_a_repository(tmp_path):
    repo = tmp_path / "firefox"
    repo.mkdir()
    (repo / "dom").mkdir()
    (repo / "dom" / "moz.build").write_text("# a\n", encoding="utf-8")

    def git(*args):
        return subprocess.run(["git", "-C", str(repo), "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], capture_output=True, check=True).stdout.decode().strip()

    git("init", "-q")
    git("add", "-A")
    git("commit", "-q", "-m", "c")
    tree = git("rev-parse", "HEAD^{tree}")
    read = gtest_list.git_tree(repo, tree)
    assert read("dom/moz.build") == "# a\n" and read("dom/none.build") is None
    assert gtest_list.git_tree(repo, "0" * 40) is None and gtest_list.git_tree(tmp_path / "no-repo", tree) is None


def test_the_command_writes_only_with_the_tree_of_the_source(tmp_path, monkeypatch, capsys):
    root = make_series(tmp_path, {"dom/TestStealthA.cpp": "TEST(StealthA, One) {}\n"})
    monkeypatch.setattr(engine, "ROOT", root)
    monkeypatch.setattr(engine, "UPSTREAM", root / "UPSTREAM.json")
    (root / "UPSTREAM.json").write_text(json.dumps({"mozilla_tag": "T", "source_branch": "b", "exported_tree": "abc"}), encoding="utf-8")
    monkeypatch.setattr(sys, "argv", ["engine.py", "gtest-list", "--write", "--source", str(tmp_path)])
    with pytest.raises(SystemExit) as stop:
        engine.main()
    assert "tree abc" in str(stop.value.code) and "--source" in str(stop.value.code)
    assert not (root / gtest_list.FILE).exists()
    monkeypatch.setattr(gtest_list, "git_tree", lambda source, tree: tree_of({}))
    assert engine.main() == 0 and "1 suites" in capsys.readouterr().out


# --------------------------------------------------------------------------------------------------------------------------- the committed list
def test_the_committed_list_holds_every_suite_of_the_series_with_its_platform():
    rows = json.loads((engine.ROOT / gtest_list.FILE).read_text(encoding="utf-8"))
    by = by_suite(rows)
    for suite in ("Idwr", "StealthBirthOrder", "StealthBundleDWrite", "StealthBundleFTFace", "StealthBundleFileCache", "StealthExclusivePort",
                  "StealthFallbackNames", "StealthJugglerEventId", "StealthScaleDeclaration", "StealthSocksUdpPool",
                  "StealthTtcFace", "TestStealthDocShellDefaults"):
        assert suite in by, suite
    assert by["StealthOwnBinaries"] == (True, False), "toolkit/xre/moz.build builds dllservices, and its gtests, on Windows only"
    assert by["StealthBundleFTFace"] == (False, True) and by["StealthExclusivePort"] == (True, False)
    assert by["StealthDeclaredFrameWin"] == (True, False), "widget/tests/gtest/moz.build builds its test file under the WINNT block"
    assert {r["suite"] for r in rows} == {s for s, _ in gtest_list.definitions(engine.ROOT)}


# --------------------------------------------------------------------------------------------------------------------------- the readers
def listed_series(tmp_path, suites=("StealthA", "StealthB")):
    """A series that has a release.yml whose default filter names other suites than the list does."""
    root = tmp_path / "series"
    workflows = root / "platform" / "ci" / "src" / ".github" / "workflows"
    workflows.mkdir(parents=True)
    (workflows / "release.yml").write_text("on:\n  workflow_dispatch:\n    inputs:\n      gtest_filter:\n        default: 'StealthOnlyInTheWorkflow.*'\n", encoding="utf-8")
    (root / "tools").mkdir()
    put(root, [{"suite": s, "windows_only": False, "linux_only": False} for s in suites])
    return root


def test_the_shared_reader_takes_the_suites_from_the_list(tmp_path):
    root = listed_series(tmp_path)
    assert hc.gtest_suites(root) == {"StealthA", "StealthB"}
    (root / gtest_list.FILE).unlink()
    assert hc.gtest_suites(root) is None
    (root / gtest_list.FILE).write_text("not json", encoding="utf-8")
    assert hc.gtest_suites(root) is None


def test_rule_t3_reads_the_list_and_not_the_filter_of_the_workflow(tmp_path):
    rounds = hl._Rounds(listed_series(tmp_path))
    assert rounds.runs("gtest:StealthA.Any") is True and rounds.runs("gtest:StealthB.Other") is True
    assert rounds.runs("gtest:StealthOnlyInTheWorkflow.One") is False and rounds.runs("gtest:StealthC.One") is False
    (tmp_path / "series" / gtest_list.FILE).unlink()
    assert hl._Rounds(tmp_path / "series").runs("gtest:StealthA.Any") is None, "no list: not judged"


def gtest_project(tmp_path, text, suites=("StealthA",)):
    root = listed_series(tmp_path, suites)
    head = {"dom/test/TestA.cpp": text, "dom/Other.cpp": "int o;\n"}
    return pb.Project(pb.MemTree({"dom/Other.cpp": "int o;\n"}), pb.MemTree(head), series=root)


def test_check_7_reads_the_list_and_not_the_filter_of_the_workflow(tmp_path):
    found = pb.check_gtest_suites(gtest_project(tmp_path, "TEST(StealthZ, One) {}\nTEST_F(StealthZ, Two) {}\nTEST_P(StealthY, One) {}\n"))
    assert [f.what.split()[2] for f in found] == ["StealthY", "StealthZ"], found
    assert all("tools/gtest-suites.json" in f.what and WRITE in f.fix for f in found)
    assert pb.check_gtest_suites(gtest_project(tmp_path / "ok", "TEST(StealthA, One) {}\n// TEST(StealthZ, One) {}\n")) == []
    assert pb.check_gtest_suites(gtest_project(tmp_path / "wf", "TEST(StealthOnlyInTheWorkflow, One) {}\n"))[0].level == "FAIL"


def test_check_7_without_a_list_is_red(tmp_path):
    project = gtest_project(tmp_path, "TEST(StealthA, One) {}\n")
    (project.series / gtest_list.FILE).unlink()
    found = pb.check_gtest_suites(project)
    assert len(found) == 1 and found[0].level == "FAIL" and WRITE in found[0].fix


def test_no_reader_parses_the_gtest_filter_of_the_workflow():
    for reader in (hl._Rounds, pb.check_gtest_suites, hc.gtest_suites):
        source = inspect.getsource(reader)
        assert "gtest_filter" not in source, reader
    assert not hasattr(pb, "default_gtest_filter") and not hasattr(hl._Rounds, "_gtest_filter")
