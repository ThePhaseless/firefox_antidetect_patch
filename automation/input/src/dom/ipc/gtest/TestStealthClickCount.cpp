/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The click count of Juggler's mouse events is the one Windows and nsWindow
// make of the same presses.

#include "StealthClickCount.h"
#include "gtest/gtest.h"

using mozilla::LayoutDeviceIntPoint;
using mozilla::StealthClickCounter;
using mozilla::StealthClickEvent;
using mozilla::TimeDuration;
using mozilla::TimeStamp;

namespace {

struct Mouse {
  StealthClickCounter mCounter;
  TimeStamp mStart = TimeStamp::Now();
  int mWindow = 0;

  int32_t Send(StealthClickEvent aEvent, int aMs, int aX, int aY,
               int16_t aButton = 0, int32_t aAsked = 1,
               const void* aWindow = nullptr) {
    return mCounter.Count(aEvent, aWindow ? aWindow : &mWindow,
                          LayoutDeviceIntPoint(aX, aY), aButton,
                          mStart + TimeDuration::FromMilliseconds(aMs), aAsked);
  }
  // A press and its release; the two counts must agree.
  int32_t Click(int aMs, int aX, int aY, int16_t aButton = 0,
                const void* aWindow = nullptr) {
    const int32_t down = Send(StealthClickEvent::Press, aMs, aX, aY, aButton, 1,
                              aWindow);
    EXPECT_EQ(down, Send(StealthClickEvent::Release, aMs + 10, aX, aY, aButton,
                         1, aWindow));
    return down;
  }
};

}  // namespace

TEST(StealthClickCount, ARunOfClicksAtOnePointReadsAsOnWindows)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(2, mouse.Click(100, 100, 100));
  EXPECT_EQ(3, mouse.Click(200, 100, 100));
  // WM_LBUTTONDBLCLK again: the second, not the fourth.
  EXPECT_EQ(2, mouse.Click(300, 100, 100));
  EXPECT_EQ(3, mouse.Click(400, 100, 100));
}

TEST(StealthClickCount, APressAfterTheDoubleClickTimeIsTheFirst)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(1, mouse.Click(501, 100, 100));
}

TEST(StealthClickCount, APressOutsideTheThresholdIsTheFirst)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(1, mouse.Click(100, 104, 100));
  EXPECT_EQ(2, mouse.Click(200, 107, 100));
}

TEST(StealthClickCount, TheDoubleClickRectangleIsHalfOpen)
{
  Mouse mouse;
  mouse.Click(0, 100, 100);
  const TimeStamp at = mouse.mStart + TimeDuration::FromMilliseconds(100);
  const auto isDouble = [&](int aX, int aY) {
    return mouse.mCounter.IsDoubleClickPress(
        &mouse.mWindow, LayoutDeviceIntPoint(aX, aY), 0, at);
  };
  EXPECT_TRUE(isDouble(98, 98));
  EXPECT_TRUE(isDouble(101, 101));
  EXPECT_FALSE(isDouble(102, 100));
  EXPECT_FALSE(isDouble(100, 102));
  EXPECT_FALSE(isDouble(97, 100));
  EXPECT_FALSE(isDouble(100, 97));
}

TEST(StealthClickCount, AnotherButtonStartsOver)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100, 0));
  EXPECT_EQ(1, mouse.Click(100, 100, 100, 2));
  EXPECT_EQ(1, mouse.Click(200, 100, 100, 0));
}

TEST(StealthClickCount, AMoveCarriesTheCountAndResetsItOutside)
{
  Mouse mouse;
  EXPECT_EQ(0, mouse.Send(StealthClickEvent::Move, 0, 100, 100, 0, 0));
  EXPECT_EQ(1, mouse.Click(10, 100, 100));
  EXPECT_EQ(1, mouse.Send(StealthClickEvent::Move, 30, 101, 100, 0, 0));
  EXPECT_EQ(0, mouse.Send(StealthClickEvent::Move, 40, 300, 100, 0, 0));
  // Away and back within the time: Windows still delivers a double click.
  EXPECT_EQ(2, mouse.Click(50, 100, 100));
}

TEST(StealthClickCount, ACountTheCallerStatesIsKept)
{
  Mouse mouse;
  EXPECT_EQ(2, mouse.Send(StealthClickEvent::Press, 0, 100, 100, 0, 2));
  EXPECT_EQ(2, mouse.Send(StealthClickEvent::Release, 10, 100, 100, 0, 1));
}

// A driver states the count of the presses of its own click or dblclick: it
// raises the platform's count and never lowers it.
TEST(StealthClickCount, AClickThenADoubleClickReadsOneTwoThree)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(2, mouse.Click(100, 100, 100));
  EXPECT_EQ(3, mouse.Send(StealthClickEvent::Press, 120, 100, 100, 0, 2));
}

TEST(StealthClickCount, TwoDoubleClicksInARunReadAsOnWindows)
{
  Mouse mouse;
  const int32_t asked[] = {1, 2, 1, 2};
  const int32_t want[] = {1, 2, 3, 2};
  for (int i = 0; i < 4; ++i) {
    EXPECT_EQ(want[i], mouse.Send(StealthClickEvent::Press, i * 100, 100, 100,
                                  0, asked[i]))
        << i;
    mouse.Send(StealthClickEvent::Release, i * 100 + 10, 100, 100);
  }
}

TEST(StealthClickCount, ASlowDoubleClickStaysADoubleClick)
{
  Mouse mouse;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(2, mouse.Send(StealthClickEvent::Press, 600, 100, 100, 0, 2));
}

TEST(StealthClickCount, TwoWindowsDoNotCountEachOther)
{
  Mouse mouse;
  int other = 0;
  EXPECT_EQ(1, mouse.Click(0, 100, 100));
  EXPECT_EQ(1, mouse.Click(100, 100, 100, 0, &other));
  EXPECT_EQ(2, mouse.Click(200, 100, 100));
}
