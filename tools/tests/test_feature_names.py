"""A FEATURE.md names only what the series carries (tools/feature_names.py, run by `engine.py check`).

The documents are edited by hand: after a rename in the source they kept naming functions and files that were gone, and a port reads
them as the map of what to redo.
"""
import sys
from pathlib import Path

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
import feature_names  # noqa: E402

ROOT = TOOLS.parent
FOLDER = "fingerprint/x/y"


def series(tmp_path, doc):
    folder = tmp_path / FOLDER
    (folder / "src" / "widget").mkdir(parents=True)
    (folder / "src" / "widget" / "StealthThing.cpp").write_text("void StealthDoThing() {}\n", encoding="utf-8")
    (folder / "hooks.patch").write_text("--- a/widget/nsScreen.cpp\n+++ b/widget/nsScreen.cpp\n@@ -1 +1,2 @@\n+  StealthHookedCall();\n", encoding="utf-8")
    (folder / "FEATURE.md").write_text(doc, encoding="utf-8")
    found = [str(f) for f in feature_names.problems(tmp_path, [FOLDER])]
    return [f.split(": ")[0] for f in found], found


def test_a_symbol_and_a_file_that_are_gone_are_red_with_their_line(tmp_path):
    where, found = series(tmp_path, "one\n`StealthGone()` and `widget/headless/StealthGone.{h,cpp}`\n")
    assert where == ["FAIL %s/FEATURE.md:2" % FOLDER] * 3
    assert "`StealthGone`" in found[0] and "`widget/headless/StealthGone.h`" in found[1]


def test_what_the_series_carries_is_not_red(tmp_path):
    doc = ("`StealthDoThing()` `StealthHookedCall` `widget/StealthThing.cpp` `mozilla/widget/StealthThing.cpp` `StealthThing` "
           "`widget/nsScreen.cpp` `nsMozillaOnly.h` `nsIWidget::Show` `zoom.stealth.*` `Stealth*` `STEALTH-HOOK(a/b)` outside: StealthGone\n")
    assert series(tmp_path, doc)[1] == []


def test_a_file_of_ours_named_at_the_wrong_place_is_red(tmp_path):
    assert len(series(tmp_path, "`gfx/StealthThing.cpp`\n")[1]) == 1


def test_every_feature_document_of_the_series_names_what_it_carries():
    assert feature_names.problems(ROOT, engine.series_folders()) == []


def test_check_reads_the_feature_documents(monkeypatch, capsys):
    monkeypatch.setattr(feature_names, "problems", lambda root, folders: ["FAIL planted/FEATURE.md:1: a planted name"])
    assert engine.check() == 1
    assert "planted/FEATURE.md" in capsys.readouterr().out


def test_a_name_of_ours_that_does_not_start_with_stealth_is_red(tmp_path):
    """canvas text metrics and fonts metrics, after the source dropped their override: the free function and the member it called.
    The member starts with Get, and a check that reads only the words that start with `Stealth` passes over it."""
    found = series(tmp_path, "`StealthHostIndepTextMetrics`\n`bool GetStealthHostIndepVMetrics(gfxFloat&)`\n")[1]
    assert len(found) == 2
    assert "`StealthHostIndepTextMetrics`" in found[0] and "`GetStealthHostIndepVMetrics`" in found[1]


def test_an_unwritten_line_a_missing_document_and_a_missing_gtest_are_red(tmp_path):
    folder = tmp_path / FOLDER
    (folder / "src").mkdir(parents=True)
    (folder / "src" / "T.cpp").write_text("TEST(StealthSuite, Holds) {}\n", encoding="utf-8")
    (folder / "FEATURE.md").write_text("Test: TODO\n## Not done\nSee `KNOWN-ISSUES.md`.\n`StealthSuite.Gone` fails without it.\n"
                                       "`StealthSuite.Holds`, FEATURE.md and Cache.Entry are fine.\n", encoding="utf-8")
    found = [str(f) for f in feature_names.problems(tmp_path, [FOLDER])]
    assert [f.split(":")[1] for f in found] == ["1", "2", "3", "4"], found
    assert "KNOWN-ISSUES.md" in found[2] and "StealthSuite.Gone" in found[3], found
