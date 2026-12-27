"""A folder the change touches says which other shape was counted (tools/shape.py, port-10, run by `engine.py check`)."""
import json
import subprocess
import sys
from pathlib import Path

import pytest

TOOLS = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(TOOLS))
import engine  # noqa: E402
import shape  # noqa: E402

FOLDER = "fingerprint/x/y"
OTHER = "fingerprint/x/z"
PATCH = ("diff --git a/widget/nsScreen.cpp b/widget/nsScreen.cpp\n--- a/widget/nsScreen.cpp\n+++ b/widget/nsScreen.cpp\n"
         "@@ -1,2 +1,2 @@\n-  Old();\n+  StealthHookedCall();\n")
GOOD = ("## Shape\n\n`chosen: hooks=1 files=1 removed=1 conflicts=0;\n"
        "a wrap in the caller: hooks=2 files=2 removed=2 conflicts=1; why one file of Mozilla's less`\n")


def git(root, *args):
    subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@t", "-c", "commit.gpgsign=false", *args],
                   check=True, capture_output=True)


def write(root, path, text):
    (root / path).parent.mkdir(parents=True, exist_ok=True)
    (root / path).write_text(text, encoding="utf-8", newline="\n")


def series(tmp_path, decided=True):
    """A series of two folders; the tag `base` has port-10 when `decided`."""
    git(tmp_path, "init", "-q")
    for folder in (FOLDER, OTHER):
        write(tmp_path, folder + "/hooks.patch", PATCH)
        write(tmp_path, folder + "/HOOKS.json", json.dumps([{"file": "widget/nsScreen.cpp"}]))
        write(tmp_path, folder + "/FEATURE.md", "# what it does\n")
    write(tmp_path, "tools/next-tag.json", json.dumps({"tag": "FIREFOX_2_0_RELEASE", "folders": [OTHER]}))
    if decided:
        write(tmp_path, "docs/decisions/port-10-the-shape-is-argued.md", "rule\n")
    git(tmp_path, "add", "-A")
    git(tmp_path, "commit", "-qm", "base")
    git(tmp_path, "tag", "base")
    return tmp_path


def found(root, section=None, change=True):
    if change:
        write(root, FOLDER + "/src/widget/StealthThing.cpp", "void StealthDoThing() {}\n")
    if section is not None:
        write(root, FOLDER + "/FEATURE.md", "# what it does\n\n" + section + "\n## Next\nchosen: nothing\n")
    return [str(p) for p in shape.problems(root, [FOLDER, OTHER], "base")]


def one(problems, *words):
    assert len(problems) == 1, problems
    assert problems[0].startswith("FAIL %s/FEATURE.md: " % FOLDER) and "port-10-the-shape-is-argued" in problems[0]
    assert all(w in problems[0] for w in words), problems[0]


def test_a_changed_folder_without_the_section_is_red(tmp_path):
    one(found(series(tmp_path)), "no `## Shape` section")


def test_a_changed_hooks_patch_alone_asks_for_it(tmp_path):
    root = series(tmp_path)
    write(root, FOLDER + "/hooks.patch", PATCH + "+  More();\n")
    one(found(root, change=False), "no `## Shape` section")


def test_one_shape_alone_is_red(tmp_path):
    one(found(series(tmp_path), "## Shape\nchosen: hooks=1 files=1 removed=1 conflicts=0; why it is the best\n"), "no other one")


def test_no_reason_is_red(tmp_path):
    one(found(series(tmp_path), GOOD.replace("; why one file of Mozilla's less", "")), "does not say why")


@pytest.mark.parametrize("name,written", [("hooks", "hooks=0"), ("files", "files=3"), ("removed", "removed=0"), ("conflicts", "conflicts=1")])
def test_chosen_numbers_that_are_not_the_folders_are_red(tmp_path, name, written):
    section = GOOD.replace("chosen: hooks=1 files=1 removed=1 conflicts=0",
                           "chosen: " + " ".join(written if n.startswith(name) else n for n in "hooks=1 files=1 removed=1 conflicts=0".split()))
    one(found(series(tmp_path), section), "%s (it is" % written)


def test_conflicts_is_only_required_when_there_is_no_dry_port_list(tmp_path):
    root = series(tmp_path)
    (root / "tools" / "next-tag.json").unlink()
    assert found(root, GOOD.replace("conflicts=0", "conflicts=7")) == []


def test_the_good_case_is_green(tmp_path):
    assert found(series(tmp_path), GOOD) == []


def test_a_folder_the_change_does_not_touch_is_never_asked(tmp_path):
    root = series(tmp_path)
    write(root, FOLDER + "/FEATURE.md", "# only words\n")
    assert found(root, change=False) == []


def test_a_base_without_the_decision_asks_nothing(tmp_path):
    assert found(series(tmp_path, decided=False)) == []


def test_check_asks_it_against_the_compare_base(monkeypatch, capsys):
    asked = []
    monkeypatch.setattr(shape, "problems", lambda root, folders, base: asked.append(base) or ["FAIL planted/FEATURE.md: a planted shape"])
    assert engine.check(against_main=True) == 1
    assert asked == [engine.compare_ref()] and "planted/FEATURE.md" in capsys.readouterr().out
