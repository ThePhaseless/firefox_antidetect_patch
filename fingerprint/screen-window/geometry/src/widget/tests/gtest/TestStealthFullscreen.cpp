/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The rectangle a fullscreen window fills (widget/StealthFullscreen.cpp): the
// declared screen in device pixels, never the host's monitor. Retail Windows at
// 100% fills 1920x1080 device pixels for a 1920x1080 screen, at 125% the same
// 1920x1080 (a 1536x864 CSS screen), and at 175% a 1600x1200 screen fills
// 1600x1200 device pixels (RetailCaptures r14, dpr1.75/1600x1200/a,
// fullscreen_max_in: native window_rect [0, 0, 1600, 1200]) although a page
// reads 907x680 CSS pixels there.

#include "StealthFullscreen.h"
#include "gtest/gtest.h"

using namespace mozilla;
using widget::StealthFullscreenRect;

namespace {

Maybe<LayoutDeviceIntRect> DeclaredScreen(int32_t aWidth, int32_t aHeight) {
  return Some(LayoutDeviceIntRect(0, 0, aWidth, aHeight));
}

}  // namespace

TEST(StealthFullscreen, TheDeclaredScreenInDevicePixels)
{
  // 100%: one CSS pixel is one device pixel is one desktop pixel.
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1920, 1080),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Some(DesktopRect(0, 0, 1920, 1080)));
  // 125%: a 1536x864 CSS screen is the 1920x1080 window, on a desktop that
  // counts device pixels (Windows, X11).
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1920, 1080),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Some(DesktopRect(0, 0, 1920, 1080)));
  // A desktop that counts in scaled pixels gets the same window in its units.
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1920, 1080),
                                  DesktopToLayoutDeviceScale(1.25f),
                                  DesktopPoint(0, 0)),
            Some(DesktopRect(0, 0, 1536, 864)));
  // 175%: a page reads 907x680 CSS pixels and the window is the 1600x1200
  // device pixels declared (907 x 1.75 would be 1587).
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1600, 1200),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Some(DesktopRect(0, 0, 1600, 1200)));
}

// 2560x1440 at 150% (apd 40, a page reads 1707x960 CSS pixels): the window is
// the declared 2560x1440 device pixels. The expected value is the declared
// screen itself (the retail window fills the monitor, widget/nsIWidget.cpp:869,
// as the 1600x1200 cell of capture r14 does at 175%), not a computed one. The
// code before this change took the CSS screen and a CSS scale: 1707 x 1.5 =
// 2560.5 wide, which the window rounds to 2561 (the declared screen is 2560).
// That signature is gone (the argument is the device rect now), so on the code
// before this test does not compile: the value-level difference is the 2561.
TEST(StealthFullscreen, TheDeclaredScreenAt150IsTheDeclaredPixelsNotTheRoundedCssScreen)
{
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(2560, 1440),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Some(DesktopRect(0, 0, 2560, 1440)));
}

TEST(StealthFullscreen, PlacedOnTheScreenTheWindowIsOn)
{
  // A second monitor to the right of the first: the window fills it from its
  // own origin, with the declared size, not that monitor's size.
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1920, 1080),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(2560, 0)),
            Some(DesktopRect(2560, 0, 1920, 1080)));
}

TEST(StealthFullscreen, NothingWithoutADeclaredScreenOrADesktopScale)
{
  EXPECT_EQ(StealthFullscreenRect(Nothing(), DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Nothing());
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(0, 0),
                                  DesktopToLayoutDeviceScale(1.0f),
                                  DesktopPoint(0, 0)),
            Nothing());
  EXPECT_EQ(StealthFullscreenRect(DeclaredScreen(1920, 1080),
                                  DesktopToLayoutDeviceScale(0.0f),
                                  DesktopPoint(0, 0)),
            Nothing());
}

// nsIWidget::InfallibleMakeFullScreen moves the window to the declared screen
// when there is one, and to the rectangle Firefox chose (the host's monitor)
// otherwise: the second is the control of the first.
TEST(StealthFullscreen, TheRectOrTakesTheDeclaredScreenAndElseMozillas)
{
  const DesktopRect host(0, 0, 1024, 768);
  const DesktopRect declared(0, 0, 1920, 1080);
  EXPECT_EQ(widget::StealthFullscreenRectOr(Some(declared), host), declared);
  EXPECT_EQ(widget::StealthFullscreenRectOr(Nothing(), host), host);
}

// Windows' own rules for a fullscreen window (StealthFullscreenWin.cpp). Run
// 41325657085: on the GPU-less CI desktop (a 1024x768 monitor) the window of a
// persona with a 1280x720 or 1920x1080 screen went fullscreen at 1024x768,
// because OnWindowPosChanging forced it onto the monitor and the size was
// clamped to about the monitor's.
TEST(StealthFullscreen, AFullscreenMoveAndResizeLandsOnTheDeclaredRect)
{
  const auto declared = Some(LayoutDeviceIntRect(0, 0, 1920, 1080));
  int32_t x = 0, y = 0, w = 1024, h = 768;
  widget::StealthHeldFullscreenPosition(declared, true, true, true, &x, &y, &w,
                                        &h);
  EXPECT_EQ(LayoutDeviceIntRect(x, y, w, h), *declared);

  // A message that only moves, or only resizes, is left as it is.
  w = 1024;
  h = 768;
  widget::StealthHeldFullscreenPosition(declared, true, true, false, &x, &y, &w,
                                        &h);
  EXPECT_EQ(w, 1024);
  widget::StealthHeldFullscreenPosition(declared, true, false, true, &x, &y, &w,
                                        &h);
  EXPECT_EQ(h, 768);
  // Outside fullscreen, or without a declaration, Mozilla's rect stands.
  widget::StealthHeldFullscreenPosition(declared, false, true, true, &x, &y, &w,
                                        &h);
  EXPECT_EQ(w, 1024);
  widget::StealthHeldFullscreenPosition(Nothing(), true, true, true, &x, &y, &w,
                                        &h);
  EXPECT_EQ(w, 1024);
}

TEST(StealthFullscreen, TheLargestSizeGrowsToTheDeclaredScreenInFullscreen)
{
  const auto declared = Some(LayoutDeviceIntRect(0, 0, 1920, 1080));
  int32_t w = 1040, h = 784;  // about a 1024x768 monitor plus frame
  widget::StealthFullscreenMaxTrackSize(declared, true, &w, &h);
  EXPECT_EQ(w, 1920);
  EXPECT_EQ(h, 1080);
  // Never smaller than Windows' own limit.
  w = 2600;
  h = 1500;
  widget::StealthFullscreenMaxTrackSize(declared, true, &w, &h);
  EXPECT_EQ(w, 2600);
  EXPECT_EQ(h, 1500);
  // Outside fullscreen the limit is Windows'.
  w = 1040;
  h = 784;
  widget::StealthFullscreenMaxTrackSize(declared, false, &w, &h);
  EXPECT_EQ(w, 1040);
  widget::StealthFullscreenMaxTrackSize(Nothing(), true, &w, &h);
  EXPECT_EQ(w, 1040);
}
