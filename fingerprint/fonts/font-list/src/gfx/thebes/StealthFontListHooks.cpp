/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthFontListHooks.h"

#include "SharedFontList-impl.h"
#include "gfxFontEntry.h"
#include "gfxPlatformFontList.h"
#include "mozilla/MemoryReporting.h"
#include "nsIMemoryReporter.h"
#include "nsTArray.h"
#include "nsXULAppAPI.h"

#ifdef XP_WIN
#  include "gfxDWriteFontList.h"
#  include "mozilla/gfx/UnscaledFontDWrite.h"
#endif

namespace fontlist = mozilla::fontlist;

// ---------------------------------------------------------------------------
// ReadCMAP (gfxDWriteFontList.cpp, gfxFcPlatformFontList.cpp).
// ---------------------------------------------------------------------------
// Every back end's ReadCMAP asked `!IsUserFont() && mShmemFace`, and that rule
// is WRONG for a bundled face built from file data while IsUserFont() is true,
// though it is one of the list's own faces (the two bundle back ends now mark
// theirs as installed). The consequence was that no bundled face's cmap ever reached shared memory, and
// IsFullyInitialized() was false for every family forever. The hook keeps
// Mozilla's expression and its `&& mShmemFace`, and ORs in the bundled case.
// Under bundle-only every face in the list is instantiated from its bundle
// file; publishing is what makes
// the family character map a real union instead of the deliberate empty
// "unusable family" map. A `src: local()` reference borrows the list's face
// but carries the @font-face rule's own weight/stretch/style ranges, so its
// cmap must not overwrite the slot the list's own face owns.
bool StealthPublishCharacterMap(const gfxFontEntry* aEntry, bool aMozilla) {
  return aMozilla || (aEntry->mIsDataUserFont && !aEntry->mIsLocalUserFont);
}

// ---------------------------------------------------------------------------
// GetFacesInitDataForFamily (gfxDWriteFontList.cpp).
// ---------------------------------------------------------------------------
// The faces come from the manifest; no platform query runs. Same contract as the
// platforms' GetFacesInitDataForFamily.
bool StealthFacesForFamily(const gfxPlatformFontList* aList,
                           const fontlist::Family* aFamily,
                           nsTArray<fontlist::Face::InitData>& aFaces) {
  StealthBundleFontList::Get()->GetFaces(
      aFamily->DisplayName().AsString(aList->SharedFontList()), aFaces);
  return true;
}

// ---------------------------------------------------------------------------
// The substitute-table call sites (GetDirectWriteSubstitutes and
// GetFontSubstitutes: four calls in the tag, two in InitSharedFontListForPlatform
// and two in InitFontListForPlatform, all under the same condition).
// ---------------------------------------------------------------------------
// STEALTH: the aliases come from the manifest and are applied for every OS in
// gfxPlatformFontList::FindAndAddFamiliesLocked. These two build the platform's
// own table instead, and GetFontSubstitutes() reads it from the HOST REGISTRY
// (HKLM\...\FontSubstitutes), so the set of resolvable alias names varied by
// machine and existed on no other OS. Suppressed only when the manifest actually
// carries aliases; against a v1/v2 manifest the platform table stands.
bool StealthSkipsHostSubstitutes(const gfxPlatformFontList* aList) {
  return StealthBundleFontList::Get()->HasAliases();
}

// ---------------------------------------------------------------------------
// InitFontListForPlatform (gfxDWriteFontList.cpp): no host enumeration.
// ---------------------------------------------------------------------------
// Skip the host system-font enumeration entirely; only the bundled collection
// populates the list, so no host font enters. A list that holds the bundled
// fonts and nothing else is the expected state, so Mozilla's "no font found"
// bail-out to the GDI backend never applies.
bool StealthNoFontsFound(const gfxPlatformFontList* aList, bool aMozilla) {
  return false;
}

// InitSharedFontListForPlatform (gfxDWriteFontList.cpp): the family list of the
// shared font list is the manifest's, assigned in place of the host's system
// collection, which is never enumerated (no read of the host's fonts or of its
// locale: AppendFamiliesFromCollection asks both). The bundled collection, which
// Mozilla appends next, is not appended either (StealthBundledFontsApply), so
// its timing is not recorded in the parent.
#ifdef XP_WIN
void gfxDWriteFontList::StealthAppendFamiliesFromCollection(
    IDWriteFontCollection* aCollection,
    nsTArray<fontlist::Family::InitData>& aFamilies,
    const nsTArray<nsCString>* aForceClassicFams) {
  aFamilies = StealthBundleFontList::Get()->Families().Clone();
  StealthMarkBadUnderlineFamilies(aFamilies);
}
#endif

bool StealthBundledFontsApply(const gfxPlatformFontList* aList,
                              const IDWriteFontCollection* aBundled) {
  return false;
}

bool StealthSkipsHostCollection(const gfxPlatformFontList* aList,
                                const IDWriteFontCollection* aCollection,
                                const IDWriteFontCollection* aSystemCollection) {
  return aCollection == aSystemCollection;
}

bool StealthSkipsBundledCollection(const gfxPlatformFontList* aList) {
  return StealthBundleFontList::SkipsPlatformBundledCollection(
      aList->SharedFontList() != nullptr, XRE_IsParentProcess());
}

// ---------------------------------------------------------------------------
// CreateFontFace and CreateFontInstance (gfxDWriteFontList.cpp).
// ---------------------------------------------------------------------------
// CreateFontFace passes the face index of the bundle entry instead of 0, so
// one face of a multi-face .ttc file is addressed by index; the member is 0 for
// every other font.
uint32_t StealthFaceIndex(uint16_t aBundleFaceIndex, uint32_t aMozillaIndex) {
  return aBundleFaceIndex ? aBundleFaceIndex : aMozillaIndex;
}

#ifdef XP_WIN
// STEALTH: the bundle path travels with the unscaled font. Without it,
// `GetFontDescriptor` fails and Gecko sends the font BYTES to WebRender; and it
// cannot work the path out by itself because our loader is not an
// `IDWriteLocalFontFileLoader`. For every other font the path is empty and the
// upstream behavior does not move. The path sits where Mozilla keeps the file
// name (UnscaledFontDWrite::StealthSeedFilePath, in
// StealthDWriteFontList.cpp). Known bug B154.
mozilla::gfx::UnscaledFontDWrite* StealthWithBundlePath(
    const std::wstring& aPath, mozilla::gfx::UnscaledFontDWrite* aFont) {
  if (!aPath.empty()) {
    aFont->StealthSeedFilePath(aPath);
  }
  return aFont;
}
#endif

// ---------------------------------------------------------------------------
// AddGenericFonts (gfxFcPlatformFontList.cpp) and GlobalFontFallback.
// ---------------------------------------------------------------------------
// AddGenericFonts: the standard pref font lookup is always used, so the CSS
// generics resolve via the base-class ResolveGenericFontNames (the
// font.name-list prefs of Windows, StealthWindowsFontPrefs.js) and not via
// fontconfig, which would map them to a host font we have dropped.
bool StealthUsePrefFontList(const gfxPlatformFontList* aList, bool aMozilla) {
  return true;
}

// GlobalFontFallback: the cmap route is always taken. The platform fallback
// engine (IDWriteFontFallback on Windows, the fontconfig-backed path on Linux)
// is consulted whenever a character is missing from the requested font, and it
// answers from the HOST, outside the families the manifest declares: a leak
// whether or not it explains a particular character. The cmap route searches OUR
// font list, in manifest order, and nothing else.
bool StealthUseCmaps(const gfxPlatformFontList* aList, bool aMozilla) {
  return true;
}

// The ONE place that decides whether a fallback search may skip a family whose
// character maps are not loaded yet, kicking off an async load and moving on.
// Two sites ask (GlobalFontFallback and gfxFontGroup::FindFallbackFaceForChar)
// and the answer has to be the same in both: skipping makes the result depend
// on what this process happens to have touched already, and that is observable
// in measureText widths. Never: measured 2026-08-07, the regional-indicator pair
// through "Arial" gave 52.63 on BOTH platforms when it was the first thing a
// fresh page measured, and 63.53 (Windows) vs 80.07 (Linux) once other families
// had been measured first. 68 bundled families is a small enough list to search
// synchronously, and a deterministic answer is the whole point of moving
// fallback into the manifest.
bool StealthMayDeferCmapLoading(const gfxPlatformFontList* aList, bool aPref) {
  return false;
}

// ---------------------------------------------------------------------------
// CommonFontFallback (gfxPlatformFontList.cpp).
// ---------------------------------------------------------------------------
// The list that decides which font renders a character its own font lacks.
// Mozilla fills aOut from the platform; when the manifest carries a fallback
// table (a v4 manifest), the manifest's names, in its order, replace what the
// platform wrote. The platform's list (the upstream one) is what stays when the
// manifest has no table. The names of the manifest are the same on every host;
// only the classification of the character stays in
// StealthCommonFallbackFromManifest (StealthBundleFontList.cpp).
void StealthReplaceCommonFallbackFonts(const gfxPlatformFontList* aList,
                                       uint32_t aCh,
                                       mozilla::intl::Script aRunScript,
                                       FontPresentation aPresentation,
                                       nsTArray<const char*>& aOut) {
  AutoTArray<const char*, 8> manifest;
  if (StealthCommonFallbackFromManifest(aCh, aRunScript, aPresentation,
                                        manifest)) {
    aOut.Clear();
    aOut.AppendElements(manifest);
  }
}

// ---------------------------------------------------------------------------
// The overload of the alias lookup that takes the font list, for the hook.
// ---------------------------------------------------------------------------
void StealthApplyAlias(const gfxPlatformFontList* aList, nsACString& aKey) {
  StealthApplyAlias(aKey);
}

// ---------------------------------------------------------------------------
// InitializeFamily (gfxPlatformFontList.cpp): the eager character-map loader
// of the bundle.
// ---------------------------------------------------------------------------
// Declared in gfxPlatformFontList.h as a member, because CreateFontEntry is a
// protected virtual of gfxPlatformFontList; the loop is
// ::StealthLoadMissingCharacterMaps (StealthBundleFontList.cpp), which has the
// reason it runs after BOTH branches of Mozilla's `if (!aFamily->IsInitialized())`.
void gfxPlatformFontList::StealthLoadMissingCharacterMaps(
    fontlist::FontList* aList, fontlist::Family* aFamily, bool aLoadCmaps) {
  ::StealthLoadMissingCharacterMaps(
      aList, aFamily, aLoadCmaps,
      [&](fontlist::Face* aFace) { return CreateFontEntry(aFace, aFamily); });
}

// ---------------------------------------------------------------------------
// MemoryReporter::CollectReports (gfxPlatformFontList.cpp).
// ---------------------------------------------------------------------------
// The bundled font files are the largest single allocation this build makes;
// they are reported with a size function of this file (Mozilla's
// FontListMallocSizeOf is static to gfxPlatformFontList.cpp).
MOZ_DEFINE_MALLOC_SIZE_OF(StealthFontListMallocSizeOf)

void StealthReportBundleFiles(nsIHandleReportCallback* aHandleReport,
                              nsISupports* aData) {
  StealthReportBundleFiles(StealthFontListMallocSizeOf, aHandleReport, aData);
}
