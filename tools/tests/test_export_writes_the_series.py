"""`export` writes the series into the checkout it sits in, and into another one when a test points it at one.

It runs no test and no check (the pull request round does, on the commit that holds the export), so what it writes is judged on the series
that it wrote: here, on a small series (the real tools, an empty inventory, no Firefox) and a two-commit source repository:

  * the folder of a file of ours is written with the file, SERIES and UPSTREAM.json;
  * a folder the head no longer owns goes with everything in it, and a stale file of a kept folder goes too;
  * a stop after the export began to write says that the checkout is written in part and how to take it back, and a stop before it says nothing of the kind;
  * the path constants of engine.py follow `rebased` and come back.

The fixtures (`world`, `make_series`, `git`) are the ones other tests import to build a toy series.

    python -m pytest -q tools/tests/test_export_writes_the_series.py
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402

IDENTITY = {"GIT_AUTHOR_NAME": "t", "GIT_AUTHOR_EMAIL": "t@users.noreply.github.com", "GIT_COMMITTER_NAME": "t",
            "GIT_COMMITTER_EMAIL": "t@users.noreply.github.com"}
OURS = "browser/fonts/StealthFonts.cpp"                    # a file of ours that layout.OWN_FILES gives to this folder
FOLDER = "fingerprint/fonts/bundle"
TAG = "FIREFOX_159_0_RELEASE"


def git(cwd, *args):
    return subprocess.run(["git", "-C", str(cwd), *args], check=True, capture_output=True, text=True,
                          env={**os.environ, **IDENTITY}).stdout.strip()


@pytest.fixture
def world(tmp_path):
    """(series, source, head): a committed series with one folder, and a source whose head adds one file of ours."""
    source = tmp_path / "firefox"
    source.mkdir()
    git(source, "init", "-q")
    git(source, "config", "core.autocrlf", "false")
    (source / "README").write_bytes(b"mozilla\n")
    git(source, "add", ".")
    git(source, "commit", "-qm", "upstream")
    git(source, "tag", TAG)
    (source / OURS).parent.mkdir(parents=True)
    (source / OURS).write_bytes(b"// ours\n")
    git(source, "add", ".")
    git(source, "commit", "-qm", "ours")
    series = make_series(tmp_path, [FOLDER])
    return series, source, git(source, "rev-parse", "HEAD")


def make_series(tmp_path, folders):
    """A committed series (origin/main is its HEAD) with the real tools, empty data files, the decisions a failure names and a FOLDER.json
    for each of `folders`: the checkout the export is asked to write."""
    series = tmp_path / "series"
    (series / "tools" / "tests").mkdir(parents=True)
    for tool in TOOLS.glob("*.py"):
        shutil.copy(tool, series / "tools" / tool.name)
    for name, empty in {"hook-budget.json": {}, "removed-budget.json": {}, "hook-debt.json": [],
                        "hook-budget-raises.json": [], "budget-realign-69.json": []}.items():
        (series / "tools" / name).write_text(json.dumps(empty) + "\n", encoding="utf-8")
    shutil.copy(TOOLS / "hook-names.json", series / "tools" / "hook-names.json")
    ledger = json.loads((TOOLS / "birth-ledger.json").read_text(encoding="utf-8"))
    ledger.update(entries=[], chrome_js_http={})
    (series / "tools" / "birth-ledger.json").write_text(json.dumps(ledger), encoding="utf-8")
    (series / "UPSTREAM.json").write_text(json.dumps({"mozilla_tag": TAG, "source_branch": "main", "exported_from": "",
                                                      "exported_tree": ""}), encoding="utf-8")
    (series / "SERIES").write_text("", encoding="utf-8")
    shutil.copytree(TOOLS.parent / "docs" / "decisions", series / "docs" / "decisions")        # the rules a failure names
    for folder in folders:
        (series / folder).mkdir(parents=True)
        (series / folder / "FOLDER.json").write_text(json.dumps({"relation": "product"}) + "\n", encoding="utf-8")      # said once by hand (series-02)
    (series / "tools" / "churn.json").write_text(json.dumps({"base": TAG, "releases": [], "band": 2, "hooks": []}), encoding="utf-8")
    (series / ".gitignore").write_text("__pycache__/\n", encoding="utf-8")
    git(series, "init", "-q")
    git(series, "add", "-A")
    git(series, "commit", "-qm", "main")
    git(series, "update-ref", "refs/remotes/origin/main", "HEAD")
    return series


def test_the_export_writes_the_folder_of_our_file_with_the_series_and_the_head_it_came_from(world):
    series, source, head = world
    engine.export_into(series, source, TAG, head, {OURS: FOLDER})
    assert (series / FOLDER / "src" / OURS).read_bytes() == b"// ours\n"
    assert (series / "SERIES").read_text(encoding="utf-8") == FOLDER + "\n"
    assert json.loads((series / "UPSTREAM.json").read_text(encoding="utf-8"))["exported_from"] == head


def test_a_folder_the_head_no_longer_owns_goes_with_its_files_and_so_does_a_stale_file_of_a_kept_folder(world):
    series, source, head = world
    engine.export_into(series, source, TAG, head, {OURS: FOLDER})
    stale = series / "port" / "old"
    (stale / "src").mkdir(parents=True)
    (stale / "src" / "x.cpp").write_bytes(b"x\n")
    (stale / "MANIFEST.json").write_text(json.dumps({"modified": [], "added": {"x.cpp": "100644"}}), encoding="utf-8")
    (stale / "FEATURE.md").write_text("# port/old\n", encoding="utf-8")
    (series / "SERIES").write_text("%s\nport/old\n" % FOLDER, encoding="utf-8")
    (series / FOLDER / "src" / "browser" / "fonts" / "Leftover.cpp").write_bytes(b"left\n")
    engine.export_into(series, source, TAG, head, {OURS: FOLDER})
    assert not stale.exists(), "a folder that owns nothing is removed with everything in it"
    assert not (series / FOLDER / "src" / "browser" / "fonts" / "Leftover.cpp").exists()
    assert (series / FOLDER / "src" / OURS).read_bytes() == b"// ours\n"
    assert (series / "SERIES").read_text(encoding="utf-8") == FOLDER + "\n"


def test_a_path_constant_of_engine_follows_the_root_it_is_rebased_to_and_comes_back(tmp_path):
    here = engine.ROOT
    named = {n: v for n, v in vars(engine).items() if isinstance(v, Path) and (v == here or here in v.parents)}
    assert {"ROOT", "UPSTREAM", "BUDGET", "REMOVED_BUDGET", "HOOK_DEBT", "WORKFLOWS_ROOT"} <= set(named)
    with engine.rebased(tmp_path):
        for name, value in named.items():
            assert getattr(engine, name) == tmp_path / value.relative_to(here), name
    for name, value in named.items():
        assert getattr(engine, name) == value, name


WRITTEN_IN_PART = "FAIL the checkout of the series at"
RULE_LINE = "Rule: docs/decisions/series-01-export-is-the-only-writer.md"


def test_an_export_that_stops_after_it_began_to_write_says_the_checkout_is_written_in_part_and_how_to_take_it_back(world, monkeypatch, capsys):
    """Proves: a stop in the write phase of the export (here the HOOKS.json step, after the folders and SERIES were written) is raised again as it
    came, and one failure line on stderr says that the checkout is written in part, with the commands that put it back (git status, git stash -u)."""
    series, source, head = world
    stop = engine.halt(engine.fail("HOOKS.json", "the step failed", "fix the step and run the export again", engine.R_SERIES),
                       engine.command("export", "--source", "<source>", "--head", head))
    monkeypatch.setattr(engine, "write_hooks_list", lambda pool=None: (_ for _ in ()).throw(SystemExit(stop)))
    with pytest.raises(SystemExit) as raised:
        engine.export_into(series, source, TAG, head, {OURS: FOLDER})
    assert raised.value.code == stop, "the stop is the one the step raised, unchanged"
    assert (series / FOLDER / "src" / OURS).is_file(), "the export did write before it stopped"
    said = [line for line in capsys.readouterr().err.splitlines() if line.startswith(WRITTEN_IN_PART)]
    assert len(said) == 1, said
    line = said[0]
    assert str(series) in line and "written in part" in line and "git status" in line and "git stash -u" in line
    assert line.endswith(RULE_LINE)


def test_an_export_that_stops_before_it_wrote_anything_does_not_say_the_checkout_is_written_in_part(world, monkeypatch, capsys):
    """Proves: a stop before the first write (the patches of the folders cannot be made) is the stop it was, with no line about a checkout
    written in part, and the checkout is as it was."""
    series, source, head = world

    def cannot_split(*args, **kwargs):
        raise SystemExit("the patches of the folders cannot be made")

    monkeypatch.setattr(engine.split, "folder_patches", cannot_split)
    with pytest.raises(SystemExit) as raised:
        engine.export_into(series, source, TAG, head, {OURS: FOLDER})
    assert raised.value.code == "the patches of the folders cannot be made"
    assert WRITTEN_IN_PART not in capsys.readouterr().err
    assert not (series / FOLDER / "src").exists() and (series / "SERIES").read_text(encoding="utf-8") == ""
