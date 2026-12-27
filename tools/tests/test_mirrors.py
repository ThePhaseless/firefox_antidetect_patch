"""The mirror ledger (tools/mirrors.py, prebuild check 14): a copy of Mozilla's logic in a file of ours is reread when the tag changes it.

Our engine copies a region of nsWindow::DealWithPopups into a file of ours so Linux closes a menu as Windows does. Nothing tells a port that Mozilla
changed the original, so the ledger pins each region (its text with comments blanked and whitespace collapsed) and its lines at the tag.
Each verdict shown on the input it exists for:

  * the tag as the ledger pins it, and our marker comment naming the function and the version: green;
  * one token of the region changed: red (the sha); a reflow, a trailing comment: green;
  * the function moves, or a comment line is added inside the region: the sha stays green and so does the comment;
  * a marker comment that cites line numbers (a range, `file.cpp:12`, `line 12`) is red; a date is not one;
  * an anchor gone, an anchor twice, the function gone, our marker gone, our file gone: red;
  * the negative control: a changed region whose sha was accepted is green;
  * the real ledger of the series has its shape, and prebuild runs it as check 14.

    python -m pytest -q tools/tests/test_mirrors.py
"""
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import mirrors  # noqa: E402
import prebuild as pb  # noqa: E402

MOZ = "widget/windows/Win.cpp"
OURS = "widget/StealthRollup.cpp"

TAG_CPP = """\
#include "Win.h"

// static
bool Win::Deal(HWND aWnd, UINT aMessage) {
  // a comment of Mozilla's
  switch (aMessage) {
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
      if (!Inside(popup) &&
          GetRollup(listener, &n)) {
        break;
      }
      return false;
    case WM_POINTERDOWN: {
      break;
    }
    default:
      return false;
  }
  Rollup(options);
  Done();
  return false;
}

bool Win::Other() {
  return Deal(0, 0);
}
"""

# The region lines of the fixture: from `case WM_LBUTTONDOWN:` to the `return false;` before `case WM_POINTERDOWN:`, and from `Rollup(options);`
# to the closing brace.
PRESS = "7-13"
TAIL = "20-23"

ROWS = [
    {"id": "press", "folder": "automation/input", "ours": {"file": OURS, "marker": "STEALTH-MIRROR(press)"},
     "mozilla": {"file": MOZ, "function": "bool Win::Deal(", "from": "case WM_LBUTTONDOWN:", "to": "case WM_POINTERDOWN:"},
     "lines_at_tag": "0-0", "sha": "0" * 12},
    {"id": "tail", "folder": "automation/input", "ours": {"file": OURS, "marker": "STEALTH-MIRROR(tail)"},
     "mozilla": {"file": MOZ, "function": "bool Win::Deal(", "from": "Rollup(options);", "to": None},
     "lines_at_tag": "0-0", "sha": "0" * 12},
]


def ours_cpp(press="", tail=""):
    return ("// STEALTH-MIRROR(press): the press case of Win::Deal, Win.cpp at TAG, read 2026-08-09%s\n"
            "bool StealthPress() { return true; }\n"
            "// STEALTH-MIRROR(tail)\n"
            "//   the tail of Win::Deal%s\n"
            "bool StealthTail() { return true; }\n") % (press, tail)


def pinned(tag_text=TAG_CPP):
    """The ledger rows accepted from a tag with `tag_text`."""
    return mirrors.accept(pb.MemTree({MOZ: tag_text}), ROWS)


def verdicts(tag_text=TAG_CPP, head_text=None, rows=None, head_files=None):
    rows = pinned() if rows is None else rows
    head = {OURS: ours_cpp() if head_text is None else head_text}
    head.update(head_files or {})
    return mirrors.check(pb.MemTree({MOZ: tag_text}), pb.MemTree({k: v for k, v in head.items() if v is not None}), rows, "TAG")


def test_the_fixture_ranges_are_the_ranges_the_tool_finds():
    rows = pinned()
    assert [r["lines_at_tag"] for r in rows] == [PRESS, TAIL]
    assert all(len(r["sha"]) == 12 for r in rows)


def test_green_on_the_tag_the_ledger_pins():
    assert verdicts() == []


def test_one_token_of_the_region_changed_is_red():
    changed = TAG_CPP.replace("!Inside(popup) &&", "!Inside(popup) ||")
    found = verdicts(tag_text=changed)
    assert len(found) == 1
    assert "press" in found[0] and "changed at TAG" in found[0] and "mirrors.py --accept" in found[0] and mirrors.RULE in found[0]


def test_one_token_of_the_open_ended_region_changed_is_red():
    found = verdicts(tag_text=TAG_CPP.replace("Done();", "Finish();"))
    assert len(found) == 1 and "tail" in found[0]


def test_a_token_outside_the_regions_is_green():
    assert verdicts(tag_text=TAG_CPP.replace("Deal(0, 0)", "Deal(1, 1)")) == []


def test_whitespace_and_a_trailing_comment_are_green():
    spaced = TAG_CPP.replace("if (!Inside(popup) &&", "if (!Inside(popup)   &&   // a note").replace("GetRollup(listener, &n))", "GetRollup(listener,\t&n))")
    assert spaced != TAG_CPP and verdicts(tag_text=spaced) == []


def test_a_comment_line_added_in_the_region_keeps_the_sha_and_the_verdict():
    assert verdicts(tag_text=TAG_CPP.replace("    case WM_RBUTTONDOWN:\n", "    // new\n    case WM_RBUTTONDOWN:\n")) == []


def test_the_function_moving_keeps_the_sha_and_the_verdict():
    assert verdicts(tag_text=TAG_CPP.replace("// static\n", "int a;\n" * 50 + "// static\n")) == []
    declared = TAG_CPP.replace("bool Win::Deal(HWND aWnd, UINT aMessage) {", "bool Win::Deal(HWND aWnd, UINT aMessage);\n\nbool Win::Deal(HWND aWnd,\n                UINT aMessage) {")
    found = verdicts(tag_text=declared)
    assert not any("is not in the file" in f for f in found)


@pytest.mark.parametrize("cited", [", lines 7-13 of the tag", " (7-13)", " (Win.cpp:7)", " at line 7"])
def test_a_marker_comment_that_cites_line_numbers_is_red(cited):
    found = verdicts(head_text=ours_cpp(press=cited))
    assert len(found) == 1 and "cites line numbers" in found[0] and "STEALTH-MIRROR(press)" in found[0] and OURS in found[0] and mirrors.RULE in found[0]


def test_line_numbers_on_a_continuation_line_of_the_marker_comment_are_red():
    found = verdicts(head_text=ours_cpp(tail=", Win.cpp:20-23"))
    assert len(found) == 1 and "STEALTH-MIRROR(tail)" in found[0]


def test_every_comment_of_a_marker_is_read():
    again = ours_cpp() + "// STEALTH-MIRROR(press): lines 7-13\n"
    found = verdicts(head_text=again)
    assert len(found) == 1 and "cites line numbers" in found[0]


def test_numbers_in_code_after_the_comment_are_not_a_citation():
    assert verdicts(head_text=ours_cpp() + "int x = 9-9;\n") == []


WHOLE = {"id": "whole", "folder": "automation/input", "ours": {"files": [OURS, "widget/StealthOther.cpp"], "marker": "STEALTH-MIRROR(whole)"},
         "mozilla": {"file": MOZ, "function": "bool Win::Deal(", "from": None, "to": None}, "lines_at_tag": "0-0", "sha": "0" * 12}
OTHER = "widget/StealthOther.cpp"


def test_a_region_without_anchors_is_the_whole_function_and_may_be_held_by_two_files():
    rows = mirrors.accept(pb.MemTree({MOZ: TAG_CPP}), [WHOLE])
    assert rows[0]["lines_at_tag"] == "4-23"
    both = {OURS: "// STEALTH-MIRROR(whole): all of Win::Deal\n", OTHER: "// STEALTH-MIRROR(whole): all of Win::Deal\n"}
    tag, head = pb.MemTree({MOZ: TAG_CPP}), pb.MemTree(both)
    assert mirrors.check(tag, head, rows, "TAG") == []
    stale = pb.MemTree({**both, OTHER: "// STEALTH-MIRROR(whole): lines 4-22 of the tag\n"})
    found = mirrors.check(tag, stale, rows, "TAG")
    assert len(found) == 1 and OTHER in found[0] and "cites line numbers" in found[0]
    lost = pb.MemTree({OURS: both[OURS]})
    found = mirrors.check(tag, lost, rows, "TAG")
    assert len(found) == 1 and OTHER in found[0] and "no such file" in found[0]
    changed = TAG_CPP.replace("Done();", "Finish();")
    assert len(mirrors.check(pb.MemTree({MOZ: changed}), head, rows, "TAG")) == 1


def test_the_marker_missing_from_our_file_is_red():
    found = verdicts(head_text=ours_cpp().replace("STEALTH-MIRROR(press)", "STEALTH-MIRROR(pressed)"))
    assert len(found) == 1 and "STEALTH-MIRROR(press) is missing" in found[0] and OURS in found[0]


def test_our_file_missing_is_red():
    found = verdicts(head_files={OURS: None})
    assert len(found) == 2 and all("no such file" in f for f in found)


def test_negative_control_a_changed_region_with_its_sha_accepted_is_green():
    changed = TAG_CPP.replace("!Inside(popup) &&", "!Inside(popup) ||")
    assert verdicts(tag_text=changed) != []
    assert verdicts(tag_text=changed, rows=pinned(changed)) == []


def test_accept_writes_the_sha_and_the_lines_and_nothing_else():
    old, new = pinned(), pinned(TAG_CPP.replace("Done();", "Finish();"))
    assert [r["sha"] for r in old][0] == [r["sha"] for r in new][0] and old[1]["sha"] != new[1]["sha"]
    assert {k: v for k, v in new[1].items() if k not in ("sha", "lines_at_tag")} == {k: v for k, v in ROWS[1].items() if k not in ("sha", "lines_at_tag")}


def test_accept_stops_on_a_region_it_cannot_find():
    with pytest.raises(SystemExit) as e:
        mirrors.accept(pb.MemTree({MOZ: TAG_CPP.replace("case WM_POINTERDOWN: {", "")}), ROWS)
    assert "is not in" in str(e.value) and mirrors.RULE in str(e.value)


# ---------------------------------------------------------------------------------------------------------------- a JS region
JS_MOZ = "toolkit/actors/Sel.sys.mjs"
JS_TAG = """\
export class Sel {
  _create() {
    let popup = make();
    if (AppConstants.platform == "win") {
      popup.setAttribute("consumeoutsideclicks", "false");
      popup.setAttribute("ignorekeys", "shortcuts");
    } else if (Helper.disableMacNativeMenu()) {
      popup.toggleAttribute("nonnative", true);
    }
    return popup;
  }
}
"""
JS_ROW = {"id": "sel-windows", "folder": "automation/input", "ours": {"file": "toolkit/actors/StealthSel.sys.mjs", "marker": "STEALTH-MIRROR(sel-windows)"},
          "mozilla": {"file": JS_MOZ, "function": "_create(", "from": 'if (AppConstants.platform == "win") {', "to": "} else if (Helper.disableMacNativeMenu())"},
          "lines_at_tag": "0-0", "sha": "0" * 12}


def test_a_javascript_method_region():
    rows = mirrors.accept(pb.MemTree({JS_MOZ: JS_TAG}), [JS_ROW])
    assert rows[0]["lines_at_tag"] == "4-6"
    head = {"toolkit/actors/StealthSel.sys.mjs": "// STEALTH-MIRROR(sel-windows): the popup of Sel._create on Windows\n"}
    assert mirrors.check(pb.MemTree({JS_MOZ: JS_TAG}), pb.MemTree(head), rows, "TAG") == []
    changed = JS_TAG.replace('"shortcuts"', '"true"')
    assert len(mirrors.check(pb.MemTree({JS_MOZ: changed}), pb.MemTree(head), rows, "TAG")) == 1


# ---------------------------------------------------------------------------------------------------------------- the ledger and prebuild
def test_the_ledger_of_the_series_has_its_shape():
    rows = mirrors.load_ledger()
    assert rows and len({r["id"] for r in rows}) == len(rows)
    for r in rows:
        assert r["ours"]["marker"] == "STEALTH-MIRROR(%s)" % r["id"]


@pytest.mark.parametrize("edit, words", [
    (lambda r: r.update(sha="xyz"), "sha is 12 hex digits"),
    (lambda r: r["ours"].update(marker="STEALTH-MIRROR(other)"), "the marker STEALTH-MIRROR("),
    (lambda r: r.update(folder="nowhere/none"), "is not a folder of the series"),
    (lambda r: r["mozilla"].pop("to"), "mozilla needs file, function, from and to"),
])
def test_a_ledger_row_of_the_wrong_shape_is_refused(tmp_path, edit, words):
    (tmp_path / "automation" / "input").mkdir(parents=True)
    (tmp_path / "tools").mkdir()
    row = json.loads(json.dumps(pinned()[0]))
    edit(row)
    (tmp_path / mirrors.LEDGER_FILE).write_text(json.dumps([row]), encoding="utf-8")
    with pytest.raises(SystemExit) as e:
        mirrors.load_ledger(tmp_path)
    assert words in str(e.value) and mirrors.RULE in str(e.value)


def _series(tmp_path):
    (tmp_path / "automation" / "input").mkdir(parents=True)
    (tmp_path / "tools").mkdir()
    (tmp_path / mirrors.LEDGER_FILE).write_text(json.dumps(pinned()), encoding="utf-8")
    return tmp_path


def test_prebuild_check_13_is_red_on_a_changed_region_and_green_on_the_pinned_one(tmp_path):
    series = _series(tmp_path)
    head = {MOZ: TAG_CPP, OURS: ours_cpp()}
    green = pb.run(pb.Project(pb.MemTree({MOZ: TAG_CPP}, "TAG"), pb.MemTree(head), series=series, hooks_entries=[]), checks=(14,))
    assert green["findings"] == []
    red = pb.run(pb.Project(pb.MemTree({MOZ: TAG_CPP.replace("Done();", "Finish();")}, "TAG"), pb.MemTree(head), series=series, hooks_entries=[]), checks=(14,))
    assert [f.check for f in red["findings"]] == [14] and red["findings"][0].level == pb.FAIL
    assert "tail" in red["findings"][0].line() and "Rule: docs/decisions/" in red["findings"][0].line()


def test_prebuild_runs_check_13_by_default():
    import inspect
    assert 14 in inspect.signature(pb.run).parameters["checks"].default
    assert pb.CHECK_NAMES[14]


# ---------------------------------------------------------------------------------------------------- `through`, `to_close` and markers with no row
TWO = """\
bool Win::First() {
  return a();
}

bool Win::Second() {
  for (int i = 0; i < 3; ++i) {
    if (b(i)) {
      c(i);
    }
  }
  return true;
}
"""


def _row(mozilla):
    return {"id": "two", "folder": "automation/input", "ours": {"file": OURS, "marker": "STEALTH-MIRROR(two)"}, "mozilla": {"file": MOZ, **mozilla},
            "lines_at_tag": "0-0", "sha": "0" * 12}


def test_through_ends_the_region_at_the_closing_brace_of_a_later_function():
    rows = mirrors.accept(pb.MemTree({MOZ: TWO}), [_row({"function": "bool Win::First(", "from": None, "to": None, "through": "bool Win::Second("})])
    assert rows[0]["lines_at_tag"] == "1-12"
    changed = TWO.replace("return true;", "return false;")
    assert mirrors.accept(pb.MemTree({MOZ: changed}), rows)[0]["sha"] != rows[0]["sha"]


def test_to_close_ends_the_region_before_the_closing_brace_of_the_block_of_from():
    rows = mirrors.accept(pb.MemTree({MOZ: TWO}), [_row({"function": "bool Win::Second(", "from": "for (int i = 0;", "to": None, "to_close": True})])
    assert rows[0]["lines_at_tag"] == "6-9"


def test_a_marker_with_no_row_is_red_in_a_source_file_and_in_a_hooks_patch(tmp_path):
    series = _series(tmp_path)
    src = series / "automation" / "input" / "src" / "widget"
    src.mkdir(parents=True)
    (src / "StealthRollup.cpp").write_text("// STEALTH-MIRROR(press): 7-13\n// STEALTH-MIRROR(lost)\n", encoding="utf-8")
    (series / "automation" / "input" / "hooks.patch").write_text("+++ b/x.cpp\n+  // STEALTH-MIRROR(gone)\n   // STEALTH-MIRROR(of-mozilla-context)\n", encoding="utf-8")
    found = mirrors.unledgered(series, ["automation/input"])
    assert len(found) == 2
    assert any("STEALTH-MIRROR(gone)" in f and "hooks.patch:2" in f for f in found)
    assert any("STEALTH-MIRROR(lost)" in f and "StealthRollup.cpp:2" in f and mirrors.RULE in f for f in found)


def test_check_reads_the_markers_of_the_series(monkeypatch, capsys):
    import engine
    monkeypatch.setattr(mirrors, "unledgered", lambda root, folders, rows=None: ["FAIL the marker has no row"])
    assert engine.check() == 1
    assert "FAIL the marker has no row" in capsys.readouterr().out


def test_every_marker_of_the_series_has_a_row():
    import engine
    assert mirrors.unledgered(mirrors.ROOT, engine.series_folders()) == []


CONSTRUCTOR = """Win::Win(int aA, int aB)
    : mA(aA),
      mB(std::max(aB, 0)) {
  Start();
}

void Win::Run(int aA) const {
  Start();
}

Win::Kind Win::Of(int aA) {
  return Kind::None;
}
"""


@pytest.mark.parametrize("function,lines", [("Win::Win(", "1-5"), ("void Win::Run(", "7-9"), ("Win::Kind Win::Of(", "11-13")])
def test_a_constructor_is_found_past_its_initializer_list(function, lines):
    rows = mirrors.accept(pb.MemTree({MOZ: CONSTRUCTOR}), [_row({"function": function, "from": None, "to": None})])
    assert rows[0]["lines_at_tag"] == lines


def test_a_qualified_name_after_a_call_is_not_an_initializer_list():
    text = "int x = Win::Run(1)\n    ::kValue + sizeof(int) {\n};\n"
    assert mirrors.find_region(MOZ, text, {"function": "int x = Win::Run(", "from": None, "to": None}).what


def test_a_ternary_inside_a_condition_is_not_a_definition_with_an_initializer_list():
    text = "void g() {\n  if (c ?\n      Foo(a) : bar(b)) {\n    X();\n  }\n}\n\nvoid\nFoo(int a) {\n}\n"
    rows = mirrors.accept(pb.MemTree({MOZ: text}), [_row({"function": "Foo(", "from": None, "to": None})])
    assert rows[0]["lines_at_tag"] == "9-10"


# ------------------------------------------------------------------------------------------------ a data row: the prefs of a data file
DATA_MOZ = "modules/libpref/init/all.js"
DATA_OURS = "modules/libpref/init/StealthPrefs.js"
DATA_TAG = """\
// The default fonts.
pref("font.name.serif.ar", "");
pref("font.size.ar", 16);
pref("other.thing", 1);
// The end of the default fonts.

#ifdef XP_WIN
// The fonts of Windows.
  pref("font.name.serif.ar", "Times New Roman");
// The end of the fonts of Windows.
#endif

// The Linux block.
  pref("font.name.serif.ar", "serif");
  pref("font.name.emoji", "Noto");
// The end of the Linux block.
"""
DATA_COPY = """\
// Generated by scripts/gen.py.
// STEALTH-MIRROR(win-prefs): the font prefs of a Windows build.
pref("font.name.serif.ar", "Times New Roman");
pref("font.size.ar", 16);
pref("font.name.emoji", "");
"""
DATA_ROW = {"id": "win-prefs", "folder": "automation/input",
            "ours": {"file": DATA_OURS, "marker": "STEALTH-MIRROR(win-prefs)", "regenerate": "python -I scripts/gen.py <retail> <tree>"},
            "mozilla": {"file": DATA_MOZ, "data": [{"from": "// The default fonts.", "to": "// The end of the default fonts."},
                                                   {"from": "// The fonts of Windows.", "to": "// The end of the fonts of Windows."}],
                        "linux": {"from": "// The Linux block.", "to": "// The end of the Linux block."}, "prefs": ["font.name.", "font.size."]},
            "lines_at_tag": "0-0", "sha": "0" * 12}


def data_verdicts(tag_text=DATA_TAG, copy=DATA_COPY):
    rows = mirrors.accept(pb.MemTree({DATA_MOZ: DATA_TAG}), [DATA_ROW])
    return mirrors.check(pb.MemTree({DATA_MOZ: tag_text}), pb.MemTree({DATA_OURS: copy}), rows, "TAG")


def test_a_data_row_pins_its_regions_and_the_last_value_of_a_pref_wins():
    assert mirrors.accept(pb.MemTree({DATA_MOZ: DATA_TAG}), [DATA_ROW])[0]["lines_at_tag"] == "1-4,8-9"
    assert data_verdicts() == []


def test_a_changed_data_region_is_red_and_names_the_pref_and_the_command():
    found = data_verdicts(tag_text=DATA_TAG.replace('pref("font.size.ar", 16);', 'pref("font.size.ar", 17);'))
    assert len(found) == 2 and "the data we copy changed at TAG" in found[0]
    assert "different: font.size.ar is 16, the tag has 17" in found[1]
    assert all("python -I scripts/gen.py <retail> <tree>" in f and mirrors.RULE in f for f in found)


@pytest.mark.parametrize("edit, words", [
    (lambda t: t.replace("// The end of the fonts of Windows.\n", ""), "is not in the file"),
    (lambda t: t + "// The default fonts.\n", "is 2 times in the file"),
])
def test_an_anchor_of_a_data_region_gone_or_twice_is_red(edit, words):
    found = data_verdicts(tag_text=edit(DATA_TAG))
    assert len(found) == 1 and words in found[0] and "cannot be found in TAG" in found[0]


@pytest.mark.parametrize("edit, words", [
    (lambda c: c.replace('"Times New Roman"', '"Arial"'), 'different: font.name.serif.ar is "Arial", the tag has "Times New Roman"'),
    (lambda c: c.replace('pref("font.size.ar", 16);\n', ""), "missing: font.size.ar"),
    (lambda c: c.replace('pref("font.name.emoji", "");\n', ""), "missing: font.name.emoji"),
    (lambda c: c + 'pref("font.name.serif.el", "Arial");\n', "new: font.name.serif.el"),
])
def test_a_pref_of_the_copy_that_says_otherwise_than_the_tag_is_red(edit, words):
    found = data_verdicts(copy=edit(DATA_COPY))
    assert len(found) == 1 and words in found[0] and DATA_OURS in found[0]


def test_a_data_row_without_its_command_is_refused(tmp_path):
    (tmp_path / "automation" / "input").mkdir(parents=True)
    (tmp_path / "tools").mkdir()
    row = json.loads(json.dumps(mirrors.accept(pb.MemTree({DATA_MOZ: DATA_TAG}), [DATA_ROW])[0]))
    del row["ours"]["regenerate"]
    (tmp_path / mirrors.LEDGER_FILE).write_text(json.dumps([row]), encoding="utf-8")
    with pytest.raises(SystemExit) as e:
        mirrors.load_ledger(tmp_path)
    assert "a data row needs" in str(e.value)


def test_check_19_takes_every_region_of_a_data_row_as_pinned():
    import copy_blocks
    row = mirrors.accept(pb.MemTree({DATA_MOZ: DATA_TAG}), [DATA_ROW])[0]
    ours = "automation/input/src/" + DATA_OURS
    assert [copy_blocks.pinned([row], ours, DATA_MOZ, line) for line in (2, 9, 6)] == [True, True, False]
