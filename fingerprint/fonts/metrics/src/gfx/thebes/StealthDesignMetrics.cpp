/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH: design-space glyph metrics for gfxHarfBuzzShaper. The struct that
// reads them is declared in StealthDesignFontAccess.h and befriended by
// gfxHarfBuzzShaper.h, so that the Mozilla file carries only a hook. No
// `using`: everything is spelled out, so the file does not depend on what a
// unified blob would have opened before it. It also holds the any-thread
// mirror of the declared rendering mode (StealthTextMeasuring.h).

#include "StealthDesignFontAccess.h"
#include "StealthHBFace.h"
#include "gfxHarfBuzzShaper.h"

#include <stdint.h>

#include "StealthTextMeasuring.h"
#include "gfxFont.h"
#include "gfxFontEntry.h"
#include "gfxFontVariations.h"
#include "harfbuzz/hb-ot.h"
#include "harfbuzz/hb.h"
#include "mozilla/Assertions.h"
#include "mozilla/Atomics.h"
#include "mozilla/Preferences.h"
#include "mozilla/RecursiveMutex.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"

// STEALTH: the design-space metrics font (member mDesignFont, declared in
// gfxHarfBuzzShaper.h), built on demand by GetFont and never used for
// shaping. Mutable because GlyphExtents and Advance below take the shaper
// const and a font that is only read has no business forcing them not to be.
// The member is a StealthDesignFont (StealthDesignFontAccess.h): it releases
// the font when the shaper dies.
hb_font_t* StealthDesignFontAccess::GetFont(const gfxHarfBuzzShaper& aShaper) {
  // Under mMutex, like EVERY other mutable state of this class.
  //
  // The header says it plainly two members further down: the shaper "is shared
  // across threads via the global gfxFontCache", and that is why the mutex
  // exists. mDesignFont was the only mutable member that did not respect that
  // contract - a bare check-then-assign. Two threads could see it null
  // together, both build a font and both take a reference to the face: one
  // wins the assignment, the other is left with a pointer that nobody will
  // destroy and that it is already using. The destructor frees only one.
  //
  // It is recursive on purpose, so taking it here is safe even when the caller
  // already holds it.
  mozilla::RecursiveMutexAutoLock lock(aShaper.mMutex);

  // A second hb_font on the same face, used for nothing but design-space
  // metrics, and deliberately NOT the shaping font: that one carries our own
  // callbacks, which route back into the platform backend, which is the thing
  // being avoided here.
  //
  // hb_ot_font_set_funcs is called EXPLICITLY rather than relying on whatever
  // hb_font_create picks by default. That default comes from
  // get_default_funcs_name() in hb-font.cc, which reads the environment
  // variable HB_FONT_FUNCS, and "ft", "directwrite" and "coretext" are all
  // accepted values. An environment variable that silently redirects our
  // metrics to a host rasteriser is exactly the second source of truth engine
  // rule 7 forbids, so the implementation is pinned rather than inherited.
  //
  // The scale is unitsPerEm, so every answer arrives in FONT UNITS and the
  // caller multiplies by the unrounded size. That is what makes this path
  // TOTAL: hb-ot-font reads glyf, CFF and CFF2 alike, so a PostScript-outline
  // webfont is served by the same code as a bundled TrueType face and there is
  // nothing left to fall through to. Measured before this existed: a CFF
  // webfont diverged on 108 of 150 measureText fields between Windows and
  // Linux, because the CFF case fell through to FreeType's grid-fitted bounds
  // and came back as whole integers.
  if (hb_font_t* existing = aShaper.mDesignFont.Get()) {
    return existing;
  }
  gfxFont* const shapedFont = aShaper.GetFont();
  const uint16_t upem = shapedFont->GetFontEntry()->UnitsPerEm();
  if (!upem || upem == gfxFontEntry::kInvalidUPEM) {
    return nullptr;
  }
  // `auto`, not `hb_face_t*`, and NO hb_face_destroy by hand.
  //
  // GetHBFace() returns an AutoHBFace BY VALUE, which is an RAII object: if it
  // is assigned to a raw pointer, the temporary is converted and then
  // DESTROYED at the end of that same statement, so the pointer is already
  // dangling on the next line. hb_font_create takes its own reference by
  // writing into freed memory, and the explicit release below was the third
  // decrement on the same dead object: from there on the allocator is
  // corrupted and the segmentation fault shows up elsewhere, usually much
  // later, inside HarfBuzz composing the text.
  //
  // Measured BEFORE this fix: the CONTENT process died in 6 browsing sessions
  // out of 10 on Linux and 4 out of 10 on Windows, against 0 out of 10 for
  // Playwright's Firefox on the same machine, and the cores landed on
  // hb_face_t::get_num_glyphs with the face already freed.
  //
  // The other THIRTEEN callers of GetHBFace() in the tree keep the RAII object
  // alive; this was the only one that threw it away. The owner must be ONE,
  // and here it is the AutoHBFace. Known bug entry of 2026-08-10.
  // StealthGetHBFace (StealthHBFace.h) makes the dangling form a compile
  // error: the result converts to hb_face_t* only as a named object.
  const auto face(StealthGetHBFace(shapedFont->GetFontEntry()));
  if (!face) {
    return nullptr;
  }
  hb_font_t* font = hb_font_create(face);
  if (!font) {
    return nullptr;
  }
  hb_ot_font_set_funcs(font);
  hb_font_set_scale(font, upem, upem);
  hb_font_set_ppem(font, 0, 0);

  // Variations travel too, or a variable font would be measured at its default
  // instance while it renders at another.
  AutoTArray<gfxFontVariation, 8> vars;
  shapedFont->GetFontEntry()->GetVariationsForStyle(vars,
                                                    *shapedFont->GetStyle());
  if (vars.Length() > 0) {
    static_assert(sizeof(gfxFontVariation) == sizeof(hb_variation_t),
                  "gfxFontVariation and hb_variation_t must be compatible");
    hb_font_set_variations(
        font, reinterpret_cast<hb_variation_t*>(vars.Elements()), vars.Length());
  }
  aShaper.mDesignFont.Adopt(font);
  return font;
}

// STEALTH: glyph metrics in DESIGN space, in FONT UNITS, read from the font's
// own outlines by HarfBuzz and never by a platform rasteriser (this applies to
// GlyphExtents and Advance, declared in StealthDesignFontAccess.h).
//
// They exist so the FreeType backend reports the same ink box and the same
// advance the DirectWrite one does. gfxDWriteFont::GetGlyphBounds calls
// GetDesignGlyphMetrics, which is the outline and nothing else, while
// gfxFT2FontBase asks FreeType for HINTED bounds - so the two disagree, and
// the disagreement reaches the page through measureText's four
// actualBoundingBox fields. Measured 2026-08-09 against stock Firefox 151:
// with the ink box reported honestly, Windows matches on 12960 of 12960
// fields and Linux differs on 1440.
//
// Confirmed by hand before it was written: Arial 'C' has xMin 102 at 2048
// units per em, so at 16px the left edge is -0.796875, and that is exactly
// what stock Firefox reports for actualBoundingBoxLeft.
//
// These replaced a glyf-only reader on 2026-08-09, and the replacement is the
// whole point rather than a tidy-up. The old one returned false for a font
// with no glyf table and the caller fell through to its own backend, which is
// every CFF webfont a page cares to load: measured, 108 of 150 measureText
// fields diverged between Windows and Linux on one, with Linux returning
// whole integers straight out of FreeType's grid fitting. hb-ot-font reads
// glyf, CFF and CFF2 alike, so there is no case left to fall through with -
// engine rule 7, make the declared path total rather than add a fallback.
bool StealthDesignFontAccess::GlyphExtents(const gfxHarfBuzzShaper& aShaper,
                                           uint16_t aGID, int32_t& aXBearing,
                                           int32_t& aYBearing, int32_t& aWidth,
                                           int32_t& aHeight) {
  hb_font_t* font = GetFont(aShaper);
  if (!font) {
    return false;
  }
  hb_glyph_extents_t ext;
  if (!hb_font_get_glyph_extents(font, aGID, &ext)) {
    // A glyph with no outline at all - a space - has no extents, and an empty
    // box is the honest answer rather than a failure.
    aXBearing = aYBearing = aWidth = aHeight = 0;
    return true;
  }
  aXBearing = ext.x_bearing;
  aYBearing = ext.y_bearing;
  aWidth = ext.width;
  aHeight = ext.height;
  return true;
}

bool StealthDesignFontAccess::Advance(const gfxHarfBuzzShaper& aShaper,
                                      uint16_t aGID, int32_t& aAdvance) {
  hb_font_t* font = GetFont(aShaper);
  if (!font) {
    return false;
  }
  aAdvance = hb_font_get_glyph_h_advance(font, aGID);
  return true;
}

// STEALTH: the declared rendering mode, mirrored for any thread
// (StealthTextMeasuring.h says why).
namespace {

const char kStealthRenderingModePref[] =
    "gfx.font_rendering.cleartype_params.rendering_mode";

mozilla::Atomic<int32_t, mozilla::Relaxed> sStealthRenderingMode(-1);

void StealthRenderingModeChanged(const char* aPref, void* aClosure) {
  sStealthRenderingMode =
      mozilla::Preferences::GetInt(kStealthRenderingModePref, -1);
}

}  // namespace

void mozilla::gfx::StealthTextMeasuringInit() {
  MOZ_ASSERT(NS_IsMainThread());
  static bool sRegistered = false;
  if (sRegistered) {
    return;
  }
  sRegistered = true;
  mozilla::Preferences::RegisterCallbackAndCall(StealthRenderingModeChanged,
                                                kStealthRenderingModePref);
}

int32_t mozilla::gfx::StealthDeclaredRenderingMode() {
  return sStealthRenderingMode;
}
