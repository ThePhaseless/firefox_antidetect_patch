#!/usr/bin/env python3
"""The tree's `juggler/` is the union of the series' `<folder>/src/juggler/`, file for file and byte for byte.

The core's `prove` of the `node:` rows builds `juggler/` as that union (every `<folder>/src/juggler/**` of the series, laid side by side), and `materialize` builds the
tree's `juggler/` from Mozilla's tag, the series' patches and the same `src` files. Two constructions of one directory: this check reads both and is red when they come apart,
so that the tests the core runs on its union are the tests of the juggler/ the build compiles, and one cannot change without the other (series-01: the series is what the export
wrote, and the tree is what the series gives).

A `src` folder of the series is the first directory called `src` along a path (`<group>/<folder>/src`, three deep for `fingerprint/js-surface/branding`); the walk does not go
below it (a Rust crate has its own `src/` further down), and skips `.git`. The files of `<src>/juggler/` are `juggler/<path>` of the union.

    python3 scripts/ci/juggler_union.py --series .series --tree .

One RED line per problem, each with where, what, how to fix it and the rule:
  - a path that two folders both have (the union has no order: one of the two files is dropped);
  - a file of the union that the tree's juggler/ lacks (the folder it comes from is named);
  - a file of the tree's juggler/ that no folder has (a hooks.patch of a folder or Mozilla's tag put it there, and the core's union does not have it);
  - the same path with other bytes (the folder and the sha256 of both).
Exit 0 and one `OK <files> files of <folders> folders` line when the two are the same, 1 when they are not, 2 on bad usage, a series or a tree-juggler/ that is not
there, or a series with no `<folder>/src/juggler/` at all (a check that read nothing is never a pass).
"""
from __future__ import annotations

import argparse
import hashlib
import os
import sys
from pathlib import Path

RULE = "Rule: series-01 (the series is what export wrote, the tree is what the series gives): the tree's juggler/ is the union of the series' <folder>/src/juggler/"


def src_folders(series: Path) -> list:
    """Every `src` directory of the series, the first of its path (not descended into), without .git: [Path], sorted."""
    found = []
    for base, dirs, _names in os.walk(series):
        dirs[:] = [d for d in dirs if d != ".git"]
        if "src" in dirs:
            found.append(Path(base) / "src")
            dirs.remove("src")
    return sorted(found)


def files_under(root: Path) -> dict:
    """{path relative to root, posix: absolute Path} of every file under root."""
    out = {}
    for base, _dirs, names in os.walk(root):
        for name in names:
            path = Path(base) / name
            out[path.relative_to(root).as_posix()] = path
    return out


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def union(series: Path) -> tuple:
    """({`juggler/<rel>`: [(folder, Path)]}, [folders with a juggler/]); the folder is the parent of its src, relative to the series, posix."""
    files, folders = {}, []
    for src in src_folders(series):
        if not (src / "juggler").is_dir():
            continue
        folder = src.parent.relative_to(series).as_posix()
        folders.append(folder)
        for rel, path in files_under(src / "juggler").items():
            files.setdefault("juggler/" + rel, []).append((folder, path))
    return files, folders


def problems(series: Path, tree: Path) -> tuple:
    """([one line per problem], number of files of the union, number of folders): the series' union against <tree>/juggler/."""
    series_files, folders = union(series)
    tree_files = {"juggler/" + rel: path for rel, path in files_under(tree / "juggler").items()}
    out = []
    for rel in sorted(series_files):
        owners = series_files[rel]
        if len(owners) > 1:
            out.append("RED %s: the series has it in %d folders (%s). Fix: keep it in one of them (git rm the other, in the source repository, then export): "
                       "the union has no order, so which one the core's prove builds is not the one the tree has. %s"
                       % (rel, len(owners), ", ".join(f + "/src" for f, _p in owners), RULE))
            continue
        folder, path = owners[0]
        if rel not in tree_files:
            out.append("RED %s: the series has it (%s/src/%s) and the tree's juggler/ does not. Fix: run `python tools/engine.py materialize` again from this series, or "
                       "export the source branch if %s/src is behind it (never write the tree by hand). %s" % (rel, folder, rel, folder, RULE))
        elif sha256(path) != sha256(tree_files[rel]):
            out.append("RED %s: its bytes differ: the series' %s/src/%s has sha256 %s, the tree's has %s. Fix: a hooks.patch of another folder edits this file "
                       "(it must not: a folder's own file is only its src), or %s/src is not the head the tree was built from; export the source branch. %s"
                       % (rel, folder, rel, sha256(path), sha256(tree_files[rel]), folder, RULE))
    for rel in sorted(set(tree_files) - set(series_files)):
        out.append("RED %s: the tree's juggler/ has it and no folder of the series has it in <folder>/src/juggler (a hooks.patch or Mozilla's tag put it there; "
                   "the core's prove builds its union without it). Fix: move the file into a folder's src/juggler in the source repository and export, or have the "
                   "core's union read this file from where it is. %s" % (rel, RULE))
    return out, len(series_files), len(folders)


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--series", required=True, help="the series checkout (`.series` in the job `tree`)")
    ap.add_argument("--tree", required=True, help="the materialized source tree (`.` in the job `tree`); its juggler/ is compared")
    args = ap.parse_args(argv)
    series, tree = Path(args.series), Path(args.tree)
    if not series.is_dir():
        print("the series %s is not a directory: nothing to compare (--series <series checkout>)" % series, file=sys.stderr)
        return 2
    if not (tree / "juggler").is_dir():
        print("%s has no juggler/: the tree is not materialized there (--tree <the folder `engine.py materialize --into` wrote>)" % tree, file=sys.stderr)
        return 2
    _files, folders = union(series)
    if not folders:
        print("the series %s has no <folder>/src/juggler/: a union of nothing proves nothing (--series <series checkout>)" % series, file=sys.stderr)
        return 2
    found, count, folder_count = problems(series, tree)
    for line in found:
        print(line)
    if found:
        return 1
    print("OK %d files of %d folders: the tree's juggler/ is the union of the series' <folder>/src/juggler, byte for byte" % (count, folder_count))
    return 0


if __name__ == "__main__":
    sys.exit(main())
