/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHFCFONTLIST_H
#define GFX_STEALTHFCFONTLIST_H

// The fontconfig (Linux) half of the bundle-only font list. Each function is
// the body of one STEALTH-HOOK in gfxFcPlatformFontList.cpp, moved out of that
// file unchanged. The bundle itself (manifest, mapped files) is
// StealthBundleFontList.
//
// Hooks of gfxFcPlatformFontList.cpp that are a condition on a Mozilla member
// (each is one line there, a call to a function declared below). Their
// comments, which used to sit in that file, are here:
//
//  - AddPatternToFontList: StealthDropPatternWithoutFamily(aFontFamily)
//
//    Stealth bundle-only: drop every pattern that arrives while aFontFamily is
//    still null. aFontFamily is null only while the first patterns of an
//    AddFontSetFamilies call carry an empty canonical family name:
//    lastFamilyName starts as "", so the block that assigns the family is
//    skipped (and so are faces 2..N of such a family, which take the
//    FcStrCmp==0 path and never re-enter that block). Upstream would go on to
//    AddOtherFamilyNames / MOZ_ASSERT(aFontFamily) and dereference null in
//    AddFontPattern.
//
//    The comment this guard used to carry said "a skipped family (above) left
//    aFontFamily null". That was false: nothing in AddPatternToFontList skips a
//    family (fontFamily starts null and is assigned whenever the canonical name
//    differs from lastFamilyName), so the sentence is replaced by the one
//    above.
//
//  - InitFontListForPlatform: StealthSkipsSystemFontSet(this)
//
//    Stealth bundle-only: skip the host system-font enumeration entirely; only
//    the app-bundled set (processed just before the hook) populates the list,
//    so no host font enters.
//
//  - FindAndAddFamiliesLocked: StealthBundleOnly() and the call to the base
//    class.
//
//    STEALTH: no host fontconfig in name resolution, at all.
//
//    Everything below the hook asks the HOST's fontconfig what a name means -
//    the "sans"/"mono" legacy aliases just after it, which exist on no Windows
//    machine, and then the whole -moz-sentinel FcConfigSubstitute machinery
//    further down, which resolves arbitrary names against /etc/fonts and
//    ~/.config/fontconfig. Information goes into the host config and comes back
//    out, which is exactly the shape this build exists to remove.
//
//    It is not a theoretical leak. A public fingerprinting test page reads the
//    operating system off the font system, and measured 2026-08-07 on the
//    shipped firefox-18 it reported `system_fonts: Segoe UI:Windows` on Windows
//    and `system_fonts: Sans:Linux` on Linux - it named the platform outright.
//    Probing the names directly: "Sans", "Serif", "Monospace" and "sans-serif"
//    all resolved as families on Linux and none of them on Windows. No host
//    font FILE leaked (DejaVu, Liberation, Ubuntu, Cantarell, Noto, FreeSans
//    all failed to resolve, so the bundle-only family list itself is sealed) -
//    what leaked was fontconfig's own alias NAMES, which no Windows install
//    has.
//
//    Delegating to the base class gives Windows' behaviour by construction: the
//    manifest's canonical substitute table (see
//    StealthBundleFontList::GetAlias, applied in
//    gfxPlatformFontList::FindAndAddFamiliesLocked) and then the bundle family
//    list, and nothing else. CSS generics do not depend on this path -
//    AddGenericFonts already forces the base class under bundle-only, so
//    serif/sans-serif/monospace/cursive resolve through
//    StealthDeclaredGenericFont (StealthBundleFontList.h, reached through
//    StealthPrependDeclaredGeneric in gfxPlatformFontList::
//    ResolveGenericFontNames).
//
//    (The text said `StealthGenericWindowsFont`, a name that exists nowhere in
//    the tree; StealthDeclaredGenericFont is the function that does what the
//    sentence describes.)
//
//  - AddGenericFonts: StealthUsePrefFontList(this, usePrefFontList)
//
//    when pref fonts exist, use standard pref font lookup. Stealth: also force
//    this path when bundle-only, so the CSS generics resolve via the base-class
//    ResolveGenericFontNames (StealthDeclaredGenericFont -> Windows fonts,
//    through StealthPrependDeclaredGeneric) instead of fontconfig, which would
//    map them to a host font we have dropped (making serif/monospace collapse
//    to Arial). (Same correction as above: the name used to be
//    `StealthGenericWindowsFont`.)

#include <stdint.h>

#include <string>

#include "SharedFontList.h"
#include "StealthFcEmptyConfig.h"
#include "StealthFontListHooks.h"
#include "gfxFcPlatformFontList.h"
#include "mozilla/AlreadyAddRefed.h"

// Puts the file of a data-font face back into its pattern. Called by
// StealthCreateBundleFontEntry right after it builds the entry with the
// data-font constructor of gfxFontconfigFontEntry, which stays Mozilla's.
//
// STEALTH: `aFile`/`aIndex` are the file that face comes from, when there is
// one. For a font downloaded by a page there is none and they stay empty,
// which is the upstream behavior; for the faces of our bundle there is one, and
// declaring it keeps WebRender from receiving the BYTES instead of the path.
// See known bug B154: it was 65.9 MB in the parent process.
void StealthDeclareFontFile(FcPattern* aPattern, const char* aFile,
                            int aIndex);

// Writes zoom.stealth.text.freetype_hintstyle (FC_HINT_STYLE + FC_HINTING) and
// zoom.stealth.text.freetype_antialias (FC_ANTIALIAS) into the render pattern.
// Must run before PrepareFontOptions.
void StealthDeclareTextOptions(FcPattern* aPattern);

// The body of gfxFcPlatformFontList::UpdateSystemFontOptions, for every
// process mode (headless included): the system font options come from the
// declaration, and neither GDK nor Xft is asked.
//  - antialias: CAIRO_ANTIALIAS_NONE when zoom.stealth.text.freetype_antialias
//    is 0; otherwise SUBPIXEL for an RGB or BGR pixel geometry, GRAY for FLAT;
//  - subpixel order: gfx.font_rendering.cleartype_params.pixel_structure, the
//    DWRITE_PIXEL_GEOMETRY the Windows engine reads (0 FLAT: default order,
//    1 RGB, 2 BGR);
//  - hint style: CAIRO_HINT_STYLE_DEFAULT, the declared one is in the pattern
//    (StealthDeclareTextOptions);
//  - LCD filter: none declared, so Mozilla's default stays.
// With no pixel geometry declared (-1) the options are the cairo defaults. The
// options go through Mozilla's own UpdateSystemFontOptionsFromIpc, so
// Factory::SetSubpixelOrder is Mozilla's SetSubpixelOrderFromCairo on them.
// Returns whether the options changed, as UpdateSystemFontOptions does.
bool StealthUpdateSystemFontOptions(gfxFcPlatformFontList* aList);

// The body of gfxFcPlatformFontList::GetDefaultFontForPlatform: the family of
// the declared row "-moz-default" of zoom.stealth.fonts.generics for the
// language group, looked up in the font list. FontFamily() when no row matches
// or the family is not in the list: Mozilla's last resort (the first family of
// the list) then applies.
FontFamily StealthDefaultFontForPlatform(
    gfxFcPlatformFontList* aList,
    FontVisibilityProvider* aFontVisibilityProvider, nsAtom* aLanguage);

// AddPatternToFontList: true when the pattern arrives with no family (see the
// comment above). InitFontListForPlatform: true under bundle-only, when only
// the app-bundled set (processed just before the hook) populates the list.
// The Core takes the flag as a value so a test can see the answer of stock
// Firefox.
bool StealthDropPatternWithoutFamily(
    const RefPtr<gfxFontconfigFontFamily>& aFamily);
bool StealthSkipsSystemFontSetCore(bool aBundleOnly);
bool StealthSkipsSystemFontSet(const gfxPlatformFontList* aList);

// Bundle-only: builds the shared family list and, eagerly (Linux builds faces
// eagerly), the faces of every family from the manifest, so no fontconfig
// enumeration and no host font enters. Returns false when aList is null (the
// caller then continues as upstream). Calls StealthBundleFontList::Get() before
// the null test, as the code it replaces did.
bool StealthPopulateSharedList(mozilla::fontlist::FontList* aList);

// The hook of InitSharedFontListForPlatform: under bundle-only, the shared list
// is built from the manifest; when it is built, returns true and the function
// returns.
bool StealthPopulateSharedList(gfxFcPlatformFontList* aList);

// Bundle-only CreateFontEntry: instantiates the face from its bundle file via
// FreeType and wires it back to its shared-list face. Null when the file cannot
// be read or the face cannot be opened.
already_AddRefed<gfxFontEntry> StealthCreateBundleFontEntry(
    mozilla::fontlist::Face* aFace, const mozilla::fontlist::Family* aFamily,
    mozilla::fontlist::FontList* aList);

// The hook of gfxFcPlatformFontList::CreateFontEntry: the same, with the list
// read from the font list.
already_AddRefed<gfxFontEntry> StealthCreateBundleFontEntry(
    gfxFcPlatformFontList* aList, mozilla::fontlist::Face* aFace,
    const mozilla::fontlist::Family* aFamily);

#endif  // GFX_STEALTHFCFONTLIST_H
