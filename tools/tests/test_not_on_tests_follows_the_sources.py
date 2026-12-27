"""hook-04 (docs/decisions/hook-04-one-test-per-hook.md): NOT_ON_TESTS of gtest_run.py is what the sources of the series say, and nothing written by hand.

The named hook tests judge (tools/hook_tests_judge.py) is red for a test that no report of a leg has. A test under `#ifdef XP_WIN`, in a suite that also
has a test of both platforms, is in no report of the linux leg, and the judge excuses it only when `NOT_ON_TESTS["linux"]` of gtest_run.py lists it. The
candidate 48257879159 was red for that: StealthWebGPUInstanceEnv.TheHostsVariablesDoNotReachTheInstance, under `#ifdef XP_WIN`, was not in the table, which
was written by hand. The table is now derived: tools/gtest-suites.json (written by `python tools/engine.py gtest-list --write`, tools/gtest_list.py) says
for each suite of both platforms the tests built on Windows only (`windows_only_tests`) and on Linux only (`linux_only_tests`), from the #if of the file,
the moz.build of the series and the moz.build files above the directory (Mozilla's, read from the tree the series writes), over every test of the series.
gtest_run.py serves them as NOT_ON_TESTS = {"linux": the Windows-only tests, "win": the Linux-only tests}, read by running it
(tools/hook_tests_judge.py `load_not_on`). The linux leg is the platform `linux`, the win leg the platform `windows`.

On the series as it is:
  * `differences`: NOT_ON_TESTS is exactly the lists of tools/gtest-suites.json. A hand-written entry, or a list the table does not serve, is red.
  * `missing`: a test a HOOKS.json names that a leg does not build, in a suite the leg has (not in NOT_ON of the leg), is in NOT_ON_TESTS of that leg. Else
    the judge is red with "is in no gtest report of the <leg> leg". A named test that no TEST, TEST_F or TEST_P of the series defines, or that no
    platform builds, is red too: its platform cannot be told.
On a made-up series the derivation (`gtest_list.suites`, with a fake reader of the Firefox tree) gives the lists, and the same two functions judge them.

    python -m pytest -q tools/tests/test_not_on_tests_follows_the_sources.py
"""
import json
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import gtest_list  # noqa: E402
import hook_tests_judge  # noqa: E402
from failure import fail  # noqa: E402

ROOT = TOOLS.parent
RULE = "hook-04-one-test-per-hook"
GTEST_RUN = "platform/ci/src/scripts/ci/gtest_run.py"
PLATFORM_OF_LEG = {"linux": "linux", "win": "windows"}
LIST_OF_LEG = {"linux": "windows_only_tests", "win": "linux_only_tests"}    # the leg that lacks the tests <- the list of the tests only the other platform builds
WRITE = "python tools/engine.py gtest-list --write"


def _split(entry):
    suite, _, name = entry.partition(".")
    return suite, name


def derived_table(rows):
    """NOT_ON_TESTS as the records of tools/gtest-suites.json give it: {"linux": {"Suite.Name" of windows_only_tests}, "win": {... of linux_only_tests}}."""
    return {leg: {"%s.%s" % (row["suite"], name) for row in rows for name in row.get(key, ())} for leg, key in LIST_OF_LEG.items()}


def differences(rows, not_on_tests, where=GTEST_RUN):
    """The failures of a NOT_ON_TESTS that is not the table the records give."""
    want = derived_table(rows)
    found = []
    for leg in sorted(want):
        have = set(not_on_tests.get(leg, ()))
        for entry in sorted(have - want[leg]):
            found.append(fail(where, "NOT_ON_TESTS[%r] lists %s and no record of %s has it in %s" % (leg, entry, gtest_list.FILE, LIST_OF_LEG[leg]),
                              "do not edit the table: read it from %s (written by `%s`, which keeps in %s the tests the sources build on the other platform only)"
                              % (gtest_list.FILE, WRITE, LIST_OF_LEG[leg]), RULE))
        for entry in sorted(want[leg] - have):
            found.append(fail(where, "%s is in %s of %s and NOT_ON_TESTS[%r] does not serve it" % (entry, LIST_OF_LEG[leg], gtest_list.FILE, leg),
                              "make gtest_run.py read NOT_ON_TESTS from %s (the lists %s and %s of its records), not a table of its own"
                              % (gtest_list.FILE, *LIST_OF_LEG.values()), RULE))
    return found


def _built(built, suite, name):
    """The platforms that build `Suite.Name`, those of the suite when a CLOSED.json lists it, None when nothing of the series defines it."""
    if (suite, name) in built:
        return built[(suite, name)], (suite, name)
    if (suite, gtest_list.CLOSED_TEST) in built:
        return built[(suite, gtest_list.CLOSED_TEST)], (suite, gtest_list.CLOSED_TEST)
    return None, None


def missing(root: Path, not_on: dict, not_on_tests: dict, tree=None) -> list:
    """The failures of the named gtests that a leg does not build and that NOT_ON_TESTS of that leg does not list (and the named tests no source defines)."""
    named, _, _, found = hook_tests_judge.collect(root)
    built, defined = gtest_list.built_platforms(root, tree), gtest_list.definitions(root)
    seen = set()
    for folder, _, ref in named:
        if not ref.startswith("gtest:"):
            continue
        suite, name = _split(ref[len("gtest:"):])
        if not (suite and name) or (suite, name) in seen:
            continue
        seen.add((suite, name))
        hooks = "%s/HOOKS.json" % folder
        platforms, key = _built(built, suite, name)
        if platforms is None:
            found.append(fail(hooks, "%s names %s.%s and no TEST, TEST_F or TEST_P of the series defines it: its platform cannot be told" % (hooks, suite, name),
                              "name a test that a file under a src/ of the series or a hooks.patch defines, or add the test the hook names", RULE))
            continue
        if not platforms:
            found.append(fail(hooks, "%s names %s.%s and no platform builds it (%s)" % (hooks, suite, name, defined[key][0][3]),
                              "make the sources of the series build the test on a platform: lift the #if or the moz.build condition that keeps it out of both", RULE))
            continue
        for leg, platform in PLATFORM_OF_LEG.items():
            entry = "%s.%s" % (suite, name)
            if suite in not_on.get(leg, ()) or platform in platforms or entry in not_on_tests.get(leg, ()):
                continue
            found.append(fail(hooks, "%s is built only on %s (%s) and is in no gtest report of the %s leg: it is not in NOT_ON_TESTS[%r]"
                              % (entry, " and ".join(sorted(platforms)), defined[key][0][3], leg, leg),
                              "do not edit NOT_ON_TESTS: write %s again with `%s`, and make gtest_run.py read %s of the record of %s from it (%s)"
                              % (gtest_list.FILE, WRITE, LIST_OF_LEG[leg], suite, GTEST_RUN), RULE))
    return found


# --------------------------------------------------------------------------------------------------------------------------- the series today
def test_not_on_tests_of_gtest_run_is_what_gtest_suites_json_says():
    """Red until the export that brings the gtest_run.py reading the lists, and tools/gtest-suites.json with them."""
    rows = json.loads((ROOT / gtest_list.FILE).read_text(encoding="utf-8"))
    _, not_on_tests = hook_tests_judge.load_not_on(ROOT / GTEST_RUN)
    found = differences(rows, not_on_tests)
    assert not found, "\n".join(map(str, found))


def test_every_named_gtest_a_leg_does_not_build_is_in_not_on_tests_of_that_leg():
    not_on, not_on_tests = hook_tests_judge.load_not_on(ROOT / GTEST_RUN)
    found = missing(ROOT, not_on, not_on_tests)
    assert not found, "\n".join(map(str, found))


# --------------------------------------------------------------------------------------------------------------------------- a made-up series
def make(tmp_path, files, named=()):
    """A series with one folder: `files` maps a path under its src/ to the text of a C++ file, its HOOKS.json names `named` (gtest refs without the
    `gtest:`). Returns the root."""
    root = tmp_path / "series"
    folder = root / "fingerprint" / "a"
    for path, text in files.items():
        (folder / "src" / path).parent.mkdir(parents=True, exist_ok=True)
        (folder / "src" / path).write_text(text, encoding="utf-8")
    (folder / "HOOKS.json").write_text("[%s]" % ", ".join('{"file": "gfx/x.cpp", "test": "gtest:%s"}' % ref for ref in named), encoding="utf-8")
    (root / "SERIES").write_text("fingerprint/a\n", encoding="utf-8")
    return root


def tree_of(files):
    """A reader of a fake Firefox tree: path -> text."""
    return lambda path: files.get(path)


def table(root, tree=None):
    """What the derivation gives for the series: NOT_ON_TESTS."""
    return derived_table(gtest_list.suites(root, tree))


def suite_row(root, tree=None, suite="S"):
    return next(r for r in gtest_list.suites(root, tree) if r["suite"] == suite)


EMPTY = {"linux": set(), "win": set()}
X = "gfx/tests/gtest/TestX.cpp"
WIN_ONLY = "TEST(S, Both) {}\n#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n"
GTK_ONLY = "TEST(S, Both) {}\n#ifdef MOZ_WIDGET_GTK\nTEST(S, Name) {}\n#endif\n"
EVERYWHERE = "TEST(S, Both) {}\nTEST(S, Name) {}\n"
DEFINED_ON_BOTH = "TEST(S, Both) {}\n#if defined(XP_WIN) || (defined(XP_LINUX) && defined(__x86_64__))\nTEST(S, Name) {}\n#endif\n"


def test_a_test_under_ifdef_xp_win_in_a_suite_of_both_platforms_is_derived_as_windows_only_and_needs_a_row_for_the_linux_leg(tmp_path):
    root = make(tmp_path, {X: WIN_ONLY}, ["S.Name", "S.Both"])
    assert suite_row(root)["windows_only_tests"] == ["Name"] and "linux_only_tests" not in suite_row(root)
    assert table(root) == {"linux": {"S.Name"}, "win": set()}
    found = missing(root, {}, EMPTY)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "linux" in str(found[0]) and "NOT_ON_TESTS['linux']" in str(found[0]), found
    assert "TestX.cpp" in str(found[0]) and "fingerprint/a/HOOKS.json" in str(found[0]), found


def test_the_derived_table_makes_the_test_under_ifdef_xp_win_green(tmp_path):
    root = make(tmp_path, {X: WIN_ONLY}, ["S.Name", "S.Both"])
    assert missing(root, {}, table(root)) == [] and differences(gtest_list.suites(root), table(root)) == []


def test_a_test_under_ifdef_gtk_in_a_suite_of_both_platforms_is_derived_as_linux_only_and_needs_a_row_for_the_win_leg(tmp_path):
    root = make(tmp_path, {X: GTK_ONLY}, ["S.Name"])
    assert suite_row(root)["linux_only_tests"] == ["Name"] and "windows_only_tests" not in suite_row(root)
    assert table(root) == {"linux": set(), "win": {"S.Name"}}
    found = missing(root, {}, EMPTY)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'win'" in str(found[0]), found
    assert missing(root, {}, table(root)) == []


def test_a_test_built_on_both_platforms_by_a_compound_condition_has_no_list_and_needs_no_row(tmp_path):
    root = make(tmp_path, {X: DEFINED_ON_BOTH}, ["S.Name"])
    assert suite_row(root) == {"suite": "S", "windows_only": False, "linux_only": False}
    assert table(root) == EMPTY and missing(root, {}, table(root)) == []


def test_a_row_for_a_test_the_compound_condition_builds_on_that_leg_differs_from_the_derived_table(tmp_path):
    root = make(tmp_path, {X: DEFINED_ON_BOTH}, ["S.Name"])
    found = differences(gtest_list.suites(root), {"linux": {"S.Name"}, "win": set()})
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'linux'" in str(found[0]) and "gtest-list --write" in str(found[0]), found


def test_a_row_for_a_test_built_everywhere_differs_from_the_derived_table(tmp_path):
    root = make(tmp_path, {X: EVERYWHERE}, ["S.Name"])
    found = differences(gtest_list.suites(root), {"linux": {"S.Name"}, "win": set()})
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'linux'" in str(found[0]), found


def test_a_row_for_a_test_no_source_defines_differs_from_the_derived_table(tmp_path):
    root = make(tmp_path, {X: EVERYWHERE}, ["S.Name"])
    found = differences(gtest_list.suites(root), {"linux": {"S.Gone"}, "win": set()})
    assert len(found) == 1 and "S.Gone" in str(found[0]), found


def test_a_list_the_table_does_not_serve_differs_from_the_derived_table(tmp_path):
    root = make(tmp_path, {X: WIN_ONLY}, ["S.Name"])
    found = differences(gtest_list.suites(root), EMPTY)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "windows_only_tests" in str(found[0]), found


def test_a_suite_that_is_in_not_on_for_a_leg_needs_no_row_for_that_leg(tmp_path):
    root = make(tmp_path, {X: "#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n"}, ["S.Name"])
    assert suite_row(root) == {"suite": "S", "windows_only": True, "linux_only": False}, "a suite on one platform has no list: the suite is in NOT_ON"
    assert table(root) == EMPTY
    assert missing(root, {"linux": {"S"}}, table(root)) == []


def test_a_suite_built_on_the_linux_leg_with_no_not_on_entry_is_red_for_a_windows_only_test(tmp_path):
    root = make(tmp_path, {X: "#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n"}, ["S.Name"])
    found = missing(root, {}, table(root))
    assert len(found) == 1 and "'linux'" in str(found[0]), found


def test_a_moz_build_above_the_directory_that_builds_it_on_one_platform_makes_a_test_of_a_suite_of_both_a_list_entry(tmp_path):
    """Mozilla's moz.build files are not in the series: the derivation reads them from the tree. As StealthBranding.SandboxPolicyAllowsTheDeclaredArchive:
    security/sandbox/moz.build lists the directory under OS_ARCH == "Linux"."""
    root = make(tmp_path, {X: "TEST(S, Both) {}\n", "security/sandbox/linux/gtest/TestY.cpp": "TEST(S, Name) {}\n"}, ["S.Name"])
    tree = tree_of({"security/sandbox/moz.build": 'if CONFIG["OS_ARCH"] == "Linux":\n    TEST_DIRS += ["linux/gtest"]\n'})
    assert table(root) == EMPTY, "the series alone does not see it"
    assert suite_row(root, tree)["linux_only_tests"] == ["Name"]
    assert table(root, tree) == {"linux": set(), "win": {"S.Name"}}
    assert missing(root, {}, table(root, tree), tree) == []
    found = missing(root, {}, EMPTY, tree)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'win'" in str(found[0]), found


def test_a_moz_build_that_is_not_above_the_directory_gives_no_row(tmp_path):
    root = make(tmp_path, {X: "TEST(S, Both) {}\n", "security/sandbox/linux/gtest/TestY.cpp": "TEST(S, Name) {}\n"}, ["S.Name"])
    tree = tree_of({"widget/moz.build": 'if CONFIG["OS_ARCH"] == "Linux":\n    TEST_DIRS += ["linux/gtest"]\n'})
    assert suite_row(root, tree) == {"suite": "S", "windows_only": False, "linux_only": False}
    assert table(root, tree) == EMPTY


def test_a_named_test_no_source_defines_is_red(tmp_path):
    root = make(tmp_path, {X: EVERYWHERE}, ["S.Name", "S.Gone"])
    found = missing(root, {}, table(root))
    assert len(found) == 1 and "S.Gone" in str(found[0]) and "its platform cannot be told" in str(found[0]), found
