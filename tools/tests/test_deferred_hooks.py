"""port-07: a `deferred` quiet-anchor reason only shrinks against main, and a candidate or a release has none."""
import json

import hook_contract
import hooks_list

DEFERRED = {"kind": "deferred", "quieter": "dom/base/Document.cpp:void Document::Init()"}


def a_hook(tmp_path, value):
    """A series of one folder with one hook carrying `value` as its `quiet_anchor_why`."""
    (tmp_path / "SERIES").write_text("area/one\n", encoding="utf-8")
    folder = tmp_path / "area" / "one"
    folder.mkdir(parents=True)
    (folder / "hooks.patch").write_bytes(b"diff --git a/dom/x.cpp b/dom/x.cpp\n--- a/dom/x.cpp\n+++ b/dom/x.cpp\n@@ -1,2 +1,3 @@ void F() {\n"
                                         b" void F() {\n+  StealthF(); // STEALTH-HOOK(area/one)\n }\n")
    entry = dict(hooks_list.generated(tmp_path, "area/one")[0], quiet_anchor_why=value)
    (folder / "HOOKS.json").write_text(json.dumps([entry]), encoding="utf-8")
    return entry


def test_a_new_deferred_is_refused(tmp_path):
    entry = a_hook(tmp_path, DEFERRED)
    found = hook_contract.new_deferred_problems(tmp_path, [dict(entry, quiet_anchor_why={"kind": "only-place", "why": "w"})])
    assert len(found) == 1 and "new `deferred` reason" in str(found[0])


def test_a_deferred_main_has_passes_the_pull_request_and_stops_the_candidate(tmp_path):
    entry = a_hook(tmp_path, DEFERRED)
    assert hook_contract.new_deferred_problems(tmp_path, [entry]) == []
    stopped = hook_contract.candidate_deferred_problems(tmp_path)
    assert len(stopped) == 1 and "still `deferred`" in str(stopped[0])


def test_no_deferred_passes_the_candidate(tmp_path):
    a_hook(tmp_path, {"kind": "only-place", "why": "w"})
    assert hook_contract.candidate_deferred_problems(tmp_path) == []
