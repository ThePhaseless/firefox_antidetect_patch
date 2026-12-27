"""`engine.py numbers`: each number of portability, of the working tree and of the previous release tag."""
import json
import subprocess

import engine
import portability

PATCH = """diff --git a/dom/A.cpp b/dom/A.cpp
index 1..2 100644
--- a/dom/A.cpp
+++ b/dom/A.cpp
@@ -1,2 +1,3 @@
 int a;
+int b;
"""
MORE = """diff --git a/dom/B.cpp b/dom/B.cpp
--- a/dom/B.cpp
+++ b/dom/B.cpp
@@ -1,2 +1,2 @@
-int c;
+int d;
"""


def git(root, *args):
    subprocess.run(["git", "-C", str(root), "-c", "user.name=t", "-c", "user.email=t@example.invalid", *args], check=True, capture_output=True)


def write(root, patch, hooks):
    (root / "SERIES").write_text("fingerprint/x\n", encoding="utf-8")
    (root / "fingerprint" / "x").mkdir(parents=True, exist_ok=True)
    (root / "fingerprint" / "x" / "hooks.patch").write_text(patch, encoding="utf-8")
    (root / "fingerprint" / "x" / "HOOKS.json").write_text(json.dumps(hooks), encoding="utf-8")


def release(root, tag):
    git(root, "add", "-A")
    git(root, "commit", "-qm", tag)
    git(root, "tag", tag)


def test_the_command_prints_every_number_against_the_highest_release_tag(tmp_path, monkeypatch, capsys):
    git(tmp_path, "init", "-q")
    write(tmp_path, "", [])
    release(tmp_path, "firefox-9")
    write(tmp_path, PATCH, [{"exception": "why"}, {"quiet_anchor_why": {"kind": "deferred", "quieter": "a:b"}}])
    release(tmp_path, "firefox-10")
    write(tmp_path, PATCH + MORE, [{}, {}, {"quiet_anchor_why": {"kind": "only-place", "why": "w"}}])
    assert portability.previous_release(tmp_path) == "firefox-10"
    monkeypatch.setattr(engine, "ROOT", tmp_path)
    assert engine.numbers(None) == 0
    assert capsys.readouterr().out.splitlines() == [
        "hooks: 3 (firefox-10: 2, +1)",
        "lines added: 2 (firefox-10: 1, +1)",
        "lines removed: 1 (firefox-10: 0, +1)",
        "Mozilla files: 2 (firefox-10: 1, +1)",
        "exceptions: 0 (firefox-10: 1, -1)",
        "anchors deferred: 0 (firefox-10: 1, -1)",
        "anchors only-place: 1 (firefox-10: 0, +1)",
    ]
    assert engine.numbers("firefox-9") == 0
    assert "hooks: 3 (firefox-9: 0, +3)" in capsys.readouterr().out
