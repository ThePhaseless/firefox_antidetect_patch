/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHDESIGNFONTACCESS_H
#define GFX_STEALTHDESIGNFONTACCESS_H

// The design-space metrics of a gfxHarfBuzzShaper. gfxHarfBuzzShaper.h carries
// three lines for them (the include of this file, `friend struct
// StealthDesignFontAccess;` and the member `mDesignFont`, of the type below);
// everything else lives in StealthDesignMetrics.cpp. A struct and not three
// methods of the class so that the Mozilla header holds no declaration of ours
// beyond those lines. Cross-platform: the shaper is shared by every backend,
// only the FreeType one asks for these values.

#include <stdint.h>

#include "harfbuzz/hb.h"
#include "mozilla/Assertions.h"

class gfxHarfBuzzShaper;

// The one reference of one hb_font_t that a shaper holds for design-space
// metrics. It is a member of the shaper, so the font dies with the shaper,
// after the body of Mozilla's destructor, and no line of ours stands in that
// destructor. Not copyable; there is no conversion to the raw pointer, only Get()
// (a borrowed pointer, valid while the shaper lives, used inside one function).
class StealthDesignFont {
 public:
  StealthDesignFont() = default;
  ~StealthDesignFont() { hb_font_destroy(mFont); }  // null is fine
  StealthDesignFont(const StealthDesignFont&) = delete;
  StealthDesignFont& operator=(const StealthDesignFont&) = delete;

  hb_font_t* Get() const { return mFont; }

  // Takes the caller's reference of aFont; once only.
  void Adopt(hb_font_t* aFont) {
    MOZ_ASSERT(!mFont);
    mFont = aFont;
  }

 private:
  hb_font_t* mFont = nullptr;
};

struct StealthDesignFontAccess {
  // A second hb_font on the shaper's face, built on demand, used for nothing
  // but design-space metrics and never for shaping; owned by the shaper's
  // StealthDesignFont member (destroyed with the shaper). Null when the font has no usable unitsPerEm
  // or no face. Takes the shaper's mutex (recursive).
  static hb_font_t* GetFont(const gfxHarfBuzzShaper& aShaper);

  // Ink box of glyph aGID in FONT UNITS (hb_glyph_extents_t's own sign
  // convention). A glyph with no outline gives an empty box and true. False
  // only when there is no design font.
  static bool GlyphExtents(const gfxHarfBuzzShaper& aShaper, uint16_t aGID,
                           int32_t& aXBearing, int32_t& aYBearing,
                           int32_t& aWidth, int32_t& aHeight);

  // Advance of glyph aGID in FONT UNITS. False only when there is no design
  // font.
  static bool Advance(const gfxHarfBuzzShaper& aShaper, uint16_t aGID,
                      int32_t& aAdvance);
};

#endif  // GFX_STEALTHDESIGNFONTACCESS_H
