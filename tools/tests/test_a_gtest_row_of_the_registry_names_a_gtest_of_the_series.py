"""A row `gtest:<Suite>.<Name>` of tools/regressions.json names a test the series' code defines.

The defect: a gtest was replaced and its row kept the old name; every round before the candidate was green, and the candidate was red with "no
result in this candidate". Red on the code before the check: `registry_problems` does not exist, and `check` says nothing about the old name.

    python -m pytest -q tools/tests/test_a_gtest_row_of_the_registry_names_a_gtest_of_the_series.py
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import engine  # noqa: E402
import hooks_list  # noqa: E402

TESTS = "TEST(StealthA, Plain) {}\nTEST_F(StealthA, Fixture) {}\nTEST_P(StealthA, Parameter) {}\n"


def make_series(tmp_path, *tests):
    root = tmp_path / "series"
    src = root / "network" / "a" / "src" / "gtest"
    src.mkdir(parents=True)
    (src / "TestA.cpp").write_text(TESTS, encoding="utf-8")
    closed_folder = root / "gfx" / "idwr"
    closed_folder.mkdir(parents=True)
    (closed_folder / "CLOSED.json").write_text(json.dumps({
        "dest": "gfx/idwr", "repo": "o/r", "path": "p", "commit": "b" * 40, "tree_sha256": "a" * 64,
        "gtest_suites": [{"suite": "Idwr", "windows_only": False, "linux_only": False}]}), encoding="utf-8")
    (root / "SERIES").write_text("network/a\ngfx/idwr\n", encoding="utf-8")
    (root / "tools").mkdir()
    (root / "tools" / "regressions.json").write_text(json.dumps([{"test": t} for t in tests]), encoding="utf-8")
    return root


def test_a_row_that_names_a_gtest_the_code_does_not_define_is_a_failure_that_names_the_row(tmp_path):
    root = make_series(tmp_path, "gtest:StealthA.TheOldName")
    problems = [str(p) for p in hooks_list.registry_problems(root)]
    assert len(problems) == 1
    assert "gtest:StealthA.TheOldName" in problems[0] and "`replaced`" in problems[0] and "repo-04" in problems[0]


def test_rows_of_the_series_gtests_of_a_closed_suite_and_of_other_kinds_are_no_failure(tmp_path):
    root = make_series(tmp_path, "gtest:StealthA.Plain", "gtest:StealthA.Fixture", "gtest:StealthA.Parameter", "gtest:Idwr.One",
                       "tree:tests/test_x.py::test_x")
    assert hooks_list.registry_problems(root) == []


def test_engine_check_reads_the_registry(monkeypatch):
    monkeypatch.setattr(hooks_list, "registry_problems", lambda root: ["THE REGISTRY WAS READ"])
    assert "THE REGISTRY WAS READ" in engine.problems()
