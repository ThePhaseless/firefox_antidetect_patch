"""tools/prebuild.py with a closed directory: a run that has no closed source does not report the directory as deleted.

A folder that holds a CLOSED.json owns the directory `dest` of the Firefox tree, and its files are fetched at build time. A run without them has a
head with no file under `dest`, so the comparison with --base (checks 4, 5 and 8) skips those paths and the report says `<dest> not verified`. Red on
the code before the change: the base's files under `dest` were rows of class `removed`, and a Mozilla file there that the head lacks was a growth
of the removed lines (check 8, a FAIL).

    python -m pytest -q tools/tests/test_closed_prebuild.py
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import prebuild as pb  # noqa: E402

DEST = "gfx/idwr"
NOT_VERIFIED = "gfx/idwr not verified: no closed source given"
CHECKS = (4, 5, 8)
TAG = {"dom/a.cpp": "int a;\n", "gfx/idwr/Moz.cpp": "m1\nm2\n"}
BASE = {"dom/a.cpp": "int a;\n", "gfx/idwr/Moz.cpp": "m1\nchanged\n", "gfx/idwr/Idwr.cpp": "int idwr;\n"}
HEAD_WITHOUT = {"dom/a.cpp": "int a;\n"}


def make_series(tmp_path, closed=True):
    root = tmp_path / "series"
    (root / "gfx" / "idwr").mkdir(parents=True)
    (root / "SERIES").write_text("gfx/idwr\n", encoding="utf-8")
    if closed:
        (root / "gfx" / "idwr" / "CLOSED.json").write_text(json.dumps({
            "dest": DEST, "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/idwr", "commit": "a" * 40, "tree_sha256": "b" * 64,
            "gtest_suites": []}), encoding="utf-8")
    return root


def run(series, head, base=BASE):
    proj = pb.Project(pb.MemTree(TAG), pb.MemTree(head), pb.MemTree(base), series=series, hooks_entries=[])
    res = pb.run(proj, CHECKS)
    return res, pb.report(res, proj, CHECKS)


def files(res):
    return [r["file"] for r in res["equivalence"]]


def fails(res):
    return [f.line() for f in res["findings"] if f.level == pb.FAIL]


def test_files_of_a_closed_dest_that_the_head_lacks_are_skipped_and_the_run_says_so(tmp_path):
    res, text = run(make_series(tmp_path), HEAD_WITHOUT)
    assert [f for f in files(res) if f.startswith("gfx/idwr/")] == [], files(res)
    assert fails(res) == [], fails(res)
    assert text.splitlines().count(NOT_VERIFIED) == 1, text


def test_without_a_closed_json_the_same_run_reports_the_deletion(tmp_path):
    res, text = run(make_series(tmp_path, closed=False), HEAD_WITHOUT)
    assert sorted(f for f in files(res) if f.startswith("gfx/idwr/")) == ["gfx/idwr/Idwr.cpp", "gfx/idwr/Moz.cpp"], files(res)
    assert any("gfx/idwr/Moz.cpp" in f for f in fails(res)), fails(res)
    assert NOT_VERIFIED not in text


def test_files_of_a_closed_dest_that_the_head_has_are_compared_as_always(tmp_path):
    head = dict(BASE, **{"gfx/idwr/Idwr.cpp": "int idwr2;\n"})
    res, text = run(make_series(tmp_path), head)
    assert [(r["file"], r["class"]) for r in res["equivalence"] if r["file"].startswith("gfx/idwr/")] == [("gfx/idwr/Idwr.cpp", "changed")]
    assert NOT_VERIFIED not in text


def test_a_path_outside_every_dest_is_never_skipped(tmp_path):
    head = {"gfx/idwr/Moz.cpp": "m1\nm2\n"}
    res, text = run(make_series(tmp_path), head, base=dict(BASE, **{"dom/b.cpp": "int b;\n"}))
    assert "dom/a.cpp" in files(res) and "dom/b.cpp" in files(res), files(res)
