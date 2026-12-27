"""mirror-01: a comment of our source that says it copies Mozilla's code carries STEALTH-MIRROR(<id>)."""
import pytest

import copies

CLAIMS = (
    "// Copied from gfxWindowsPlatform::GetCommonFallbackFonts so the condition matches.",
    "// This is a copy of InitCacheInternal::Run: if that one changes, this one must.",
    "// mirrors gfxDWriteFonts.cpp:396-421 on purpose.",
    "/**\n * A copy of Mozilla's arithmetic, kept for the gtests.\n */",
    "# taken from dom/base/Document.cpp",
    "// Mirrored from nsWindow::Show.",
    "// Copied verbatim from nsWindow.cpp",
    "// Adapted from nsWindow.cpp",
    "// Copies nsWindow::Show line by line.",
    "// CSS to device pixels the way AppWindow::SizeShell does.",
    "// Put the files there the way Firefox does when a user hands them over.",
    "// nsWindowWatcher.cpp, the same order: the end first, then the start.",
    "// The work area as nsWindowWatcher::SizeOpenedWindow clamps a window with it.",
    "// The connection, as GfxInfo::GetData computes it.",
    "// The steps of ResourceCache::clear_namespace on the shared resources, in the same order.",
    "// gfxDWriteFont::MeasureGlyphWidth scales the design advance, so doing the same here agrees.",
)
NOT_CLAIMS = (
    "// A copy of the response body is kept for the client.",
    "// mirrors the pref, see StealthState.h",
    "// This is not a copy of nsWindow.cpp.",
    "// Copied from StealthOther::Run, our own.",
    "// This Source Code Form is subject to the MPL. If a copy of the MPL was not distributed with this\n// file, You can obtain one at http://mozilla.org/MPL/2.0/. */",
    "// Copied from Mozilla's Init. STEALTH-MIRROR(an-id)",
    "// Copied from gfxWindowsPlatform::GetCommonFallbackFonts.\n// STEALTH-MIRROR(fallback)",
    "// nsBaseDragService::InvokeDragSessionImpl reads it to place the drag image.",
    "// HTTPSRecordResolver::FetchHTTPSRRInternal: whether the resolver checks the record.",
    "// The same type as PlatformEncoderModule::Promise, so the header does not pull it in.",
    "// The same order as our own StealthOther::Run.",
)


def series(tmp_path, text, name="dom/base/StealthThing.cpp"):
    path = tmp_path / "area" / "one" / "src" / name
    path.parent.mkdir(parents=True)
    path.write_text("int a;\n%s\nint b;\n" % text, encoding="utf-8")
    return copies.undeclared(tmp_path, ["area/one"])


@pytest.mark.parametrize("comment", CLAIMS)
def test_a_copy_without_a_marker_is_red(tmp_path, comment):
    found = series(tmp_path, comment)
    assert len(found) == 1 and "area/one/src/dom/base/StealthThing.cpp:2" in str(found[0])


@pytest.mark.parametrize("comment", NOT_CLAIMS)
def test_a_marked_copy_and_what_is_no_copy_pass(tmp_path, comment):
    assert series(tmp_path, comment) == []


@pytest.mark.parametrize("name", [
    "dom/base/test/thing.py", "dom/base/tests/thing.js", "dom/base/gtest/Thing.cpp", "js/loader/stealth-gtest/Thing.cpp",
    "scripts/ci/test_thing.py", "dom/base/TestThing.cpp", "juggler/thing.test.mjs",
])
def test_a_test_file_is_not_read(tmp_path, name):
    assert series(tmp_path, CLAIMS[0], name) == []


@pytest.mark.parametrize("name", ["layout/HitTestX.cpp", "layout/HitTest.cpp", "layout/StealthTest_Mode.h", "gfx/latest_frame.cpp"])
def test_a_product_file_with_test_inside_its_name_is_read(tmp_path, name):
    assert len(series(tmp_path, CLAIMS[0], name)) == 1
