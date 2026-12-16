"""port-08 (docs/decisions/port-08-a-mozilla-defect-waits-for-the-port.md): `check` against origin/main judges what is NEW.

A new BACKPORT.json has "purpose": "feature" and a non-empty "reason"; a defect FOLDER.json that is new, or changed to defect, has a "cost" of
memory, cpu or broken. A folder that main already has is not judged. Each case runs on a temporary git repository whose origin/main is the
state before the change, and judges it the way `check` does: folders.problems (the shape) plus folders.main_problems (what is new).

    python -m pytest tools/tests/test_port08_defect_cost_backport_purpose.py
"""
import json
import subprocess
import sys
from pathlib import Path

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
sys.path.insert(0, str(Path(__file__).resolve().parent))
import folders  # noqa: E402
from test_folders import DEFECT, PRODUCT  # noqa: E402

RULE = "docs/decisions/port-08-a-mozilla-defect-waits-for-the-port.md"
REAL = Path(__file__).resolve().parents[2]
FEATURE = {"upstream": "https://github.com/mozilla-firefox/firefox", "purpose": "feature", "reason": "the pipe transport needs it"}
COSTED = {**DEFECT, "cost": "memory"}


def git(root, *args):
    subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@t", "-c", "core.autocrlf=false", "-c", "commit.gpgsign=false", *args],
                   check=True, capture_output=True)


def put(path, text):
    """A file with LF line ends (write_text on Windows would write CRLF)."""
    path.write_text(text, encoding="utf-8", newline="\n")


def write(root, state):
    """The series `state` in `root`: SERIES, UPSTREAM.json, and per folder its FOLDER.json (a dict with a relation) or BACKPORT.json (any other dict)."""
    for old in list(root.rglob("*.json")):
        old.unlink()
    put(root / "SERIES", "\n".join(state) + "\n")
    put(root / "UPSTREAM.json", json.dumps({"mozilla_tag": "FIREFOX_159_0_RELEASE"}))
    for folder, value in state.items():
        (root / folder).mkdir(parents=True, exist_ok=True)
        put(root / folder / ("FOLDER.json" if "relation" in value else "BACKPORT.json"), json.dumps(value))


def world(tmp_path, before, after):
    """A repository whose origin/main holds the series `before` and whose work tree holds `after`."""
    root = tmp_path / "series"
    root.mkdir()
    git(root, "init", "-q")
    write(root, before)
    git(root, "add", "-A")
    git(root, "commit", "-q", "-m", "main")
    git(root, "update-ref", "refs/remotes/origin/main", "HEAD")
    write(root, after)
    return root


def judged(root):
    return list(folders.problems(root)) + folders.main_problems(root)


def said(problem, where, *words):
    """Names the file, ends on the rule, and says what to add."""
    assert problem.startswith("FAIL %s: " % where) and problem.endswith(RULE), problem
    assert ". Fix: " in problem
    for word in words:
        assert word in problem, (word, problem)


# ---------------------------------------------------------------------------------------------------------------- BACKPORT.json
def test_a_new_backport_without_a_purpose_is_red(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "platform/backports/x": {"upstream": FEATURE["upstream"]}})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "platform/backports/x/BACKPORT.json", "new against origin/main", "a feature of ours", '"purpose": "feature"', "non-empty \"reason\"")


def test_a_new_backport_with_purpose_feature_and_a_reason_is_green(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "platform/backports/x": FEATURE})
    assert judged(root) == []


@pytest.mark.parametrize("reason", ["", "   ", None, 3, ["x"]])
def test_purpose_feature_with_an_empty_reason_is_red(tmp_path, reason):
    record = {**FEATURE, "reason": reason}
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "platform/backports/x": record})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "platform/backports/x/BACKPORT.json", '"reason"')


@pytest.mark.parametrize("purpose", ["defect", "Feature", "", None, 1, ["feature"]])
@pytest.mark.parametrize("on_main", [False, True])
def test_a_purpose_that_is_neither_feature_nor_legacy_defect_is_red(tmp_path, purpose, on_main):
    record = {**FEATURE, "purpose": purpose}
    before = {"fingerprint/a": PRODUCT, "platform/backports/x": record} if on_main else {"fingerprint/a": PRODUCT}
    root = world(tmp_path, before, {"fingerprint/a": PRODUCT, "platform/backports/x": record})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "platform/backports/x/BACKPORT.json", "is neither feature nor legacy-defect")


LEGACY = {**FEATURE, "purpose": "legacy-defect", "reason": "Fixes Mozilla bug 1, a race that aborts the process."}


def test_legacy_defect_on_a_new_backport_is_red(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "platform/backports/x": LEGACY})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "platform/backports/x/BACKPORT.json", "new against origin/main", "legacy-defect", "already on main", "gets no new backport")


def test_legacy_defect_on_a_backport_already_on_main_is_green(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT, "platform/backports/x": LEGACY}, {"fingerprint/a": PRODUCT, "platform/backports/x": LEGACY})
    assert judged(root) == []


def test_legacy_defect_added_to_a_backport_that_main_has_without_a_purpose_is_green(tmp_path):
    old = {"upstream": FEATURE["upstream"]}
    root = world(tmp_path, {"fingerprint/a": PRODUCT, "platform/backports/x": old}, {"fingerprint/a": PRODUCT, "platform/backports/x": {**old, **LEGACY}})
    assert judged(root) == []


@pytest.mark.parametrize("purpose", ["feature", "legacy-defect"])
def test_a_purpose_on_main_without_a_reason_is_red(tmp_path, purpose):
    record = {"upstream": FEATURE["upstream"], "purpose": purpose}
    root = world(tmp_path, {"fingerprint/a": PRODUCT, "platform/backports/x": record}, {"fingerprint/a": PRODUCT, "platform/backports/x": record})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "platform/backports/x/BACKPORT.json", "has no reason")


def test_a_backport_already_on_main_is_green(tmp_path):
    old = {"upstream": FEATURE["upstream"]}                       # main's record has neither purpose nor reason
    root = world(tmp_path, {"fingerprint/a": PRODUCT, "platform/backports/x": old}, {"fingerprint/a": PRODUCT, "platform/backports/x": old})
    assert judged(root) == []


# ---------------------------------------------------------------------------------------------------------------- FOLDER.json
def test_a_new_defect_without_a_cost_is_red(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "network/b": DEFECT})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "network/b/FOLDER.json", "new against origin/main", "no cost", "memory, cpu or broken", '"cost": "memory", "cpu" or "broken"')


@pytest.mark.parametrize("cost", ["memory", "cpu", "broken"])
def test_a_new_defect_with_a_cost_of_the_list_is_green(tmp_path, cost):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "network/b": {**DEFECT, "cost": cost}})
    assert judged(root) == []


@pytest.mark.parametrize("cost", ["time", "Memory", "", None, 1, ["memory"]])
def test_a_new_defect_with_a_cost_outside_the_list_is_red(tmp_path, cost):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "network/b": {**DEFECT, "cost": cost}})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "network/b/FOLDER.json", "is not one of memory, cpu, broken")


def test_a_folder_on_main_changed_to_defect_without_a_cost_is_red(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": DEFECT})
    found = judged(root)
    assert len(found) == 1
    said(found[0], "fingerprint/a/FOLDER.json", "changed to defect against origin/main", "no cost")


def test_a_folder_on_main_changed_to_defect_with_a_cost_is_green(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": COSTED})
    assert judged(root) == []


def test_a_defect_already_on_main_without_a_cost_is_not_judged(tmp_path):
    root = world(tmp_path, {"fingerprint/a": DEFECT}, {"fingerprint/a": DEFECT})
    assert judged(root) == []


def test_a_new_non_defect_folder_is_unaffected(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": PRODUCT, "network/b": PRODUCT})
    assert judged(root) == []


def test_a_product_with_a_cost_is_red(tmp_path):
    root = world(tmp_path, {"fingerprint/a": PRODUCT}, {"fingerprint/a": {**PRODUCT, "cost": "cpu"}})
    found = judged(root)
    assert len(found) == 1 and 'a product has no "cost"' in found[0]


# ---------------------------------------------------------------------------------------------------------------- without main
def test_without_origin_main_the_judgement_is_red(tmp_path):
    root = tmp_path / "series"
    root.mkdir()
    git(root, "init", "-q")
    write(root, {"fingerprint/a": PRODUCT})
    found = folders.main_problems(root)
    assert len(found) == 1
    said(found[0], "origin/main in this repository", "it does not resolve", "fetch")


def test_the_real_series_is_green_against_main_and_its_five_old_folders_say_why():
    """Every folder main has says its cost or its purpose now; `check` against the real origin/main finds nothing new that is red."""
    assert folders.problems(REAL) == []
    assert folders.main_problems(REAL) == []
    costs = {f: json.loads((REAL / f / "FOLDER.json").read_text(encoding="utf-8")).get("cost")
             for f in folders.series_folders(REAL) if (REAL / f / "FOLDER.json").is_file()
             and json.loads((REAL / f / "FOLDER.json").read_text(encoding="utf-8")).get("relation") == "defect"}
    assert costs and all(c in folders.COSTS for c in costs.values()), costs
    purposes = {f: json.loads((REAL / f / "BACKPORT.json").read_text(encoding="utf-8")) for f in folders.series_folders(REAL)
                if (REAL / f / "BACKPORT.json").is_file()}
    assert purposes and all(r.get("purpose") in folders.PURPOSES and str(r.get("reason", "")).strip() for r in purposes.values()), purposes


def test_check_against_main_runs_the_port08_rules():
    import engine
    import inspect
    assert "folders.main_problems(ROOT)" in inspect.getsource(engine.check)
