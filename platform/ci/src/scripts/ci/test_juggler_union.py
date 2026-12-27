#!/usr/bin/env python3
"""scripts/ci/juggler_union.py: the tree's juggler/ is the union of the series' <folder>/src/juggler/, against toy series and trees made here.

  1. equal: green, with the count of files and folders in the OK line;
  2. different bytes, a file the tree lacks, a file the tree has in excess, a path in two folders: red, and the line names the file and the folder;
  3. a `src/` below `<folder>/src/` (a Rust crate's) is not a folder of the series: its juggler/ does not count;
  4. no juggler/ in the tree, no series, a series with no juggler: exit 2, never 0.

    python3 scripts/ci/test_juggler_union.py        (or python -m pytest scripts/ci/test_juggler_union.py)
"""
from __future__ import annotations

import hashlib
import subprocess
import sys
import tempfile
from pathlib import Path

HERE = Path(__file__).resolve().parent
SCRIPT = HERE / "juggler_union.py"


def put(root, rel, text):
    path = Path(root) / rel
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(text.encode("utf-8"))


def run(series, tree):
    done = subprocess.run([sys.executable, str(SCRIPT), "--series", str(series), "--tree", str(tree)], capture_output=True, text=True, encoding="utf-8")
    return done.returncode, done.stdout, done.stderr


def toy(tmp):
    """A series with two folders that have a juggler/, one that has none, and a tree that is their union."""
    series, tree = Path(tmp) / "series", Path(tmp) / "tree"
    put(series, "fingerprint/a/src/juggler/Main.js", "main\n")
    put(series, "fingerprint/a/src/juggler/protocol/Page.js", "page\n")
    put(series, "platform/b/src/juggler/Extra.js", "extra\n")
    put(series, "platform/c/src/other/File.js", "not juggler\n")
    put(series, "platform/c/hooks.patch", "patch\n")
    put(series, ".git/src/juggler/Ignored.js", "inside .git\n")
    put(tree, "juggler/Main.js", "main\n")
    put(tree, "juggler/protocol/Page.js", "page\n")
    put(tree, "juggler/Extra.js", "extra\n")
    return series, tree


def test_equal_is_green_and_says_how_many():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        code, out, _err = run(series, tree)
        assert code == 0, out
        assert out.startswith("OK 3 files of 2 folders"), out


def test_other_bytes_are_red_and_name_the_file_the_folder_and_both_hashes():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        put(tree, "juggler/protocol/Page.js", "page, edited\n")
        code, out, _err = run(series, tree)
        assert code == 1, out
        lines = out.splitlines()
        assert len(lines) == 1, out
        assert "fingerprint/a/src/juggler/protocol/Page.js" in lines[0] and "differ" in lines[0] and "Fix:" in lines[0] and "Rule:" in lines[0]
        assert hashlib.sha256(b"page\n").hexdigest() in lines[0] and hashlib.sha256(b"page, edited\n").hexdigest() in lines[0]


def test_a_file_the_tree_lacks_is_red_and_names_its_folder():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        (tree / "juggler" / "Extra.js").unlink()
        code, out, _err = run(series, tree)
        assert code == 1 and len(out.splitlines()) == 1, out
        assert "juggler/Extra.js" in out and "platform/b" in out and "does not" in out, out


def test_a_file_in_excess_in_the_tree_is_red():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        put(tree, "juggler/FromAHook.js", "a hooks.patch put it here\n")
        code, out, _err = run(series, tree)
        assert code == 1 and len(out.splitlines()) == 1, out
        assert "juggler/FromAHook.js" in out and "no folder of the series has it" in out, out


def test_a_path_in_two_folders_is_red_and_names_both_even_with_the_same_bytes():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        put(series, "platform/b/src/juggler/Main.js", "main\n")
        code, out, _err = run(series, tree)
        assert code == 1 and len(out.splitlines()) == 1, out
        assert "juggler/Main.js" in out and "fingerprint/a" in out and "platform/b" in out, out


def test_a_src_below_a_src_is_not_a_folder_of_the_series():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        # a crate under platform/b/src has its own src/, and a juggler/ in it would be the crate's, not the series'
        put(series, "platform/b/src/crate/src/juggler/Crate.js", "a crate's file\n")
        put(series, "platform/b/src/crate/Cargo.toml", "[package]\n")
        code, out, _err = run(series, tree)
        assert code == 0, out
        assert out.startswith("OK 3 files of 2 folders"), out


def test_no_juggler_in_the_tree_is_2():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        for path in sorted((tree / "juggler").rglob("*"), reverse=True):
            path.unlink() if path.is_file() else path.rmdir()
        (tree / "juggler").rmdir()
        code, out, err = run(series, tree)
        assert code == 2 and out == "" and "juggler/" in err, (code, out, err)


def test_no_series_is_2():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = toy(tmp)
        code, out, err = run(Path(tmp) / "absent", tree)
        assert code == 2 and out == "" and "series" in err, (code, out, err)


def test_a_series_with_no_juggler_is_2():
    with tempfile.TemporaryDirectory() as tmp:
        series, tree = Path(tmp) / "series", Path(tmp) / "tree"
        put(series, "platform/c/src/other/File.js", "not juggler\n")
        put(tree, "juggler/Main.js", "main\n")
        code, out, err = run(series, tree)
        assert code == 2 and out == "" and "src/juggler" in err, (code, out, err)


def main() -> int:
    failures = 0
    tests = [(n, f) for n, f in sorted(globals().items()) if n.startswith("test_") and callable(f)]
    for name, fn in tests:
        try:
            fn()
        except Exception as exc:  # noqa: BLE001
            print("FAIL  %s: %s: %s" % (name, type(exc).__name__, exc))
            failures += 1
        else:
            print("ok    %s" % name)
    print("%d/%d cases as expected" % (len(tests) - failures, len(tests)))
    return 1 if failures else 0


if __name__ == "__main__":
    sys.exit(main())
