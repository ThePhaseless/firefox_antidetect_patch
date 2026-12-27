/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHFONTLISTHOOKS_H
#define GFX_STEALTHFONTLISTHOOKS_H

// The functions the hooks of fingerprint/fonts/font-list call from
// gfxPlatformFontList.cpp, gfxDWriteFontList.cpp and gfxFcPlatformFontList.cpp.
// The Mozilla files keep one line per hook (the call and, in a guard, the
// return); what each hook decides, and why, is written next to the function
// here and in the other files of the folder (StealthFcFontList.*, and the
// bundle-only helpers in StealthBundleFontList.*). The comments the hooks
// used to carry in the Mozilla files are in FEATURE.md.
//
// Every function takes the font list (`this` of the hook) and, where the hook
// wraps a Mozilla expression, the value Mozilla computed. The build is always
// bundle-only, so none of them has a branch for any other list.

#include <stdint.h>

#include <string>

#include "SharedFontList.h"
#include "StealthBundleFontList.h"
#include "mozilla/intl/UnicodeScriptCodes.h"
#include "nsString.h"
#include "nsTArray.h"

class gfxFontEntry;
class gfxPlatformFontList;
class nsIHandleReportCallback;
class nsISupports;
enum class FontPresentation : uint8_t;  // defined in gfxPlatform.h, same type
struct IDWriteFontCollection;

#ifdef XP_WIN
namespace mozilla::gfx {
class UnscaledFontDWrite;
}  // namespace mozilla::gfx
#endif

// ReadCMAP: whether the entry's character map goes into the shared font list.
// aMozilla is Mozilla's own term (`!IsUserFont()`), which is true for the faces
// of the bundle (they are installed fonts). A data face publishes as well; a
// face made for src:local() is never published.
bool StealthPublishCharacterMap(const gfxFontEntry* aEntry, bool aMozilla);

// GetFacesInitDataForFamily: the faces of the family come from the manifest and
// no platform query runs. Appends them and returns true.
bool StealthFacesForFamily(
    const gfxPlatformFontList* aList, const mozilla::fontlist::Family* aFamily,
    nsTArray<mozilla::fontlist::Face::InitData>& aFaces);

// The host substitute tables (registry FontSubstitutes and DirectWrite's own
// list): skipped when the manifest carries the aliases. Called at the top of
// GetDirectWriteSubstitutes and GetFontSubstitutes, which are called from four
// places in the tag and all four had the same condition.
bool StealthSkipsHostSubstitutes(const gfxPlatformFontList* aList);

// InitFontListForPlatform: "no font found" is the expected state when the list
// is the bundle and nothing else, so the answer is always false.
bool StealthNoFontsFound(const gfxPlatformFontList* aList, bool aMozilla);

// InitSharedFontListForPlatform: the bundled DirectWrite collection is not
// appended to the family list, and its timing is not recorded (the manifest is
// the list). aBundled is Mozilla's own condition (`mBundledFonts`).
bool StealthBundledFontsApply(const gfxPlatformFontList* aList,
                              const IDWriteFontCollection* aBundled);

// GetFontsFromCollection: the system collection is not enumerated; the bundled
// collection still is (its other caller).
bool StealthSkipsHostCollection(const gfxPlatformFontList* aList,
                                const IDWriteFontCollection* aCollection,
                                const IDWriteFontCollection* aSystemCollection);

// CreateBundledFontsCollection: no platform collection of the bundled files in
// a content process while the shared list is built
// (StealthBundleFontList::SkipsPlatformBundledCollection).
bool StealthSkipsBundledCollection(const gfxPlatformFontList* aList);

// CreateFontFace: the face index of a face of a .ttc (0 for every other font);
// aMozillaIndex is Mozilla's own value, the literal 0.
uint32_t StealthFaceIndex(uint16_t aBundleFaceIndex, uint32_t aMozillaIndex);

#ifdef XP_WIN
// CreateFontInstance: the bundle path travels with the unscaled font, so
// GetFontDescriptor does not fail and WebRender is given the path and not the
// bytes of the font ([B154]). aFont is the object Mozilla just built; an empty
// aPath (every other font) leaves it as Mozilla made it. Returns aFont.
mozilla::gfx::UnscaledFontDWrite* StealthWithBundlePath(
    const std::wstring& aPath, mozilla::gfx::UnscaledFontDWrite* aFont);
#endif

// AddGenericFonts (fontconfig): the CSS generics are resolved by the base
// class, always. aMozilla is Mozilla's `usePrefFontList`.
bool StealthUsePrefFontList(const gfxPlatformFontList* aList, bool aMozilla);

// GlobalFontFallback: the cmap route is always taken. aMozilla is Mozilla's
// `IsFontFamilyWhitelistActive()`.
bool StealthUseCmaps(const gfxPlatformFontList* aList, bool aMozilla);

// A fallback search never skips a family whose character maps are not loaded
// yet to start an async load: the answer is false whatever aPref (Mozilla's
// StaticPrefs::gfx_font_rendering_fallback_async()) says. The one predicate both
// sites that ask use (GlobalFontFallback, gfxFontGroup::FindFallbackFaceForChar).
bool StealthMayDeferCmapLoading(const gfxPlatformFontList* aList, bool aPref);

// CommonFontFallback: Mozilla has just filled aOut from the platform; when the
// manifest carries a fallback table, aOut becomes the manifest's list, in its
// order.
void StealthReplaceCommonFallbackFonts(const gfxPlatformFontList* aList,
                                       uint32_t aCh,
                                       mozilla::intl::Script aRunScript,
                                       FontPresentation aPresentation,
                                       nsTArray<const char*>& aOut);

// FindAndAddFamiliesLocked: the alias lookup of StealthBundleFontList.h, for a
// hook that has the font list.
void StealthApplyAlias(const gfxPlatformFontList* aList, nsACString& aKey);

// MemoryReporter::CollectReports: the bundled font files, with the report
// function of this file.
void StealthReportBundleFiles(nsIHandleReportCallback* aHandleReport,
                              nsISupports* aData);

// The variation settings of a system face are applied through
// IDWriteFontFace5, which a host below Windows build 16299 does not have:
// there they are not applied (platform/windows-version).
template <class Face>
inline bool StealthWithFontFace5(const Face& aFace5, bool aWanted) {
  return aFace5 && aWanted;
}

#endif  // GFX_STEALTHFONTLISTHOOKS_H
