"""`port` resolves by itself the conflicts that are additions only: we add lines, and Mozilla added lines around them.

A file is resolved when every conflict of it (`git merge-file --diff3`) has all of the base lines, in order, both in Mozilla's side
and in ours: nothing of Mozilla's was changed or removed under us, and we changed or removed nothing. The result is Mozilla's side
with our lines added before the base line that followed them (after what Mozilla added at the same place; in a moz.build, a list
that both sides keep sorted stays sorted). A line that Mozilla adds too is written once, and only when the conflict has nothing
but such lines: under an `#ifdef` of each side the two are not the same line. One conflict of a file
that is anything else leaves the whole file with its markers, to be resolved by hand.
"""
import os
import re
import subprocess
import tempfile
from pathlib import Path

#: A moz.build list entry: the lists are StrictOrderingOnAppendList, an unsorted one stops configure.
ENTRY = re.compile(rb'^\s*"[^"]*",\s*$')
#: A line that must not be there twice, when Mozilla adds the one we add.
ONCE = re.compile(rb'^\s*("[^"]*",|#\s*include\s.*)\s*$')


def _positions(base: list, side: list):
    """Where each line of `base` is in `side`, in order; None when `side` does not keep them all."""
    found, at = [], 0
    for line in base:
        while at < len(side) and side[at] != line:
            at += 1
        if at == len(side):
            return None
        found.append(at)
        at += 1
    return found


def _resolve_hunk(mozilla: list, base: list, ours: list, sorted_lists: bool):
    in_mozilla, in_ours = _positions(base, mozilla), _positions(base, ours)
    if in_mozilla is None or in_ours is None:
        return None
    if sorted_lists and not base and all(ENTRY.match(l) for l in mozilla + ours):
        key = lambda l: l.strip().lower()
        if mozilla == sorted(mozilla, key=key) and ours == sorted(ours, key=key):
            return sorted(mozilla + [l for l in ours if l not in mozilla], key=key)
    added = [[] for _ in range(len(base) + 1)]        # our lines, by the number of base lines before them
    seen, dropped = 0, False
    for i, line in enumerate(ours):
        if seen < len(base) and i == in_ours[seen]:
            seen += 1
        elif ONCE.match(line) and line in mozilla:
            dropped = True
        else:
            added[seen].append(line)
    # Ours is Mozilla's line only when nothing else of the conflict can put the two under different conditions (`#ifdef`, `if`).
    if dropped and not all(ONCE.match(l) or not l.strip() for l in mozilla + ours if l not in base):
        return None
    out, start = [], 0
    for k, run in enumerate(added):
        end = in_mozilla[k] if k < len(base) else len(mozilla)
        out += mozilla[start:end] + run
        start = end
    return out


def merge_additions(path: str, mozilla: bytes, base: bytes, ours: bytes):
    """The merged content of the file at `path` when every conflict in it is additions only, else None."""
    sorted_lists = path.endswith(("moz.build", ".mozbuild"))
    if b"\0" in mozilla or b"\0" in base or b"\0" in ours:
        return None
    with tempfile.TemporaryDirectory() as tmp:
        paths = []
        for name, data in (("mozilla", mozilla), ("base", base), ("ours", ours)):
            paths.append(Path(tmp) / name)
            paths[-1].write_bytes(data)
        done = subprocess.run(["git", "merge-file", "-p", "--diff3", "--marker-size=32", *map(str, paths)], capture_output=True)
    if not 0 < done.returncode < 128:
        return None
    out, sides, side = [], None, 0
    for line in done.stdout.splitlines(keepends=True):
        if sides is None and line.startswith(b"<" * 32):
            sides, side = ([], [], []), 0
        elif sides is not None and side == 0 and line.startswith(b"|" * 32):
            side = 1
        elif sides is not None and side == 1 and line.startswith(b"=" * 32):
            side = 2
        elif sides is not None and side == 2 and line.startswith(b">" * 32):
            merged = _resolve_hunk(*sides, sorted_lists)
            if merged is None:
                return None
            out += merged
            sides = None
        elif sides is None:
            out.append(line)
        else:
            sides[side].append(line)
    return b"".join(out)


def resolve(source: Path, mozilla: str, base: str, ours: str, tree: str, conflicts: list) -> tuple:
    """(tree, resolved, left): the merge's `tree` with every additions-only file of `conflicts` written resolved. `mozilla`, `base`
    and `ours` are the three commits `git merge-tree` merged; a file one of them does not have (add, delete) is left."""
    def run(*args, **kw):
        return subprocess.run(["git", "-C", str(source), *args], capture_output=True, **kw)

    resolved, left, entries = [], [], []
    for path in conflicts:
        blobs = [run("cat-file", "blob", "%s:%s" % (rev, path)) for rev in (mozilla, base, ours)]
        merged = None if any(b.returncode for b in blobs) else merge_additions(path, *(b.stdout for b in blobs))
        if merged is None:
            left.append(path)
            continue
        mode = run("ls-tree", tree, "--", path, check=True).stdout.split()[0].decode()
        blob = run("hash-object", "-w", "--stdin", input=merged, check=True).stdout.strip().decode()
        entries.append("%s,%s,%s" % (mode, blob, path))
        resolved.append(path)
    if entries:
        with tempfile.TemporaryDirectory() as tmp:
            env = dict(os.environ, GIT_INDEX_FILE=str(Path(tmp) / "index"))
            run("read-tree", tree, env=env, check=True)
            for entry in entries:
                run("update-index", "--add", "--cacheinfo", entry, env=env, check=True)
            tree = run("write-tree", "--missing-ok", env=env, check=True).stdout.strip().decode()      # port-dry: a partial clone
    return tree, resolved, left
