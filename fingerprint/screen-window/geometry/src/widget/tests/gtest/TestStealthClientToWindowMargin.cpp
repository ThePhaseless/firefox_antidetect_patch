/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared Windows frame as a pure margin (gfx/thebes/StealthWindowArithmetic)
// and the client area it leaves (widget/StealthDeclaredFrame), which the
// windows and the gtk widgets read. The expected frame is the one measured on
// retail Firefox 159.0 on Windows 11 build 26100 at the four persona scales
// (the same captures as dom/events/test/gtest/TestStealthWindowGeometry.cpp).

#include "StealthDeclarationGate.h"
#include "Units.h"
#include "gtest/gtest.h"
#include "mozilla/widget/StealthDeclaredFrame.h"

using namespace mozilla;

namespace {

// The frame of retail at one scale: border, maximized UI, popup UI, client top.
struct RetailFrame {
  double mScale;
  gfx::StealthWindowFrame mFrame;
};

const RetailFrame kRetailFrames[] = {
    {1.0, {8, 85, 72, 31}},
    {1.25, {9, 106, 89, 38}},
    {1.5, {11, 109, 106, 45}},
    {2.0, {13, 146, 140, 58}},
};

}  // namespace

// The margin from the client area to the window, in the normal size mode, as
// Windows 11 builds it from the declared frame: a popup (no custom titlebar)
// has the border on the left, right and bottom and the client top on top; the
// main window (custom titlebar) has the border on the left, right and bottom
// and nothing on top. LayoutDeviceIntMargin is (top, right, bottom, left).
TEST(StealthClientToWindowMargin, APopupHasTheBorderAndTheCaption)
{
  for (const RetailFrame& retail : kRetailFrames) {
    SCOPED_TRACE(retail.mScale);
    const gfx::StealthWindowFrame& f = retail.mFrame;
    const LayoutDeviceIntMargin margin =
        gfx::StealthDeclaredClientToWindowMargin(f, false);
    EXPECT_EQ(margin, LayoutDeviceIntMargin(f.mPopupClientTop, f.mBorder,
                                            f.mBorder, f.mBorder));
  }
  // The values at 100%: a client area 31 below the window top, 8 in from the
  // left and right and 8 above the bottom: a 500x400 client area is a 516x439
  // window.
  const LayoutDeviceIntMargin at100 =
      gfx::StealthDeclaredClientToWindowMargin(kRetailFrames[0].mFrame, false);
  EXPECT_EQ(at100, LayoutDeviceIntMargin(31, 8, 8, 8));
  EXPECT_EQ(at100.LeftRight(), 16);
  EXPECT_EQ(at100.TopBottom(), 39);
}

TEST(StealthClientToWindowMargin, TheMainWindowHasTheBorderAndNoTitlebar)
{
  for (const RetailFrame& retail : kRetailFrames) {
    SCOPED_TRACE(retail.mScale);
    const gfx::StealthWindowFrame& f = retail.mFrame;
    EXPECT_EQ(gfx::StealthDeclaredClientToWindowMargin(f, true),
              LayoutDeviceIntMargin(0, f.mBorder, f.mBorder, f.mBorder));
  }
}

// The client size of a window is its bounds minus the
// margin, never negative.
TEST(StealthClientToWindowMargin, TheClientSizeIsTheBoundsMinusTheMargin)
{
  const LayoutDeviceIntMargin popup =
      gfx::StealthDeclaredClientToWindowMargin(kRetailFrames[1].mFrame, false);
  // 125%: the 643x597 window of a 500x400 popup has a client area of 625x550
  // (18 and 47 of margin), the 499 pixel tall content and the 51 of its toolbar.
  EXPECT_EQ(widget::StealthClientSizeWithin(LayoutDeviceIntSize(643, 597), popup),
            LayoutDeviceIntSize(625, 550));
  EXPECT_EQ(widget::StealthClientSizeWithin(LayoutDeviceIntSize(10, 10), popup),
            LayoutDeviceIntSize(0, 0));
  EXPECT_EQ(widget::StealthClientSizeWithin(LayoutDeviceIntSize(643, 597),
                                            LayoutDeviceIntMargin()),
            LayoutDeviceIntSize(643, 597));
}

// A maximized window sits a border off the screen on every side, so its client
// area is the window less a border on the left, right and bottom and, on top,
// the border (a window with a custom titlebar: the page's own titlebar starts
// at the screen top) or the client top (a popup: its caption). A main window
// maximized at the four scales has the work area as its client area; a
// maximized popup of no size is a 1920x968 content at 100% (1936x1048 window,
// less the popup UI of 72 and a border of 8 at the bottom; retail Firefox 159
// on Windows, measured).
TEST(StealthClientToWindowMargin, AMaximizedWindowHasTheBorderOnEverySide)
{
  const LayoutDeviceIntSize workArea[] = {
      LayoutDeviceIntSize(1920, 1032), LayoutDeviceIntSize(1920, 1020),
      LayoutDeviceIntSize(1920, 1008), LayoutDeviceIntSize(1600, 1104)};
  size_t i = 0;
  for (const RetailFrame& retail : kRetailFrames) {
    SCOPED_TRACE(retail.mScale);
    const gfx::StealthWindowFrame& f = retail.mFrame;
    EXPECT_EQ(gfx::StealthDeclaredMaximizedClientToWindowMargin(f, true),
              LayoutDeviceIntMargin(f.mBorder, f.mBorder, f.mBorder, f.mBorder));
    EXPECT_EQ(gfx::StealthDeclaredMaximizedClientToWindowMargin(f, false),
              LayoutDeviceIntMargin(f.mPopupClientTop, f.mBorder, f.mBorder,
                                    f.mBorder));
    const LayoutDeviceIntSize window(workArea[i].width + 2 * f.mBorder,
                                     workArea[i].height + 2 * f.mBorder);
    // The main window's client area is the work area.
    EXPECT_EQ(widget::StealthClientSizeWithin(
                  window,
                  gfx::StealthDeclaredMaximizedClientToWindowMargin(f, true)),
              workArea[i]);
    i++;
  }
  // The popup at 100%: 1936x1048 less a border on each side, the client top
  // and the bottom border is 1920x1009; the toolbar (72 - 31 = 41 high) is the
  // rest of the popup UI, so the content is 1920x968.
  const gfx::StealthWindowFrame& f = kRetailFrames[0].mFrame;
  const LayoutDeviceIntSize client = widget::StealthClientSizeWithin(
      LayoutDeviceIntSize(1936, 1048),
      gfx::StealthDeclaredMaximizedClientToWindowMargin(f, false));
  EXPECT_EQ(client, LayoutDeviceIntSize(1920, 1009));
  EXPECT_EQ(client.height - (f.mPopupUi - f.mPopupClientTop), 968);
}
