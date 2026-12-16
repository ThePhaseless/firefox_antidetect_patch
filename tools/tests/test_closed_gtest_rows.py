"""Closed directories (tools/closed.py): the gtest list keeps the suites of a directory whose sources are private.

A folder may hold a CLOSED.json instead of src/ files. Its `gtest_suites` rows are the suites the directory defines, pinned when the directory was
pinned. Each case is red on the code before the change:

  * the list written from a folder with only a CLOSED.json holds its suites (it was empty: no source in the series defines them);
  * the check trusts the pinned rows when no directory is given, and says once that it did not verify them;
  * the check derives the rows again from the directory when it is given, and is red on a hand edit of the pinned rows.

    python -m pytest -q tools/tests/test_closed_gtest_rows.py
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import gtest_list  # noqa: E402

DEST = "gfx/idwr"
SHA = "a" * 64
COMMIT = "b" * 40
NOT_VERIFIED = "gfx/idwr not verified: no closed source given"
WINDOWS_TEST = "#ifdef XP_WIN\nTEST(Idwr, One) {}\n#endif\n"


def row(suite, windows_only=False, linux_only=False):
    return {"suite": suite, "windows_only": windows_only, "linux_only": linux_only}


def make_series(tmp_path, rows):
    """A series of one folder that holds only a CLOSED.json with `rows` as its pinned suites, and no src/."""
    root = tmp_path / "series"
    folder = root / "gfx" / "idwr"
    folder.mkdir(parents=True)
    (folder / "CLOSED.json").write_text(json.dumps({"dest": DEST, "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/idwr", "commit": COMMIT,
                                                    "tree_sha256": SHA, "gtest_suites": rows}), encoding="utf-8")
    (root / "SERIES").write_text("gfx/idwr\n", encoding="utf-8")
    (root / "tools").mkdir()
    return root


def make_checkout(tmp_path, text):
    """The directory of the private repository that holds the closed files: one test file."""
    directory = tmp_path / "private" / "firefox" / "gfx" / "idwr"
    directory.mkdir(parents=True)
    (directory / "TestIdwr.cpp").write_text(text, encoding="utf-8")
    return directory


def test_the_list_written_from_a_folder_with_only_a_closed_json_holds_its_suites(tmp_path):
    root = make_series(tmp_path, [row("Idwr", windows_only=True)])
    gtest_list.write(root)
    assert json.loads((root / gtest_list.FILE).read_text(encoding="utf-8")) == [row("Idwr", windows_only=True)]


def test_without_the_directory_the_pinned_rows_are_trusted_and_the_line_is_printed_once(tmp_path, capsys):
    root = make_series(tmp_path, [row("Idwr")])
    gtest_list.write(root)
    capsys.readouterr()
    assert gtest_list.problems(root) == []
    assert capsys.readouterr().out.splitlines() == [NOT_VERIFIED]


def test_with_the_directory_a_hand_edited_row_is_red_and_the_pinned_rows_are_green(tmp_path, capsys):
    directory = make_checkout(tmp_path, WINDOWS_TEST)
    root = make_series(tmp_path, [row("Idwr", windows_only=True)])
    gtest_list.write(root)
    assert [r["suite"] for r in json.loads((root / gtest_list.FILE).read_text(encoding="utf-8"))] == ["Idwr"]
    capsys.readouterr()
    assert gtest_list.problems(root, closed_dirs={DEST: directory}) == []
    assert capsys.readouterr().out == "", "a directory that was given is verified, so the line is not printed"
    (root / "gfx" / "idwr" / "CLOSED.json").write_text(json.dumps({
        "dest": DEST, "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/idwr", "commit": COMMIT, "tree_sha256": SHA,
        "gtest_suites": [row("Idwr")]}), encoding="utf-8")
    gtest_list.write(root)
    found = gtest_list.problems(root, closed_dirs={DEST: directory})
    assert len(found) == 1, found
    assert "Idwr" in found[0] and "gfx/idwr/CLOSED.json" in found[0] and "pinned both platforms, files windows only" in found[0], found
