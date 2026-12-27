"""tools/closed.py: the tree_sha256 of a closed directory, the pin that writes CLOSED.json, and the entries it reads.

`tree_sha256` is the sha256 of one line per regular file under the directory, sorted by relative POSIX path: `<sha256 of the bytes>  <path>` and a
newline. These cases are about the new module, so each imports it.

  * a tampered directory hashes differently and `problems` names both hashes; the hash of the blobs in git is the hash of the files on disk;
  * `pin` on a clean checkout writes the commit of its HEAD, the hash of the directory and the suites the files define; a dirty checkout is refused;
  * a malformed CLOSED.json, two dests that overlap and a `--closed` dest nobody declares stop; `lay_in` puts the files in the index as 100644.

    python -m pytest -q tools/tests/test_closed_tree_hash.py
"""
import hashlib
import json
import os
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))

ENV = dict(os.environ, GIT_CONFIG_GLOBAL=os.devnull, GIT_CONFIG_NOSYSTEM="1", GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@example.invalid",
           GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@example.invalid")
DEST = "gfx/shut"
FILES = {"a.cpp": b"int a;\n", "sub/b.h": b"#pragma once\r\n", "TestShut.cpp": b"#ifdef XP_WIN\nTEST(Idwr, One) {}\n#endif\n"}


def git(cwd, *args, env=None):
    done = subprocess.run(["git", "-C", str(cwd), *args], check=True, capture_output=True, env=env or ENV)
    return done.stdout.decode().strip()


def formula(files):
    """The tree_sha256 as the rule states it, written out here and not read from the module."""
    text = "".join("%s  %s\n" % (hashlib.sha256(data).hexdigest(), rel) for rel, data in sorted(files.items()))
    return hashlib.sha256(text.encode("utf-8")).hexdigest()


def put(directory, files):
    for rel, data in files.items():
        (directory / rel).parent.mkdir(parents=True, exist_ok=True)
        (directory / rel).write_bytes(data)


def make_checkout(tmp_path):
    """A git checkout of a private repository: the closed files under firefox/gfx/shut, committed."""
    checkout = tmp_path / "private"
    checkout.mkdir()
    git(checkout, "init", "-q")
    git(checkout, "config", "core.autocrlf", "false")
    put(checkout / "firefox" / "gfx" / "shut", FILES)
    (checkout / "README").write_text("private\n", encoding="utf-8")
    git(checkout, "add", ".")
    git(checkout, "commit", "-qm", "closed files")
    return checkout


def make_series(tmp_path, folders=("gfx/shut",)):
    root = tmp_path / "series"
    for folder in folders:
        (root / folder).mkdir(parents=True)
    (root / "SERIES").write_text("".join(f + "\n" for f in folders), encoding="utf-8")
    return root


def pin(root, checkout, folder="gfx/shut", dest=DEST, path="firefox/gfx/shut"):
    return subprocess.run([sys.executable, "-I", str(TOOLS / "closed.py"), "pin", "--root", str(root), "--folder", folder, "--dest", dest,
                           "--repo", "oss-invisible/DWriteCore", "--path", path, "--checkout", str(checkout)], capture_output=True, text=True)


def write_entry(root, folder, **over):
    data = {"dest": DEST, "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/shut", "commit": "a" * 40, "tree_sha256": "b" * 64,
            "gtest_suites": []}
    data.update(over)
    (root / folder / "CLOSED.json").write_text(json.dumps(data), encoding="utf-8")


def test_the_hash_of_a_directory_is_the_formula_and_a_tampered_file_changes_it_and_is_named(tmp_path):
    import closed
    directory = tmp_path / "dir"
    put(directory, FILES)
    pinned = closed.tree_sha256_of_dir(directory)
    assert pinned == formula(FILES)
    assert closed.files_of_dir(directory) == ["TestShut.cpp", "a.cpp", "sub/b.h"]
    entry = {"folder": "gfx/shut", "dest": DEST, "repo": "oss-invisible/DWriteCore", "path": "firefox/gfx/shut", "commit": "c" * 40,
             "tree_sha256": pinned, "gtest_suites": []}
    assert closed.problems(entry, directory) == []
    (directory / "a.cpp").write_bytes(b"int a; // tampered\n")
    tampered = closed.tree_sha256_of_dir(directory)
    found = closed.problems(entry, directory)
    assert tampered != pinned and len(found) == 1, found
    assert tampered in found[0] and pinned in found[0], found


def test_the_hash_of_the_blobs_in_git_is_the_hash_of_the_files_and_an_absent_dest_is_none(tmp_path):
    import closed
    checkout = make_checkout(tmp_path)
    assert closed.tree_sha256_of_git(checkout, "HEAD", "firefox/gfx/shut") == formula(FILES)
    assert closed.tree_sha256_of_git(checkout, "HEAD", "firefox/gfx/none") is None
    assert closed.tree_sha256_of_git(checkout, "HEAD", "README") is None


def test_pin_writes_the_commit_the_hash_and_the_suites_of_a_clean_checkout(tmp_path):
    import closed
    checkout = make_checkout(tmp_path)
    root = make_series(tmp_path)
    done = pin(root, checkout)
    assert done.returncode == 0, done.stdout + done.stderr
    text = (root / "gfx" / "shut" / "CLOSED.json").read_text(encoding="utf-8")
    data = json.loads(text)
    printed = subprocess.run([sys.executable, "-I", str(TOOLS / "closed.py"), "tree-sha256", str(checkout / "firefox" / "gfx" / "shut")],
                             capture_output=True, text=True, check=True).stdout.strip()
    assert data["commit"] == git(checkout, "rev-parse", "HEAD")
    assert data["tree_sha256"] == printed == formula(FILES)
    assert data["gtest_suites"] == [{"linux_only": False, "suite": "Idwr", "windows_only": True}]
    assert (data["dest"], data["repo"], data["path"]) == (DEST, "oss-invisible/DWriteCore", "firefox/gfx/shut")
    assert text == json.dumps(data, indent=1, ensure_ascii=False, sort_keys=True) + "\n"
    assert [e["dest"] for e in closed.entries(root)] == [DEST]


@pytest.mark.parametrize("change", ["modify", "untracked"])
def test_pin_refuses_a_dirty_checkout_and_writes_nothing(tmp_path, change):
    checkout = make_checkout(tmp_path)
    root = make_series(tmp_path)
    if change == "modify":
        (checkout / "firefox" / "gfx" / "shut" / "a.cpp").write_bytes(b"int a; // edited\n")
    else:
        (checkout / "firefox" / "gfx" / "shut" / "new.cpp").write_bytes(b"int n;\n")
    done = pin(root, checkout)
    assert done.returncode != 0 and "uncommitted or untracked" in done.stdout + done.stderr, done.stdout + done.stderr
    assert not (root / "gfx" / "shut" / "CLOSED.json").exists()


@pytest.mark.parametrize("over, words", [
    ({"commit": "abc"}, "commit"), ({"tree_sha256": "B" * 64}, "tree_sha256"), ({"dest": "/gfx/shut"}, "dest"), ({"dest": "gfx/../shut"}, "dest"),
    ({"dest": "gfx\\shut"}, "dest"), ({"repo": "nowhere"}, "repo"), ({"gtest_suites": [{"suite": "X"}]}, "gtest_suites")])
def test_a_malformed_entry_stops(tmp_path, over, words):
    import closed
    root = make_series(tmp_path)
    write_entry(root, "gfx/shut", **over)
    with pytest.raises(SystemExit) as stop:
        closed.entries(root)
    assert "gfx/shut/CLOSED.json" in str(stop.value) and words in str(stop.value) and "next: " in str(stop.value), stop.value


def test_a_missing_key_and_two_overlapping_dests_stop_and_a_valid_pair_is_read(tmp_path):
    import closed
    root = make_series(tmp_path, ("gfx/shut", "gfx/other"))
    write_entry(root, "gfx/shut")
    (root / "gfx" / "other" / "CLOSED.json").write_text(json.dumps({"dest": "gfx/other"}), encoding="utf-8")
    with pytest.raises(SystemExit) as stop:
        closed.entries(root)
    assert "gfx/other/CLOSED.json" in str(stop.value) and "keys" in str(stop.value), stop.value
    write_entry(root, "gfx/other", dest="gfx/shut/inner")
    with pytest.raises(SystemExit) as stop:
        closed.entries(root)
    assert "overlaps" in str(stop.value), stop.value
    write_entry(root, "gfx/other", dest="gfx/other")
    assert [(e["folder"], e["dest"]) for e in closed.entries(root)] == [("gfx/shut", DEST), ("gfx/other", "gfx/other")]


def test_closed_values_name_a_declared_dest_and_an_existing_directory(tmp_path):
    import closed
    root = make_series(tmp_path)
    write_entry(root, "gfx/shut")
    here = tmp_path / "files"
    here.mkdir()
    assert closed.parse_args(["%s=%s" % (DEST, here)], root) == {DEST: here}
    assert closed.parse_args([], root) == {}
    wrong = (["gfx/nobody=%s" % here], ["%s=%s" % (DEST, tmp_path / "missing")], [DEST], ["%s=%s" % (DEST, here)] * 2)
    for values in wrong:
        with pytest.raises(SystemExit):
            closed.parse_args(values, root)


def test_a_symbolic_link_in_a_closed_directory_stops(tmp_path, monkeypatch):
    import closed
    directory = tmp_path / "dir"
    put(directory, {"a.cpp": b"x\n", "link.cpp": b"y\n"})
    real = os.path.islink     # a link is made by the walk's own test: creating one needs a privilege on some machines
    monkeypatch.setattr(closed.os.path, "islink", lambda path: os.path.basename(path) == "link.cpp" or real(path))
    with pytest.raises(SystemExit) as stop:
        closed.files_of_dir(directory)
    assert "link.cpp" in str(stop.value), stop.value


def test_lay_in_puts_every_file_in_the_index_as_100644(tmp_path):
    import closed
    source = tmp_path / "source"
    source.mkdir()
    git(source, "init", "-q")
    directory = tmp_path / "dir"
    put(directory, FILES)
    env = dict(ENV, GIT_INDEX_FILE=str(tmp_path / "index"))
    closed.lay_in(source, DEST, directory, env)
    listing = git(source, "ls-files", "-s", env=env).splitlines()
    assert sorted((line.split()[0], line.split("\t")[1]) for line in listing) == [
        ("100644", "gfx/shut/TestShut.cpp"), ("100644", "gfx/shut/a.cpp"), ("100644", "gfx/shut/sub/b.h")]
    blob = git(source, "rev-parse", ":gfx/shut/sub/b.h", env=env)
    assert subprocess.run(["git", "-C", str(source), "cat-file", "blob", blob], capture_output=True, check=True).stdout == FILES["sub/b.h"]
