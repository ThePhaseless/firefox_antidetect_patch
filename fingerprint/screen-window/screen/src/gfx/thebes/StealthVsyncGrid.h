/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHVSYNCGRID_H
#define GFX_STEALTHVSYNCGRID_H

#include <cmath>
#include <cstdint>

#include "StealthWholeMillisecondDelay.h"
#include "mozilla/TimeStamp.h"

namespace mozilla {
namespace gfx {

/**
 * The time of the next tick of the software vsync, on the grid of a display:
 * aOrigin + k * aPeriod. The stock source ticks aPeriod after the previous one,
 * so its phase is born again each time it is enabled. The Windows source of
 * Firefox (D3DVsyncSource::VBlankLoop) ticks at once and then at the next
 * vertical blank of the display, whose phase no page decides.
 *
 * aLast is the previous tick and aNow the time of the call. The result is the
 * first point of the grid after both. As VBlankLoop does when its wait for the
 * vertical blank takes under 1 ms, a point under 1 ms away is not used: the tick
 * comes the whole milliseconds of one period after it.
 */
inline TimeStamp StealthVsyncNextTick(const TimeStamp& aOrigin,
                                      const TimeStamp& aLast,
                                      const TimeStamp& aNow,
                                      const TimeDuration& aPeriod) {
  const TimeStamp from = aLast < aNow ? aNow : aLast;
  const int64_t passed = static_cast<int64_t>((from - aOrigin) / aPeriod);
  TimeStamp next = aOrigin + aPeriod * (passed + 1);
  if (next <= from) {
    next += aPeriod;
  }

  const TimeDuration shortestWait = TimeDuration::FromMilliseconds(1);
  if (aPeriod >= shortestWait && next - from < shortestWait) {
    next +=
        TimeDuration::FromMilliseconds(std::floor(aPeriod.ToMilliseconds()));
  }
  return next;
}

/**
 * aStockNext is aLast plus one period. The grid is born with the process and
 * lasts as long as it does; a change of the rate keeps its origin.
 */
inline TimeStamp StealthVsyncOnGrid(const TimeStamp& aStockNext,
                                    const TimeStamp& aLast) {
  return StealthVsyncNextTick(TimeStamp::ProcessCreation(), aLast,
                              TimeStamp::Now(), aStockNext - aLast);
}

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHVSYNCGRID_H
