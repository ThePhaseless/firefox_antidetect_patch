"""tools/prefs_os.py and tools/prefs-os.json: a default that differs between the Windows and the Linux build has a row with a reason."""
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import prefs_os  # noqa: E402

FILLER = {"filler.%d" % n: {"value": n} for n in range(prefs_os.MINIMUM_PREFS)}
ROWS = [{"why": "only one build reads it", "names": ["a.differs", "b.windows"]}]
WINDOWS = dict(FILLER, **{"a.differs": {"value": True}, "b.windows": {"value": 1}})
LINUX = dict(FILLER, **{"a.differs": {"value": False}})


def test_named_differences_are_green():
    assert prefs_os.problems(WINDOWS, LINUX, ROWS) == []


def test_a_difference_without_a_row_is_red():
    found = prefs_os.problems(dict(WINDOWS, **{"c.new": {"value": 1}}), LINUX, ROWS)
    assert len(found) == 1 and found[0].startswith("c.new differs")


def test_a_row_that_no_longer_differs_is_red():
    found = prefs_os.problems(WINDOWS, dict(LINUX, **{"a.differs": {"value": True}}), ROWS)
    assert len(found) == 1 and found[0].startswith("a.differs has a row")


def test_a_dump_that_is_not_whole_is_red():
    assert "not a whole dump" in prefs_os.problems({"a.differs": {"value": 1}}, LINUX, ROWS)[0]


def test_a_row_needs_a_reason_and_names_each_preference_once():
    assert prefs_os.declared_problems([{"why": " ", "names": ["a"]}])
    assert prefs_os.declared_problems([{"why": "x", "names": ["a"]}, {"why": "y", "names": ["a"]}])
    assert prefs_os.declared_problems([{"why": "x", "names": ["b", "a"]}])


def test_the_command_reads_the_default_branch_of_two_dumps(tmp_path, capsys):
    paths = []
    for name, data in (("w", {"default": WINDOWS}), ("l", {"default": LINUX}), ("rows", ROWS)):
        paths.append(tmp_path / (name + ".json"))
        paths[-1].write_text(json.dumps(data), encoding="utf-8")
    args = ["--windows", str(paths[0]), "--linux", str(paths[1]), "--declared", str(paths[2])]
    assert prefs_os.main(args) == 0
    paths[2].write_text(json.dumps([{"why": "x", "names": ["a.differs"]}]), encoding="utf-8")
    assert prefs_os.main(args) == 1
    assert "b.windows differs" in capsys.readouterr().out


def test_the_declared_file_of_the_series_is_well_formed():
    assert prefs_os.declared_problems(json.loads(prefs_os.DECLARED.read_text(encoding="utf-8"))) == []
