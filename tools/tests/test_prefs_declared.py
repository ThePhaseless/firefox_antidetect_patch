"""tools/prefs-declared.json: the preference changes a release declares against the latest published engine (the prefs job of xpcshell.yml, `xpcshell_run.py prefs-compare --declared`).

  * the committed file is a list of well-formed rows, each with its reason and the pm who decided it (the judge's own validation, xpcshell_run.declared_problems);
  * it is written by hand: no tool of the series writes it, and its path is a series-own one (a hand commit may touch it, the export never does);
  * the prefs job reads exactly this file, from the series checkout of the run.

  * a row of kind "removed" (name, reason, decided_by) says the release removes a preference the published engine has: the engine no longer declares that name.

The cases of the judge itself (undeclared red, declared green, stale red, wrong value red, removed row green, stale or unremoved removed row red) are scripts/ci/test_xpcshell_run.py's, in the source.

    python -m pytest -q tools/tests/test_prefs_declared.py
"""
import importlib.util
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools"
sys.path.insert(0, str(TOOLS))
import export_paths  # noqa: E402

DECLARED = ROOT / "tools" / "prefs-declared.json"
CI = ROOT / "platform" / "ci" / "src" / "scripts" / "ci"


def judge():
    """xpcshell_run.py of the series, loaded without writing bytecode: a __pycache__ under a folder's src/ is a file the manifest does not list."""
    spec = importlib.util.spec_from_file_location("xpcshell_run", CI / "xpcshell_run.py")
    module = importlib.util.module_from_spec(spec)
    before, sys.dont_write_bytecode = sys.dont_write_bytecode, True
    try:
        spec.loader.exec_module(module)
    finally:
        sys.dont_write_bytecode = before
    return module


def test_the_declared_file_is_a_list_of_well_formed_rows_with_a_reason_and_a_decider():
    rows = json.loads(DECLARED.read_text(encoding="utf-8"))
    assert judge().declared_problems(rows) == []
    assert all(r["decided_by"].strip() and r["reason"].strip() for r in rows)


def test_the_declared_file_is_written_by_hand_and_no_tool_of_the_series_writes_it():
    assert export_paths.kind("tools/prefs-declared.json") == export_paths.OWN
    writers = [p.name for p in sorted(TOOLS.glob("*.py")) if "prefs-declared" in p.read_text(encoding="utf-8")]
    assert writers == [], "a tool names the file: it is by hand, rows are read by the pm in the pull request"


def test_the_prefs_job_reads_this_file_from_the_series_checkout_of_the_run():
    text = (ROOT / "platform" / "ci" / "src" / ".github" / "workflows" / "xpcshell.yml").read_text(encoding="utf-8")
    assert "--declared engine-series/tools/prefs-declared.json" in text and "/tools/prefs-declared.json" in text
    assert "there is no list of expected differences" not in text


def test_a_row_the_judge_refuses_is_refused_by_the_validation_of_this_file():
    bad = [{"name": "a", "branch": "default", "type": "int", "value": -1, "reason": "", "decided_by": "pm"}]
    assert judge().declared_problems(bad) != []


def test_a_removed_row_the_judge_refuses_is_refused_by_the_validation_of_this_file():
    good = {"kind": "removed", "name": "a.b", "reason": "gone", "decided_by": "pm"}
    assert judge().declared_problems([good]) == []
    for bad in (dict(good, branch="default"), {k: v for k, v in good.items() if k != "reason"}, dict(good, decided_by=" "), dict(good, kind="renamed"), dict(good, name="")):
        assert judge().declared_problems([bad]) != [], bad
    assert judge().declared_problems([good, good]) != []


def test_a_removed_name_is_no_longer_declared_by_the_engine_and_has_no_value_row():
    rows = json.loads(DECLARED.read_text(encoding="utf-8"))
    removed = [r["name"] for r in rows if r.get("kind") == "removed"]
    yaml_text = (ROOT / "platform" / "prefs" / "src" / "modules" / "libpref" / "init" / "StealthPrefList.yaml").read_text(encoding="utf-8")
    declared_by_engine = [n for n in removed if "- name: %s" % n in yaml_text.splitlines()]
    assert declared_by_engine == [], "a removed row names a pref that StealthPrefList.yaml still declares: remove the declaration or the row"
    assert not [r["name"] for r in rows if r.get("kind") != "removed" and r["name"] in removed]


def compare(tmp_path, rows, system, base_value, candidate_value):
    """prefs-compare of two one-pref dumps of `system`, with `rows` declared; (exit code of the judge of the series)."""
    files = []
    for name, value in (("published.json", base_value), ("candidate.json", candidate_value)):
        dump = {"meta": {"os": system}, "default": {"a.b": {"type": "bool", "value": value, "locked": False}}, "user": {}}
        files.append(tmp_path / name)
        files[-1].write_text(json.dumps(dump), encoding="utf-8")
    declared = tmp_path / "declared.json"
    declared.write_text(json.dumps(rows), encoding="utf-8")
    return judge().prefs_compare(files[0], files[1], declared=declared)


LINUX_ROW = {"name": "a.b", "branch": "default", "type": "bool", "value": False, "reason": "r", "decided_by": "pm", "os": "linux", "why_os": "only Linux differs"}


def test_a_row_of_one_system_applies_on_that_system_and_not_on_the_other(tmp_path, capsys):
    assert compare(tmp_path, [LINUX_ROW], "linux", True, False) == 0
    assert compare(tmp_path, [LINUX_ROW], "windows", True, True) == 0
    assert "1 row(s) of the other system not applied" in capsys.readouterr().out
    # the row excuses nothing on the other system: the same difference on Windows stays red
    assert compare(tmp_path, [LINUX_ROW], "windows", True, False) == 1


def test_a_row_of_one_system_is_stale_on_that_system_when_the_difference_is_not_there(tmp_path, capsys):
    assert compare(tmp_path, [LINUX_ROW], "linux", False, False) == 1
    assert "stale row: default a.b" in capsys.readouterr().out
    published = tmp_path / "published.json"
    declared = tmp_path / "declared.json"
    assert judge().prefs_stale(published, declared) == 1
    published.write_text(published.read_text(encoding="utf-8").replace('"linux"', '"windows"'), encoding="utf-8")
    assert judge().prefs_stale(published, declared) == 0


def test_a_row_with_a_system_nobody_knows_is_refused():
    found = judge().declared_problems([dict(LINUX_ROW, os="macos")])
    assert len(found) == 1 and "os is linux or windows" in found[0], found


def test_a_row_with_os_without_why_os_is_refused():
    for bad in ({k: v for k, v in LINUX_ROW.items() if k != "why_os"}, dict(LINUX_ROW, why_os=" "), {k: v for k, v in LINUX_ROW.items() if k != "os"}):
        found = judge().declared_problems([bad])
        assert len(found) == 1 and "why_os" in found[0], (bad, found)
    assert judge().declared_problems([LINUX_ROW]) == []
