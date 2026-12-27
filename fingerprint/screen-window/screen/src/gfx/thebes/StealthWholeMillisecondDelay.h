/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHWHOLEMILLISECONDDELAY_H
#define GFX_STEALTHWHOLEMILLISECONDDELAY_H

#include <algorithm>
#include <cmath>

#include "mozilla/TimeStamp.h"

namespace mozilla {
namespace gfx {

/**
 * The delay the software vsync asks the message loop for, as whole
 * milliseconds. PostDelayedTask truncates the milliseconds, so a delay with a
 * fraction woke the thread up to 1 ms before the grid point. Rounded up, the
 * wake is on or after the grid point; never negative.
 */
inline TimeDuration StealthWholeMillisecondDelay(const TimeDuration& aDelay) {
  return TimeDuration::FromMilliseconds(
      std::max(0.0, std::ceil(aDelay.ToMilliseconds())));
}

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHWHOLEMILLISECONDDELAY_H
