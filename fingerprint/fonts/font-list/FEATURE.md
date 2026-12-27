# fingerprint/fonts/font-list

Category: spoof
Prefs: gfx.font_rendering.cleartype_params.pixel_structure, gfx.font_rendering.fallback.async, zoom.stealth.text.freetype_antialias, zoom.stealth.text.freetype_hintstyle
Test: gtest StealthFontListHooks.* (PublishCharacterMap, ABundleFaceIsAnInstalledFont, FontFace5, NoFontsFound, BundledFontsApply, SkipsHostCollection, UsePrefFontList, UseCmaps, MayDeferCmapLoading, FaceIndex; TestStealthFontListHooks.h, included by TestStealthFcFontList.cpp on Linux and TestStealthBundledCollection.cpp on Windows), StealthFcFontList.* (DeclareFontFile, TextOptions, PatternWithoutFamily, SkipsSystemFontSet), StealthFcEmptyConfig.* (HookedBeforeTheFontList, EmptyAndCurrent, IdempotentAndStaysEmpty, GtkHasOneBundleFont; TestStealthFcEmptyConfig.cpp, Linux), StealthFcDeclaredOptions.* (SubpixelOrderFollowsTheDeclaredGeometry, FlatGeometryIsGrayAntialiasing, DeclaredNoAntialiasMeansNoSubpixelRendering, ReportsWhetherTheOptionsChanged, TheFontListBuildReadsTheDeclaration), StealthFcDeclaredFamilies.* (SystemUiIsTheDeclaredMenuFontAndNothingElse, DefaultFontIsArialAsOnWindows), StealthFcDescriptor.* (AFileOfTheManifestIsMadeFromItsOwnPathAndIndex, APathOutsideTheManifestNeverBecomesAHostFont; these two suites are in TestStealthFcDeclaredFonts.cpp, Linux), StealthFcBundleFonts.* (the font of a file of the bundle, each face of a collection, SkipsHostSubstitutes, AliasOfTheManifestIsApplied, FacesForFamilyComeFromTheManifest, CommonFallbackIsTheManifestList, ReportBundleFiles, EveryFaceAnswersTheTablesTheOldPathAnswered, EveryFaceIsOpenedOverTheMappingWithItsPath, CloneFaceOfAVariableFaceKeepsTheCharmapAndTheGlyphs, FallbackNeverDefers), StealthPasswordCharacter.* (AnswersWindows, TheLookAndFeelAnswersWindows), StealthBundledCollection.*, StealthFontList.* (on Windows SystemUiIsTheDeclaredMenuFontAndNothingElse declares two bundle families as ui.font.menu in turn and requires system-ui to resolve to exactly the declared one each time), StealthFallbackNames.*, StealthTtcFace.*; wrapper e2e tests/test_the_font_list_is_the_bundle_e2e.py, tests/test_bundle_font_names_e2e.py (src:local()), tests/test_screenshot_of_text_returns_linux_e2e.py, tests/test_the_host_fontconfig_rules_do_not_reach_the_text_pixels_linux_e2e.py, tests/test_no_fontconfig_file_of_the_host_is_opened_and_the_screenshot_draws_the_bundle_linux_e2e.py

## What it does

The font list of every browser is the bundle and nothing else (`gfxPlatformFontList::StealthBundleOnly`, true in every build): no
enumeration of the host on DirectWrite or fontconfig, the families and faces come from the manifest
(`fonts/bundle-fonts.list`, read by StealthBundleFontList), `src: local()` finds the PostScript and full names of the
bundled faces, the manifest's aliases replace the host substitute tables, the CSS generics, the emoji family and
the default font are those of the Windows font prefs, system-ui is the declared menu font (`ui.font.menu`) resolved by Mozilla's own code, the fallback list and the cmaps are deterministic (the cmap of a
bundled face is published to the shared list, and a fallback search never defers a family's cmap loading), and on
Linux the faces are made from the bundle files through FreeType with the file path declared to WebRender. The files
of the bundle and the lending of their bytes are fingerprint/fonts/bundle. `CoreTextFontList.cpp` (macOS) is not in the
series: no leg builds it.

On Linux nothing of the host's fontconfig reaches a page. The process runs on its own empty fontconfig configuration
(`StealthFcEmptyConfig`: no configuration file, no font directory, no cache directory, no rule, rescan interval 0), made by
the first of the two constructors that call it, `nsLookAndFeel`'s (before its `FcInit()`) and the font list's, so neither
`/etc/fonts`, the user's configuration, the host's font directories and caches nor the `FONTCONFIG_*` variables are read.
`nsLookAndFeel` calls `StealthFcEmptyConfigForGtk`, which adds one application font, the bundle's regular Segoe UI: GTK
shapes with Pango, and Pango with no font at all crashes on RHEL 9.
The text options are declared: the hint style and the antialias come from `zoom.stealth.text.freetype_*`, the subpixel order
(`FC_RGBA`) from `gfx.font_rendering.cleartype_params.pixel_structure` (flat is gray antialiasing, 1 RGB, 2 BGR) through
`UpdateSystemFontOptions`, with no GDK or Xft read, and Mozilla's own code carries them to the font pattern, to
`Factory::SetSubpixelOrder` and to the content processes; `FC_LCD_FILTER` is not in the pattern, so Mozilla's default
applies; `FC_EMBEDDED_BITMAP` and `FC_AUTOHINT` are what `FcDefaultSubstitute` gives a pattern on the empty configuration
(embedded bitmaps on, autohint off). The default font is Arial, as `gfxDWriteFontList` answers on Windows. The descriptor a screenshot sends for a bundle font is the
manifest's own file and face index: `StealthIsBundleFontFile` accepts only a path the manifest lists, at an index it lists for
it, the font is made from that path with no fontconfig lookup, and any other path never becomes a host font.

## Names in other languages and the weight of a face

The manifest declares each family by its English name. The names a face has in other languages are read from its name
table by Mozilla's `InitOtherFamilyNames`, which Firefox starts `gfx.font_loader.delay` after startup: a retail that has
been running answers to them at the first read. The core sets that delay to 0, so they are there when the list is built,
with no line of ours in the engine. The manifest therefore carries no name record of its own and the generator takes no
family and no name from DirectWrite: with the delay at 0 the names and faces a retail resolves resolve here. A retail
with the same pref loses some of its own `Sitka` and `Segoe UI Variable` names, so the reference of a test is a retail
that has been running, waited for on a condition and never on a time.

The price of the delay at 0 is that a name nothing has asked before loads the other names at once when the loader has not
finished. First canvas read of a family that exists nowhere, five runs each, product through the wrapper against a retail
159.0 that has been running, same machine: `Arial Zzqx` 6 to 13 ms against 4 to 40, a CJK name 2 to 20 ms against 3 to
31, a plain ASCII name 0.1 ms on both. The product is not above the retail, so the loader is not started any earlier. A
page given on the command line of a browser without the wrapper reads before the loader has finished and paid 11 to
85 ms.

One value of a face does come from DirectWrite, through `scripts/windows-font-source.json`: the weight of a static face
is `IDWriteFont::GetWeight`, which Firefox on Windows reads, not `OS/2.usWeightClass` (Candara Light is 300 to
DirectWrite and 400 in its OS/2 table).

## The font prefs of Windows

The per language-group font prefs a Linux build reads are those of the Windows retail build: `all.js` includes, at the end of
its Linux block, `StealthWindowsFontPrefs.js`, a generated file. Source: `greprefs.js` in the `omni.ja` of Firefox 159.0,
build 20261022150525, `omni.ja` sha256 `dae28e2f2adc361f0df636b94f90f47b615140bf939f866850756885ff54d71d`. It is written by
`python -I scripts/gen_windows_font_prefs.py <retail install dir> <tree>`; no GitHub round can regenerate it (the retail is
not there), so the round checks what the build reads: `modules/libpref/test/test_stealth_prefs_final_values.py::test_linux_has_the_font_prefs_of_windows`.

## Hooks in Mozilla files

One line each, with the marker `// STEALTH-HOOK(fingerprint/fonts/font-list)` on it. Every function they call
takes `this` (or a field, or the value Mozilla computed) and has no switch for any other font list.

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
  `GetDirectWriteSubstitutes` and `CreateBundledFontsCollection`. The substitute guard is in the callee, whose four callers all need it. In
  InitSharedFontListForPlatform the manifest is assigned instead of the system collection and the bundled collection
  is not appended.
- `gfx/2d/Factory.cpp`: registration `#include "mozilla/gfx/StealthBundleFontFile.h"` in a block of ours after Mozilla's includes; anchor
  `StealthIsBundleFontFile(aData, aDataLength, aIndex)` in `Factory::CreateUnscaledFontFromFontDescriptor`, `case FontType::FONTCONFIG`,
  before Mozilla's call, which returns `StealthBundleUnscaledFont(...)` for a file of the manifest (any other descriptor reaches
  `UnscaledFontFontconfig::CreateFromFontDescriptor` unchanged).
- `gfx/2d/moz.build`: registration `EXPORTS.mozilla.gfx += ["StealthBundleFontFile.h"]`.
- `widget/gtk/nsLookAndFeel.cpp`: registration `#include "StealthFcEmptyConfig.h"`; notice `StealthFcEmptyConfigForGtk()`, the first
  statement of the constructor.
- `widget/nsXPLookAndFeel.cpp`: registration `#include "StealthPasswordCharacter.h"` and a guard at the head of
  `LookAndFeel::GetPasswordCharacter()`: a password field shows Windows' U+25CF on every system.
- `gfx/thebes/gfxFcPlatformFontList.cpp`: registration `#include "StealthFcFontList.h"`; wrap
  `StealthPublishCharacterMap(this, !IsUserFont()) && mShmemFace` (ReadCMAP) and
  `StealthUsePrefFontList(this, usePrefFontList)` (AddGenericFonts); guards at the head of `CreateFontEntry` and `FindAndAddFamiliesLocked` (the two local lines above the guard do
  not feed the base call); notice `StealthDeclareTextOptions(aPattern)` at the head of `PrepareFontOptions` (its only
  caller); notice `StealthFcEmptyConfig()`, the first statement of the constructor; guards at the head of
  `UpdateSystemFontOptions` (`StealthUpdateSystemFontOptions(this)`) and of `GetDefaultFontForPlatform`
  (`StealthDefaultFontForPlatform(this, ...)`); anchors `StealthDropPatternWithoutFamily`, `StealthSkipsSystemFontSet` and `StealthPopulateSharedList(this)` (anchors with
  an early return).
- `gfx/thebes/gfxFcPlatformFontList.h`: members `friend struct StealthFcAccess;` in `gfxFontconfigFontEntry` (for the protected
  `InitializeFrom`) and in `gfxFcPlatformFontList` (for the protected system font options).
- `gfx/thebes/gfxPlatformFontList.cpp`: registration `#include "StealthFontListHooks.h"`; wraps
  `StealthUseCmaps(this, IsFontFamilyWhitelistActive())` and
  `StealthMayDeferCmapLoading(this, StaticPrefs::gfx_font_rendering_fallback_async())` in GlobalFontFallback (the
  other two lines of Mozilla's condition are Mozilla's); anchors `StealthReportBundleFiles(aHandleReport, aData)`, `StealthReplaceCommonFallbackFonts`
  (Mozilla's platform call runs first), `StealthApplyAlias(this, key)`,
  `StealthLoadMissingCharacterMaps(list, aFamily, aLoadCmaps)`. The four anchors on the list built from the shared list stay: the in-process font
  list is Mozilla's fallback when the shared one cannot be initialised.
- `gfx/thebes/gfxPlatformFontList.h`: members `StealthBundleOnly`, `StealthReadFaceNames`,
  `RecordFaceNamesFromTable`, `StealthLoadMissingCharacterMaps`, `ReadFaceNamesForFamily` (ours, declared after
  Mozilla's, which is renamed `ReadFaceNamesForFamily_Mozilla`: one line rewritten, its inline empty stub stays); the stub of `ReadFaceNames` is Mozilla's with one guard line inside:
  `if (gfxPlatformFontList::StealthBundleOnly()) return StealthReadFaceNames(...)`.

## Where the comments are

The comments the hooks carry inline are next to the functions of ours: StealthFontListHooks.cpp (cmap publishing,
substitute tables, no host enumeration, bundle path and face index, generics and cmap route, the may-defer predicate,
the fallback list, the eager cmap loader, about:memory), StealthFcFontList.h and .cpp (the fontconfig hooks: the pattern
without a family, the system font set, the alias leak of `Sans:Linux` in FindAndAddFamiliesLocked, the generics, the declared
system font options, `-moz-default`, the screenshot's descriptor), StealthFcEmptyConfig.h and .cpp (the empty configuration),
StealthBundleFontFile.h (the two functions gfx/2d calls), StealthDWriteFontList.cpp
(the DirectWrite sections) and StealthBundleFontList.cpp/.h (the bundle-only helpers).

## Limits

- The two lines of Mozilla in `GetHBFace` and `GetFontTableInternal` are declared exceptions.
- `RecordFaceNamesFromTable` is a member of gfxPlatformFontList (one line in the header), not a lambda inside
  `ReadFaceNamesForFamily`, so the thread-safety annotations apply to it.
- `StealthLoadMissingCharacterMaps`, `StealthWithBundlePath` and the Windows guards of the bundle are covered by the
  e2e tests above: they need a `fontlist::FontList` or a real `IDWriteFontFace`.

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

## Shape

chosen: hooks=54 files=13 removed=11 conflicts=0; our own subclass of each platform font list: hooks=51 files=15 removed=14 conflicts=0; only the font.system.whitelist pref with the fonts in Mozilla's bundled directory: hooks=0 files=0 removed=0 conflicts=0; why the hooks sit where Mozilla reads the host, the subclass saves three lines at the price of two more Mozilla files and rewritten class lines, and the pref keeps the host's font files.

A subclass would override the methods that today are whole-function guards (CreateFontEntry, FindAndAddFamiliesLocked and the like). gfxDWriteFontList and gfxFcPlatformFontList are declared final, so both class lines in their headers and the two `new` expressions in gfxWindowsPlatform.cpp and gfxPlatformGtk.cpp would be rewritten, while the other hooks stay: GetFontsFromCollection, GetFontSubstitutes, GetDirectWriteSubstitutes and UpdateSystemFontOptions are not virtual.
The pref alone gives a different result: gfxPlatformFontList::ApplyWhitelist filters families by name and keeps whatever file the host has for that name, so measureText and canvas text change from one machine to the next.
