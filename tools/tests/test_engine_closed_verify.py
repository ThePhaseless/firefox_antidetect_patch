"""series-01: a series with closed directories (tools/closed.py) is rebuilt and compared the way `export` wrote it.

On the toy of test_engine_closed_export.py (a tag, a head with our own file and the closed directory gfx/idwr, a folder that pins it), each test
exports the series and then rebuilds it:

  * `verify` and `materialize` with no `--closed`: the tree is compared without the closed directory (the head's tree without it, UPSTREAM.json's
    `exported_tree_open`) and `gfx/idwr not verified: no closed source given` is printed;
  * with `--closed gfx/idwr=<dir>` the directory is checked against the pin and laid in, and the tree is the head's (`exported_tree`);
  * a directory that is not the pinned one, or an `exported_tree_open` that is not the open tree, is red;
  * `--require-closed` with no directory is red and names the dest and the option.

The commands are run as the command line does (`engine.entry()`), except the two that have no new argument.

    python -m pytest tools/tests/test_engine_closed_verify.py
"""
import json
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import engine  # noqa: E402
from test_apply_builds_the_layer_stack import run  # noqa: E402
from test_engine_closed_export import (CLOSED_FOLDER, DEST, FILES, SECOND_DEST, SECOND_FOLDER, SECOND_FILES, export, make_world,  # noqa: E402,F401
                                       own_all, stopped_by, tree_of, upstream_json, world)

LINE = "%s not verified: no closed source given" % DEST


def cli(monkeypatch, capsys, *argv):
    """-> (exit code, everything printed): the command line, as `python tools/engine.py <argv>` runs it; a stop that carries a message is code 1."""
    monkeypatch.setattr(sys, "argv", ["engine.py", *argv])
    capsys.readouterr()
    try:
        code = engine.entry()
    except SystemExit as stop:
        code = stop.code
        if isinstance(code, str):
            print(code)
            code = 1
    seen = capsys.readouterr()
    return code or 0, seen.out + seen.err


def tamper(directory: Path):
    (directory / "a.cpp").write_bytes(b"int a() { return 3; }\n")


# ------------------------------------------------------------------------------------------------ verify

def test_verify_without_the_closed_directory_compares_the_open_tree_and_says_what_it_did_not_verify(world, capsys):
    src, _series, _dirs = world
    export(world)
    capsys.readouterr()
    assert engine.verify(src, "TAG", "head") == 0
    said = capsys.readouterr().out
    assert said.count(LINE) == 1, said
    assert "identical" in said and DEST in said.split("identical", 1)[1], "the identical line says which directory it is outside of: " + said
    assert tree_of(src, "head", without=[DEST]) in said, "it is the open tree that was compared"


def test_verify_with_the_closed_directory_compares_the_whole_tree(world, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code == 0 and "identical" in said and "not verified" not in said, said
    assert run(src, "rev-parse", "head^{tree}") in said


def test_verify_with_a_closed_directory_that_is_not_the_pinned_one_is_red(world, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    tamper(dirs[DEST])
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code != 0 and "tree_sha256" in said and "identical" not in said and "next: " in said, said


def test_verify_without_the_closed_directory_is_red_when_the_open_files_differ(world, capsys):
    src, series, _dirs = world
    export(world)
    (series / "fingerprint" / "a" / "src" / "dom" / "StealthA.cpp").write_bytes(b"// edited by hand\n")
    capsys.readouterr()
    assert engine.verify(src, "TAG", "head") == 1
    said = capsys.readouterr().out
    assert "DIFFERENT" in said and "identical" not in said
    assert LINE in said, "the run says what it could not verify even when it is red"


def test_verify_with_one_of_two_directories_compares_without_both_and_names_the_missing_one(tmp_path, monkeypatch, capsys):
    world = make_world(tmp_path, monkeypatch, closed=((CLOSED_FOLDER, DEST, FILES), (SECOND_FOLDER, SECOND_DEST, SECOND_FILES)))
    src, _series, dirs = world
    engine.export(src, "TAG", "head", declared={**own_all(DEST), SECOND_DEST + "/": SECOND_FOLDER})
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code == 0 and "identical" in said, said
    assert said.count("not verified") == 1 and "%s not verified: no closed source given" % SECOND_DEST in said, said
    tamper(dirs[DEST])
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code != 0 and "tree_sha256" in said, "the directory that is given is checked even when another is missing: " + said


def test_a_dest_no_closed_json_declares_is_refused(world, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--closed", "gfx/other=%s" % dirs[DEST])
    assert code != 0 and "gfx/other" in said and DEST in said and "next: " in said, said


# ------------------------------------------------------------------------------------------------ materialize and apply

def materialize_args(world, tmp_path, *more):
    return ("materialize", "--into", str(tmp_path / "leg"), *more)


def test_materialize_without_the_closed_directory_gives_the_open_tree_and_says_so(world, tmp_path, monkeypatch, capsys):
    src, _series, _dirs = world
    export(world)
    code, said = cli(monkeypatch, capsys, *materialize_args(world, tmp_path))
    assert code == 0, said
    assert said.count(LINE) == 1, said
    assert run(tmp_path / "leg", "rev-parse", "HEAD^{tree}") == tree_of(src, "head", without=[DEST])
    assert not (tmp_path / "leg" / DEST).exists()


def test_materialize_with_an_exported_tree_open_that_is_not_the_open_tree_is_red(world, tmp_path, monkeypatch, capsys):
    src, _series, _dirs = world
    export(world)
    up = upstream_json()
    up["exported_tree_open"] = "0" * 40
    engine.UPSTREAM.write_text(json.dumps(up), encoding="utf-8")
    said = stopped_by(lambda: engine.materialize(tmp_path / "leg"))
    assert said is not None, "a tree that is not the declared one was accepted"
    assert "exported_tree_open" in said and "next: " in said, said


def test_materialize_with_the_closed_directory_gives_exported_tree(world, tmp_path, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    code, said = cli(monkeypatch, capsys, *materialize_args(world, tmp_path, "--closed", "%s=%s" % (DEST, dirs[DEST])))
    assert code == 0, said
    assert "not verified" not in said
    assert run(tmp_path / "leg", "rev-parse", "HEAD^{tree}") == upstream_json()["exported_tree"] == run(src, "rev-parse", "head^{tree}")
    assert (tmp_path / "leg" / DEST / "sub" / "b.h").read_bytes().replace(b"\r\n", b"\n") == FILES["sub/b.h"]
    assert "100644" in run(src, "ls-tree", "head", DEST + "/a.cpp")


def test_materialize_with_a_closed_directory_that_is_not_the_pinned_one_is_red(world, tmp_path, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    tamper(dirs[DEST])
    code, said = cli(monkeypatch, capsys, *materialize_args(world, tmp_path, "--closed", "%s=%s" % (DEST, dirs[DEST])))
    assert code != 0 and "tree_sha256" in said and "next: " in said, said


# ------------------------------------------------------------------------------------------------ --require-closed

@pytest.mark.parametrize("command_line", [("materialize", "--into", "{leg}"), ("verify", "--source", "{src}"), ("apply", "--source", "{src}", "--head", "built")])
def test_require_closed_without_a_directory_is_red_and_names_the_dest_and_the_option(world, tmp_path, monkeypatch, capsys, command_line):
    src, _series, _dirs = world
    export(world)
    argv = [a.format(leg=tmp_path / "leg", src=src) for a in command_line] + ["--require-closed"]
    code, said = cli(monkeypatch, capsys, *argv)
    assert code != 0, said
    assert DEST in said and "--closed" in said and "--require-closed" in said and "next: " in said, said
    assert "identical" not in said and not (tmp_path / "leg").exists()
    if command_line[0] == "apply":
        assert run(src, "branch", "--list", "built") == "", "no branch is made"


def test_require_closed_with_the_directory_rebuilds_exported_tree(world, tmp_path, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    closed = "%s=%s" % (DEST, dirs[DEST])
    code, said = cli(monkeypatch, capsys, "materialize", "--into", str(tmp_path / "leg"), "--require-closed", "--closed", closed)
    assert code == 0, said
    assert run(tmp_path / "leg", "rev-parse", "HEAD^{tree}") == upstream_json()["exported_tree"]
    code, said = cli(monkeypatch, capsys, "verify", "--source", str(src), "--require-closed", "--closed", closed)
    assert code == 0 and "identical" in said and "not verified" not in said, said
    code, said = cli(monkeypatch, capsys, "apply", "--source", str(src), "--head", "built", "--require-closed", "--closed", closed)
    assert code == 0, said
    assert run(src, "rev-parse", "built^{tree}") == upstream_json()["exported_tree"]
    assert run(src, "show", "built:%s/sub/deep/c.txt" % DEST) == "c"


def test_an_option_of_closed_directories_on_a_command_that_has_none_is_refused(world, monkeypatch, capsys):
    src, _series, dirs = world
    code, said = cli(monkeypatch, capsys, "status", "--source", str(src), "--require-closed")
    assert code != 0 and "has no closed directory" in said and "--require-closed" in said and "materialize" in said and "next: " in said, said
