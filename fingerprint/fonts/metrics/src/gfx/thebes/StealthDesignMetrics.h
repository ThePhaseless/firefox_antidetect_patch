/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHDESIGNMETRICS_H
#define GFX_STEALTHDESIGNMETRICS_H

// Design-space glyph advance, ink box and average character width for the
// FreeType backend. Included only by gfxFT2FontBase.cpp (Linux and Android).

#include <math.h>
#include <stddef.h>
#include <stdint.h>

#include <algorithm>

#include <ft2build.h>
#include FT_TRUETYPE_TABLES_H


#include "StealthDeclarationGate.h"
#include "StealthDesignFontAccess.h"
#include "StealthTextMeasuring.h"
#include "gfxFT2FontBase.h"
#include "gfxFont.h"
#include "gfxFontEntry.h"
#include "gfxFontUtils.h"
#include "gfxHarfBuzzShaper.h"
#include "gfxRect.h"
#include "harfbuzz/hb.h"
#include "mozilla/Assertions.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "nsMathUtils.h"

namespace mozilla {
namespace gfx {

/**
 * The advance of glyph aGID the way DirectWrite scales it: the DESIGN advance
 * times the size the font was asked for, not the size FreeType rounded it to.
 *
 * Called from gfxFT2FontBase::GetFTGlyphExtents right after Mozilla's own
 * advance block, with *aAdvance holding the FreeType value (and aAdvance
 * possibly null, when only the bounds were asked for). With the engine on and
 * the design advance readable it overwrites *aAdvance with the final value,
 * already at the desired size (so it skips the hint rounding and the
 * extentsScale multiply that the FreeType value went through, and nothing later
 * in the caller scales it again). Otherwise, the engine off or the design
 * advance unreadable, it writes nothing and the FreeType value stands. The
 * FreeType block that ran before is pure arithmetic on the loaded glyph slot, so
 * the final value is the same as when that block was skipped.
 *
 * aBoldX is the synthetic-bold strength in 26.6 (bold.x in the caller); it is
 * added after the scaling exactly as the stock FreeType path adds it.
 *
 * Why. FreeType scales the design advance by an INTEGER ppem.
 * FT_Request_Metrics computes x_ppem = (scaled + 32) >> 6 and then derives
 * x_scale from that already-rounded value, so linearHoriAdvance carries the
 * rounding even though ComputeMetrics prefers x_scale precisely because
 * "x_ppem does not have subpixel accuracy". DirectWrite scales by the size it
 * was handed. Whole sizes therefore agree by construction and fractional ones
 * cannot, which is the entire divergence measured on 2026-08-09: 112 of 3120
 * (family, size, string) combinations, every one of them at a fractional size.
 *
 * Courier New is the worked example. Its glyphs are 1229 units on a 2048 em,
 * and at a requested 13.383333px Windows reports 8.0313px per glyph while the
 * stock FreeType path reports 7.8022 - which is 1229 * 13 / 2048, the right
 * arithmetic on the wrong ppem. Scaling the DESIGN advance by the unrounded
 * size is what gfxDWriteFont::MeasureGlyphWidth does on its design path, so
 * doing the same here makes the two agree by construction rather than by luck.
 *
 * The declared path is total in practice, and that is deliberate (engine
 * rule 7). The first version asked FreeType for the design advance and fell
 * through to the rasterised one whenever the face was not scalable or the call
 * failed - the same hole the ink box had, and the ink box's version of it was
 * measured leaking on every CFF webfont. StealthDesignFontAccess::Advance asks
 * HarfBuzz's own OpenType implementation, which reads glyf, CFF and CFF2 alike
 * and needs no FreeType face at all, so a CFF or a bitmap-strike face is served
 * by the same code as a bundled TrueType one. Leaving the FreeType value
 * standing is therefore not a second path to rely on: it covers only a missing
 * shaper, a font with no usable unitsPerEm, or an unreadable design advance,
 * none of which is expected for a font the engine can shape.
 *
 * STEALTH-MIRROR(glyph-advance-design) gfxDWriteFont::MeasureGlyphWidth,
 * gfxDWriteFonts.cpp: the design advance scaled by the unrounded size.
 *
 * In two steps, because of the lock order (FEATURE.md of
 * fingerprint/fonts/metrics). Reading the shaper, the unitsPerEm and the
 * advance takes the font entry's mLock, and Mozilla's
 * gfxFT2FontEntryBase::GetGlyph takes that lock first and the FreeType face
 * after: so the read is the constructor, BEFORE GetFTGlyphExtents locks the
 * face, and StealthDesignAdvanceWrite, which runs with the face held, takes no
 * lock at all.
 */
class MOZ_STACK_CLASS StealthDesignAdvance final {
 public:
  StealthDesignAdvance(gfxFT2FontBase& aFont, uint16_t aGID,
                       const int32_t* aAdvance) {
    if (!aAdvance || !StealthEngineActive() ||
        !(aFont.GetAdjustedSize() > 0.0)) {
      return;
    }
    gfxHarfBuzzShaper* shaper = aFont.GetHarfBuzzShaper();
    const uint16_t upem = aFont.GetFontEntry()->UnitsPerEm();
    int32_t designAdvance = 0;
    if (!shaper || !upem ||
        !StealthDesignFontAccess::Advance(*shaper, aGID, designAdvance)) {
      return;
    }
    // The design advance arrives in FONT UNITS, so this is the only place the
    // unrounded size enters, and 65536 puts it in the 16.16 the caller speaks.
    mAdvance = NS_lround(double(designAdvance) * aFont.GetAdjustedSize() *
                         65536.0 / double(upem));
    mRead = true;
  }
  bool Read() const { return mRead; }
  FT_Fixed Advance() const { return mAdvance; }

 private:
  FT_Fixed mAdvance = 0;
  bool mRead = false;
};

inline void StealthDesignAdvanceWrite(const StealthDesignAdvance& aDesign,
                                      FT_Pos aBoldX, int32_t* aAdvance) {
  if (!aDesign.Read()) {
    return;
  }
  FT_Fixed advance = aDesign.Advance();
  if (advance) {
    advance += aBoldX << 10;  // convert 26.6 to 16.16
  }
  // Already at the desired size, so it must not go through GetAdjustedSize() /
  // mFTSize a second time.
  *aAdvance = NS_lround(advance);
}

/**
 * The ink box of glyph aGID the way DirectWrite reports it: the font's own
 * bounding box scaled by size / upem, with no hinting and no rasteriser.
 *
 * Called from gfxFT2FontBase::GetGlyphBounds. Returns true when *aBounds has
 * been written (the caller returns it as is); returns false, writing nothing,
 * when the engine is off or the design extents cannot be read, and the caller
 * then runs stock code.
 *
 * Why. gfxDWriteFont::GetGlyphBounds calls GetDesignGlyphMetrics, which is the
 * glyf table's own bounding box scaled by size/upem and nothing else. The
 * stock FreeType path asks for HINTED bounds instead, and the two disagree by
 * up to a pixel. That reaches the page directly: measureText's four
 * actualBoundingBox fields are built from this, and measured 2026-08-09
 * against stock Firefox 151 over the whole finite domain of textBaseline x
 * textAlign x direction, Windows matched on 12960 of 12960 fields while Linux
 * differed on 1440.
 *
 * The arithmetic mirrors gfxDWriteFont::GetGlyphBounds deliberately, including the
 * float (not double) conversion factor, so Windows keeps the numbers it already
 * had and Linux is brought TO them. DWrite's Inflate(1.0, 0.0) is NOT mirrored:
 * it is guarded by !aBounds->IsEmpty() on the uninitialised out-parameter,
 * which gfxFont::SetupGlyphExtents default-constructs to an empty rect, so on
 * Windows that branch never runs.
 *
 * The declared path is total in practice, and that is the point (engine
 * rule 7). This used to read the glyf table directly and return false for a
 * font that has none, letting the caller fall through to FreeType. Every CFF
 * webfont a page loads is exactly that case, and it was a live tell rather than
 * a corner: measured 2026-08-09 on a purpose-built CFF face, 108 of 150
 * measureText fields diverged between Windows and Linux, with Linux handing
 * back whole integers because FreeType had grid-fitted them.
 * StealthDesignFontAccess::GlyphExtents asks HarfBuzz's own OpenType
 * implementation, which reads glyf, CFF and CFF2 alike, so no ordinary font reaches the false return.
 * It remains only for a missing shaper or a font with no usable unitsPerEm at
 * all, where the number computed here would be meaningless too.
 *
 * The ORDER of operations is copied from gfxDWriteFont::GetGlyphBounds, not
 * just the formula, and it has to be. DWrite builds the rect in font UNITS and
 * calls gfxRect::Scale afterwards, so every product is a double times a float.
 * Multiplying each component as int-times-float instead does the arithmetic in
 * float precision and only then widens, which is close but not equal: measured,
 * that alone left 22 of 150 fields differing in the eighth significant digit
 * after the grid-fitting leak was already closed.
 *
 * HarfBuzz's y_bearing is the top extremum measured upward and its height is
 * negative in a y-up system (hb-common.h says so), which is why both are
 * negated here to reach gfxRect's y-down box.
 *
 * STEALTH-MIRROR(glyph-bounds-design) gfxDWriteFont::GetGlyphBounds, gfxDWriteFonts.cpp at FIREFOX_159_0_RELEASE
 */
inline bool StealthDesignGlyphBounds(gfxFT2FontBase& aFont, uint16_t aGID,
                                     gfxRect* aBounds) {
  MOZ_ASSERT(aBounds);
  if (!StealthEngineActive()) {
    return false;
  }
  gfxHarfBuzzShaper* shaper = aFont.GetHarfBuzzShaper();
  const uint16_t upem = aFont.GetFontEntry()->UnitsPerEm();
  int32_t xb, yb, w, h;
  if (!shaper || !upem ||
      !StealthDesignFontAccess::GlyphExtents(*shaper, aGID, xb, yb, w, h)) {
    return false;
  }
  const float conv = float(aFont.GetAdjustedSize() / gfxFloat(upem));
  gfxRect bounds(double(xb), double(-yb), double(w), double(-h));
  bounds.Scale(conv);
  *aBounds = bounds;
  return true;
}

/**
 * Would gfxDWriteFont::ComputeMetrics measure this font in design space
 * (mUseSubpixelPositions)? Read from the same declaration Windows reads, never
 * a second one.
 *
 * Windows: (anAAOption == kAntialiasDefault && UsingClearType() &&
 * GetMeasuringMode() == DWRITE_MEASURING_MODE_NATURAL). A FreeType font is
 * always built with kAntialiasDefault (gfxFT2FontBase's constructor).
 * - UsingClearType() is gfxVars::SystemTextQuality() == CLEARTYPE_QUALITY (5),
 *   and with the engine on that var is zoom.stealth.text.system_quality
 *   (StealthDeclaredTextQuality, StealthTextQuality.h).
 * - The measuring mode comes from the rendering mode in DWriteSettings'
 *   UpdateRenderingMode: ALIASED (1) and CLEARTYPE_GDI_CLASSIC (2) measure GDI
 *   classic, CLEARTYPE_GDI_NATURAL (3) GDI natural, every other mode natural.
 *   UpdateClearTypeVars takes the mode from
 *   gfx.font_rendering.cleartype_params.rendering_mode when it is 0-5 and
 *   otherwise leaves DWRITE_RENDERING_MODE_DEFAULT (0); with the engine on the
 *   system's own default is never asked (StealthDWriteFactoryProxy).
 * - GetForceGDIClassic() can force GDI classic per family, but only for the
 *   families in gfx.font_rendering.cleartype_params.force_gdi_classic_for_families,
 *   which Firefox ships empty ("We no longer force GDI Classic mode on any
 *   fonts by default", all.js), and never while a rendering mode is declared.
 *
 * STEALTH-MIRROR(designmetrics-subpixel) gfxDWriteFont::ComputeMetrics,
 * gfxDWriteFonts.cpp: the choice of mUseSubpixelPositions.
 */
inline bool StealthDWriteSubpixelPositions() {
  constexpr int32_t kClearTypeQuality = 5;  // CLEARTYPE_QUALITY
  if (StaticPrefs::zoom_stealth_text_system_quality() != kClearTypeQuality) {
    return false;
  }
  // Any thread: InitMetrics runs on workers too, so the pref is read through
  // its mirror (StealthTextMeasuring.h), never Preferences.
  int32_t mode = StealthDeclaredRenderingMode();
  if (mode < 0 || mode > 5) {
    mode = 0;  // DWRITE_RENDERING_MODE_DEFAULT
  }
  return mode != 1 && mode != 2 && mode != 3;
}

/**
 * GetCharAdvance(aChar) as gfxDWriteFont answers it, from the design advance;
 * -1 when the font has no glyph for it (gfxFont::GetCharAdvance's answer).
 * - Design space (aSubpixel): gfxHarfBuzzShaper reads hmtx and returns
 *   FloatToFixed(mFUnitsConvFactor * advance), a float product truncated to
 *   16.16.
 * - Otherwise: MeasureGlyphWidth's GDI-compatible branch, NS_lround(advance *
 *   mFUnitsConvFactor). Windows asks DirectWrite for the GDI-compatible advance
 *   there; the design advance stands for it, as everywhere else on this path.
 */
inline gfxFloat StealthDWriteCharAdvance(gfxFT2FontBase& aFont,
                                         uint32_t aChar, float aConv,
                                         bool aSubpixel) {
  gfxHarfBuzzShaper* shaper = aFont.GetHarfBuzzShaper();
  const hb_codepoint_t gid = shaper ? shaper->GetNominalGlyph(aChar) : 0;
  int32_t design = 0;
  if (!gid ||
      !StealthDesignFontAccess::Advance(*shaper, uint16_t(gid), design)) {
    return -1.0;
  }
  const float scaled = design * aConv;
  if (aSubpixel) {
    return int32_t(65536 * scaled) / 65536.0;
  }
  return gfxFloat(NS_lround(scaled));
}

/**
 * The x-height and cap-height of a font in font units, as DirectWrite puts them
 * in DWRITE_FONT_METRICS: the OS/2 sxHeight and sCapHeight (version 2 and
 * later) when above 0; otherwise the top of the 'x' and 'H' outlines; with no
 * such glyph, half the em and seven tenths of it, both truncated. Measured on
 * retail Firefox with web fonts that lack the fields, the glyphs or both, at
 * 1000, 1001 and 2048 units per em. Stock FreeType takes the ascent for a
 * missing cap-height and hinted bounds for the glyphs.
 */
inline void StealthDWriteXAndCapUnits(gfxFT2FontBase& aFont, uint16_t aUpem,
                                      int32_t& aXHeight, int32_t& aCapHeight) {
  aXHeight = 0;
  aCapHeight = 0;
  if (FT_Face face = aFont.LockFTFace()) {
    const auto* os2 =
        static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(face, ft_sfnt_os2));
    if (os2 && os2->version != 0xFFFF && os2->version >= 2) {
      aXHeight = os2->sxHeight;
      aCapHeight = os2->sCapHeight;
    }
    aFont.UnlockFTFace();
  }
  gfxHarfBuzzShaper* shaper = aFont.GetHarfBuzzShaper();
  const auto top = [shaper](uint32_t aChar) -> int32_t {
    const hb_codepoint_t gid = shaper ? shaper->GetNominalGlyph(aChar) : 0;
    int32_t xb = 0, yb = 0, w = 0, h = 0;
    return gid && StealthDesignFontAccess::GlyphExtents(*shaper, uint16_t(gid),
                                                        xb, yb, w, h)
               ? yb
               : 0;
  };
  if (aXHeight <= 0) {
    aXHeight = top('x');
  }
  if (aXHeight <= 0) {
    aXHeight = aUpem / 2;
  }
  if (aCapHeight <= 0) {
    aCapHeight = top('H');
  }
  if (aCapHeight <= 0) {
    aCapHeight = aUpem * 7 / 10;
  }
}

/**
 * The average character width the way gfxDWriteFont::ComputeMetrics sets it.
 *
 * Called from gfxFT2FontBase::InitExtraMetrics after Mozilla's own value is
 * final and before maxAdvance is taken from it. With the engine on it replaces
 * that value; with the engine off it does nothing.
 *
 * Why. FreeType rounds the OS/2 xAvgCharWidth to whole pixels at an integer
 * ppem (ScaleRoundDesignUnits) and then raises it to the '0' advance. Windows
 * does neither. That reaches the page through every element sized in
 * characters: nsTextControlFrame::CalcFixedSize takes max(ZeroOrAve, Ave), and
 * nsFontMetrics::AveCharWidth ceils this value to app units. Consolas (1126 on
 * a 2048 em) at 13px and DPR 1.5 is 19.5 device px: the host gate measured
 * the default textarea at 143px on Windows and 146.667px on Linux, which is
 * an average of 10.7212 against 11.
 *
 * The steps, in DirectWrite's order (gfxDWriteFonts.cpp, ComputeMetrics):
 * 1. In design space (StealthDWriteSubpixelPositions), int16(xAvgCharWidth)
 *    times the float factor float(size / upem): one IEEE float multiply, so
 *    x86-64 and arm64 give the same bits.
 * 2. Below 1 (no OS/2, or not in design space): the 'x' advance
 *    (StealthDWriteCharAdvance).
 * 3. Still below 1: the font's x-height (StealthDWriteXAndCapUnits) times the
 *    factor. Step 3 is read from the code, not measured.
 *
 * Not mirrored: the CJK bitmap-strike case, where Windows rounds the size and
 * leaves design space (gfxDWriteFontEntry::HasBitmapStrikeForSize).
 *
 * STEALTH-MIRROR(designmetrics-avecharwidth) gfxDWriteFont::ComputeMetrics,
 * gfxDWriteFonts.cpp: aveCharWidth.
 */
inline void StealthDWriteAveCharWidth(gfxFT2FontBase& aFont,
                                      gfxFont::Metrics& aMetrics) {
  if (!StealthEngineActive() || !(aFont.GetAdjustedSize() > 0.0)) {
    return;
  }
  gfxFontEntry* fe = aFont.GetFontEntry();
  const uint16_t upem = fe->UnitsPerEm();
  if (!upem || upem == gfxFontEntry::kInvalidUPEM) {
    return;
  }
  // mFUnitsConvFactor = float(mAdjustedSize / fontMetrics.designUnitsPerEm).
  const float conv = float(aFont.GetAdjustedSize() / upem);
  const bool subpixel = StealthDWriteSubpixelPositions();

  gfxFontEntry::AutoTable os2Table(fe, TRUETYPE_TAG('O', 'S', '/', '2'));
  uint32_t os2Len = 0;
  const OS2Table* os2 =
      os2Table ? reinterpret_cast<const OS2Table*>(
                     hb_blob_get_data(os2Table, &os2Len))
               : nullptr;

  gfxFloat ave = 0.0;
  if (subpixel && os2 && os2Len >= 4) {
    ave = int16_t(os2->xAvgCharWidth) * conv;
  }
  if (ave < 1) {
    ave = StealthDWriteCharAdvance(aFont, 'x', conv, subpixel);
  }
  if (ave < 1) {
    int32_t xHeight = 0, capHeight = 0;
    StealthDWriteXAndCapUnits(aFont, upem, xHeight, capHeight);
    ave = gfxFloat(uint16_t(xHeight) * conv);
  }
  aMetrics.aveCharWidth = ave;
}

/**
 * The ascent, descent and line gap of an sfnt, in font units (descent positive,
 * below the baseline), as DirectWrite puts them in DWRITE_FONT_METRICS:
 * - OS/2 fsSelection USE_TYPO_METRICS (bit 7) set, whatever the table version:
 *   sTypoAscender, -sTypoDescender, sTypoLineGap;
 * - otherwise usWinAscent and usWinDescent, with the hhea line gap less what
 *   the win pair already adds over the hhea pair, never below 0.
 * The same rule gen_bundle_font_manifest.py applies to the bundled faces;
 * measured on retail Firefox with web fonts whose three sets differ. False when
 * the win pair is empty and the bit is clear: the caller keeps its values.
 */
inline bool StealthDWriteVerticalUnits(const TT_OS2& aOS2,
                                       const TT_HoriHeader* aHhea,
                                       int32_t& aAscent, int32_t& aDescent,
                                       int32_t& aLineGap) {
  constexpr uint16_t kUseTypoMetrics = 1 << 7;
  if (aOS2.fsSelection & kUseTypoMetrics) {
    aAscent = aOS2.sTypoAscender;
    aDescent = -aOS2.sTypoDescender;
    aLineGap = aOS2.sTypoLineGap;
    return true;
  }
  aAscent = aOS2.usWinAscent;
  aDescent = aOS2.usWinDescent;
  aLineGap = 0;
  if (aHhea) {
    const int32_t added =
        aAscent + aDescent - (aHhea->Ascender - aHhea->Descender);
    aLineGap = std::max(0, int32_t(aHhea->Line_Gap) - added);
  }
  return aAscent + aDescent > 0;
}

/**
 * The vertical metrics of a font, and its widest advance, the way
 * gfxDWriteFont::ComputeMetrics sets them: x-height and cap-height
 * (StealthDWriteXAndCapUnits), ascent, descent, em box and leading.
 *
 * Called from gfxFT2FontBase::InitExtraMetrics when Mozilla's own values are
 * final, before SanitizeMetrics. With the engine on it replaces them; with the
 * engine off it does nothing, and for a face with no OS/2 table it sets the
 * x-height and cap-height only.
 *
 * Why. FreeType's ascender and descender are the hhea ones, DirectWrite's are
 * not (StealthDWriteVerticalUnits), so a web font whose tables differ gave a
 * page another fontBoundingBox, em box, baseline and normal line height on
 * Linux than on Windows. The tables are read through FreeType, which has
 * applied a variable font's MVAR deltas to them.
 *
 * The widest advance is hhea's advanceWidthMax scaled and not rounded, with or
 * without an OS/2 table; FreeType rounds it to a whole pixel, and the width of
 * a text control changes where that rounding crosses its average advance.
 */
inline void StealthDWriteVerticalMetrics(gfxFT2FontBase& aFont,
                                         gfxFont::Metrics& aMetrics) {
  const gfxFloat size = aFont.GetAdjustedSize();
  if (!StealthEngineActive() || !(size > 0.0)) {
    return;
  }
  const uint16_t upem = aFont.GetFontEntry()->UnitsPerEm();
  if (!upem || upem == gfxFontEntry::kInvalidUPEM) {
    return;
  }
  // mFUnitsConvFactor = float(mAdjustedSize / fontMetrics.designUnitsPerEm).
  const float conv = float(size / upem);
  int32_t xHeight = 0, capHeight = 0;
  StealthDWriteXAndCapUnits(aFont, upem, xHeight, capHeight);
  aMetrics.xHeight = uint16_t(xHeight) * conv;
  aMetrics.capHeight = uint16_t(capHeight) * conv;
  int32_t ascent = 0, descent = 0, lineGap = 0;
  FT_Face face = aFont.LockFTFace();
  if (!face) {
    return;
  }
  const auto* os2 =
      static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(face, ft_sfnt_os2));
  const auto* hhea =
      static_cast<const TT_HoriHeader*>(FT_Get_Sfnt_Table(face, ft_sfnt_hhea));
  const bool read =
      os2 && StealthDWriteVerticalUnits(*os2, hhea, ascent, descent, lineGap);
  const int32_t widest = hhea ? hhea->advance_Width_Max : -1;
  aFont.UnlockFTFace();
  if (widest >= 0) {
    aMetrics.maxAdvance = widest * conv;
  }
  if (!read) {
    return;
  }
  aMetrics.maxAscent = round(ascent * conv);
  aMetrics.maxDescent = round(descent * conv);
  aMetrics.maxHeight = aMetrics.maxAscent + aMetrics.maxDescent;
  aMetrics.emHeight = size;
  aMetrics.emAscent =
      aMetrics.maxHeight > 0.0
          ? aMetrics.emHeight * aMetrics.maxAscent / aMetrics.maxHeight
          : aMetrics.emHeight;
  aMetrics.emDescent = aMetrics.emHeight - aMetrics.emAscent;
  aMetrics.internalLeading =
      std::max(aMetrics.maxHeight - aMetrics.emHeight, 0.0);
  aMetrics.externalLeading = ceil(lineGap * conv);
}

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHDESIGNMETRICS_H
