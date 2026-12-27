/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "ScreencastPace.h"

#include <cstdint>
#include <vector>

using namespace mozilla;

namespace {

// The tick of the session (kHeartbeatTickMs of nsScreencastService.cpp).
constexpr double kTickMs = 100.0;

// When the client of a screencast receives a frame, in ms, with no clock of the machine: the module captures every aCapturePeriod, and at
// each tick, which begins at aPhase, the last frame is repeated if nothing went out for longer than HeartbeatAgeMs.
std::vector<double> Deliveries(uint32_t aFps, double aCapturePeriod, double aPhase, double aEnd) {
  std::vector<double> out;
  double tick = aPhase;
  for (double capture = 0.0; capture <= aEnd; capture += aCapturePeriod) {
    for (; tick < capture; tick += kTickMs) {
      if (!out.empty() && tick - out.back() > HeartbeatAgeMs(aFps)) {
        out.push_back(tick);
      }
    }
    out.push_back(capture);
  }
  return out;
}

}  // namespace

// The module arms its timer again after each capture, so its period is the one asked plus the time of the capture: on a loaded machine the
// silence passes the period asked just before every frame. A repetition there is one frame more than the rate, each time.
TEST(StealthScreencastPace, ARateIsNeverExceededWhenTheCaptureComesALittleLate)
{
  for (uint32_t fps = 1; fps <= 30; ++fps) {
    const double period = 1000.0 / fps;
    for (double late : {0.0, 1.0, 5.0, 10.0, 20.0, 40.0, 60.0, 99.0, 150.0}) {
      for (double phase = 0.0; phase < kTickMs; phase += 9.0) {
        const std::vector<double> at = Deliveries(fps, period + late, phase, 20000.0);
        ASSERT_GT(at.size(), 5u);
        // Any six frames in a row, the measure of the client: five periods or more, but for the rounding of the sums.
        for (size_t i = 0; i + 5 < at.size(); ++i) {
          ASSERT_GE(at[i + 5] - at[i], 5 * period - 1e-6)
              << fps << " frames a second asked, captures " << late << " ms late, ticks from " << phase << " ms: six frames from " << at[i] << " ms";
        }
      }
    }
  }
}

// A module that hands over nothing (a window that does not change) is still answered with its last frame: silence means a dead capture.
TEST(StealthScreencastPace, AQuietWindowIsRepeatedWithinTwoPeriodsAndATick)
{
  for (uint32_t fps = 1; fps <= 30; ++fps) {
    const std::vector<double> at = Deliveries(fps, 60000.0, 50.0, 60000.0);
    const double silence = std::max(double(kHeartbeatMs), 2000.0 / fps) + kTickMs;
    for (size_t i = 0; i + 1 < at.size(); ++i) {
      ASSERT_LE(at[i + 1] - at[i], silence + 1e-6) << fps << " frames a second asked, silence from " << at[i] << " ms";
    }
  }
}
