/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The rule of a mouse move that stays where the last one was
// (StealthLastMouseMove.h).

#include "StealthLastMouseMove.h"
#include "gtest/gtest.h"

using mozilla::LayoutDeviceIntPoint;
using mozilla::StealthLastMouseMove;

TEST(StealthLastMouseMove, TheFirstMoveIsSent)
{
  StealthLastMouseMove last;
  EXPECT_FALSE(last.ShouldIgnore(LayoutDeviceIntPoint(0, 0), false));
}

TEST(StealthLastMouseMove, AMoveToTheSamePixelIsDropped)
{
  StealthLastMouseMove last;
  last.WillDispatch(LayoutDeviceIntPoint(500, 300), false);
  EXPECT_TRUE(last.ShouldIgnore(LayoutDeviceIntPoint(500, 300), false));
}

// At a scale of 1.25 two pixels of the screen can be one CSS pixel: they are two
// moves.
TEST(StealthLastMouseMove, AnotherPixelIsSent)
{
  StealthLastMouseMove last;
  last.WillDispatch(LayoutDeviceIntPoint(500, 300), false);
  EXPECT_FALSE(last.ShouldIgnore(LayoutDeviceIntPoint(501, 300), false));
  EXPECT_FALSE(last.ShouldIgnore(LayoutDeviceIntPoint(500, 301), false));
}

// Two pages driven side by side stand on the same pixels.
TEST(StealthLastMouseMove, TheSamePixelOfAnotherPageIsSent)
{
  StealthLastMouseMove first;
  StealthLastMouseMove second;
  first.WillDispatch(LayoutDeviceIntPoint(500, 300), false);
  EXPECT_FALSE(second.ShouldIgnore(LayoutDeviceIntPoint(500, 300), false));
  second.WillDispatch(LayoutDeviceIntPoint(500, 300), false);
  EXPECT_TRUE(first.ShouldIgnore(LayoutDeviceIntPoint(500, 300), false));
  EXPECT_TRUE(second.ShouldIgnore(LayoutDeviceIntPoint(500, 300), false));
}

TEST(StealthLastMouseMove, AChangeOfFullscreenForgetsThePixel)
{
  StealthLastMouseMove last;
  last.WillDispatch(LayoutDeviceIntPoint(500, 300), false);
  EXPECT_FALSE(last.ShouldIgnore(LayoutDeviceIntPoint(500, 300), true));
  last.WillDispatch(LayoutDeviceIntPoint(500, 300), true);
  EXPECT_TRUE(last.ShouldIgnore(LayoutDeviceIntPoint(500, 300), true));
}
