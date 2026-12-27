# platform/backports/fontconfig-face-index

Category: backport
Prefs: none read directly
Test: StealthFcBundleFonts.EachFaceOfACollectionIsMadeWithItsOwnIndex (gfx/tests/gtest/TestStealthFcFontList.cpp)

## What it does

Mozilla bug 2077661, mozilla-central commit 53aca1462bf3b9965d1eae9a2bf3b74767e6c6da, carried as its diff before the
tag has it. UnscaledFontFontconfig::CreateFromFontDescriptor confirms a font file with FcFontMatch on a pattern of FC_FILE and
FC_INDEX. Without the fix it then replaces the path and the index with the answer's. FcFontMatch chooses by likeness, not by index, so for a collection
(.ttc) it answers with another face of the same file and WebRender draws the wrong face. The fix keeps the index asked for, and
reads the answer's index only when fontconfig returns another path.

Not ours: the folder has no budget. BACKPORT.json names the commit and the sha256 of its diff of the file, upstream-53aca1462bf3.diff
is that diff, and `check` requires hooks.patch to carry it byte for byte (index lines and hunk offsets apart). The folder goes when
the Mozilla tag has the commit: `engine.py port --to <tag>` and `engine.py check --against <tag>` fail on a tag that does.

Not taken with it, on purpose: the FcPatternDestroy of the FcFontMatch answer arrived with bug 2088688 (15121caee00a, the
ValidateFontDescriptor refactor), which is not this commit.

## Hooks in Mozilla files

- `gfx/2d/ScaledFontFontconfig.cpp` (UnscaledFontFontconfig::CreateFromFontDescriptor, the block after FcFontMatch, hard): the diff of the commit.

## Shape

chosen: hooks=0 files=1 removed=12 conflicts=0; a fix of ours called from `ScaledFontFontconfig.cpp`: hooks=2 files=1 removed=0 conflicts=0; why the backport is the diff of Mozilla and leaves with no work when the new tag has it, while code of ours would stay and repeat the fix.

The numbers of the other shape are an estimate: one include and one call. At a port the folder is removed if the tag has the upstream change; if not, the upstream diff is applied again.
