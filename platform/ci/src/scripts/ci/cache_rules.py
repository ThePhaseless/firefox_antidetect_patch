#!/usr/bin/env python3
"""When a leg's compile cache is saved, and which old entries go after it.

    cache_rules.py snapshot --dir D --out F
        after the restore: which objects the leg starts from
    cache_rules.py worth --stats sccache-stats.txt --dir D --restored F
        prints save=true|false for $GITHUB_OUTPUT, and how many objects it counted
    cache_rules.py heat --leg L --stats sccache-stats.txt
        for the step summary: whether this build was cold or warm, from its hits
    cache_rules.py still-copy --from D --to S
        before the save: a copy of the folder sccache writes to, which nothing writes to, for actions/cache to archive
    cache_rules.py trim --run R --attempt A --ref refs/heads/main
        after this run's saves: this ref's older entries of the legs it saved
    cache_rules.py guard
        for the step summary: what enters the compile's key and can move by itself

Worth it: the node uploads at about 5 MB/s, so an entry of 4-5 GB costs about 15
minutes of a machine paid by the hour. A run after a small fix recompiled a handful
of objects and the next run loses seconds without them, so it does not save. Two
witnesses, and either saves: sccache's count, and what is on disk that the restore did
not bring, because a server that restarted counts from zero (run 40593659072). And never
an entry that holds next to nothing, on any leg: the next run restores only the newest.

Still copy: sccache goes on writing to its folder while the build compiles (and sets the times of a file on every hit). In run 49106034642, on both legs, tar read a
file that changed ("file changed as we read it") and exited 1, the action only warned ("Failed to save") and the entry was not saved, so the next run started cold. The copy is made of real files (a hard link shares the
inode and its times, and tar fails again), with their times kept (sccache orders its files by them). A file that vanishes while it is copied is counted and left
out. It does not start unless the disk has twice the folder's size and a margin free (the copy, and the archive that actions/cache writes beside it before it uploads it). Any other error is said
with ::error:: (where, what) and the exit code is 1, so the save does not start; a copy that failed half way is removed, never left for the save to archive.

Trim: the repository's caches are over their quota (504 of 500 GB) and GitHub evicts
by itself, without knowing which entries matter. Every entry this removes is proved
to belong to this ref and to a leg this run saved: other refs belong to other work
on the same repository and are never touched. It needs actions: write, which is why
it runs in a job on GitHub's runners and never on the node.

Standard library only, from the series' own copy: no source tree needed.
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import subprocess
import sys
import time
import urllib.error
import urllib.parse
import urllib.request
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))

import legs  # noqa: E402

# Objects compiled by this build, below which its entry is not worth the upload: one.
# It was 300 when a node uploaded at about 5 MB/s, and a set that misses on every run
# and stays below it is never saved, so every run compiles it again: the Windows leg
# compiled the same 284 objects, mostly Rust, on every run from 2026-11-03 to 11-04
# (Rust hits 76.5%), the Linux leg the same 60. A leg's runner uploads a 2.1 GB entry
# in 12 s (about 300 MB/s, run 41819266470), while its link goes on.
NEW_OBJECTS_WORTH_SAVING = 1
NEW_BYTES_WORTH_SAVING = 2**30
# A whole leg has about 5,500. Fewer than this is a build that stopped early.
ENTRY_OBJECTS_FLOOR = 1000
# Fewer compiles than this say nothing about the cache: a server that restarted.
HEAT_MIN_COMPILES = 100
KEEP_NEWEST = 2
# The entries with a run in their key. Each is <prefix><leg>-<run>-<attempt>.
PREFIXES = ("sccache-",)
# The environment that can move a compile's key.
KEY_ENV = re.compile(r"^(CARGO|RUSTUP|SDKROOT|CCC_|SCCACHE_C|CPATH|C_INCLUDE|CPLUS)")


def new_objects(stats: str):
    """What sccache compiled and stored, from --show-stats: every miss is an object
    written, less those it failed to store. None if the statistics say nothing."""
    misses = re.search(r"^Cache misses\s+(\d+)\s*$", stats, re.M)
    if not misses:
        return None
    errors = re.search(r"^Cache write errors\s+(\d+)\s*$", stats, re.M)
    return max(0, int(misses.group(1)) - (int(errors.group(1)) if errors else 0))


def objects_on_disk(directory: Path) -> dict:
    """relative path -> size of what a sccache directory holds as compiled objects:
    its preprocessor cache and its own files are not objects."""
    found = {}
    try:
        for path in directory.rglob("*"):
            relative = path.relative_to(directory)
            if relative.parts[0] != "preprocessor" and not relative.name.startswith(".") and path.is_file():
                found[relative.as_posix()] = path.stat().st_size
    except OSError:
        pass
    return found


def grown(now: dict, restored) -> tuple:
    """(objects, bytes) on disk that the restore did not bring; None when unknown."""
    if restored is None:
        return None
    new = [size for name, size in now.items() if name not in restored]
    return len(new), sum(new)


def worth_saving(stats: str, threshold: int = NEW_OBJECTS_WORTH_SAVING, now=None, restored=None) -> tuple:
    """(save or not, why). `now` is what the directory holds, `restored` the names it
    held after the restore. A witness that cannot say saves: losing a build's objects
    costs far more than one needless upload. An entry next to empty never does, because
    it would become what the next run restores."""
    if now is not None and len(now) < ENTRY_OBJECTS_FLOOR:
        return False, "%d objects in the directory, below %d: an entry this small would be the next run's start" % (len(now), ENTRY_OBJECTS_FLOOR)
    count = new_objects(stats)
    if count is not None and count >= threshold:
        return True, "%d new objects, at least %d: saving" % (count, threshold)
    on_disk = grown(now, restored) if now is not None else None
    if on_disk is not None and (on_disk[0] >= threshold or on_disk[1] >= NEW_BYTES_WORTH_SAVING):
        return True, "%d objects and %d MB on disk that the restore did not bring: saving" % (on_disk[0], on_disk[1] // 2**20)
    if count is None:
        return True, "no object count in the statistics, saving"
    if now is not None and on_disk is None:
        return True, "%d new objects, but nothing to compare the disk with: saving" % count
    if on_disk is None:
        return False, "%d new objects, below %d: not worth the upload" % (count, threshold)
    return False, "%d new objects and %d on disk, below %d: not worth the upload" % (count, on_disk[0], threshold)


def heat(stats: str, leg: str) -> str:
    """Whether the build was cold or warm, from the hits it really had: an entry that
    restores and matches nothing reads, until here, like a good one."""
    hits = re.search(r"^Cache hits\s+(\d+)\s*$", stats, re.M)
    misses = re.search(r"^Cache misses\s+(\d+)\s*$", stats, re.M)
    if not hits or not misses:
        return "compile cache: %s has no counts, cold or warm cannot be said" % leg
    hit, miss = int(hits.group(1)), int(misses.group(1))
    total = hit + miss
    if total < HEAT_MIN_COMPILES:
        return "compile cache: %s counted only %d compiles, so a restarted server or a build that stopped: cold or warm cannot be said" % (leg, total)
    return "compile cache: %s was %s, %d hits of %d compiles (%.1f%%)" % (
        leg, "WARM" if hit * 2 >= total else "COLD", hit, total, 100.0 * hit / total)


def to_delete(caches, ref, leg, run, attempt, prefix="sccache-", keep=KEEP_NEWEST) -> list:
    """The ids of the entries to delete for one leg: nothing unless this run saved
    that leg's entry on this ref, and never another ref's or another leg's."""
    start = "%s%s-" % (prefix, leg)
    mine = [c for c in caches if c.get("ref") == ref and c.get("key", "").startswith(start)
            and re.fullmatch(r"\d+-\d+", c["key"][len(start):])]
    if "%s%s-%s" % (start, run, attempt) not in [c["key"] for c in mine]:
        return []
    mine.sort(key=lambda c: c.get("created_at", ""), reverse=True)
    kept, older = mine[:keep], mine[keep:]
    # Entries that slipped through small must not push a good one out.
    largest = max(older, key=lambda c: c.get("size_in_bytes", 0), default=None)
    if largest and largest.get("size_in_bytes", 0) > 2 * max(c.get("size_in_bytes", 0) for c in kept):
        older.remove(largest)
    return [c["id"] for c in older]


class StillCopyError(Exception):
    """A copy that cannot be made whole, with where and what."""


# Free space the copy needs besides twice the folder (the copy, and the archive that actions/cache writes beside it before the upload, at most as big as the copy):
# 16 GB, the whole use of the worse leg. Run 49106034642, memwatch.log of both legs, free GB: Windows 304 at the start of the build, 296 when the save began, 289 at
# the end of the job; Linux 313, 304, 297. After the save the rest of the job used 7 GB on both; the whole build with the rest of the job used 15 on Windows and 16 on
# Linux, more than twice what is left to do after the save. The cache was 2 GiB.
STILL_COPY_MARGIN_BYTES = 16 * 2**30


def folder_bytes(folder: Path) -> int:
    """The sum of the sizes of the files under `folder`; a file that is gone while it is measured is left out."""
    total = 0
    for here, _, names in os.walk(folder):
        for name in names:
            try:
                total += os.lstat(os.path.join(here, name)).st_size
            except OSError:
                pass
    return total


def free_bytes(path: Path) -> int:
    """The free bytes of the disk that `path` is, or would be, on: asked of its first ancestor that exists."""
    while not path.is_dir():
        path = path.parent
    return shutil.disk_usage(path).free


def still_copy(src: Path, dst: Path, copy=shutil.copy2) -> tuple:
    """Copy the folder `src` to `dst` (emptied first) as real files with their times; -> (files, bytes, vanished). A file or folder that is gone from `src` by the time it is
    copied is counted in `vanished` and left out; every other OSError raises StillCopyError("<where>: <what>"). Below
    twice the size of `src` plus STILL_COPY_MARGIN_BYTES free on the disk of `dst`, nothing is written. A copy that fails after it began is removed, and the error says it when it cannot be."""
    if not src.is_dir():
        raise StillCopyError("%s: not a folder, nothing to copy" % src)
    try:
        if dst.is_symlink() or dst.is_file():
            dst.unlink()
        elif dst.exists():
            shutil.rmtree(dst)
    except OSError as exc:
        raise StillCopyError("%s: cannot be emptied: %s" % (dst, exc)) from exc
    size = folder_bytes(src)
    try:
        available = free_bytes(dst)
    except OSError as exc:
        raise StillCopyError("%s: the free space of its disk cannot be read: %s" % (dst, exc)) from exc
    needed = 2 * size + STILL_COPY_MARGIN_BYTES
    if available < needed:
        raise StillCopyError("%s: %.1f GiB free, %.1f GiB needed (twice the %.1f GiB of %s, for the copy and its archive, and %.1f GiB of margin); nothing is written. "
                             "To fix: delete what the leg no longer needs on that disk before this step, or give the leg a runner with a bigger disk (RUNNER, scripts/ci/legs.py)"
                             % (dst, available / 2**30, needed / 2**30, size / 2**30, src, STILL_COPY_MARGIN_BYTES / 2**30))
    try:
        dst.mkdir(parents=True)
    except OSError as exc:
        raise StillCopyError("%s: cannot be created: %s" % (dst, exc)) from exc
    totals = {"files": 0, "bytes": 0, "vanished": 0}

    def walk(source: Path, target: Path) -> None:
        try:
            with os.scandir(source) as listing:
                entries = list(listing)
        except FileNotFoundError:
            totals["vanished"] += 1
            return
        except OSError as exc:
            raise StillCopyError("%s: cannot be listed: %s" % (source, exc)) from exc
        for entry in entries:
            here, there = Path(entry.path), target / entry.name
            try:
                if entry.is_dir(follow_symlinks=False):
                    there.mkdir()
                    walk(here, there)
                elif entry.is_symlink():
                    os.symlink(os.readlink(here), there)
                    totals["files"] += 1
                else:
                    copy(here, there, follow_symlinks=False)
                    totals["files"] += 1
                    totals["bytes"] += there.stat().st_size
            except OSError as exc:
                if not os.path.lexists(here):
                    totals["vanished"] += 1
                    continue
                raise StillCopyError("%s: cannot be copied to %s: %s" % (here, there, exc)) from exc

    try:
        walk(src, dst)
    except StillCopyError as failed:
        try:
            shutil.rmtree(dst)
        except OSError as exc:
            raise StillCopyError("%s; and %s cannot be removed either, so it holds a copy that is not whole: %s" % (failed, dst, exc)) from failed
        raise
    return totals["files"], totals["bytes"], totals["vanished"]


def sha256_of(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(2**20), b""):
            h.update(chunk)
    return h.hexdigest()


def key_guard(home: Path, cwd: Path, environ: dict, sysroot) -> list:
    """What enters the compile cache's key and can move without anyone deciding it, one
    line each for the step summary: two runs that miss for no reason differ here. For
    Rust sccache hashes every inherited CARGO_* variable (but CARGO_MAKEFLAGS,
    CARGO_BUILD_JOBS, CARGO_ENCODED_RUSTFLAGS and CARGO_REGISTRIES_*), the working
    directory and the compiler's files; for C and C++ the compiler."""
    def named(label, files):
        files = sorted(p for p in files if p.is_file())
        return "%s: %s" % (label, " ".join(sha256_of(p)[:16] for p in files) or "absent")

    env = sorted("%s=%s" % (k, v) for k, v in environ.items() if KEY_ENV.match(k))
    mozbuild = home / ".mozbuild"
    tarballs = list(mozbuild.glob("sysroot*.tar*")) + list(mozbuild.glob("toolchains/*sysroot*.tar*"))
    tree = sorted(str(p.relative_to(mozbuild)) + ":%d" % p.stat().st_size
                  for d in mozbuild.glob("sysroot*") if d.is_dir() for p in d.rglob("*") if p.is_file())
    return ["cwd: %s" % cwd, "HOME: %s" % home,
            "env: %s" % hashlib.sha256("\n".join(env).encode()).hexdigest()[:16],
            named("clang", [mozbuild / "clang" / "bin" / "clang"]),
            named("librustc_driver", list((Path(sysroot) / "lib").glob("librustc_driver-*")) if sysroot else []),
            named("sysroot tarball", tarballs),
            "sysroot tree: %s" % (hashlib.sha256("\n".join(tree).encode()).hexdigest()[:16] if tree else "absent")]


def urllib_transport(method, url, headers):
    req = urllib.request.Request(url, method=method, headers=headers)
    try:
        with urllib.request.urlopen(req, timeout=60) as r:
            return r.status, r.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def trim(repo, token, ref, run, attempt, transport=urllib_transport, out=print) -> list:
    headers = {"Accept": "application/vnd.github+json", "Authorization": "Bearer %s" % token,
               "User-Agent": "firefox-ci", "X-GitHub-Api-Version": "2022-11-28"}
    base = "https://api.github.com/repos/%s/actions/caches" % repo
    deleted = []
    for leg in legs.LEGS:
        for prefix in PREFIXES:
            caches, page = [], 1
            while True:
                query = urllib.parse.urlencode({"ref": ref, "key": "%s%s-" % (prefix, leg.leg), "per_page": 100, "page": page})
                status, raw = transport("GET", "%s?%s" % (base, query), headers)
                if status != 200:
                    raise RuntimeError("listing the caches: HTTP %d" % status)
                found = json.loads(raw).get("actions_caches", [])
                caches += found
                if len(found) < 100:
                    break
                page += 1
            for cache_id in to_delete(caches, ref, leg.leg, run, attempt, prefix):
                status, _ = transport("DELETE", "%s/%d" % (base, cache_id), headers)
                out("%s %d of %s on %s" % ("deleted" if status in (200, 204) else "could not delete (HTTP %d)" % status,
                                           cache_id, leg.leg, ref))
                if status in (200, 204):
                    deleted.append(cache_id)
    return deleted


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description="the compile cache's save and trim rules")
    sub = ap.add_subparsers(dest="cmd", required=True)
    w = sub.add_parser("worth")
    w.add_argument("--stats", type=Path, required=True)
    w.add_argument("--dir", type=Path)
    w.add_argument("--restored", type=Path)
    n = sub.add_parser("snapshot")
    n.add_argument("--dir", type=Path, required=True)
    n.add_argument("--out", type=Path, required=True)
    h = sub.add_parser("heat")
    h.add_argument("--leg", required=True)
    h.add_argument("--stats", type=Path, required=True)
    t = sub.add_parser("trim")
    t.add_argument("--run", required=True)
    t.add_argument("--attempt", required=True)
    t.add_argument("--ref", required=True)
    sub.add_parser("guard")
    s = sub.add_parser("still-copy")
    s.add_argument("--from", dest="src", type=Path, required=True)
    s.add_argument("--to", dest="dst", type=Path, required=True)
    a = ap.parse_args(argv)
    if a.cmd == "still-copy":
        began = time.monotonic()
        try:
            files, size, vanished = still_copy(a.src, a.dst)
        except StillCopyError as exc:
            print("::error::compile cache: the still copy failed at %s, so this leg's entry is not saved and the next run compiles cold; free the disk or fix the permission and re-run the leg" % exc)
            return 1
        print("compile cache: still copy of %s: %d files, %d bytes, %.1f s, %d vanished while copying" % (a.src, files, size, time.monotonic() - began, vanished))
        return 0
    if a.cmd == "guard":
        try:
            sysroot = subprocess.run(["rustc", "--print", "sysroot"], capture_output=True, text=True).stdout.strip()
        except OSError:
            sysroot = ""
        print("\n".join(["```"] + key_guard(Path.home(), Path.cwd(), dict(os.environ), sysroot) + ["```"]))
        return 0
    if a.cmd == "worth":
        text = a.stats.read_text(encoding="utf-8", errors="replace") if a.stats.is_file() else ""
        now = objects_on_disk(a.dir) if a.dir else None
        restored = None
        if a.restored and a.restored.is_file():
            try:
                restored = set(json.loads(a.restored.read_text(encoding="utf-8")))
            except ValueError:
                pass
        save, why = worth_saving(text, now=now, restored=restored)
        print("compile cache: %s" % why, file=sys.stderr)
        print("save=%s" % str(save).lower())
        return 0
    if a.cmd == "snapshot":
        a.out.write_text(json.dumps(sorted(objects_on_disk(a.dir))), encoding="utf-8")
        return 0
    if a.cmd == "heat":
        text = a.stats.read_text(encoding="utf-8", errors="replace") if a.stats.is_file() else ""
        print(heat(text, a.leg))
        return 0
    repo, token = os.environ.get("GITHUB_REPOSITORY"), os.environ.get("GH_TOKEN")
    if not repo or not token:
        print("ERROR: GITHUB_REPOSITORY and GH_TOKEN are required", file=sys.stderr)
        return 1
    try:
        print("trimmed %d entries" % len(trim(repo, token, a.ref, a.run, a.attempt)))
    except (RuntimeError, OSError) as exc:
        # Only housekeeping, GitHub evicts anyway: it never fails a run.
        print("::warning::the old cache entries stay: %s" % exc, file=sys.stderr)
    return 0


if __name__ == "__main__":
    sys.exit(main())
