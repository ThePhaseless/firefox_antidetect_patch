"""series-01: a folder that holds CLOSED.json instead of src/ files (tools/closed.py): the files of its `dest` live in a private repository, so the
export never writes them under src/ nor lists them, pins the tree the head holds, and writes `exported_tree_open` beside `exported_tree`.

The source is a tiny repository (a tag and a head). The head adds one file of ours (dom/StealthA.cpp, placed with --own) and the closed directory
gfx/idwr; the series has a folder, platform/idwr, whose CLOSED.json pins that directory. Each test exports it into a throwaway series.

The export is given `--own gfx/idwr/=platform/idwr` as well: a series without closed directories takes that to write the files under
platform/idwr/src, which is the behaviour these tests refuse; one with them owns the files by the CLOSED.json and ignores it.

    python -m pytest tools/tests/test_engine_closed_export.py
"""
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import engine  # noqa: E402
import layout  # noqa: E402
from test_apply_builds_the_layer_stack import run  # noqa: E402

OWN, CLOSED_FOLDER, DEST = "fingerprint/a", "platform/idwr", "gfx/idwr"
SECOND_FOLDER, SECOND_DEST = "platform/idwr2", "gfx/idwr2"
FILES = {"a.cpp": b"int a() { return 1; }\n", "sub/b.h": b"#pragma once\n", "sub/deep/c.txt": b"c\n"}
SECOND_FILES = {"x.cpp": b"int x;\n"}


def tree_sha256(files: dict) -> str:
    """The pin of a closed directory, from its definition: one `<sha256 of the bytes>  <relative path>` line per file, sorted by path."""
    text = "".join("%s  %s\n" % (hashlib.sha256(data).hexdigest(), rel) for rel, data in sorted(files.items()))
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def write_dir(base: Path, files: dict) -> Path:
    for rel, data in files.items():
        (base / rel).parent.mkdir(parents=True, exist_ok=True)
        (base / rel).write_bytes(data)
    return base


def make_world(tmp_path, monkeypatch, closed=((CLOSED_FOLDER, DEST, FILES),)):
    """-> (source repository, series root, {dest: directory with its files}). The head has our own file and every closed directory."""
    src = tmp_path / "firefox"
    src.mkdir()
    run(src, "init", "-q")
    run(src, "config", "core.autocrlf", "false")
    (src / "mozilla.txt").write_bytes(b"one\ntwo\n")
    run(src, "add", ".")
    run(src, "commit", "-qm", "upstream")
    run(src, "tag", "TAG")
    run(src, "checkout", "-q", "-B", "head")
    (src / "dom").mkdir()
    (src / "dom" / "StealthA.cpp").write_bytes(b"// ours\n")
    dirs = {}
    for _folder, dest, files in closed:
        write_dir(src / dest, files)
        dirs[dest] = write_dir(tmp_path / "closed" / dest.replace("/", "-"), files)
    run(src, "add", ".")
    run(src, "commit", "-qm", "ours and closed")
    series = tmp_path / "engine"
    series.mkdir()
    for folder, dest, files in closed:
        (series / folder).mkdir(parents=True)
        (series / folder / "CLOSED.json").write_text(json.dumps(
            {"dest": dest, "repo": "owner/private", "path": "firefox/" + dest, "commit": "1" * 40, "tree_sha256": tree_sha256(files),
             "gtest_suites": []}, indent=1) + "\n", encoding="utf-8")
    (series / "SERIES").write_text("".join(folder + "\n" for folder, _d, _f in closed), encoding="utf-8")
    budget, removed = tmp_path / "hook-budget.json", tmp_path / "removed-budget.json"
    budget.write_text("{}", encoding="utf-8")
    removed.write_text("{}", encoding="utf-8")
    upstream = tmp_path / "UPSTREAM.json"
    upstream.write_text(json.dumps({"mozilla_repository": str(src), "mozilla_tag": "TAG", "source_branch": "head"}), encoding="utf-8")
    for name, value in (("ROOT", series), ("BUDGET", budget), ("REMOVED_BUDGET", removed), ("UPSTREAM", upstream),
                        ("WORKFLOWS_SERIES", tmp_path / "wf-series"), ("WORKFLOWS_ROOT", tmp_path / "wf-root")):
        monkeypatch.setattr(engine, name, value)
    monkeypatch.setattr(layout, "FEATURES", {})
    return src, series, dirs


@pytest.fixture
def world(tmp_path, monkeypatch):
    return make_world(tmp_path, monkeypatch)


def own_all(*dests):
    declared = {"dom/StealthA.cpp": OWN}
    declared.update({d + "/": CLOSED_FOLDER for d in dests})
    return declared


def export(world, head="head", dests=(DEST,)):
    src, _series, _dirs = world
    engine.export(src, "TAG", head, declared=own_all(*dests))


def stopped_by(call):
    """The text of the stop a call ends in, None when it ends without one."""
    try:
        call()
    except SystemExit as stop:
        return str(stop.code)
    return None


def tree_of(src, rev, without=()):
    """The tree of `rev`, with `without` removed, made the plain way: a throwaway index and `git rm --cached`."""
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        env = {**os.environ, "GIT_INDEX_FILE": str(Path(tmp) / "index")}
        for args in (("read-tree", rev),) + tuple(("rm", "-r", "--cached", "-q", d) for d in without):
            subprocess.run(["git", "-C", str(src), *args], check=True, capture_output=True, env=env)
        return subprocess.run(["git", "-C", str(src), "write-tree"], check=True, capture_output=True, env=env).stdout.decode().strip()


def upstream_json():
    return json.loads(engine.UPSTREAM.read_text(encoding="utf-8"))


# ------------------------------------------------------------------------------------------------ what the export writes

def test_the_closed_files_are_not_written_under_src(world):
    src, series, _dirs = world
    export(world)
    assert not (series / CLOSED_FOLDER / "src" / DEST).exists(), "the files of a closed directory stay in the private repository"
    assert [p.relative_to(series).as_posix() for p in series.rglob("*") if p.is_file() and DEST in p.relative_to(series).as_posix()] == []
    assert (series / OWN / "src" / "dom" / "StealthA.cpp").read_bytes() == b"// ours\n", "our own file is written as before"


def test_no_manifest_lists_a_closed_file(world):
    src, series, _dirs = world
    export(world)
    for manifest in series.glob("*/*/MANIFEST.json"):
        data = json.loads(manifest.read_text(encoding="utf-8"))
        listed = [p for field in ("added", "sha256") for p in data[field] if p.startswith(DEST + "/")]
        assert listed == [], "%s lists %s" % (manifest.relative_to(series), listed)
    assert json.loads((series / OWN / "MANIFEST.json").read_text(encoding="utf-8"))["added"] == {"dom/StealthA.cpp": "100644"}


def test_the_closed_folder_stays_in_the_series_with_its_pin(world):
    src, series, _dirs = world
    before = (series / CLOSED_FOLDER / "CLOSED.json").read_bytes()
    export(world)
    assert (series / CLOSED_FOLDER / "CLOSED.json").read_bytes() == before
    listed = (series / "SERIES").read_text(encoding="utf-8").split()
    assert CLOSED_FOLDER in listed and OWN in listed
    assert (series / CLOSED_FOLDER / "MANIFEST.json").is_file() and (series / CLOSED_FOLDER / "FEATURE.md").is_file()
    assert not (series / CLOSED_FOLDER / "src").exists(), "the folder holds the pin and nothing else of the closed directory"
    assert json.loads((series / CLOSED_FOLDER / "MANIFEST.json").read_text(encoding="utf-8"))["added"] == {}


def test_upstream_has_the_whole_tree_and_the_tree_without_the_closed_directories(world):
    src, series, _dirs = world
    export(world)
    up = upstream_json()
    assert up["exported_tree"] == run(src, "rev-parse", "head^{tree}")
    open_tree = tree_of(src, "head", without=[DEST])
    assert up.get("exported_tree_open") == open_tree != up["exported_tree"]
    names = run(src, "ls-tree", "-r", "--name-only", open_tree).splitlines()
    assert "dom/StealthA.cpp" in names and "mozilla.txt" in names and not [n for n in names if n.startswith(DEST + "/")]


def test_two_closed_directories_are_both_left_out_of_the_open_tree(tmp_path, monkeypatch):
    world = make_world(tmp_path, monkeypatch, closed=((CLOSED_FOLDER, DEST, FILES), (SECOND_FOLDER, SECOND_DEST, SECOND_FILES)))
    src, series, _dirs = world
    engine.export(src, "TAG", "head", declared={**own_all(DEST), SECOND_DEST + "/": SECOND_FOLDER})
    assert not (series / SECOND_FOLDER / "src").exists() and not (series / CLOSED_FOLDER / "src" / DEST).exists()
    assert upstream_json().get("exported_tree_open") == tree_of(src, "head", without=[DEST, SECOND_DEST])


# ------------------------------------------------------------------------------------------------ what stops it

def commit_change(src, rel, data):
    (src / rel).write_bytes(data)
    run(src, "add", "-A")
    run(src, "commit", "-qm", "change " + rel)


def written(series):
    return sorted(p.relative_to(series).as_posix() for p in series.rglob("*") if p.is_file())


def test_a_head_whose_closed_files_differ_from_the_pin_stops_the_export_before_it_writes(world):
    src, series, _dirs = world
    commit_change(src, DEST + "/a.cpp", b"int a() { return 2; }\n")
    before = written(series)
    said = stopped_by(lambda: export(world))
    assert said is not None, "the export went on with a closed directory the CLOSED.json does not pin"
    assert DEST in said and tree_sha256(FILES) in said and "tree_sha256" in said and "next: " in said, said
    assert written(series) == before and "exported_tree" not in upstream_json(), "nothing is written"


def test_a_head_without_the_closed_directory_stops_the_export_before_it_writes(world):
    src, series, _dirs = world
    run(src, "rm", "-rq", DEST)
    run(src, "commit", "-qm", "no closed directory")
    before = written(series)
    said = stopped_by(lambda: export(world))
    assert said is not None, "the export went on with a head that has no closed directory"
    assert DEST in said and "has no" in said and "next: " in said, said
    assert written(series) == before
