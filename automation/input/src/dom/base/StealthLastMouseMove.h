/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthLastMouseMove_h
#define StealthLastMouseMove_h

// A mouse move that Juggler hands to the widget does not pass the window
// procedure, where a real one that stays on the same pixel of the screen is
// dropped before the page. It is dropped here by the same rule.
//
// STEALTH-MIRROR(lastmousemove) nsWindow::LastMouseMoveData, nsWindow.cpp at FIREFOX_159_0_RELEASE
// - the point is the one of the screen, in device pixels. Windows keeps one for
//   the mouse; here one is kept for each page, which has a pointer of its own;
// - only eMouseMove reads it and writes it: a press or a release leaves it;
// - it is forgotten when the pointer leaves over the window of the fullscreen
//   transition, which covers the screen while a window enters or leaves
//   fullscreen. There is no real pointer to leave here, so the change of the
//   window's fullscreen state forgets it.

#include "Units.h"
#include "mozilla/Maybe.h"

namespace mozilla {

class StealthLastMouseMove {
 public:
  // True when a move to aScreenPoint would not reach the page.
  bool ShouldIgnore(const LayoutDeviceIntPoint& aScreenPoint,
                    bool aFullscreen) const {
    return mLast.isSome() && mFullscreen == aFullscreen &&
           *mLast == aScreenPoint;
  }

  void WillDispatch(const LayoutDeviceIntPoint& aScreenPoint,
                    bool aFullscreen) {
    mLast = Some(aScreenPoint);
    mFullscreen = aFullscreen;
  }

 private:
  Maybe<LayoutDeviceIntPoint> mLast;
  bool mFullscreen = false;
};

}  // namespace mozilla

#endif  // StealthLastMouseMove_h
