"""series-01: the commands that read the whole series treat a closed directory (tools/closed.py) as `verify` and `materialize` do.

  * `port --closed <dest>=<dir>` lays the closed files into the layers it replays, so the branch it makes holds them and the export that follows
    finds the dest in its head; without the option the branch has none of them;
  * `check` judges tools/gtest-suites.json once, so the line `<dest> not verified: no closed source given` comes once per run, and not at all for a
    dest it was given a directory for.

On the toy of test_engine_closed_export.py, with a second Mozilla tag that moves the one file the series does not touch.

    python -m pytest tools/tests/test_engine_closed_port.py
"""
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import engine  # noqa: E402
from test_apply_builds_the_layer_stack import run  # noqa: E402
from test_engine_closed_export import DEST, FILES, export, stopped_by, upstream_json, world  # noqa: E402,F401
from test_engine_closed_verify import LINE, cli  # noqa: E402


def new_tag(src, name="NEW"):
    run(src, "checkout", "-q", "-B", "up-" + name, "TAG")
    (src / "mozilla.txt").write_bytes(b"zero\none\ntwo\n")
    run(src, "commit", "-qam", "upstream " + name)
    run(src, "tag", name)


def names(src, rev):
    return run(src, "ls-tree", "-r", "--name-only", rev).splitlines()


def test_a_port_with_the_closed_directory_makes_a_branch_that_holds_its_files(world, monkeypatch, capsys):
    src, _series, dirs = world
    export(world)
    new_tag(src)
    code, said = cli(monkeypatch, capsys, "port", "--to", "NEW", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code == 0, said
    held = [n for n in names(src, "port/NEW") if n.startswith(DEST + "/")]
    assert held == sorted(DEST + "/" + rel for rel in FILES), held
    assert run(src, "show", "port/NEW:%s/sub/deep/c.txt" % DEST) == "c"
    assert "dom/StealthA.cpp" in names(src, "port/NEW") and run(src, "show", "port/NEW:mozilla.txt") == "zero\none\ntwo"
    assert upstream_json()["mozilla_tag"] == "NEW", "the port wrote the tag it moved to"


def test_the_export_after_a_port_with_the_closed_directory_finds_the_dest(world, monkeypatch, capsys):
    src, series, dirs = world
    export(world)
    new_tag(src)
    code, said = cli(monkeypatch, capsys, "port", "--to", "NEW", "--source", str(src), "--closed", "%s=%s" % (DEST, dirs[DEST]))
    assert code == 0, said
    assert stopped_by(lambda: engine.export(src, "NEW", "port/NEW", declared={"dom/StealthA.cpp": "fingerprint/a"})) is None
    assert upstream_json()["exported_tree"] == run(src, "rev-parse", "port/NEW^{tree}")


def test_a_port_without_the_closed_directory_makes_a_branch_the_export_refuses(world, monkeypatch, capsys):
    src, _series, _dirs = world
    export(world)
    new_tag(src)
    code, said = cli(monkeypatch, capsys, "port", "--to", "NEW", "--source", str(src))
    assert code == 0, said
    assert [n for n in names(src, "port/NEW") if n.startswith(DEST + "/")] == []
    said = stopped_by(lambda: engine.export(src, "NEW", "port/NEW", declared={"dom/StealthA.cpp": "fingerprint/a"}))
    assert said is not None and DEST in said and "has no" in said, said


def test_check_says_a_closed_dest_was_not_verified_once(world, capsys):
    src, _series, dirs = world
    export(world)
    capsys.readouterr()
    engine.check(src, None)
    assert capsys.readouterr().out.count(LINE) == 1, "with the source the gtest list is judged once, with the tree"
    engine.check(None, None)
    assert capsys.readouterr().out.count(LINE) == 1, "without the source too"
    engine.check(src, None, closed_dirs=dirs)
    assert LINE not in capsys.readouterr().out, "a dest given a directory is verified, not named"
