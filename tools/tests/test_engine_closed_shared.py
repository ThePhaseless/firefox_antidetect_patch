"""series-01: the legs of a build node share one applied tree (`materialize --shared`), also when they are given the closed directories
(tools/closed.py): the first leg applies the series with the closed files laid in, the second borrows it, and a leg that was given other directories
never borrows a tree made the other way (the shared tree is named by what it holds).

The flock the legs take is the build nodes' (Linux); here the two legs run one after the other, so it is replaced by a no-op and the tests run
everywhere. The second leg has no Mozilla repository to fetch from, as in test_apply_builds_the_layer_stack.py.

    python -m pytest tools/tests/test_engine_closed_shared.py
"""
import json
import sys
import types
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import engine  # noqa: E402
from test_apply_builds_the_layer_stack import run  # noqa: E402
from test_engine_closed_export import (CLOSED_FOLDER, DEST, FILES, SECOND_DEST, SECOND_FILES, SECOND_FOLDER, export, make_world,  # noqa: E402,F401
                                       own_all, tree_of, upstream_json, world)
from test_engine_closed_verify import LINE, cli  # noqa: E402


@pytest.fixture(autouse=True)
def no_flock(monkeypatch):
    monkeypatch.setitem(sys.modules, "fcntl", types.SimpleNamespace(LOCK_EX=2, flock=lambda fd, op: None))


def leg(monkeypatch, capsys, tmp_path, name, shared, *closed):
    argv = ["materialize", "--into", str(tmp_path / name), "--shared", str(shared)]
    for c in closed:
        argv += ["--closed", c]
    return cli(monkeypatch, capsys, *argv)


def point_upstream_at(path):
    up = upstream_json()
    up["mozilla_repository"] = str(path)
    engine.UPSTREAM.write_text(json.dumps(up), encoding="utf-8")


def test_two_legs_with_the_same_closed_directory_share_one_tree_that_holds_the_closed_files(world, tmp_path, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    exported = upstream_json()["exported_tree"]
    shared, closed = tmp_path / "shared", "%s=%s" % (DEST, dirs[DEST])
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-l", shared, closed)
    assert code == 0 and "applied in" in said and "applies the series itself" not in said, said
    point_upstream_at(tmp_path / "gone")
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-w", shared, closed)
    assert code == 0 and "by another leg" in said, said
    for name in ("leg-l", "leg-w"):
        assert run(tmp_path / name, "rev-parse", "HEAD^{tree}") == exported
        assert (tmp_path / name / DEST / "sub" / "deep" / "c.txt").read_bytes().replace(b"\r\n", b"\n") == FILES["sub/deep/c.txt"]
    assert run(shared / exported[:12], "rev-parse", "engine^{tree}") == exported, "the shared tree is the one with the closed files"


def test_a_leg_without_the_closed_directory_does_not_borrow_the_tree_that_has_it(world, tmp_path, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    up = upstream_json()
    shared = tmp_path / "shared"
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-closed", shared, "%s=%s" % (DEST, dirs[DEST]))
    assert code == 0, said
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-open", shared)
    assert code == 0 and "applied in" in said and "by another leg" not in said and said.count(LINE) == 1, said
    assert run(tmp_path / "leg-open", "rev-parse", "HEAD^{tree}") == up["exported_tree_open"] != up["exported_tree"]
    assert not (tmp_path / "leg-open" / DEST).exists()
    assert sorted(p.name for p in shared.glob("*.commit")) == sorted([up["exported_tree"][:12] + ".commit", up["exported_tree_open"][:12] + ".commit"])


def test_a_leg_with_one_of_two_closed_directories_has_a_tree_of_its_own(tmp_path, monkeypatch, capsys):
    world = make_world(tmp_path, monkeypatch, closed=((CLOSED_FOLDER, DEST, FILES), (SECOND_FOLDER, SECOND_DEST, SECOND_FILES)))
    src, _series, dirs = world
    engine.export(src, "TAG", "head", declared={**own_all(DEST), SECOND_DEST + "/": SECOND_FOLDER})
    exported = upstream_json()["exported_tree"]
    shared = tmp_path / "shared"
    both = ["%s=%s" % (d, dirs[d]) for d in (DEST, SECOND_DEST)]
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-one", shared, both[0])
    assert code == 0 and said.count("not verified") == 1, said
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-both", shared, *both)
    assert code == 0 and "applied in" in said and "by another leg" not in said, said
    assert run(tmp_path / "leg-both", "rev-parse", "HEAD^{tree}") == exported
    assert (tmp_path / "leg-one" / DEST / "a.cpp").is_file() and not (tmp_path / "leg-one" / SECOND_DEST).exists()
    code, said = leg(monkeypatch, capsys, tmp_path, "leg-one-again", shared, both[0])
    assert code == 0 and "by another leg" in said and (tmp_path / "leg-one-again" / DEST / "a.cpp").is_file(), said
