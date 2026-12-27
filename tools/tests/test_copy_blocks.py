"""mirror-01: a block of our code that is Mozilla's is pinned by the ledger or listed as an idiom (tools/copy_blocks.py).

    python -m pytest tools/tests/test_copy_blocks.py
"""
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))
import copy_blocks  # noqa: E402
import prebuild as pb  # noqa: E402

FOLDER, MOZ, OURS = "fingerprint/x", "widget/nsThing.cpp", "fingerprint/x/src/widget/StealthThing.cpp"
THEIRS = """void nsThing::Run() {
  if (!mWidget || !mWidget->IsVisible()) return;
  auto* presShell = mWidget->GetPresShell();
  presShell->FlushPendingNotifications(FlushType::Layout);
  presShell->ScheduleViewManagerFlush();
}
"""
COPY = "// Ours.\n" + THEIRS.replace("void nsThing::Run()", "void StealthRun()")


def series(tmp_path, text=COPY):
    src = tmp_path / FOLDER / "src" / "widget"
    src.mkdir(parents=True)
    (src / "StealthThing.cpp").write_text(text, encoding="utf-8")
    (tmp_path / FOLDER / "HOOKS.json").write_text(json.dumps([{"file": MOZ}]), encoding="utf-8")
    (tmp_path / "SERIES").write_text(FOLDER + "\n", encoding="utf-8")
    return tmp_path


def found(root, rows=(), idioms=()):
    return [str(f) for f in copy_blocks.problems(root, [FOLDER], pb.MemTree({MOZ: THEIRS}), list(rows), list(idioms))]


def row(lines):
    return {"ours": {"files": ["widget/StealthThing.cpp"]}, "mozilla": {"file": MOZ}, "lines_at_tag": lines}


def test_a_block_of_mozilla_s_with_no_comment_is_red(tmp_path):
    out = found(series(tmp_path))
    assert len(out) == 1 and out[0].startswith("FAIL %s:3:" % OURS) and MOZ + ":2" in out[0], out


def test_our_own_code_and_three_common_lines_are_not(tmp_path):
    lines = THEIRS.split("\n")
    assert found(series(tmp_path, "\n".join(lines[1:4] + ["  StealthApply(mWidget);"]))) == []


def test_a_ledger_row_that_pins_the_lines_covers_it_and_one_that_pins_others_does_not(tmp_path):
    root = series(tmp_path)
    assert found(root, [row("1-6")]) == []
    assert len(found(root, [row("40-50")])) == 1


def test_an_idiom_row_needs_its_reason_and_goes_with_its_block(tmp_path):
    root = series(tmp_path)
    sha = found(root)[0].split("(block ")[1].split(")")[0]
    idiom = {"ours": OURS, "sha": sha, "why": "the only way to flush a pres shell"}
    assert found(root, idioms=[idiom]) == []
    assert "gives no reason" in found(root, idioms=[dict(idiom, why=" ")])[0]
    gone = found(root, idioms=[idiom, dict(idiom, sha="000000000000")])
    assert len(gone) == 1 and "the list only goes down" in gone[0], gone


def test_check_19_of_prebuild_reads_the_tag(tmp_path):
    tag = pb.MemTree({MOZ: THEIRS}, "TAG")
    (tmp_path / "tools").mkdir()
    (tmp_path / "tools" / "mirror-ledger.json").write_text("[]", encoding="utf-8")
    res = pb.run(pb.Project(tag, tag, series=series(tmp_path), hooks_entries=[]), checks=(19,))
    assert [f.check for f in res["findings"]] == [19] and pb.CHECK_NAMES[19]


def test_a_row_main_does_not_have_is_red_and_the_list_of_this_branch_adds_none():
    old = {"ours": OURS, "sha": "a"}
    assert copy_blocks.added_idioms([old], [old]) == [] and copy_blocks.added_idioms([old], None) == []
    assert len(copy_blocks.added_idioms([old, dict(old, sha="b")], [old])) == 1
    shown = subprocess.run(["git", "-C", str(ROOT), "show", "origin/main:" + copy_blocks.IDIOMS_FILE], capture_output=True)
    main = json.loads(shown.stdout) if shown.returncode == 0 else None
    assert copy_blocks.added_idioms(copy_blocks.load_idioms(ROOT), main) == []
