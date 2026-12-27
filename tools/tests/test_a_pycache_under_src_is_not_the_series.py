"""`tools/engine.py check` judges the series, not what git ignores: the byte-code pytest writes under a folder of ours.

A run of the ci scripts' tests of `platform/ci/src/scripts/ci/` makes pytest leave a `__pycache__` next to them. It is git-ignored (the series has
`__pycache__/` in .gitignore), but `problems()` listed every file under `<folder>/src/`, so `check` then failed with "it is not in the MANIFEST of
its folder" for a file nobody tracks. `src_files` leaves out what `git check-ignore` reports; a tracked file is always judged, and outside a git work tree
nothing is left out.

    python -m pytest -q tools/tests/test_a_pycache_under_src_is_not_the_series.py
"""
import os
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402

CACHE = Path("platform") / "ci" / "src" / "scripts" / "ci" / "__pycache__"


def _git(cwd, *args):
    env = {**os.environ, "GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@users.noreply.github.com",
           "GIT_COMMITTER_NAME": "t", "GIT_COMMITTER_EMAIL": "t@users.noreply.github.com"}
    return subprocess.run(["git", "-c", "commit.gpgsign=false", *args], cwd=cwd, env=env, capture_output=True, text=True, check=True).stdout


def test_a_pycache_in_a_folder_of_ours_is_not_a_problem_of_the_series(series, monkeypatch):
    """The series itself, in a copy (the `series` fixture): a byte-code file where pytest leaves it, in a `__pycache__` the copy makes new (a folder made in the
    copy is not a link to one of the real tree, which a test run writes byte-code in). With the old listing this is `it is not in the MANIFEST of its folder`."""
    cache = series / CACHE
    assert not cache.exists()                       # the copy leaves every __pycache__ out, so the file below is written in a folder of the copy
    cache.mkdir(parents=True)
    (cache / "gate_legs.cpython-test.pyc").write_bytes(b"\0byte-code")
    monkeypatch.setattr(engine, "ROOT", series)
    assert not [p for p in engine.problems() if "__pycache__" in str(p)], "a git-ignored __pycache__ made the check fail"


@pytest.fixture
def repo(tmp_path, monkeypatch):
    (tmp_path / ".gitignore").write_text("__pycache__/\n*.log\n", encoding="utf-8")
    src = tmp_path / "folder" / "src"
    (src / "__pycache__").mkdir(parents=True)
    (src / "kept.py").write_text("x = 1\n", encoding="utf-8")
    (src / "untracked.py").write_text("y = 2\n", encoding="utf-8")
    (src / "__pycache__" / "kept.cpython-312.pyc").write_bytes(b"\0")
    (src / "build.log").write_text("log\n", encoding="utf-8")
    _git(tmp_path, "init", "-q")
    _git(tmp_path, "add", ".gitignore", "folder/src/kept.py")
    _git(tmp_path, "add", "-f", "folder/src/build.log")      # tracked although a pattern matches it
    _git(tmp_path, "commit", "-q", "-m", "x")
    monkeypatch.setattr(engine, "ROOT", tmp_path)
    return src


def test_src_files_leaves_out_what_git_ignores_and_keeps_what_it_tracks_or_does_not_know(repo):
    names = sorted(p.relative_to(repo).as_posix() for p in engine.src_files(repo))
    assert names == ["build.log", "kept.py", "untracked.py"], names     # the pyc is out; a tracked file that matches a pattern, and a new file, are in


def test_git_ignored_reports_only_ignored_paths(repo):
    pyc = repo / "__pycache__" / "kept.cpython-312.pyc"
    assert engine.git_ignored([pyc, repo / "kept.py", repo / "build.log"]) == {pyc}
    assert engine.git_ignored([]) == set()


def test_outside_a_git_work_tree_nothing_is_left_out(tmp_path, monkeypatch):
    plain = tmp_path / "plain"
    (plain / "src" / "__pycache__").mkdir(parents=True)
    (plain / "src" / "__pycache__" / "a.pyc").write_bytes(b"\0")
    monkeypatch.setattr(engine, "ROOT", plain)
    monkeypatch.setenv("GIT_CEILING_DIRECTORIES", str(tmp_path))
    assert [p.name for p in engine.src_files(plain / "src")] == ["a.pyc"]
