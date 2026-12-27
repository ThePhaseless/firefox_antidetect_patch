"""`port` resolves a conflict of additions only and leaves every other one, on the shapes the move to 160 met: sorted moz.build lists
(modules/zlib/src, js/xpconnect/loader, widget/tests/gtest, the heapsnapshot gtests) and the includes of SandboxBrokerPolicyFactory.cpp.
The files here are fixtures of those shapes, not Mozilla's."""
import subprocess

import pytest

import engine
import port_additions

LIST = 'UNIFIED_SOURCES += [\n%s]\n'
CASES = {
    "modules/zlib/src/moz.build": (
        LIST % '    "adler32.c",\n    "zutil.c",\n',
        LIST % '    "adler32.c",\n    "compress.c",\n    "zutil.c",\n',          # Mozilla
        LIST % '    "adler32.c",\n    "StealthDeflate.c",\n    "zutil.c",\n',     # ours
        LIST % '    "adler32.c",\n    "compress.c",\n    "StealthDeflate.c",\n    "zutil.c",\n'),
    "widget/tests/gtest/moz.build": (
        LIST % '    "TestA.cpp",\n',
        LIST % '    "TestA.cpp",\n    "TestZ.cpp",\n',
        LIST % '    "TestA.cpp",\n    "TestStealthB.cpp",\n',
        LIST % '    "TestA.cpp",\n    "TestStealthB.cpp",\n    "TestZ.cpp",\n'),
    "security/sandbox/SandboxBrokerPolicyFactory.cpp": (
        '#include "nsString.h"\n\nint a;\n',
        '#include "nsString.h"\n#include "nsThreadUtils.h"\n\nint a;\n',
        '#include "nsString.h"\n#include "mozilla/StealthSandbox.h"\n\nint a;\n',
        '#include "nsString.h"\n#include "nsThreadUtils.h"\n#include "mozilla/StealthSandbox.h"\n\nint a;\n'),
}
#: Mozilla changed, or removed, a line of its own where we add: by hand.
BY_HAND = [("a;\nb;\nc;\n", "a;\nb2;\nc;\n", "a;\nb;\nours;\nc;\n"),
           ("a;\nb;\nc;\n", "a;\nc;\n", "a;\nb;\nours;\nc;\n")]


@pytest.mark.parametrize("path", CASES)
def test_additions_on_both_sides_are_merged(path):
    base, mozilla, ours, merged = (t.encode() for t in CASES[path])
    assert port_additions.merge_additions(path, mozilla, base, ours) == merged


@pytest.mark.parametrize("base,mozilla,ours", BY_HAND)
def test_a_line_of_mozilla_changed_under_us_is_left(base, mozilla, ours):
    assert port_additions.merge_additions("a.cpp", mozilla.encode(), base.encode(), ours.encode()) is None


def test_an_include_that_mozilla_adds_too_is_written_once():
    base, mozilla = "a\nz\n", 'a\n#include "F.h"\n#include "M.h"\nz\n'
    ours = 'a\n#include "F.h"\nz\n'
    assert port_additions.merge_additions("a.cpp", mozilla.encode(), base.encode(), ours.encode()) == mozilla.encode()


def test_the_same_include_under_two_conditions_is_left():
    base = "a\nz\n"
    mozilla = 'a\n#ifdef XP_LINUX\n#  include "F.h"\n#endif\nz\n'
    ours = 'a\n#ifdef XP_WIN\n#  include "F.h"\n#endif\nz\n'
    assert port_additions.merge_additions("a.cpp", mozilla.encode(), base.encode(), ours.encode()) is None


def test_only_a_moz_build_list_is_sorted():
    base, mozilla, ours = 'x = [\n];\n', 'x = [\n  "zeta",\n];\n', 'x = [\n  "alpha",\n];\n'
    merged = port_additions.merge_additions("dom/a.cpp", mozilla.encode(), base.encode(), ours.encode())
    assert merged == b'x = [\n  "zeta",\n  "alpha",\n];\n'


def git(source, *args):
    return subprocess.run(["git", "-C", str(source), "-c", "user.name=t", "-c", "user.email=t@example.invalid", "-c", "core.autocrlf=false",
                           *args], check=True, capture_output=True, text=True).stdout.strip()


def commit(source, files, message):
    for path, text in files.items():
        (source / path).parent.mkdir(parents=True, exist_ok=True)
        (source / path).write_bytes(text.encode())
    git(source, "add", "-A")
    git(source, "commit", "-qm", message)
    return git(source, "rev-parse", "HEAD")


def world(tmp_path, monkeypatch, cases):
    """A source with tags T1 and T2 and a one-folder series whose layer is `ours` on T1."""
    root, source = tmp_path / "series", tmp_path / "source"
    root.mkdir()
    source.mkdir()
    (root / "SERIES").write_text("", encoding="utf-8")
    git(source, "init", "-q")
    old = commit(source, {p: c[0] for p, c in cases.items()}, "T1")
    git(source, "tag", "T1")
    layer = commit(source, {p: c[2] for p, c in cases.items()}, "ours")
    git(source, "checkout", "-q", "T1")
    commit(source, {p: c[1] for p, c in cases.items()}, "T2")
    git(source, "tag", "T2")
    monkeypatch.setattr(engine, "ROOT", root)
    monkeypatch.setattr(engine, "build_stack", lambda *a, **k: [(None, old, ""), ("fingerprint/x", layer, "")])
    return source


def test_a_port_resolves_the_additions_and_has_nothing_left_by_hand(tmp_path, monkeypatch, capsys):
    source = world(tmp_path, monkeypatch, CASES)
    assert engine.port(source, "T1", "T2", "port/T2", force=False) == 0
    out = capsys.readouterr().out
    assert "RESOLVED fingerprint/x (additions only): " in out and "CONFLICT" not in out and "by hand: none" in out
    for path, case in CASES.items():
        assert git(source, "show", "port/T2:" + path) == case[3].strip()


def test_a_port_lists_the_folders_left_by_hand(tmp_path, monkeypatch, capsys):
    cases = dict(CASES, **{"dom/a.cpp": (*BY_HAND[0], "")})
    source = world(tmp_path, monkeypatch, cases)
    assert engine.port(source, "T1", "T2", "port/T2", force=False) == 1
    out = capsys.readouterr().out
    assert "CONFLICT fingerprint/x: dom/a.cpp\n" in out and "by hand: 1 folder(s): fingerprint/x\n" in out
    assert "<<<<<<<" in git(source, "show", "port/T2:dom/a.cpp")
