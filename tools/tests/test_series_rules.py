"""The rules `engine.py check` enforces, each shown failing on the input it exists for.

The series is only useful while it stays a series: every folder listed and present,
each file of ours owned by one folder, and Mozilla's files carrying hooks rather than
our logic. These tests run the real check on the real repo (it must pass), then break
one rule at a time on a copy of the budget and prove the check notices.

    python -m pytest tools/tests
"""
import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
import engine  # noqa: E402


def test_the_series_as_committed_breaks_no_rule():
    assert engine.problems() == []


def _key(table, file):
    """The key `<file>|<folder>` of a budget for `file` (the first one: a file several folders patch has one per folder)."""
    return next(k for k in sorted(table) if k.split("|")[0] == file)


def _with_budget(tmp_path, monkeypatch, change):
    budget = json.loads(engine.BUDGET.read_text(encoding="utf-8"))
    change(budget)
    path = tmp_path / "hook-budget.json"
    path.write_text(json.dumps(budget), encoding="utf-8")
    monkeypatch.setattr(engine, "BUDGET", path)
    return engine.problems()


def test_a_mozilla_file_that_grows_past_its_budget_fails(tmp_path, monkeypatch):
    def shrink(b):
        b[_key(b, "browser/components/moz.build")] -= 1
    found = _with_budget(tmp_path, monkeypatch, shrink)
    assert any("browser/components/moz.build" in p and "budget is" in p for p in found), found


def test_a_newly_patched_mozilla_file_needs_a_budget(tmp_path, monkeypatch):
    found = _with_budget(tmp_path, monkeypatch, lambda b: b.pop(_key(b, "browser/components/moz.build")))
    assert any("no hook budget" in p for p in found), found


def test_a_budget_for_a_file_no_longer_patched_must_go(tmp_path, monkeypatch):
    found = _with_budget(tmp_path, monkeypatch, lambda b: b.__setitem__("dom/base/Gone.cpp", 3))
    assert any("dom/base/Gone.cpp" in p and "remove it" in p for p in found), found


def test_series_must_list_exactly_the_folders_on_disk(tmp_path, monkeypatch):
    listed = engine.series_folders()
    monkeypatch.setattr(engine, "series_folders", lambda: listed[1:])
    assert any("SERIES and the folders differ" in p for p in engine.problems())


def test_the_budget_only_goes_down(tmp_path, monkeypatch):
    budget = json.loads(engine.BUDGET.read_text(encoding="utf-8"))
    key = _key(budget, "browser/components/moz.build")
    budget[key] += 40
    path = tmp_path / "hook-budget.json"
    path.write_text(json.dumps(budget), encoding="utf-8")
    monkeypatch.setattr(engine, "BUDGET", path)
    monkeypatch.setattr(engine, "REMOVED_BUDGET", _copy_removed_budget(tmp_path, lambda b: None))
    engine.shrink_budget()
    after = json.loads(path.read_text(encoding="utf-8"))
    assert after[key] == budget[key] - 40


# The second budget: Mozilla's lines we remove or rewrite. Such a line conflicts at a
# port like one we add, and a copy of it moved into a file of ours stops following
# Mozilla (InitializeFamily's cmap loader, 2026-10-30).
FILE = "gfx/thebes/gfxPlatformFontList.cpp"


def _copy_removed_budget(tmp_path, change):
    budget = json.loads(engine.REMOVED_BUDGET.read_text(encoding="utf-8"))
    change(budget)
    path = tmp_path / "removed-budget.json"
    path.write_text(json.dumps(budget), encoding="utf-8")
    return path


def test_a_mozilla_file_losing_more_lines_than_its_removed_budget_fails(tmp_path, monkeypatch):
    def shrink(b):
        b[_key(b, FILE)] -= 1
    monkeypatch.setattr(engine, "REMOVED_BUDGET", _copy_removed_budget(tmp_path, shrink))
    found = engine.problems()
    assert any(FILE in p and "removed budget is" in p for p in found), found


def test_a_file_without_a_removed_budget_may_remove_nothing(tmp_path, monkeypatch):
    monkeypatch.setattr(engine, "REMOVED_BUDGET", _copy_removed_budget(tmp_path, lambda b: b.pop(_key(b, FILE))))
    found = engine.problems()
    assert any(FILE in p and "removed budget is 0" in p for p in found), found


def test_a_removed_budget_for_a_file_no_longer_patched_must_go(tmp_path, monkeypatch):
    path = _copy_removed_budget(tmp_path, lambda b: b.__setitem__("dom/base/Gone.cpp", 3))
    monkeypatch.setattr(engine, "REMOVED_BUDGET", path)
    found = engine.problems()
    assert any("removed-budget.json" in p and "dom/base/Gone.cpp" in p for p in found), found


def test_the_removed_budget_only_goes_down_and_drops_files_at_zero(tmp_path, monkeypatch):
    def loosen(b):
        b[_key(b, FILE)] += 40
        b[_key(json.loads(engine.BUDGET.read_text(encoding="utf-8")), "browser/components/moz.build")] = 7  # patched, removes nothing
    path = _copy_removed_budget(tmp_path, loosen)
    monkeypatch.setattr(engine, "REMOVED_BUDGET", path)
    hook = tmp_path / "hook-budget.json"
    hook.write_bytes(engine.BUDGET.read_bytes())
    monkeypatch.setattr(engine, "BUDGET", hook)
    engine.shrink_budget()
    after = json.loads(path.read_text(encoding="utf-8"))
    real = json.loads(engine.REMOVED_BUDGET.read_text(encoding="utf-8"))
    assert after[_key(after, FILE)] == real[_key(real, FILE)]
    assert not [k for k in after if k.split("|")[0] == "browser/components/moz.build"]


def test_lines_are_counted_inside_hunks_only(tmp_path):
    patch = tmp_path / "hooks.patch"
    patch.write_bytes(b"diff --git a/x.sql b/x.sql\n--- a/x.sql\n+++ b/x.sql\n"
                      b"@@ -1,2 +1,2 @@\n--- a comment\n+++ a line\n keep\n")
    assert engine.removed_lines(patch) == {"x.sql": 1}
    assert engine.added_lines(patch) == {"x.sql": 1}


def test_a_root_workflow_edited_by_hand_fails(tmp_path, monkeypatch):
    root = tmp_path / "wf"
    root.mkdir()
    for p in engine.WORKFLOWS_ROOT.glob("*.yml"):
        (root / p.name).write_bytes(p.read_bytes())
    (root / "release.yml").write_bytes((root / "release.yml").read_bytes() + b"# by hand\n")
    monkeypatch.setattr(engine, "WORKFLOWS_ROOT", root)
    assert any("release.yml differs" in p for p in engine.problems())


# Upstream code carried ahead of Mozilla (category backport): it is not ours, so it has
# no budget; its BACKPORT.json names the upstream, the revision Mozilla vendors and the
# commits (wgpu's Vulkan external textures on the vendored 4f4dc63, 2026-11-01).
BACKPORTED = "third_party/rust/naga/src/back/spv/image.rs"
RECORD = {"upstream": "https://github.com/gfx-rs/wgpu", "vendored": "4f4dc63",
          "commits": ["49325ca"], "drop_when": "Mozilla vendors a wgpu that has them"}


def _backport(tmp_path, monkeypatch, record):
    d = tmp_path / "f"
    d.mkdir()
    patch = d / "hooks.patch"
    patch.write_text('source = "git+https://github.com/gfx-rs/wgpu?rev=4f4dc63"\n', encoding="utf-8")
    if record is not None:
        (d / engine.BACKPORT).write_text(json.dumps(record), encoding="utf-8")
    monkeypatch.setattr(engine, "ROOT", tmp_path)
    return lambda files: engine.backport_problems("f", files, patch)


def test_a_well_formed_backport_breaks_no_rule(tmp_path, monkeypatch):
    assert _backport(tmp_path, monkeypatch, RECORD)({BACKPORTED}) == []


def test_upstream_code_needs_its_backport_record(tmp_path, monkeypatch):
    found = _backport(tmp_path, monkeypatch, None)({BACKPORTED})
    assert any("no BACKPORT.json" in p for p in found), found


def test_a_backport_record_names_all_it_must(tmp_path, monkeypatch):
    found = _backport(tmp_path, monkeypatch, dict(RECORD, drop_when=""))({BACKPORTED})
    assert any("lacks drop_when" in p for p in found), found


def test_a_backport_on_a_revision_mozilla_no_longer_vendors_fails(tmp_path, monkeypatch):
    found = _backport(tmp_path, monkeypatch, dict(RECORD, vendored="0123abc"))({BACKPORTED})
    assert any("Mozilla vendors another one now" in p for p in found), found


def test_only_vendored_code_can_be_a_backport(tmp_path, monkeypatch):
    found = _backport(tmp_path, monkeypatch, RECORD)({"gfx/wgpu_bindings/src/lib.rs"})
    assert any("outside vendored code" in p for p in found), found


def test_upstream_code_carries_no_budget(tmp_path, monkeypatch):
    folder = next(f for f in engine.existing_folders()
                  if BACKPORTED in json.loads((engine.ROOT / f / "MANIFEST.json").read_text(encoding="utf-8"))["modified"])
    found = _with_budget(tmp_path, monkeypatch, lambda b: b.__setitem__(engine.budget_key(BACKPORTED, folder), 5000))
    assert any(BACKPORTED in p and "is upstream code" in p for p in found), found


def test_a_carriage_return_inside_a_string_literal_is_refused():
    """The build of a gtest broke on a carriage return and a C1 character written raw inside a string (the two bytes of a port)."""
    bad = 'EXPECT_EQ(0, memcmp(p, "\r\u0096", 2)) << "port";\n'
    problems = engine.cxx_byte_problems(bad)
    assert problems and "literal" in problems[0][1], problems


def test_a_character_outside_ascii_inside_a_literal_is_refused_but_not_in_a_comment():
    assert engine.cxx_byte_problems('const char* s = "caf\u00e9";\n')
    assert engine.cxx_byte_problems("// caf\u00e9 \u2014 a comment may say it\n/* \u00e0 */ int x;\n") == []


def test_escapes_raw_strings_and_digit_separators_are_clean():
    clean = (
        'const char a[] = "\\x0d\\x96\\"";\n'
        'const char b = \'\\n\';\n'
        'int big = 1\'000\'000;\n'
        'const char* r = R"x(a "quoted" \u00e9 text)x";\n'
    )
    assert engine.cxx_byte_problems(clean) == [], engine.cxx_byte_problems(clean)


def test_a_control_character_anywhere_is_refused_and_a_crlf_is_not():
    assert engine.cxx_byte_problems("int x;\x0b\n")
    assert engine.cxx_byte_problems("int x;\r\nint y;\r\n") == []
    assert engine.cxx_byte_problems("int x;\rint y;\n")


def test_the_files_of_ours_as_committed_have_no_such_character():
    assert engine.own_cxx_problems() == []


def test_a_prefixed_character_literal_is_a_literal_not_a_digit_separator():
    assert engine.cxx_byte_problems("int32_t bar = body.FindChar(u'|', start);\nconst auto s = aPath.RFindChar(u'\\\\');\n") == []
    assert engine.cxx_byte_problems("char c = L'\\u00e9';\n") == []
    assert engine.cxx_byte_problems("char16_t c = u'\u00e9';\n")


# A STEALTH-HOOK tag names a folder of SERIES. The hook of nsSOCKSIOLayer.cpp that warms the
# pool was tagged network/socks while network/proxy-udp owns it (review of the UDP line, 2026-11-11).
SOCKS_LAYER = "netwerk/socket/nsSOCKSIOLayer.cpp"


def _record(file):
    return next(r for r in engine.inventory_records() if r["file"] == file)


def _patch_text(file, folder=None):
    """The text of the hooks.patch of the folder that owns `file` (the one place that has its lines); `folder` when several own lines of it."""
    for f in [folder] if folder else engine.existing_folders():
        patch = engine.ROOT / f / "hooks.patch"
        if patch.exists() and ("diff --git a/%s b/" % file) in patch.read_text(encoding="utf-8", errors="replace"):
            return patch.read_text(encoding="utf-8", errors="replace")
    raise AssertionError(file)


def test_the_tags_of_the_series_as_committed_are_all_folders():
    patches = {f: (engine.ROOT / f / "hooks.patch").read_text(encoding="utf-8", errors="replace")
               for f in engine.existing_folders() if (engine.ROOT / f / "hooks.patch").exists()}
    assert engine.hook_tag_problems(set(engine.series_folders()), patches) == []


def test_the_hook_of_the_socks_layer_names_the_folder_that_owns_it():
    text = _patch_text(SOCKS_LAYER, "network/proxy-udp")
    assert "STEALTH-HOOK(network/proxy-udp)" in text
    assert engine.hook_tag_problems(set(engine.series_folders()), {"network/proxy-udp": text}) == []


def test_a_hook_of_a_patch_tagged_with_a_folder_that_does_not_exist_fails():
    patch = "+  nsSOCKSUDPIOLayerWarm(proxy);  // STEALTH-HOOK(network/socks-udp-h3)\n"
    found = engine.hook_tag_problems(set(engine.series_folders()), {"network/proxy-udp": patch})
    assert any("network/proxy-udp/hooks.patch" in p and "network/socks-udp-h3" in p for p in found), found
    assert engine.hook_tag_problems(set(engine.series_folders()),
                                    {"network/proxy-udp": patch.replace("socks-udp-h3", "proxy-udp")}) == []


def test_the_check_refuses_an_evidence_field_in_the_inventory():
    # repo-07: the lines are the hooks.patch itself; a record that quotes them again is red, where = the MANIFEST.json of its folder, fix = delete it
    first = dict(next(r for r in engine.inventory_records() if r["file"] == SOCKS_LAYER),     # one record of the file: it has one per folder that patches it
                 evidence=["+  nsSOCKSUDPIOLayerWarm(proxy);  // STEALTH-HOOK(network/proxy-udp)"])
    found = engine.evidence_problems(engine.record_where(first), [first])
    assert len(found) == 1, found
    assert SOCKS_LAYER in found[0] and "delete the field" in found[0] and "Rule: docs/decisions/repo-07-one-fact-one-place.md" in found[0], found
    assert "MANIFEST.json" in found[0], found


def test_the_committed_series_has_no_second_copy_of_the_inventory():
    assert not engine.legacy_inventory().exists()
    assert not [p for p in engine.problems() if p.startswith("FAIL tools/inventory.json")]


def test_the_committed_series_has_no_evidence_field_anywhere():
    assert not [r["file"] for r in engine.inventory_records() if "evidence" in r]
    for f in engine.existing_folders():
        manifest = json.loads((engine.ROOT / f / "MANIFEST.json").read_text(encoding="utf-8"))
        assert not [r["file"] for r in manifest.get("inventory", []) if "evidence" in r], f


# The counts of an inventory record are the ones of its file in the hooks.patch. The record of
# nsHttpHandler.cpp (where the accept-language hook was; it is in HttpBaseChannel.cpp today) had the data of another feature (added 18, hunks 6, a
# parental-controls hook the file never had); the real diff is +11/-3 in 2 hunks, and 155
# records had counts of months ago.
HTTP_HANDLER = "netwerk/protocol/http/HttpBaseChannel.cpp"
# The file is shared with network/proxy-udp: the record and the patch are the ones of the accept-language folder.
HTTP_HANDLER_FEATURE = "accept-language-override-list"
HTTP_HANDLER_FOLDER = "fingerprint/locale-time/accept-language"


def _accept_language_record(records=None):
    return next(r for r in records or engine.inventory_records()
                if r["file"] == HTTP_HANDLER and r["feature"] == HTTP_HANDLER_FEATURE)


def _counts():
    out = {}
    for f in engine.existing_folders():
        patch = engine.ROOT / f / "hooks.patch"
        if patch.exists():
            out.update({(path, f): d for path, d in engine._diffs_of(patch).items()})
    return out


def test_every_record_as_committed_has_the_counts_of_its_patch():
    assert engine.record_count_problems(engine.inventory_records(), _counts()) == []


def test_the_record_of_the_accept_language_hook_is_its_own():
    record = _accept_language_record()
    assert (record["added"], record["removed"], record["hunks"]) == (3, 1, 2)
    text = _patch_text(HTTP_HANDLER, HTTP_HANDLER_FOLDER)
    assert "StealthAcceptLanguageOfALoad" in text and "ParentalControls" not in text


def test_a_record_with_the_counts_of_another_feature_fails():
    record = dict(_accept_language_record(), added=18, hunks=6)
    found = engine.record_count_problems([record], _counts())
    assert any(HTTP_HANDLER in p and "says added 18, removed 1, hunks 6" in p and "has 3, 1, 2" in p
               and "python tools/engine.py export" in p for p in found), found


def test_the_check_reads_the_counts_of_the_inventory(monkeypatch):
    records = engine.inventory_records()
    _accept_language_record(records)["removed"] = 0
    monkeypatch.setattr(engine, "inventory_records", lambda: records)
    assert any(HTTP_HANDLER in p and "removed 0" in p for p in engine.problems())


def test_hunks_are_counted_per_file(tmp_path):
    patch = tmp_path / "hooks.patch"
    patch.write_bytes(b"diff --git a/a.cpp b/a.cpp\n--- a/a.cpp\n+++ b/a.cpp\n@@ -1,1 +1,2 @@\n x\n+y\n@@ -9,1 +10,2 @@\n z\n+w\n"
                      b"diff --git a/b.cpp b/b.cpp\n--- a/b.cpp\n+++ b/b.cpp\n@@ -1,1 +1,2 @@\n x\n+y\n")
    assert engine.hunk_counts(patch) == {"a.cpp": 2, "b.cpp": 1}


# No carriage return enters the series. A file resolved by hand on Windows through a text-mode
# stream entered with CRLF on every line, and every gate was green: .gitattributes only keeps git from
# converting, and the C++ check looks inside literals.
def _fake_series(tmp_path, monkeypatch, src=None, patch=None):
    d = tmp_path / "platform" / "f"
    d.mkdir(parents=True, exist_ok=True)
    (d / "MANIFEST.json").write_text(json.dumps({"added": [], "modified": [], "inventory": []}), encoding="utf-8")
    for rel, data in (src or {}).items():
        (d / "src" / rel).parent.mkdir(parents=True, exist_ok=True)
        (d / "src" / rel).write_bytes(data)
    if patch is not None:
        (d / "hooks.patch").write_bytes(patch)
    monkeypatch.setattr(engine, "ROOT", tmp_path)
    monkeypatch.setattr(engine, "existing_folders", lambda: ["platform/f"])
    return engine.own_cr_problems()


def test_a_crlf_file_of_ours_under_src_is_refused(tmp_path, monkeypatch):
    found = _fake_series(tmp_path, monkeypatch, src={"a/b.py": b"x = 1\r\ny = 2\r\n"})
    assert len(found) == 1 and "platform/f/src/a/b.py has 2 carriage return" in found[0] and "first on line 1" in found[0], found
    assert "newline=" in found[0], found


def test_lf_and_binary_files_of_ours_are_not_refused(tmp_path, monkeypatch):
    assert _fake_series(tmp_path, monkeypatch, src={"a.py": b"x = 1\ny = 2\n", "b.ttf": b"\0\r\n\r\x00"}) == []


def test_a_crlf_file_the_manifest_calls_a_backport_is_not_judged(tmp_path, monkeypatch):
    _fake_series(tmp_path, monkeypatch)
    manifest = tmp_path / "platform" / "f" / "MANIFEST.json"
    manifest.write_text(json.dumps({"added": [], "modified": [], "inventory": [{"file": "u.rs", "category": "backport"}]}),
                        encoding="utf-8")
    (tmp_path / "platform" / "f" / "src").mkdir()
    (tmp_path / "platform" / "f" / "src" / "u.rs").write_bytes(b"a\r\n")
    assert engine.own_cr_problems() == []


HEAD = b"diff --git a/x.bat b/x.bat\n--- a/x.bat\n+++ b/x.bat\n"


def test_a_hooks_patch_line_ending_in_crlf_is_refused(tmp_path, monkeypatch):
    _fake_series(tmp_path, monkeypatch)
    found = engine.patch_cr_problems("f", HEAD + b"@@ -1,2 +1,3 @@\n keep\n+added\r\n keep2\n")
    assert len(found) == 1 and "f/hooks.patch:6 (adds to x.bat)" in found[0] and "not CRLF" in found[0], found


def test_a_hooks_patch_adding_a_crlf_line_to_a_crlf_hunk_passes(tmp_path, monkeypatch):
    patch = HEAD + b"@@ -1,2 +1,3 @@\n keep\r\n+added\r\n keep2\r\n"
    assert engine.patch_cr_problems("f", patch) == []
    # the context of the hunk being CRLF excuses only a line that is a plain CRLF line, and only the lines of a CRLF hunk
    assert engine.patch_cr_problems("f", HEAD + b"@@ -1,2 +1,3 @@\n keep\r\n+a\rb\r\n keep2\r\n")
    assert engine.patch_cr_problems("f", HEAD + b"@@ -1,2 +1,3 @@\n keep\r\n+added\r\n keep2\n")
    assert engine.patch_cr_problems("f", HEAD + b"@@ -1,1 +1,2 @@\n+only added\r\n")


def test_a_carriage_return_in_a_line_mozilla_wrote_is_not_judged():
    assert engine.patch_cr_problems("f", HEAD + b"@@ -1,2 +1,2 @@\n-old\r\n+new\n keep\r\n") == []


def test_problems_runs_both_cr_rules(monkeypatch):
    monkeypatch.setattr(engine, "own_cr_problems", lambda: ["src stub"])
    monkeypatch.setattr(engine, "patch_cr_problems", lambda folder, data: ["%s/hooks.patch:1 stub" % folder])
    found = engine.problems()
    assert "src stub" in found and any("hooks.patch:1 stub" in p for p in found)


def test_the_series_as_committed_has_no_carriage_return():
    assert engine.own_cr_problems() == []
    for f in engine.existing_folders():
        patch = engine.ROOT / f / "hooks.patch"
        if patch.exists():
            assert engine.patch_cr_problems(f, patch.read_bytes()) == [], f
