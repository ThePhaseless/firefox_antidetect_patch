/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// One scale for the window geometry (gfx::StealthScaleMatchesDeclaration), the
// one a page lives at (app units per CSS pixel over the whole-number app units
// per device pixel), not the nominal layout.css.devPixelsPerPx. Run
// 41325657085 forced layout.css.devPixelsPerPx=1.5 over a 100% persona and the
// page read innerWidth 1920 inside an outerWidth of 1291; forced 1.0 over a
// 150% persona read outerWidth 1942 on a 1280 screen.

#include "StealthDeclarationGate.h"
#include "gtest/gtest.h"

using mozilla::gfx::StealthScaleMatchesDeclaration;

TEST(StealthScaleDeclaration, TheScaleTheDeclarationWasMadeAt)
{
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.0f, 1920, 1920));
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.25f, 1536, 1920));
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.5f, 1280, 1920));
  // A fractional CSS width, rounded by the core: 1707 x 1.5 = 2560.5.
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.5f, 1707, 2560));
  // The scale a page lives at is 60 / apd, apd = max(1, lround(60 / scale))
  // (nsDeviceContext::ComputeAppUnitsPerDevPixelForWidgetScale,
  // gfx/src/nsDeviceContext.cpp:52-55). At 1.75 apd is 34 (lived 1.7647):
  // 1600 reads 907 (capture r14, dpr1.75/1600x1200/a), 2560 reads 1451 (the
  // formula, 2560 x 34 / 60 = 1450.7: r14 has no 2560 screen at 1.75, its
  // 1.75 panels are 1366x768, 1600x1200, 1680x1050 and 1920x1080), 2.25 gives
  // apd 27 (lived 2.2222) and 2880 reads 1296 (the formula too).
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.75f, 907, 1600));
  EXPECT_TRUE(StealthScaleMatchesDeclaration(1.75f, 1451, 2560));
  EXPECT_TRUE(StealthScaleMatchesDeclaration(2.25f, 1296, 2880));
}

TEST(StealthScaleDeclaration, AnyOtherScaleIsAnIdentityNoMachineHas)
{
  // The two cases of run 41325657085.
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.5f, 1920, 1920));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.0f, 1280, 1920));
  // The division by the nominal scale, which retail never gives (capture r14:
  // 1600 at 175% reads 907, not 914; apd rounds 34.29 to 34).
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.75f, 914, 1600));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.75f, 1463, 2560));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(2.25f, 1280, 2880));
  // The host's own scale (-1), and nonsense.
  EXPECT_FALSE(StealthScaleMatchesDeclaration(-1.0f, 1920, 1920));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(0.0f, 1920, 1920));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.0f, 0, 1920));
  EXPECT_FALSE(StealthScaleMatchesDeclaration(1.0f, 1920, 0));
}
