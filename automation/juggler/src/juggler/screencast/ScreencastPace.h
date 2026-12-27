/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#pragma once

#include <algorithm>
#include <cstdint>

namespace mozilla {

// The shortest silence after which nsScreencastService.cpp repeats the last frame of a screencast (why it repeats one: there).
constexpr uint32_t kHeartbeatMs = 250;

// The silence, in ms, after which the last frame is repeated at the rate the caller asked for: kHeartbeatMs, or two periods of the rate
// when they are longer. A capture comes a little later than its period, so after one period of silence the next frame is on its way: a
// repetition there and the frame right behind it were two in one period (asking for 2 delivered 3.4). After two periods a capture has
// been missed, and the repetition with the frame that follows are the two of those periods. aFps is never 0: Start refuses it.
constexpr double HeartbeatAgeMs(uint32_t aFps) {
  return std::max(double(kHeartbeatMs), 2000.0 / double(aFps));
}

}  // namespace mozilla
