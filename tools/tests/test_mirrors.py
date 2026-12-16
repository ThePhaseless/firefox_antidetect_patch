"""The mirror ledger (tools/mirrors.py, prebuild check 14): a copy of Mozilla's logic in a file of ours is reread when the tag changes it.

Our engine copies a region of nsWindow::DealWithPopups into a file of ours so Linux closes a menu as Windows does. Nothing tells a port that Mozilla
changed the original, so the ledger pins each region (its text with comments blanked and whitespace collapsed) and the lines our comment cites.
Each verdict shown on the input it exists for:

  * the tag as the ledger pins it, and our marker citing its lines: green;
  * one token of the region changed: red (the sha); a reflow, a trailing comment: green;
  * the function moves 50 lines: the sha stays green, the cited range is red; a comment line added inside the region moves the end: red too;
  * an anchor gone, an anchor twice, the function gone, our marker gone, our file gone: red;
  * the negative control: a changed region whose sha was accepted (and whose comment cites the new lines) is green;
  * the real ledger of the series has its shape, and prebuild runs it as check 13.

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


def ours_cpp(press=PRESS, tail=TAIL):
    return ("// STEALTH-MIRROR(press): the press case, lines %s of the tag\n"
            "bool StealthPress() { return true; }\n"
            "// STEALTH-MIRROR(tail)\n"
            "//   lines %s of the tag\n"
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


def test_a_comment_line_added_in_the_region_keeps_the_sha_and_moves_the_range():
    found = verdicts(tag_text=TAG_CPP.replace("    case WM_RBUTTONDOWN:\n", "    // new\n    case WM_RBUTTONDOWN:\n"))
    assert len(found) >= 1 and all("cites" in f and "changed at" not in f for f in found)


def test_the_function_moving_keeps_the_sha_and_turns_the_cited_range_red():
    moved = TAG_CPP.replace("// static\n", "int a;\n" * 50 + "// static\n")
    found = verdicts(tag_text=moved)
    assert len(found) == 2 and all("changed at" not in f for f in found)
    assert "cites lines 7-13" in found[0] and "57-63" in found[0] and OURS in found[0]
    assert "write 57-63" in found[0]


def test_the_moved_function_is_green_once_the_comment_cites_the_new_lines():
    moved = TAG_CPP.replace("// static\n", "int a;\n" * 50 + "// static\n")
    assert verdicts(tag_text=moved, head_text=ours_cpp("57-63", "70-73")) == []


@pytest.mark.parametrize("old, new, words", [
    ("case WM_POINTERDOWN: {", "case WM_POINTER2: {", "`to` anchor `case WM_POINTERDOWN:` is not in"),
    ("case WM_LBUTTONDOWN:", "case WM_MOUSEDOWN:", "`from` anchor `case WM_LBUTTONDOWN:` is not in"),
    ("bool Win::Deal(HWND aWnd, UINT aMessage) {", "bool Win::Deal2(HWND aWnd, UINT aMessage) {", "definition `bool Win::Deal(` is not in the file"),
    ("    case WM_RBUTTONDOWN:\n", "    case WM_LBUTTONDOWN:\n", "`from` anchor `case WM_LBUTTONDOWN:` is 2 times"),
])
def test_an_anchor_or_the_function_gone_or_not_unique_is_red(old, new, words):
    found = verdicts(tag_text=TAG_CPP.replace(old, new))
    assert found and any(words in f for f in found)
    assert all("Fix:" in f and mirrors.RULE in f for f in found)


def test_a_declaration_is_not_the_definition():
    declared = TAG_CPP.replace("bool Win::Deal(HWND aWnd, UINT aMessage) {", "bool Win::Deal(HWND aWnd, UINT aMessage);\n\nbool Win::Deal(HWND aWnd,\n                UINT aMessage) {")
    found = verdicts(tag_text=declared)
    assert not any("is not in the file" in f for f in found)


WHOLE = {"id": "whole", "folder": "automation/input", "ours": {"files": [OURS, "widget/StealthOther.cpp"], "marker": "STEALTH-MIRROR(whole)"},
         "mozilla": {"file": MOZ, "function": "bool Win::Deal(", "from": None, "to": None}, "lines_at_tag": "0-0", "sha": "0" * 12}
OTHER = "widget/StealthOther.cpp"


def test_a_region_without_anchors_is_the_whole_function_and_may_be_held_by_two_files():
    rows = mirrors.accept(pb.MemTree({MOZ: TAG_CPP}), [WHOLE])
    assert rows[0]["lines_at_tag"] == "4-23"
    both = {OURS: "// STEALTH-MIRROR(whole): lines 4-23 of the tag\n", OTHER: "// STEALTH-MIRROR(whole): lines 4-23 of the tag\n"}
    tag, head = pb.MemTree({MOZ: TAG_CPP}), pb.MemTree(both)
    assert mirrors.check(tag, head, rows, "TAG") == []
    stale = pb.MemTree({**both, OTHER: "// STEALTH-MIRROR(whole): lines 4-22 of the tag\n"})
    found = mirrors.check(tag, stale, rows, "TAG")
    assert len(found) == 1 and OTHER in found[0] and "cites lines 4-22" in found[0]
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


def test_a_marker_comment_that_cites_no_range_is_red():
    found = verdicts(head_text="// STEALTH-MIRROR(press)\nint a;\n// STEALTH-MIRROR(tail): 20-23\n")
    assert len(found) == 1 and "no line range" in found[0]


def test_the_range_is_read_from_the_comment_of_the_marker_only():
    # a range written in code after the comment is not the citation
    assert verdicts(head_text=ours_cpp().replace("lines 7-13 of the tag", "of the tag") + "int x = 9-9;\n") != []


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
    head = {"toolkit/actors/StealthSel.sys.mjs": "// STEALTH-MIRROR(sel-windows): 4-6\n"}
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
