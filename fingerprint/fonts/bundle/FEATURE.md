# fingerprint/fonts/bundle

Category: build, other, spoof
Prefs: none read directly
Test: gtest StealthBundleHooks.FallbackNamesTakeThePresentation, StealthBundleHooks.TwoArgumentLookupReadsFaceZeroOfACollection, StealthBundleHooks.CollectionWithNoFaceFindsNothing, StealthBundleHooks.FontDataOwnsAndFreesItsBuffer (FontData is the tag's: an owning one frees its buffer), StealthBundleFileCache.TwoThreadsGetTheSameBlobAndTheFileIsMappedOnce (TestStealthBundleHooks.h, included by TestStealthFcFontList.cpp on Linux and TestStealthBundledCollection.cpp on Windows), StealthBundleDWrite.* (Windows: our stream and loader, TestStealthBundledCollection.cpp), StealthBundleFTFace.* and StealthFcBundleFonts.EveryFaceIsOpenedOverTheMappingWithItsPath (Linux: the FreeType face over the mapping, TestStealthFcFontList.cpp), StealthFcBundleFonts.FallbackNeverDefers, StealthTtcFace.* and StealthFallbackNames.* (TestStealthBundledCollection.cpp, TestStealthFcFontList.cpp, folder fingerprint/fonts/font-list); wrapper e2e tests/test_screenshot_of_text_returns_linux_e2e.py, tests/test_bundle_font_names_e2e.py, tests/test_the_font_list_is_the_bundle_e2e.py

## What it does

The Windows retail fonts (121 files, 218.7 MB) travel in the package under `fonts/` and are the only fonts
the browser has, on every host. DirectWrite and FreeType read each file through ONE shared mapping of the file
(`StealthBundleFontList`, a cache that lives for the process, taken under its own lock). On Windows DirectWrite
reads each file through a stream and a loader of ours (`StealthBundleFontStream`, `StealthBundleFontLoader`,
`StealthCreateBundleFontFile`): the stream holds the file's blob, answers with pointers into it and checks its bounds
without a sum that can wrap, the loader is a process-lifetime singleton with one stream per file. On Linux FreeType
opens each face from the blob's bytes in place (`FT_New_Memory_Face`, `StealthCreateBundleSharedFTFace`), and the face's
`generic.finalizer` releases the reference it holds on the blob, so the
bytes live as long as the face does; the face has its path as filename, so Mozilla's own by-file branches run for it.
`FontData` is the tag's. The faces of a `.ttc` are addressed by index (`gfxFontUtils` table lookup
with a face index, `gfxDWriteFontEntry::mBundleFaceIndex`). On Windows the path of the file travels with the
`UnscaledFontDWrite`, so WebRender receives the path and not 65.9 MB of bytes. On Linux the Windows
fallback names come first (`gfxPlatformGtk::GetCommonFallbackFonts`), and the cmap of a bundled face is
published to the shared font list. The font-list side (which faces, which families, which generics) is
fingerprint/fonts/font-list.

## Hooks in Mozilla files

One line each, with the marker `// STEALTH-HOOK(fingerprint/fonts/bundle)` on it (the one of gfx/thebes/moz.build
sits beside the lines of the other folders):

- `browser/fonts/moz.build`: `include("StealthFonts.mozbuild")` after Mozilla's last statement (registration).
- `gfx/2d/ScaledFontDWrite.cpp`: guard `if (StealthGetSeededDescriptor(aCb, aBaton)) return true;` as the first
  statement of `UnscaledFontDWrite::GetFontDescriptor`. The declared path lives where Mozilla keeps the file
  name (`mFontFileName`: path plus terminator), so the callback gets the bytes, the face index and `true`.
  For a font that was never seeded the guard says no and Mozilla's lines run.
  Firefox 160 fills `mFontFileName` itself in `CreateFromFontDescriptor`; the hook becomes redundant at the port.
- `gfx/2d/UnscaledFontDWrite.h`: `#include <string>` in a block of ours; two member declarations, `void
  StealthSeedFilePath(const std::wstring&)` and `bool StealthGetSeededDescriptor(FontDescriptorOutput, void*)`
  (defined in StealthDWriteFontList.cpp). Mozilla's two-argument constructor is unchanged, and there is no data member for the path.
- `gfx/thebes/gfxDWriteFontList.h`: `#include <string>` in a block of ours, the members `mBundleFaceIndex`
  and `mBundleFilePath`, the declaration of `CreateStealthBundleFontEntry` and the declaration of
  `StealthAppendFamiliesFromCollection` (members, one line each; the last is tagged `STEALTH-HOOK(fingerprint/fonts/font-list)`, whose
  hook in `InitSharedFontListForPlatform` calls it, and sits after Mozilla's `AppendFamiliesFromCollection`).
- `gfx/thebes/gfxFcPlatformFontList.h`: `friend struct StealthFcAccess;` (marker fingerprint/fonts/font-list: the struct
  is in StealthFcFontList.cpp), after Mozilla's first friend.
- `gfx/thebes/gfxFontUtils.cpp`: `#include "StealthBundleFontList.h"` in a block of ours, and one wrap in Mozilla's
  `FindTableDirEntry`: `const SFNTHeader* header = StealthSfntHeader(reinterpret_cast<const SFNTHeader*>(aFontData));`.
  `GetTableFromFontData` is Mozilla's. For a collection the two-argument form reads face 0, like the
  three-argument form with index 0.
- `gfx/thebes/gfxPlatformGtk.cpp`: `#include "StealthBundleFontList.h"` in a block of ours and the notice
  `StealthAppendWindowsFallbackNames(aPresentation, aFontList);` as the first statement of
  `GetCommonFallbackFonts` (the overload that takes the presentation calls the bool one on `PrefersColor`).
- `gfx/thebes/gfxTextRun.cpp`: `#include "StealthBundleFontList.h"` in a block of ours and one wrap in
  `FindFallbackFaceForChar`: `StealthFallbackMayDefer(StaticPrefs::gfx_font_rendering_fallback_async()) &&`
  as the middle operand of Mozilla's condition (its other two lines are Mozilla's).
- `gfx/thebes/moz.build`: `include("StealthBundleFontList.mozbuild")`.

Files this folder does not touch: `gfx/thebes/gfxFontEntry.cpp` and `gfxFontUtils.h`, and `browser/installer/package-manifest.in`
(the macOS term of the `#if` is dead: macOS is not supported, and Linux and Windows define `MOZ_WIDGET_GTK` and `XP_WIN`,
so the packaged archives are the same). The CoreText-only helpers do not exist: no leg of the series builds
`CoreTextFontList.cpp`.

## Copies of Mozilla code

Each is marked `STEALTH-MIRROR(<id>)` in StealthBundleFontList.cpp and listed in `tools/mirror-ledger.json`:
`initializefamily-cmaps` (`gfxPlatformFontList::InitializeFamily`), `fallback-colour-emoji` and `fallback-common-tail`
(`gfxWindowsPlatform::GetCommonFallbackFonts`), and `readfacenames-table` (the name-table loop of
`gfxDWriteFontList::ReadFaceNamesForFamily`, which is bound to a DirectWrite collection and cannot be called on the
bytes of a bundled face).

## Our own files

- `browser/fonts/LEELAWUI.TTF`
- `browser/fonts/LUCON.TTF`
- `browser/fonts/L_10646.TTF`
- `browser/fonts/Nirmala.ttf`
- `browser/fonts/SitkaSmall.ttf`
- `browser/fonts/StealthFonts.mozbuild`
- `browser/fonts/arial7_04.ttf`
- `browser/fonts/arialbd7_04.ttf`
- `browser/fonts/arialbi7_04.ttf`
- `browser/fonts/ariali7_04.ttf`
- `browser/fonts/ariblk.ttf`
- `browser/fonts/bahnschrift2_07.ttf`
- `browser/fonts/bundle-fonts.list`
- `browser/fonts/calibri6_26.ttf`
- `browser/fonts/calibrib6_26.ttf`
- `browser/fonts/calibrii6_26.ttf`
- `browser/fonts/calibriz6_26.ttf`
- `browser/fonts/cambria6_99.ttc`
- `browser/fonts/cambriab6_98.ttf`
- `browser/fonts/cambriai6_98.ttf`
- `browser/fonts/cambriaz6_98.ttf`
- `browser/fonts/candara5_64.ttf`
- `browser/fonts/candarab5_64.ttf`
- `browser/fonts/candarai5_64.ttf`
- `browser/fonts/candaraz5_64.ttf`
- `browser/fonts/comic5_15.ttf`
- `browser/fonts/comicbd5_15.ttf`
- `browser/fonts/comici5_15.ttf`
- `browser/fonts/comicz5_15.ttf`
- `browser/fonts/consola7_00.ttf`
- `browser/fonts/consolab7_00.ttf`
- `browser/fonts/consolai7_00.ttf`
- `browser/fonts/consolaz7_00.ttf`
- `browser/fonts/constan5_93.ttf`
- `browser/fonts/constanb5_93.ttf`
- `browser/fonts/constani5_93.ttf`
- `browser/fonts/constanz5_93.ttf`
- `browser/fonts/corbel6_01.ttf`
- `browser/fonts/corbelb6_01.ttf`
- `browser/fonts/corbeli6_01.ttf`
- `browser/fonts/corbelz6_01.ttf`
- `browser/fonts/cour6_94.ttf`
- `browser/fonts/courbd6_94.ttf`
- `browser/fonts/courbi6_94.ttf`
- `browser/fonts/couri6_94.ttf`
- `browser/fonts/ebrima5_19.ttf`
- `browser/fonts/ebrimabd5_19.ttf`
- `browser/fonts/framd5_02.ttf`
- `browser/fonts/framdit5_01.ttf`
- `browser/fonts/gabriola5_93.ttf`
- `browser/fonts/gadugi1_13.ttf`
- `browser/fonts/gadugib1_13.ttf`
- `browser/fonts/georgia5_59.ttf`
- `browser/fonts/georgiab5_59.ttf`
- `browser/fonts/georgiai5_59.ttf`
- `browser/fonts/georgiaz5_59.ttf`
- `browser/fonts/himalaya5_23.ttf`
- `browser/fonts/impact5_11.ttf`
- `browser/fonts/inkfree2_00.ttf`
- `browser/fonts/javatext1_10.ttf`
- `browser/fonts/leelauib5_06.ttf`
- `browser/fonts/leelawui5_06.ttf`
- `browser/fonts/malgun.ttf`
- `browser/fonts/marlett5_01.ttf`
- `browser/fonts/micross7_03.ttf`
- `browser/fonts/mingliub.ttc`
- `browser/fonts/mmrtext1_21.ttf`
- `browser/fonts/mmrtextb1_21.ttf`
- `browser/fonts/monbaiti5_54.ttf`
- `browser/fonts/msgothic5_32.ttc`
- `browser/fonts/msjh6_15.ttc`
- `browser/fonts/msyh6_31.ttc`
- `browser/fonts/msyi6_00.ttf`
- `browser/fonts/mvboli6_85.ttf`
- `browser/fonts/ntailu5_99.ttf`
- `browser/fonts/ntailub5_99.ttf`
- `browser/fonts/pala5_03.ttf`
- `browser/fonts/palab5_03.ttf`
- `browser/fonts/palabi5_03.ttf`
- `browser/fonts/palai5_03.ttf`
- `browser/fonts/phagspa6_00.ttf`
- `browser/fonts/phagspab6_00.ttf`
- `browser/fonts/segmdl21_86.ttf`
- `browser/fonts/segoeicons1_44.ttf`
- `browser/fonts/segoepr5_04.ttf`
- `browser/fonts/segoeprb5_04.ttf`
- `browser/fonts/segoesc5_03.ttf`
- `browser/fonts/segoescb5_03.ttf`
- `browser/fonts/segoeui5_67.ttf`
- `browser/fonts/segoeuib5_67.ttf`
- `browser/fonts/segoeuii5_66.ttf`
- `browser/fonts/segoeuil.ttf`
- `browser/fonts/segoeuisl.ttf`
- `browser/fonts/segoeuiz5_66.ttf`
- `browser/fonts/seguiemj1_60.ttf`
- `browser/fonts/seguihis1_09.ttf`
- `browser/fonts/seguisym6_24.ttf`
- `browser/fonts/seguivar2_03.ttf`
- `browser/fonts/simsun.ttc`
- `browser/fonts/simsunb5_08.ttf`
- `browser/fonts/sylfaen5_08.ttf`
- `browser/fonts/symbol5_01.ttf`
- `browser/fonts/tahoma7_04.ttf`
- `browser/fonts/tahomabd7_04.ttf`
- `browser/fonts/taile6_00.ttf`
- `browser/fonts/taileb6_00.ttf`
- `browser/fonts/times7_11.ttf`
- `browser/fonts/timesbd7_11.ttf`
- `browser/fonts/timesbi7_11.ttf`
- `browser/fonts/timesi7_11.ttf`
- `browser/fonts/trebuc5_15.ttf`
- `browser/fonts/trebucbd5_15.ttf`
- `browser/fonts/trebucbi5_15.ttf`
- `browser/fonts/trebucit5_15.ttf`
- `browser/fonts/verdana5_33.ttf`
- `browser/fonts/verdanab5_33.ttf`
- `browser/fonts/verdanai5_33.ttf`
- `browser/fonts/verdanaz5_33.ttf`
- `browser/fonts/webdings5_01.ttf`
- `browser/fonts/wingding5_01.ttf`
- `browser/fonts/yugothm1_95.ttc`
- `gfx/tests/gtest/TestStealthBundleHooks.h`
- `gfx/thebes/StealthBundleDWriteFile.cpp`, `gfx/thebes/StealthBundleDWriteFile.h` (Windows: the stream and the loader)
- `gfx/thebes/StealthBundleFTFace.cpp`, `gfx/thebes/StealthBundleFTFace.h` (Linux: the FreeType face over the blob and the shared face)
- `gfx/thebes/StealthBundleFontList.cpp`
- `gfx/thebes/StealthBundleFontList.h`
- `gfx/thebes/StealthBundleFontList.mozbuild`
- `gfx/thebes/StealthDWriteFontList.cpp`

## gfx/2d/ScaledFontDWrite.cpp: UnscaledFontDWrite::GetFontDescriptor

Hook: the guard `StealthGetSeededDescriptor` as the first statement. Explanation of the hook:

STEALTH: if the path is DECLARED, use it and skip the rest.

The `!mFont` guard that follows, in `GetFontDescriptor`, is a PROXY: "it is not a system font" stands for "it has
no file", and the comment at the construction site says so explicitly ("this signals whether or not we can safely
query a descriptor"). For a font downloaded by a page this is correct, because there a file does not exist. For
our bundled faces it is false: the file exists and we know it, and keeping silent about it makes WebRender receive
the BYTES of the font instead of the path.

We do not go through `GetFontFileName` because it requires an `IDWriteLocalFontFileLoader`, and our loader lends
bytes in memory: it is not local and never will be. The byte convention is the same one it uses, null terminator
included (`mFontFileName` is its place).

## gfx/2d/UnscaledFontDWrite.h: the seeded file name

Hooks: `StealthSeedFilePath` (called by `StealthWithBundlePath`, fingerprint/fonts/font-list, on the object Mozilla
just built in `gfxDWriteFontEntry::CreateFontInstance`) and `StealthGetSeededDescriptor`, both defined in
StealthDWriteFontList.cpp, plus the `<string>` include. The path goes into `mFontFileName`, which is where Mozilla keeps the file name (path plus
terminator), so the descriptor callback gets the same bytes. Mozilla's two-argument constructor is unchanged, so
`ScaledFontDWrite.cpp` and `Moz2DImageRenderer.cpp` bind to it as in the tag. Explanation of the constructor parameter:

STEALTH: `aFilePath` is the file this face comes from, when there is one.

It is needed because `GetFontDescriptor` cannot work it out by itself for our faces: that path goes through
`IDWriteLocalFontFileLoader`, and our loader lends bytes in memory, so it is not local. Without the path Gecko falls
back to sending the BYTES of the font to WebRender.

Whoever does not pass a path sees no difference: the upstream behaviour stays, which for a font downloaded by a page
is the right one because there a file does not really exist.

## Windows: the DirectWrite stream and loader are ours

`StealthCreateBundleFontFile` (StealthBundleDWriteFile.cpp) makes the `IDWriteFontFile` of a bundled face through our
loader, registered once for the process, with one stream per FILE in a table under a leaf lock (never held across a
DirectWrite call). The stream holds the file's blob (the owner of the bytes) and answers DirectWrite with pointers
into it. The entry of the face (`CreateStealthBundleFontEntry`, StealthDWriteFontList.cpp) is built with Mozilla's
constructor and a null stream: every use of `mFontFileStream` in gfxDWriteFontList.cpp is null-safe, and a stream of
ours is never cast to Mozilla's type. `gfxDWriteCommon.cpp` and `.h` and `FontData.h` are Mozilla's; one mapping per
file serves every face.

A stream of ours reports no size of its own: the bundle cache is where the bytes belong and where they are reported,
and counting them again would double-count them in about:memory.

## Linux: the FreeType face over the mapping

`StealthCreateBundleSharedFTFace` (StealthBundleFTFace.cpp, gtk only) opens the face with `FT_New_Memory_Face` over the
blob's bytes, with no copy. The face holds a reference on the blob, which its `generic.finalizer` releases when
`FT_Done_Face` runs, so the bytes live as long as the face does.
The `SharedFTFace` is made with its public (face, filename, index) constructor: `GetFontData()` is null and
`GetFilename()` is the bundle path, so Mozilla's by-file branches run for it (`CloneFace` opens the path,
`CreateFontInstance` reads FC_FILE and FC_INDEX, the table reads go through FreeType and HarfBuzz by face index,
correct for a `.ttc`). A face with no path is refused: `StealthCreateBundleFontEntry` returns null with a warning, and
`StealthCreateBundleSharedFTFace` refuses an empty path.


## gfx/thebes/gfxDWriteFontList.h: gfxDWriteFontEntry::mBundleFaceIndex and mBundleFilePath

Hook: the two members (and the `<string>` include). Explanation of the two members:

mBundleFaceIndex: Face index within a custom (bundle) font file; 0 for single-face files and
for system fonts. Lets a .ttc face be addressed by index in CreateFontFace.

mBundleFilePath: Bundle file path; see StealthDWriteFontList.cpp (CreateFontInstance).


## gfx/thebes/gfxFontUtils: the face index of a .ttc

Hook: `StealthSfntHeader`, the wrap in Mozilla's `FindTableDirEntry`. It returns the header it was given for a
single-face sfnt, the header of face 0 for a collection, and an empty header (numTables 0, so nothing is found) for a
collection that lists no face. A face of a collection by index is looked up by our own functions, declared in
StealthBundleFontList.h: `StealthFindSfntOffset`, `StealthFindTableDirEntry` (the sfnt header of that face, then
Mozilla's two-argument function) and `StealthGetTableFromFontData`. Table offsets are relative to the start of the file
in every face, so the blob is made from the file start and the entry's offset; it does not own the data.

## gfx/thebes/gfxTextRun.cpp: gfxFontGroup::FindFallbackFaceForChar

Hook: the middle operand of the three-part async-fallback condition goes through `StealthFallbackMayDefer`, which
asks `StealthMayDeferCmapLoading` (fingerprint/fonts/font-list), as `GlobalFontFallback` does, and answers false: no
text run returns early to have character maps loaded asynchronously. Explanation of the hook:

Under bundle-only no family is ever fully initialized, so without the wrap every text run that needs a fallback face
within a family would take this early return in the content process. `StealthFallbackMayDefer` is the single answer for
both sites.

## Shape

chosen: hooks=17 files=9 removed=2 conflicts=0; Mozilla bundled-fonts collection on Windows: hooks=9 files=6 removed=2 conflicts=0; why the faces of a Windows host would be listed and resolved by its own DirectWrite, while Linux has only our manifest.

The other shape lets gfxDWriteFontList::CreateBundledFontsCollection open the files, which would drop the members in gfxDWriteFontList.h and the path hooks in UnscaledFontDWrite.h and ScaledFontDWrite.cpp.
gfxDWriteFontList::CreateFontEntry resolves a shared face by family name and by its index inside the IDWriteFontFamily, so the list has to come from that collection (AppendFamiliesFromCollection) and not from a manifest.
What the host DirectWrite derives from the same files (family grouping, the named instances of the variable fonts) can differ between Windows versions, and Linux has no DirectWrite: the same seed would read different fonts on different hosts.
