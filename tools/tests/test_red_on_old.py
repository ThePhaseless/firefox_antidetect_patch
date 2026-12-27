"""hook-04, rules C22 and C23: a behaviour hook names the GitHub run where its test is red without it; the list of those of
before only shrinks."""
import json

import hook_contract
import hooks_list

GUARD = "if (StealthF()) return;"
CALL = "StealthF();"


def a_series(tmp_path, line, **fields):
    """A series of one folder with one hook `line`, its HOOKS.json entry carrying `fields`."""
    (tmp_path / "SERIES").write_text("area/one\n", encoding="utf-8")
    folder = tmp_path / "area" / "one"
    folder.mkdir(parents=True, exist_ok=True)
    (folder / "hooks.patch").write_bytes(("diff --git a/dom/x.cpp b/dom/x.cpp\n--- a/dom/x.cpp\n+++ b/dom/x.cpp\n@@ -1,2 +1,3 @@ void F() {\n"
                                          " void F() {\n+  %s // STEALTH-HOOK(area/one)\n }\n" % line).encode("utf-8"))
    (folder / "HOOKS.json").write_text(json.dumps([dict(hooks_list.generated(tmp_path, "area/one")[0], **fields)]), encoding="utf-8")
    return hook_contract.proof_violations(tmp_path)


def test_a_new_behaviour_hook_without_red_on_old_is_red(tmp_path):
    found = a_series(tmp_path, GUARD)
    assert [v.rule for v in found] == ["C22"]
    problems = hook_contract.debt_problems(found, [], [])
    assert len(problems) == 1 and "red_on_old" in str(problems[0])


def test_the_debt_of_before_passes_and_cannot_grow_against_main(tmp_path):
    found = a_series(tmp_path, GUARD)
    debt = [hook_contract.entry_of(v) for v in found]
    assert hook_contract.debt_problems(found, debt, debt) == []
    other = [{"key": "C22|area/two|dom/y.cpp|void G()|0", "rule": "C22", "folder": "area/two", "file": "dom/y.cpp", "text": "t"}]
    assert any("main's list does not have" in str(p) for p in hook_contract.debt_problems(found, debt, other))


def test_a_run_id_or_url_is_the_proof(tmp_path):
    assert a_series(tmp_path, GUARD, red_on_old="51410079389") == []
    assert a_series(tmp_path, GUARD, red_on_old="https://github.com/o/r/actions/runs/51410079389/job/7") == []


def test_words_are_not_a_proof_and_are_never_debt(tmp_path):
    found = a_series(tmp_path, GUARD, red_on_old="seen red")
    assert [v.rule for v in found] == ["C23"]
    assert hook_contract.update_debt([], found, init=True) == []


def test_a_notice_needs_none(tmp_path):
    assert a_series(tmp_path, CALL) == []
