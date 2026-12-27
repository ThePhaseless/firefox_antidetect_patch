/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "gtest/gtest.h"

#include "../../../gfx/thebes/StealthVsyncGrid.h"

// The function alone: every time is one of ours, no thread and no clock.

using mozilla::TimeDuration;
using mozilla::TimeStamp;
using mozilla::gfx::StealthVsyncNextTick;

static TimeDuration Ms(double aMilliseconds) {
  return TimeDuration::FromMilliseconds(aMilliseconds);
}

static const TimeDuration kPeriod = Ms(1000.0 / 60);
// floor of the period: what a software tick adds to a point under 1 ms away.
static const TimeDuration kWholeMs = Ms(16);

TEST(StealthVsyncGrid, ATickAfterAnEnableAtAnyPhaseFallsOnTheGrid)
{
  const TimeStamp origin = TimeStamp::Now();
  for (int step = 0; step < 1000; ++step) {
    const TimeStamp enabled =
        origin + kPeriod * 100 + kPeriod.MultDouble(step / 1000.0);
    const TimeStamp next =
        StealthVsyncNextTick(origin, enabled, enabled, kPeriod);
    const TimeDuration after = (next - origin) % kPeriod;
    EXPECT_TRUE(after == TimeDuration() || after == kWholeMs) << step;
    EXPECT_TRUE(next - enabled >= Ms(1)) << step;
  }
}

TEST(StealthVsyncGrid, TheGridDoesNotDrift)
{
  const TimeStamp origin = TimeStamp::Now();
  TimeStamp last = origin;
  for (int i = 1; i <= 10000; ++i) {
    // A task that runs a little late, as every task does.
    last = StealthVsyncNextTick(origin, last, last + Ms(0.7), kPeriod);
    ASSERT_TRUE(last == origin + kPeriod * i) << i;
  }
}

TEST(StealthVsyncGrid, ATaskLateByPeriodsSkipsToTheNextPoint)
{
  const TimeStamp origin = TimeStamp::Now();
  const TimeStamp last = origin + kPeriod * 10;
  const TimeStamp now = last + kPeriod.MultDouble(2.5);
  EXPECT_TRUE(StealthVsyncNextTick(origin, last, now, kPeriod) ==
              origin + kPeriod * 13);
}

TEST(StealthVsyncGrid, AChangeOfTheRateKeepsTheOrigin)
{
  const TimeStamp origin = TimeStamp::Now();
  const TimeDuration faster = Ms(1000.0 / 144);
  const TimeStamp last = origin + kPeriod * 7;
  const TimeStamp next = StealthVsyncNextTick(origin, last, last, faster);
  EXPECT_TRUE((next - origin) % faster == TimeDuration());
  EXPECT_TRUE(next > last && next - last <= faster.MultDouble(2));
}

// At 240 Hz the first interval after an enable is spread, as on the Windows
// source: the phases under 1 ms from a point of the grid take the software tick,
// 4 to 5 ms later, and the others come between 1 ms and a period.
TEST(StealthVsyncGrid, TheFirstIntervalHasTheShapeOfTheWindowsSource)
{
  const TimeStamp origin = TimeStamp::Now();
  const TimeDuration period = Ms(1000.0 / 240);
  constexpr int kPhases = 1000;
  int software = 0;
  for (int step = 0; step < kPhases; ++step) {
    const TimeStamp enabled =
        origin + period * 100 + period.MultDouble((step + 0.5) / kPhases);
    const TimeDuration interval =
        StealthVsyncNextTick(origin, enabled, enabled, period) - enabled;
    ASSERT_TRUE(interval >= Ms(1)) << step;
    ASSERT_TRUE(interval < Ms(5.01)) << step;
    if ((enabled + interval - origin) % period != TimeDuration()) {
      ++software;
    }
  }
  // 1 ms of a period of 4.1667 ms is 24% of the phases.
  EXPECT_NEAR(240, software, 2);
}
