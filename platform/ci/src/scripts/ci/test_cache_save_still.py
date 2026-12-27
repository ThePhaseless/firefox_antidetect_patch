#!/usr/bin/env python3
"""The compile cache is saved from a copy that nothing writes to, and the save is checked (release.yml, job `build`; scripts/ci/cache_rules.py still-copy).

The step `Compile cache - save this leg's` archived ~/.cache/sccache-ci (SCCACHE_DIR) while `mach build` and the gtests' build were still compiling into it, and sccache sets the
times of a file on every hit. In run 49106034642 (jobs 151060476409 and 151060476453), on both legs, tar exited 1 ("file changed as we read it"), the action only
warned ("Failed to save") and the entry was not saved, so the next run started cold.

  the workflow, read as YAML (these run on the workflow of the tree and on nothing else of this repository: a copy of this file next to an older workflow is red)
    1. no actions/cache step has the folder SCCACHE_DIR names as its path;
    2. the save, the two restores and the lookup have one path, and the lookup is `lookup-only` with the save's exact key and no restore-keys;
    3. the copy comes before the save, the move into sccache's folder after both restores and before the snapshot, the lookup after the save;
    9. one step removes ~/.cache/sccache-save and nothing else, after the lookup, and whether it runs does not depend on how the copy or the save ended;
  the copy (cache_rules.py still-copy)
    4. a tree copied as it is, files, bytes and times;
    5. real files, not links: no inode shared with the original, and what happens to the original later does not reach the copy;
    6. the old destination is emptied first;
    7. a file that vanishes while it is copied is counted and left out;
    8. any other error ends with ::error:: (where, what) and a code other than 0;
    10. a copy that fails half way is removed, and the error says so when it cannot be (a destination that cannot be emptied, or a source that is no folder, is not touched);
    11. it does not start, and writes nothing, when the free space of the disk is below twice the source plus the margin; at that amount it does.

    python3 scripts/ci/test_cache_save_still.py        (or python -m pytest scripts/ci/test_cache_save_still.py)
"""
from __future__ import annotations

import contextlib
import io
import os
import re
import sys
import tempfile
import types
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

WORKFLOW = HERE.parent.parent / ".github" / "workflows" / "release.yml"
SAVE = "Compile cache - save this leg's"
COPY = "Compile cache - a still copy of this leg's, to save"
MOVE = "Compile cache - the restored entry into sccache's folder"
SNAPSHOT = "Compile cache - what this build starts from"
FOLDER_WRITTEN_TO = re.compile(r"SCCACHE_DIR=([^\s\"']+)")


# ── the workflow ─────────────────────────────────────────────────────────────────────────────

def _build_steps() -> list:
    import yaml

    return yaml.safe_load(WORKFLOW.read_text(encoding="utf-8"))["jobs"]["build"]["steps"]


def _tilde(path: str) -> str:
    return str(path).strip().replace("$HOME", "~").replace("${HOME}", "~").rstrip("/")


def _folder_sccache_writes_to(steps: list) -> str:
    found = {_tilde(m.group(1)) for s in steps for m in FOLDER_WRITTEN_TO.finditer(str(s.get("run", "")))}
    assert len(found) == 1, "the workflow must say SCCACHE_DIR once, it says %r" % sorted(found)
    return found.pop()


def _cache_paths(step) -> list:
    return [_tilde(line) for line in str((step.get("with") or {}).get("path", "")).splitlines() if line.strip() and not line.strip().startswith("!")]


def _by_id(steps: list, step_id: str) -> dict:
    found = [s for s in steps if s.get("id") == step_id]
    assert len(found) == 1, "release.yml, job build: %d steps have the id %r, one is needed" % (len(found), step_id)
    return found[0]


def _at(steps: list, name: str) -> int:
    names = [s.get("name") for s in steps]
    assert names.count(name) == 1, "release.yml, job build: %d steps are named %r, one is needed" % (names.count(name), name)
    return names.index(name)


def test_no_cache_step_saves_or_restores_the_folder_sccache_writes_to():
    steps = _build_steps()
    folder = _folder_sccache_writes_to(steps)
    on_it = [s.get("name") for s in steps if str(s.get("uses", "")).startswith("actions/cache") and folder in _cache_paths(s)]
    assert not on_it, "release.yml, job build: %s have the path %s, the folder sccache writes to (SCCACHE_DIR): an archive of it reads files that change" % (on_it, folder)


def test_the_save_the_two_restores_and_the_lookup_have_one_path_and_the_lookup_asks_for_the_exact_key():
    steps = _build_steps()
    save = _by_id(steps, "cache-save")
    others = [_by_id(steps, i) for i in ("cache-restore", "cache-restore-again", "cache-lookup")]
    assert len(_cache_paths(save)) == 1, "the save has more than one path: %r" % _cache_paths(save)
    assert all(_cache_paths(s) == _cache_paths(save) for s in others), "paths differ: save %r, restores and lookup %r" % (_cache_paths(save), [_cache_paths(s) for s in others])
    lookup = others[2]
    assert str(lookup.get("uses", "")).startswith("actions/cache/restore@") and lookup["with"].get("lookup-only") is True
    assert lookup["with"]["key"] == save["with"]["key"] and "restore-keys" not in lookup["with"], "the lookup must ask for the save's exact key, with no restore-keys"
    assert save.get("continue-on-error") is True and lookup.get("continue-on-error") is True, "neither may turn the job red"


def test_the_copy_is_before_the_save_the_move_before_the_snapshot_and_the_lookup_after_the_save():
    steps = _build_steps()
    names = [s.get("name") for s in steps]
    assert _at(steps, COPY) < _at(steps, SAVE) < names.index(_by_id(steps, "cache-lookup")["name"]), "order: the copy, the save, the lookup"
    restores = [names.index(_by_id(steps, i)["name"]) for i in ("cache-restore", "cache-restore-again")]
    assert max(restores) < _at(steps, MOVE) < _at(steps, SNAPSHOT), "the move into sccache's folder comes after both restores and before the snapshot"
    assert "still-copy" in str(steps[_at(steps, COPY)].get("run", "")), "the copy step runs cache_rules.py still-copy"
    assert "cache-copy" in str(steps[_at(steps, SAVE)].get("if", "")), "the save does not start after a failed copy"


# ── the copy ─────────────────────────────────────────────────────────────────────────────────

def _tree(root: Path) -> None:
    for name, text in (("ab/cdef", "object one"), ("ab/ghij", "object two"), ("zz/deep/er/klmn", "x" * 5000), ("top", "t")):
        (root / name).parent.mkdir(parents=True, exist_ok=True)
        (root / name).write_text(text, encoding="utf-8")
        os.utime(root / name, (1_700_000_000, 1_700_000_123))


ROOM = 2**50  # a disk with room to spare: where the disk is not what a test is about


@contextlib.contextmanager
def _disk(free: int):
    """The disk says `free` bytes are free (shutil.disk_usage, which cache_rules asks), whatever the disk the test runs on has."""
    import cache_rules

    real = cache_rules.shutil.disk_usage
    cache_rules.shutil.disk_usage = lambda path: types.SimpleNamespace(total=2**60, used=2**60 - free, free=free)
    try:
        yield
    finally:
        cache_rules.shutil.disk_usage = real


def _run(argv: list) -> tuple:
    import cache_rules

    out, err = io.StringIO(), io.StringIO()
    with contextlib.redirect_stdout(out), contextlib.redirect_stderr(err):
        code = cache_rules.main(argv)
    return code, out.getvalue() + err.getvalue()


def test_still_copy_makes_the_tree_with_its_files_bytes_and_times():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)
        files, size, vanished = cache_rules.still_copy(src, dst)
        assert (files, size, vanished) == (4, 10 + 10 + 5000 + 1, 0)
        assert (dst / "zz/deep/er/klmn").read_text(encoding="utf-8") == "x" * 5000
        assert int((dst / "ab/cdef").stat().st_mtime) == 1_700_000_123, "the times of a file are kept: sccache orders its files by them"


def test_still_copy_shares_no_inode_with_the_original_and_the_original_moving_later_does_not_reach_it():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)
        cache_rules.still_copy(src, dst)
        for name in ("ab/cdef", "top"):
            assert os.stat(src / name).st_ino != os.stat(dst / name).st_ino or os.stat(src / name).st_ino == 0, "%s shares its inode with the original: tar sees the original's changes" % name
        os.utime(src / "ab/cdef", (1_800_000_000, 1_800_000_000))
        (src / "top").write_text("changed", encoding="utf-8")
        assert int((dst / "ab/cdef").stat().st_mtime) == 1_700_000_123 and (dst / "top").read_text(encoding="utf-8") == "t"


def test_still_copy_empties_the_old_destination_first():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)
        (dst / "old" / "deeper").mkdir(parents=True)
        (dst / "old" / "deeper" / "stale").write_text("from an earlier entry", encoding="utf-8")
        files, _, _ = cache_rules.still_copy(src, dst)
        assert files == 4 and not (dst / "old").exists() and sorted(p.name for p in dst.iterdir()) == ["ab", "top", "zz"]


def test_still_copy_counts_a_file_that_vanishes_while_it_is_copied_and_goes_on():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)

        def copy(here, there, follow_symlinks=True):
            if Path(here).name == "ghij":
                os.remove(here)  # sccache renamed or evicted it between the listing and the copy
                raise FileNotFoundError(here)
            return cache_rules.shutil.copy2(here, there, follow_symlinks=follow_symlinks)

        files, _, vanished = cache_rules.still_copy(src, dst, copy=copy)
        assert (files, vanished) == (3, 1) and (dst / "ab/cdef").is_file() and not (dst / "ab/ghij").exists()


def test_still_copy_says_any_other_error_with_where_and_what_and_exits_with_1():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)

        def full_disk(here, there, follow_symlinks=True):
            raise OSError(28, "No space left on device")

        try:
            cache_rules.still_copy(src, dst, copy=full_disk)
        except cache_rules.StillCopyError as exc:
            assert "No space left on device" in str(exc) and str(src) in str(exc), str(exc)
        else:
            raise AssertionError("an error other than a vanished file did not stop the copy")
        blocker = Path(tmp) / "blocker"
        blocker.write_text("a file where a folder must be", encoding="utf-8")
        code, said = _run(["still-copy", "--from", str(src), "--to", str(blocker / "save")])
        assert code != 0 and "::error::" in said and str(blocker) in said, said
        code, said = _run(["still-copy", "--from", str(Path(tmp) / "nothing"), "--to", str(dst)])
        assert code != 0 and "::error::" in said and "nothing" in said, said


def test_still_copy_prints_its_files_bytes_and_seconds():
    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)
        code, said = _run(["still-copy", "--from", str(src), "--to", str(dst)])
        assert code == 0 and "4 files" in said and "5021 bytes" in said and re.search(r"\d+\.\d s", said) and "0 vanished" in said, said


def test_still_copy_removes_the_destination_when_it_fails_half_way_and_says_it_when_it_cannot():
    import cache_rules

    with _disk(ROOM), tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "save"
        _tree(src)
        calls = []

        def breaks_second(here, there, follow_symlinks=True):
            calls.append(here)
            if len(calls) == 2:
                raise OSError(28, "No space left on device")
            return cache_rules.shutil.copy2(here, there, follow_symlinks=follow_symlinks)

        try:
            cache_rules.still_copy(src, dst, copy=breaks_second)
        except cache_rules.StillCopyError as exc:
            assert "No space left on device" in str(exc), str(exc)
        else:
            raise AssertionError("the copy that failed was not reported")
        assert len(calls) == 2 and not dst.exists(), "a copy that failed half way is left for the save to archive"
        code, said = _run(["still-copy", "--from", str(src), "--to", str(dst)])
        assert code == 0 and dst.is_dir(), "the next copy starts clean: %s" % said
        real_rmtree, calls[:] = cache_rules.shutil.rmtree, []
        try:
            cache_rules.shutil.rmtree = lambda path, *a, **k: (_ for _ in ()).throw(PermissionError(13, "Access is denied"))
            try:
                cache_rules.still_copy(src, Path(tmp) / "other", copy=breaks_second)
            except cache_rules.StillCopyError as exc:
                assert "No space left on device" in str(exc) and "cannot be removed" in str(exc) and "Access is denied" in str(exc), str(exc)
            else:
                raise AssertionError("the copy that failed was not reported")
        finally:
            cache_rules.shutil.rmtree = real_rmtree
        keep = Path(tmp) / "keep"
        keep.mkdir()
        (keep / "old").write_text("an earlier entry", encoding="utf-8")
        try:
            cache_rules.still_copy(Path(tmp) / "nothing", keep)
        except cache_rules.StillCopyError:
            pass
        else:
            raise AssertionError("a source that is no folder was copied")
        assert (keep / "old").read_text(encoding="utf-8") == "an earlier entry", "nothing is touched when the source is no folder"


def test_still_copy_does_not_start_when_the_free_space_is_below_twice_the_source_plus_the_margin():
    import cache_rules

    with tempfile.TemporaryDirectory() as tmp:
        src, dst = Path(tmp) / "ci", Path(tmp) / "deeper" / "save"
        _tree(src)
        with _disk(1):
            try:
                cache_rules.still_copy(src, dst)
            except cache_rules.StillCopyError as exc:
                assert "GiB free" in str(exc) and "GiB needed" in str(exc) and "nothing is written" in str(exc) and str(dst) in str(exc), str(exc)
                assert "To fix:" in str(exc) and "scripts/ci/legs.py" in str(exc), "the error does not say how to fix it: %s" % exc
            else:
                raise AssertionError("the copy started on a disk with 1 byte free")
        assert not dst.exists() and not dst.parent.exists(), "something was written before the check"
        needed = 2 * 5021 + cache_rules.STILL_COPY_MARGIN_BYTES
        with _disk(needed - 1):
            try:
                cache_rules.still_copy(src, dst)
            except cache_rules.StillCopyError:
                pass
            else:
                raise AssertionError("the copy started with one byte less than it needs")
        assert not dst.exists(), "something was written before the check"
        with _disk(needed):
            files, size, _ = cache_rules.still_copy(src, dst)
        assert (files, size) == (4, 5021) and (dst / "top").is_file()
        (dst / "stale").write_text("an earlier entry", encoding="utf-8")
        with _disk(needed - 1):
            try:
                cache_rules.still_copy(src, dst)
            except cache_rules.StillCopyError:
                pass
        assert not (dst / "stale").exists(), "the old destination is emptied before the free space is asked: its bytes are free then"


CLEAN = "Compile cache - remove the copy that was saved"
SAID_WHEN_MISSING = "Compile cache - say it when the entry is not there"


def test_the_copy_is_removed_by_one_step_after_the_lookup_whatever_the_copy_and_the_save_did():
    steps = _build_steps()
    holders = [s for s in steps if re.search(r"\brm\b[^\n]*sccache-save", str(s.get("run", "")))]
    assert len(holders) == 1 and holders[0].get("name") == CLEAN, "release.yml, job build: one step removes the copy, %r do" % [s.get("name") for s in holders]
    clean = holders[0]
    assert _at(steps, CLEAN) > _at(steps, SAID_WHEN_MISSING) > names_index(steps, "cache-lookup"), "the removal comes after the lookup and what is said when the entry is missing"
    commands = [line.strip() for line in str(clean["run"]).splitlines() if line.strip() and not line.strip().startswith("#")]
    assert commands == ['rm -rf "$HOME/.cache/sccache-save"'], "the step removes this folder and nothing else: %r" % commands
    condition = str(clean.get("if", ""))
    assert "!cancelled()" in condition and "compile_cache == 'disk'" in condition, condition
    assert not re.search(r"steps\.|\boutcome\b", condition), "whether the folder goes must not depend on how the copy or the save ended: %s" % condition
    assert clean.get("continue-on-error") is True, "a cleanup never turns the job red"


def names_index(steps: list, step_id: str) -> int:
    return _at(steps, _by_id(steps, step_id)["name"])


def cases() -> list:
    """The tests above as cases for scripts/ci/test_ci.py; pytest still collects them by id."""
    import py_junit

    return py_junit.cases_of(globals(), "cache save: ")


if __name__ == "__main__":
    found = cases()
    for title, ok in found:
        print(("ok    " if ok else "FAIL  ") + title)
    bad = [c for c in found if not c[1]]
    print("%d/%d cases as expected" % (len(found) - len(bad), len(found)))
    sys.exit(1 if bad else 0)
