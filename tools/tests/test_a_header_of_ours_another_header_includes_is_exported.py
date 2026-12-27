"""A header of ours that another header includes has an EXPORTS line (tools/exported_includes.py): without one the build of the engine stops an hour in."""
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools"))

import engine  # noqa: E402

PATCH = """--- a/netwerk/base/moz.build
+++ b/netwerk/base/moz.build
%s--- a/netwerk/base/nsURLParsers.h
+++ b/netwerk/base/nsURLParsers.h
+#include "StealthFileDriveURL.h"
"""


def _tree(tmp_path, export_line):
    folder = tmp_path / "network" / "file-drive-url"
    (folder / "src" / "netwerk" / "base").mkdir(parents=True)
    (folder / "src" / "netwerk" / "base" / "StealthFileDriveURL.h").write_text("#pragma once\n", encoding="utf-8")
    (folder / "hooks.patch").write_text(PATCH % export_line, encoding="utf-8")
    (tmp_path / "SERIES").write_text("network/file-drive-url\n", encoding="utf-8")
    return tmp_path


def test_a_header_of_ours_included_by_an_exported_header_and_not_exported_is_named(tmp_path, monkeypatch, capsys):
    # Through `engine.py check`, with its other rules silenced: what is left is this one.
    for name, value in (("problems", []), ("contract_problems", ([], 0, 0)), ("series_folders", []), ("declared_exceptions", 0), ("untestable_hooks", 0)):
        monkeypatch.setattr(engine, name, lambda *a, value=value: value)
    monkeypatch.setattr(engine.folders, "problems", lambda *a: [])
    monkeypatch.setattr(engine, "ROOT", _tree(tmp_path, ""))

    assert engine.check() == 1
    said = capsys.readouterr().out
    assert "netwerk/base/nsURLParsers.h includes StealthFileDriveURL.h" in said


def test_the_exports_line_of_the_header_satisfies_the_rule(tmp_path):
    import exported_includes

    assert exported_includes.missing(_tree(tmp_path, '+EXPORTS += ["StealthFileDriveURL.h"]\n')) == []


def test_the_series_exports_every_header_of_ours_another_header_includes():
    import exported_includes

    assert exported_includes.missing(ROOT) == []


def test_each_pair_that_builds_without_an_export_is_still_in_the_series():
    import exported_includes

    exported, includes = exported_includes.read(ROOT)
    gone = sorted((name, by) for name, by in exported_includes.NOT_EXPORTED if name in exported or by not in includes.get(name, ()))
    assert gone == []
