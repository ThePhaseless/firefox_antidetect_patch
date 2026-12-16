/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef MOZILLA_GFX_STEALTHBUNDLEFONTFILE_H_
#define MOZILLA_GFX_STEALTHBUNDLEFONTFILE_H_

#include <stdint.h>

#include "mozilla/AlreadyAddRefed.h"

namespace mozilla {
namespace gfx {

class UnscaledFont;

// The font descriptor a screenshot sends for a bundle font: the path of a file
// of the bundle and the index of a face in it. gfx/2d cannot include the font
// list, so the two functions are declared here and defined in gfx/thebes
// (StealthFcFontList.cpp); both are in libxul.
//
// Factory::CreateUnscaledFontFromFontDescriptor (Factory.cpp) calls them for
// FontType::FONTCONFIG before it calls
// UnscaledFontFontconfig::CreateFromFontDescriptor, which asks fontconfig
// whether the path is a known font file and, when it is not, takes the file of
// the best match. The process runs on an empty fontconfig configuration, which knows no
// file, so a bundle font is made from the descriptor itself and fontconfig is
// not asked.

// True when aData (aLength bytes, no terminator) is the path of a file of the
// bundle manifest and aIndex is the index of one of its faces. False for every
// other path.
bool StealthIsBundleFontFile(const uint8_t* aData, uint32_t aLength,
                             uint32_t aIndex);

// The font of that file and index, made with no fontconfig lookup. Only for a
// descriptor StealthIsBundleFontFile accepted.
already_AddRefed<UnscaledFont> StealthBundleUnscaledFont(const uint8_t* aData,
                                                         uint32_t aLength,
                                                         uint32_t aIndex);

}  // namespace gfx
}  // namespace mozilla

#endif  // MOZILLA_GFX_STEALTHBUNDLEFONTFILE_H_
