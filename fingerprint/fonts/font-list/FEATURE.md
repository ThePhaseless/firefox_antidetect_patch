# fingerprint/fonts/font-list

Category: spoof
Prefs: gfx.font_rendering.cleartype_params.pixel_structure, gfx.font_rendering.fallback.async, zoom.stealth.fonts.generics, zoom.stealth.text.freetype_antialias, zoom.stealth.text.freetype_hintstyle
Test: gtest StealthFontListHooks.* (PublishCharacterMap, NoFontsFound, SkipsHostCollection, SkipsHostSubstitutes, FaceIndex, UsePrefFontList, UseCmaps, MayDeferCmapLoading, BundledFontsApply; TestStealthFontListHooks.h, included by TestStealthFcFontList.cpp on Linux and TestStealthBundledCollection.cpp on Windows), StealthFcFontList.* (DeclareFontFile, TextOptions, PatternWithoutFamily, SkipsSystemFontSet), StealthFcEmptyConfig.* (HookedBeforeTheFontList, EmptyAndCurrent, IdempotentAndStaysEmpty; TestStealthFcEmptyConfig.cpp, Linux), StealthFcDeclaredOptions.* (SubpixelOrderFollowsTheDeclaredGeometry, FlatGeometryIsGrayAntialiasing, DeclaredNoAntialiasMeansNoSubpixelRendering, ReportsWhetherTheOptionsChanged, TheFontListBuildReadsTheDeclaration), StealthFcDeclaredFamilies.* (SystemUiIsTheDeclaredMenuFontAndNothingElse, MozDefaultIsTheDeclaredRow, MozDefaultWithNoRowIsMozillasLastResort), StealthFcDescriptor.* (AFileOfTheManifestIsMadeFromItsOwnPathAndIndex, APathOutsideTheManifestNeverBecomesAHostFont; these three suites are in TestStealthFcDeclaredFonts.cpp, Linux), StealthFcBundleFonts.* (the font of a file of the bundle, each face of a collection, FacesForFamilyComeFromTheManifestOnlyUnderBundleOnly, CommonFallbackIsTheManifestListUnderBundleOnly, ReportBundleFiles, EveryFaceAnswersTheTablesTheOldPathAnswered, EveryFaceIsOpenedOverTheMappingWithItsPath, CloneFaceOfAVariableFaceKeepsTheCharmapAndTheGlyphs, FallbackNeverDefersUnderBundleOnly), StealthBundledCollection.*, StealthFontList.* (on Windows SystemUiIsTheDeclaredMenuFontAndNothingElse declares two bundle families as ui.font.menu in turn and requires system-ui to resolve to exactly the declared one each time), StealthFallbackNames.*, StealthTtcFace.*; wrapper e2e test_system_fonts_and_colors_are_windows_e2e.py, test_canvas_text_is_windows_e2e.py, tests/test_the_host_fontconfig_rules_do_not_reach_the_text_pixels_linux_e2e.py, tests/test_no_fontconfig_file_of_the_host_is_opened_and_the_screenshot_draws_the_bundle_linux_e2e.py; to write in the wrapper: test_bundle_font_names_e2e.py (src:local()), test_the_font_list_is_the_bundle_e2e.py

## What it does

The font list of every browser is the bundle and nothing else (`mStealthBundleOnly`, true in every build): no
enumeration of the host on DirectWrite or fontconfig, the families and faces come from the manifest
(`fonts/bundle-fonts.list`, read by StealthBundleFontList), `src: local()` finds the PostScript and full names of the
bundled faces, the manifest's aliases replace the host substitute tables, the CSS generics and the emoji family
are the declared Windows ones, system-ui is the declared menu font (`ui.font.menu`) resolved by Mozilla's own code, the fallback list and the cmaps are deterministic (the cmap of a
bundled face is published to the shared list, and a fallback search never defers a family's cmap loading), and on
Linux the faces are made from the bundle files through FreeType with the file path declared to WebRender. The files
of the bundle and the lending of their bytes are fingerprint/fonts/bundle. `CoreTextFontList.cpp` (macOS) is not in the
series: no leg builds it (G25).

On Linux nothing of the host's fontconfig reaches a page. The process runs on its own empty fontconfig configuration
(`StealthFcEmptyConfig`: no configuration file, no font directory, no cache directory, no rule, rescan interval 0), made by
the first of the two constructors that call it, `nsLookAndFeel`'s (before its `FcInit()`) and the font list's, so neither
`/etc/fonts`, the user's configuration, the host's font directories and caches nor the `FONTCONFIG_*` variables are read.
The text options are declared: the hint style and the antialias come from `zoom.stealth.text.freetype_*`, the subpixel order
(`FC_RGBA`) from `gfx.font_rendering.cleartype_params.pixel_structure` (flat is gray antialiasing, 1 RGB, 2 BGR) through
`UpdateSystemFontOptions`, with no GDK or Xft read, and Mozilla's own code carries them to the font pattern, to
`Factory::SetSubpixelOrder` and to the content processes; `FC_LCD_FILTER` is not in the pattern, so Mozilla's default
applies; `FC_EMBEDDED_BITMAP` and `FC_AUTOHINT` are what `FcDefaultSubstitute` gives a pattern on the empty configuration
(embedded bitmaps on, autohint off). `-moz-default` is the declared row of the generics table (`zoom.stealth.fonts.generics`), and
with no row Mozilla's own last resort, the first family of the list. The descriptor a screenshot sends for a bundle font is the
manifest's own file and face index: `StealthIsBundleFontFile` accepts only a path the manifest lists, at an index it lists for
it, the font is made from that path with no fontconfig lookup, and any other path never becomes a host font.

## Hooks in Mozilla files

One line each, with the marker `// STEALTH-HOOK(fingerprint/fonts/font-list)` on it. Every function they call
takes `this` (or a field, or the value Mozilla computed) and has a pure core `...Core(bool aBundleOnly, ...)` in
StealthFontListHooks.cpp, so the answer of stock Firefox (aBundleOnly = false) is testable.

- `gfx/thebes/gfxDWriteFontList.cpp`: registration `#include "StealthFontListHooks.h"` in a block of ours; wraps
  `StealthPublishCharacterMap(this, !IsUserFont()) && mShmemFace` (ReadCMAP),
  `StealthWithBundlePath(mBundleFilePath, new UnscaledFontDWrite(...))` (CreateFontInstance),
  `StealthFaceIndex(mBundleFaceIndex, 0)` (CreateFontFace), `StealthNoFontsFound(this, count == kBundledCount)`
  (InitFontListForPlatform), and in InitSharedFontListForPlatform the family list of the shared font list, two
  one-line hooks around Mozilla's own call and condition: the call that appends the system collection is
  `StealthAppendFamiliesFromCollection(mSystemFonts, families, &forceClassicFams)` (a member with the same arguments:
  under bundle-only it assigns the manifest's families and never enumerates the host collection, otherwise it makes
  Mozilla's call) and the condition `if (mBundledFonts)` wraps Mozilla's operand in
  `StealthBundledFontsApply(this, mBundledFonts)` (false under bundle-only, so the bundled collection is not appended
  and its timing is not recorded in the parent); guards at the head of `CreateFontEntry`, `GetFacesInitDataForFamily`, `ReadFaceNames`,
  `ReadFaceNamesForFamily`, `GetFontsFromCollection` (the system collection), `GetFontSubstitutes`,
  `GetDirectWriteSubstitutes` and `CreateBundledFontsCollection`. The four calls of the substitute functions in
  InitSharedFontListForPlatform and InitFontListForPlatform are Mozilla's: the guard is in the callee, whose
  four callers all have the same condition, and `GetFontsFromCollection(mSystemFonts)` too (the bundled collection, its
  other caller, is not skipped).
- `gfx/2d/Factory.cpp`: registration `#include "mozilla/gfx/StealthBundleFontFile.h"` in a block of ours after Mozilla's includes; anchor
  `StealthIsBundleFontFile(aData, aDataLength, aIndex)` in `Factory::CreateUnscaledFontFromFontDescriptor`, `case FontType::FONTCONFIG`,
  before Mozilla's call, which returns `StealthBundleUnscaledFont(...)` for a file of the manifest (any other descriptor reaches
  `UnscaledFontFontconfig::CreateFromFontDescriptor` unchanged).
- `gfx/2d/moz.build`: registration `EXPORTS.mozilla.gfx += ["StealthBundleFontFile.h"]`.
- `widget/gtk/nsLookAndFeel.cpp`: registration `#include "StealthFcEmptyConfig.h"`; notice `StealthFcEmptyConfig()`, the first
  statement of the constructor.
- `gfx/thebes/gfxFcPlatformFontList.cpp`: registration `#include "StealthFcFontList.h"`; wrap
  `StealthPublishCharacterMap(this, !IsUserFont()) && mShmemFace` (ReadCMAP) and
  `StealthUsePrefFontList(this, usePrefFontList)` (AddGenericFonts); guards at the head of `CreateFontEntry` and `FindAndAddFamiliesLocked` (the two local lines above the guard do
  not feed the base call); notice `StealthDeclareTextOptions(aPattern)` at the head of `PrepareFontOptions` (its only
  caller); notice `StealthFcEmptyConfig()`, the first statement of the constructor; guards at the head of
  `UpdateSystemFontOptions` (`StealthUpdateSystemFontOptions(this)`) and of `GetDefaultFontForPlatform`
  (`StealthDefaultFontForPlatform(this, ...)`); anchors `StealthDropPatternWithoutFamily`, `StealthSkipsSystemFontSet` and `StealthPopulateSharedList(this)` (Q1: anchors with
  an early return).
- `gfx/thebes/gfxFcPlatformFontList.h`: members `friend struct StealthFcAccess;` in `gfxFontconfigFontEntry` (for the protected
  `InitializeFrom`) and in `gfxFcPlatformFontList` (for the protected system font options).
- `gfx/thebes/gfxPlatformFontList.cpp`: registration `#include "StealthFontListHooks.h"`; wraps
  `StealthUseCmaps(this, IsFontFamilyWhitelistActive())` and
  `StealthMayDeferCmapLoading(this, StaticPrefs::gfx_font_rendering_fallback_async())` in GlobalFontFallback (the
  other two lines of Mozilla's condition are Mozilla's); anchors `StealthReportBundleFiles(aHandleReport, aData)`, `StealthReplaceCommonFallbackFonts`
  (Mozilla's platform call runs first), `StealthApplyAlias(this, key)`,
  `StealthLoadMissingCharacterMaps(list, aFamily, aLoadCmaps)`, `StealthPrependDeclaredGeneric` and
  `StealthPrependEmojiFamily`. The constructor has no line `mStealthBundleOnly = true;`: the member's default is true.
- `gfx/thebes/gfxPlatformFontList.h`: members `MayDeferCmapLoading`, `StealthBundleOnly`, `StealthReadFaceNames`,
  `RecordFaceNamesFromTable`, `StealthLoadMissingCharacterMaps`, `ReadFaceNamesForFamily` (ours, declared after
  Mozilla's, which is renamed `ReadFaceNamesForFamily_Mozilla`: one line rewritten, its inline empty stub stays) and
  `bool mStealthBundleOnly = true;`; the stub of `ReadFaceNames` is Mozilla's with one guard line inside:
  `if (gfxPlatformFontList::StealthBundleOnly()) return StealthReadFaceNames(...)`.

## Where the comments are

The comments the hooks carry inline are next to the functions of ours: StealthFontListHooks.cpp (cmap publishing,
substitute tables, no host enumeration, bundle path and face index, generics and cmap route, the may-defer predicate,
the fallback list, the eager cmap loader, about:memory), StealthFcFontList.h and .cpp (the fontconfig hooks: the pattern
without a family, the system font set, the alias leak of `Sans:Linux` in FindAndAddFamiliesLocked, the generics, the declared
system font options, `-moz-default`, the screenshot's descriptor), StealthFcEmptyConfig.h and .cpp (the empty configuration),
StealthBundleFontFile.h (the two functions gfx/2d calls), StealthDWriteFontList.cpp
(the DirectWrite sections) and StealthBundleFontList.cpp/.h (the bundle-only helpers).

## Not done

- `RecordFaceNamesFromTable` stays a member of gfxPlatformFontList (one line in the header) instead of a lambda inside
  `ReadFaceNamesForFamily`: the thread-safety analysis of a lambda cannot be checked without a build.
- The gtest for `StealthLoadMissingCharacterMaps` (N12), `StealthWithBundlePath` and the Windows `FacesForFamily` need a
  `fontlist::FontList` or a real `IDWriteFontFace` and are covered by the e2e tests above.

## Our own files

- `gfx/2d/StealthBundleFontFile.h`
- `gfx/tests/gtest/TestStealthBundledCollection.cpp`
- `gfx/tests/gtest/TestStealthFcDeclaredFonts.cpp`
- `gfx/tests/gtest/TestStealthFcEmptyConfig.cpp`
- `gfx/tests/gtest/TestStealthFcFontList.cpp`
- `gfx/tests/gtest/TestStealthFontListHooks.h`
- `gfx/thebes/StealthFcEmptyConfig.cpp`
- `gfx/thebes/StealthFcEmptyConfig.h`
- `gfx/thebes/StealthFcFontList.cpp`
- `gfx/thebes/StealthFcFontList.h`
- `gfx/thebes/StealthFcFontList.mozbuild`
- `gfx/thebes/StealthFontListHooks.cpp`
- `gfx/thebes/StealthFontListHooks.h`
