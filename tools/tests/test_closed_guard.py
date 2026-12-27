"""The guard of a closed directory (tools/closed.py, dead_code.py, folders.py): what the open series and the closed files share is declared, and no
closed file is named. Each rule is red on what it refuses and green on what it allows.

    python -m pytest -q tools/tests/test_closed_guard.py
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import closed  # noqa: E402
import dead_code  # noqa: E402
import folders  # noqa: E402

FOLDER = "fingerprint/x/y"
ENTRY = {"folder": FOLDER, "dest": "gfx/shut"}
INSIDE = "ZzToyInside.cpp"


def write(root, files):
    for name, text in files.items():
        path = Path(root) / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8", newline="\n")
    return Path(root)


def folder_json(*names):
    return json.dumps({"relation": "product", "on": "always", "closed_callers": list(names)})


def dead(tmp_path, names, extra="", has_closed=True):
    files = {FOLDER + "/FOLDER.json": folder_json(*names), FOLDER + "/src/dom/StealthX.cpp": "bool StealthShared() {\n  return true;\n}\n" + extra}
    if has_closed:
        files[FOLDER + "/CLOSED.json"] = "{}"
    return [str(f) for f in dead_code.problems(write(tmp_path, files), [FOLDER])]


def test_dead_code_accepts_exactly_the_declared_symbols(tmp_path):
    assert dead(tmp_path / "a", ["StealthShared"]) == []
    found = dead(tmp_path / "b", ["StealthShared"], "bool StealthOther() {\n  return true;\n}\n")
    assert len(found) == 1 and "StealthOther" in found[0]


def test_a_declaration_without_closed_files_accepts_nothing(tmp_path):
    found = dead(tmp_path, ["StealthShared"], has_closed=False)
    assert any("`StealthShared` is declared and nothing" in f for f in found), found


def test_a_declared_symbol_with_an_open_caller_is_red(tmp_path):
    found = dead(tmp_path, ["StealthShared"], "bool F() {\n  return StealthShared();\n}\n")
    assert len(found) == 1 and "closed_callers lists `StealthShared`" in found[0], found


def test_a_declared_symbol_that_does_not_exist_is_red(tmp_path):
    found = dead(tmp_path, ["StealthShared", "StealthNowhere"])
    assert len(found) == 1 and "closed_callers lists `StealthNowhere`" in found[0], found


def callers(tmp_path, files):
    root = write(tmp_path / "series", {FOLDER + "/FOLDER.json": folder_json("StealthShared")})
    return closed.caller_problems(root, ENTRY, write(tmp_path / "shut", files))


def test_a_declared_symbol_the_closed_files_use_is_green(tmp_path):
    assert callers(tmp_path, {INSIDE: "bool F() { return StealthShared(); }\n"}) == []


def test_a_use_in_a_comment_or_in_a_test_of_the_closed_files_is_red(tmp_path):
    found = callers(tmp_path, {INSIDE: "// StealthShared()\nint a;\n", "gtest/TestZzToy.cpp": "bool b = StealthShared();\n"})
    assert len(found) == 1 and "`StealthShared`" in found[0] and "ZzToy" not in found[0], found


def names(tmp_path, files):
    return closed.name_problems(write(tmp_path / "series", files), ENTRY, write(tmp_path / "shut", {INSIDE: "int a;\n"}))


def test_a_line_that_names_a_closed_file_is_red_without_the_name(tmp_path):
    found = names(tmp_path, {"docs/a.md": "one\nsee %s\n" % INSIDE})
    assert len(found) == 1 and "docs/a.md:2" in found[0] and "ZzToy" not in found[0], found


def test_a_series_that_names_no_closed_file_is_green_and_so_is_a_registered_name(tmp_path):
    assert names(tmp_path / "a", {"docs/a.md": "the closed directory\nAZzToyInside.cpp\n"}) == []
    manifest = json.dumps({"added": {"dom/" + INSIDE: "x"}, "modified": []})
    assert names(tmp_path / "b", {FOLDER + "/MANIFEST.json": manifest, "docs/a.md": INSIDE + "\n"}) == []


def paths(tmp_path, files):
    return closed.path_problems(write(tmp_path, files), ["gfx/shut"])


def test_a_path_of_a_file_under_a_closed_dest_is_red_without_the_name(tmp_path):
    for number, written in enumerate(("gfx/shut/" + INSIDE, "gfx\\shut\\sub\\" + INSIDE)):
        found = paths(tmp_path / str(number), {"docs/a.md": "see %s\n" % written})
        assert len(found) == 1 and "docs/a.md:1" in found[0] and "ZzToy" not in found[0], found


def test_a_closed_directory_and_a_registered_file_under_it_are_green(tmp_path):
    manifest = json.dumps({"modified": ["gfx/shut/moz.build"], "added": {}})
    assert paths(tmp_path, {FOLDER + "/MANIFEST.json": manifest, "docs/a.md": "gfx/shut and gfx/shut/sub, gfx/shut/moz.build\n"}) == []


def shape(value):
    data = {"relation": "product", "on": "always", "closed_callers": value}
    return [str(f) for f in folders.shape_problems(FOLDER, data, "FIREFOX_159_0_RELEASE")]


def test_folders_takes_a_list_of_symbols_of_ours(tmp_path):
    assert shape(["StealthShared", "UsesStealthThing"]) == []


def test_folders_refuses_a_malformed_closed_callers(tmp_path):
    for value in ("StealthShared", [], [1], ["NotOurs"], ["Stealth Shared"], ["StealthShared", "StealthShared"]):
        found = shape(value)
        assert len(found) == 1 and "closed_callers" in found[0], (value, found)
