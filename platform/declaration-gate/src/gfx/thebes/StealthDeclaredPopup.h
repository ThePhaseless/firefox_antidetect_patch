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
 * What is declared about one window, kept for the id of its browsing context
 * (parent process only). A popup, under the top of its tab: its position and
 * its outer size, device pixels, Nothing() until declared. A browser window,
 * under its own (chrome) context: whether it was restored from the maximized
 * state.
 */
struct StealthDeclaredPopup {
  Maybe<LayoutDeviceIntPoint> mPosition;
  Maybe<LayoutDeviceIntSize> mOuterSize;
  // Set once the client has chosen a viewport: the browser window is the
  // restored one from then on, for every tab in it.
  bool mRestored = false;
  // Did the window show the compact bar when the client last chose a viewport?
  bool mWasCompact = false;
};

// What is declared under a context's id: the default when nothing is kept.
StealthDeclaredPopup StealthPopupOfContext(uint64_t aContextId);

// Keeps aPopup under a context's id until that context is discarded. A context
// already discarded keeps nothing.
void StealthKeepPopup(uint64_t aContextId, const StealthDeclaredPopup& aPopup);

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHDECLAREDPOPUP_H
