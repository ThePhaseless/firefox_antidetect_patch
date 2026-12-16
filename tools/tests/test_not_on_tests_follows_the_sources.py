"""hook-04 (docs/decisions/hook-04-one-test-per-hook.md): NOT_ON_TESTS of gtest_run.py says what the sources of the series say, in both directions.

The named hook tests judge (tools/hook_tests_judge.py) is red for a test that no report of a leg has. A test under `#ifdef XP_WIN`, in a suite that also
has a test of both platforms, is in no report of the linux leg, and the judge excuses it only when `NOT_ON_TESTS["linux"]` of gtest_run.py lists it. The
candidate 48257879159 was red for that: StealthWebGPUInstanceEnv.TheHostsVariablesDoNotReachTheInstance, under `#ifdef XP_WIN`, was not in the table.
The table was written by hand, so nothing said a new test needed a row. This test says it before the candidate runs.

What it reads: every `gtest:<Suite>.<Name>` a HOOKS.json names (tools/hook_tests_judge.py `collect`), the platforms that build each test from the
sources of the series (tools/gtest_list.py `built_platforms`: the #if of the file and the moz.build of the series, the formula that writes
tools/gtest-suites.json), and the two tables, read by running gtest_run.py (tools/hook_tests_judge.py `load_not_on`). The linux leg is the platform
`linux`, the win leg the platform `windows`.

Two directions:
  * `missing`: a named test that a leg does not build, in a suite the leg has (not in NOT_ON of the leg), is in NOT_ON_TESTS of that leg. Else the judge
    is red with "is in no gtest report of the <leg> leg". A named test that no TEST, TEST_F or TEST_P of the series defines, or that no platform
    builds, is red too: its platform cannot be told.
  * `stale`: every entry of NOT_ON_TESTS names a test the series defines and that the sources keep off that leg. An entry for a test that ran there
    makes the judge red ("is listed as not on the <leg> leg but ran there"), and a table that grows by habit hides a test that exists.

The exception: a moz.build of Mozilla's. The moz.build files above a directory are not in the series, so the sources alone build a test on both
platforms while the build of Mozilla leaves it out of one (SandboxPolicyAllowsTheDeclaredArchive: security/sandbox/moz.build lists the directory under
OS_ARCH == "Linux"). Such an entry stands when the comment above NOT_ON_TESTS names, in the stretch about that test, a `<dir>/moz.build` with `<dir>` the
Mozilla directory of the test's file or one above it. The stretch runs from the first mention of the test name to the first mention of the name of
another entry, or to the end of the comment. The judge stays red for an entry of a test that did run, so the comment is the proof that the build of
Mozilla keeps it out, not a way to silence the table.

    python -m pytest -q tools/tests/test_not_on_tests_follows_the_sources.py
"""
import re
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
TABLE = "NOT_ON_TESTS ="
MOZ_BUILD = re.compile(r"(?<![\w./\-])([\w.\-]+(?:/[\w.\-]+)*)/moz\.build\b")


def _split(entry):
    suite, _, name = entry.partition(".")
    return suite, name


def _where(root, path):
    try:
        return Path(path).resolve().relative_to(Path(root).resolve()).as_posix()
    except ValueError:
        return Path(path).as_posix()


def _built(built, suite, name):
    """The platforms that build `Suite.Name`, those of the suite when a CLOSED.json lists it, None when nothing of the series defines it."""
    if (suite, name) in built:
        return built[(suite, name)], (suite, name)
    if (suite, gtest_list.CLOSED_TEST) in built:
        return built[(suite, gtest_list.CLOSED_TEST)], (suite, gtest_list.CLOSED_TEST)
    return None, None


def missing(root: Path, gtest_run: Path) -> list:
    """The failures of the named gtests that a leg does not build and that NOT_ON_TESTS of that leg does not list."""
    not_on, not_on_tests = hook_tests_judge.load_not_on(gtest_run)
    named, _, _, found = hook_tests_judge.collect(root)
    built, defined = gtest_list.built_platforms(root), gtest_list.definitions(root)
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
                              "add \"%s\" to NOT_ON_TESTS[%r] in scripts/ci/gtest_run.py of the Firefox source (exported as %s), with its platform condition in the comment above the table"
                              % (entry, leg, GTEST_RUN), RULE))
    return found


def _comment(text):
    """The comment above `NOT_ON_TESTS =`: its consecutive `#` lines, without the `#`, joined with spaces."""
    lines = text.splitlines()
    at = next((i for i, line in enumerate(lines) if line.startswith(TABLE)), None)
    if at is None:
        return ""
    above = []
    for line in reversed(lines[:at]):
        if not line.startswith("#"):
            break
        above.append(line[1:].strip())
    return " ".join(reversed(above))


def _word(name):
    return re.compile(r"(?<![\w])%s(?![\w])" % re.escape(name))


def _stretch(comment, name, others):
    """The part of `comment` about the entry `name`: from its first mention to the first mention of another entry after it, or to the end."""
    first = _word(name).search(comment)
    if not first:
        return ""
    end = len(comment)
    for other in others:
        again = _word(other).search(comment, first.end())
        if again:
            end = min(end, again.start())
    return comment[first.start():end]


def _justified(stretch, directory):
    return any(directory == d or directory.startswith(d + "/") for d in MOZ_BUILD.findall(stretch))


def stale(root: Path, gtest_run: Path) -> list:
    """The failures of the entries of NOT_ON_TESTS that no source keeps off their leg, or that name no test the series defines."""
    _, not_on_tests = hook_tests_judge.load_not_on(gtest_run)
    comment = _comment(Path(gtest_run).read_text(encoding="utf-8"))
    built, defined = gtest_list.built_platforms(root), gtest_list.definitions(root)
    names = {_split(e)[1] for entries in not_on_tests.values() for e in entries}
    found, where = [], _where(root, gtest_run)
    for leg, entries in sorted(not_on_tests.items()):
        platform = PLATFORM_OF_LEG.get(leg)
        for entry in sorted(entries):
            suite, name = _split(entry)
            platforms, key = _built(built, suite, name)
            if platforms is None:
                found.append(fail(where, "NOT_ON_TESTS[%r] lists %s and no TEST, TEST_F or TEST_P of the series defines it" % (leg, entry),
                                  "delete \"%s\" from NOT_ON_TESTS[%r] in scripts/ci/gtest_run.py of the Firefox source, or write the entry as the test is named" % (entry, leg), RULE))
                continue
            if platform not in platforms:
                continue
            places = [p for p in defined[key] if platform in p[1]] or defined[key]
            stretch = _stretch(comment, name, sorted(names - {name}))
            if all(_justified(stretch, p[2]) for p in places):
                continue
            found.append(fail(where, "NOT_ON_TESTS[%r] lists %s, and neither an #if around the TEST in %s nor a moz.build of the series keeps it off the %s leg"
                              % (leg, entry, places[0][3], leg),
                              "delete \"%s\" from NOT_ON_TESTS[%r] in scripts/ci/gtest_run.py of the Firefox source if the test is built there, or name in the comment above the table "
                              "the moz.build of a directory above %s that leaves it out" % (entry, leg, places[0][2] or "the file"), RULE))
    return found


# --------------------------------------------------------------------------------------------------------------------------- the series today
def test_every_named_gtest_a_leg_does_not_build_is_in_not_on_tests_of_that_leg():
    found = missing(ROOT, ROOT / GTEST_RUN)
    assert not found, "\n".join(map(str, found))


def test_every_entry_of_not_on_tests_is_kept_off_its_leg_by_its_source():
    found = stale(ROOT, ROOT / GTEST_RUN)
    assert not found, "\n".join(map(str, found))


# --------------------------------------------------------------------------------------------------------------------------- a made-up series
def make(tmp_path, cpp, named, not_on=None, not_on_tests=None, comment=()):
    """A series with one folder: src/gfx/tests/gtest/TestX.cpp holds `cpp`, its HOOKS.json names `named` (gtest refs without the `gtest:`), and
    gtest_run.py has the two tables and, above NOT_ON_TESTS, the lines of `comment`. Returns (root, path of gtest_run.py)."""
    root = tmp_path / "series"
    folder = root / "fingerprint" / "a"
    source = folder / "src" / "gfx" / "tests" / "gtest" / "TestX.cpp"
    source.parent.mkdir(parents=True)
    source.write_text(cpp, encoding="utf-8")
    (folder / "HOOKS.json").write_text(
        "[%s]" % ", ".join('{"file": "gfx/x.cpp", "test": "gtest:%s"}' % ref for ref in named), encoding="utf-8")
    (root / "SERIES").write_text("fingerprint/a\n", encoding="utf-8")
    run = root / GTEST_RUN
    run.parent.mkdir(parents=True)
    tables = {"linux": sorted((not_on_tests or {}).get("linux", ())), "win": sorted((not_on_tests or {}).get("win", ()))}
    suites = {"linux": sorted((not_on or {}).get("linux", ())), "win": sorted((not_on or {}).get("win", ()))}
    run.write_text("NOT_ON = %r\n%s%s %r\n" % (suites, "".join("# %s\n" % line for line in comment), TABLE, tables), encoding="utf-8")
    return root, run


WIN_ONLY = "TEST(S, Both) {}\n#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n"
GTK_ONLY = "TEST(S, Both) {}\n#ifdef MOZ_WIDGET_GTK\nTEST(S, Name) {}\n#endif\n"
EVERYWHERE = "TEST(S, Both) {}\nTEST(S, Name) {}\n"


def test_a_test_under_ifdef_xp_win_in_a_suite_of_both_platforms_needs_a_row_for_the_linux_leg(tmp_path):
    root, run = make(tmp_path, WIN_ONLY, ["S.Name", "S.Both"])
    found = missing(root, run)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "linux" in str(found[0]) and "NOT_ON_TESTS['linux']" in str(found[0]), found
    assert "TestX.cpp" in str(found[0]) and "fingerprint/a/HOOKS.json" in str(found[0]), found


def test_the_row_for_the_linux_leg_makes_the_test_under_ifdef_xp_win_green(tmp_path):
    root, run = make(tmp_path, WIN_ONLY, ["S.Name", "S.Both"], not_on_tests={"linux": ["S.Name"]})
    assert missing(root, run) == [] and stale(root, run) == []


def test_a_test_under_ifdef_gtk_needs_a_row_for_the_win_leg(tmp_path):
    root, run = make(tmp_path, GTK_ONLY, ["S.Name"])
    found = missing(root, run)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'win'" in str(found[0]), found


def test_the_row_for_the_win_leg_makes_the_test_under_ifdef_gtk_green(tmp_path):
    root, run = make(tmp_path, GTK_ONLY, ["S.Name"], not_on_tests={"win": ["S.Name"]})
    assert missing(root, run) == [] and stale(root, run) == []


DEFINED_ON_BOTH = "TEST(S, Both) {}\n#if defined(XP_WIN) || (defined(XP_LINUX) && defined(__x86_64__))\nTEST(S, Name) {}\n#endif\n"


def test_a_test_built_on_both_platforms_by_a_compound_condition_needs_no_row(tmp_path):
    root, run = make(tmp_path, DEFINED_ON_BOTH, ["S.Name"])
    assert missing(root, run) == [] and stale(root, run) == []


def test_a_row_for_a_test_the_compound_condition_builds_on_that_leg_is_stale(tmp_path):
    root, run = make(tmp_path, DEFINED_ON_BOTH, ["S.Name"], not_on_tests={"linux": ["S.Name"]})
    found = stale(root, run)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "'linux'" in str(found[0]), found


def test_a_suite_that_is_in_not_on_for_a_leg_needs_no_row_for_that_leg(tmp_path):
    root, run = make(tmp_path, "#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n", ["S.Name"], not_on={"linux": ["S"]})
    assert missing(root, run) == []


def test_a_suite_built_on_the_linux_leg_with_no_not_on_entry_is_red_for_a_windows_only_test(tmp_path):
    root, run = make(tmp_path, "#ifdef XP_WIN\nTEST(S, Name) {}\n#endif\n", ["S.Name"])
    found = missing(root, run)
    assert len(found) == 1 and "'linux'" in str(found[0]), found


def test_a_row_for_a_test_built_everywhere_is_stale_with_no_comment(tmp_path):
    root, run = make(tmp_path, EVERYWHERE, ["S.Name"], not_on_tests={"linux": ["S.Name"]})
    found = stale(root, run)
    assert len(found) == 1 and "S.Name" in str(found[0]) and "TestX.cpp" in str(found[0]) and "moz.build" in str(found[0]), found


def test_a_row_for_a_test_built_everywhere_stands_when_the_comment_names_a_moz_build_above_its_directory(tmp_path):
    root, run = make(tmp_path, EVERYWHERE, ["S.Name"], not_on_tests={"linux": ["S.Name"]},
                     comment=["Name is left out of the linux build by gfx/moz.build, which lists gfx/tests under a Windows condition."])
    assert stale(root, run) == []


def test_a_moz_build_of_a_directory_that_is_not_above_the_test_does_not_justify_the_row(tmp_path):
    root, run = make(tmp_path, EVERYWHERE, ["S.Name"], not_on_tests={"linux": ["S.Name"]},
                     comment=["Name is left out of the linux build by widget/moz.build."])
    found = stale(root, run)
    assert len(found) == 1 and "S.Name" in str(found[0]), found


def test_the_moz_build_must_be_in_the_stretch_of_the_entry_it_justifies(tmp_path):
    root, run = make(tmp_path, "TEST(S, A) {}\nTEST(S, B) {}\n", ["S.A", "S.B"], not_on_tests={"linux": ["S.A", "S.B"]},
                     comment=["A is under an #if, B is left out by gfx/moz.build."])
    found = stale(root, run)
    assert len(found) == 1 and "S.A" in str(found[0]) and "S.B" not in str(found[0]), found


def test_a_row_for_a_test_no_source_defines_is_stale(tmp_path):
    root, run = make(tmp_path, EVERYWHERE, ["S.Name"], not_on_tests={"linux": ["S.Gone"]})
    found = stale(root, run)
    assert len(found) == 1 and "S.Gone" in str(found[0]) and "defines it" in str(found[0]), found


def test_a_named_test_no_source_defines_is_red(tmp_path):
    root, run = make(tmp_path, EVERYWHERE, ["S.Name", "S.Gone"])
    found = missing(root, run)
    assert len(found) == 1 and "S.Gone" in str(found[0]) and "its platform cannot be told" in str(found[0]), found
