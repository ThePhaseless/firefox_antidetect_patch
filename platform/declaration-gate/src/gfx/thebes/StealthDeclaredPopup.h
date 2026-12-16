/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHDECLAREDPOPUP_H
#define GFX_STEALTHDECLAREDPOPUP_H

#include "Units.h"
#include "mozilla/Maybe.h"

namespace mozilla {
namespace gfx {

/**
 * What is declared about a popup at birth, kept on its top
 * CanonicalBrowsingContext (parent process only): its position and its outer
 * size, device pixels. Nothing() until declared.
 *
 * Its own header, with nothing but Units.h and Maybe.h: the member sits in
 * CanonicalBrowsingContext.h, which a great many files include.
 */
struct StealthDeclaredPopup {
  Maybe<LayoutDeviceIntPoint> mPosition;
  Maybe<LayoutDeviceIntSize> mOuterSize;
};

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHDECLAREDPOPUP_H
