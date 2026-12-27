/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The window that window.open(url, '', features) makes, from Mozilla's sizing
// arithmetic (browser-init.js, SizeShell, SizeOpenedWindow,
// SizeShellToWithLimit) run on the declared frame and screen
// (gfx::StealthPopupWindowSize), starting from the window store that a
// maximized main window leaves (gfx::StealthStoredWindowOuterSize: retail
// stores sizemode "maximized" and the restored size, and every new window
// reads it). The expected values are the cells measured on retail Firefox 159
// on Windows 11 build 26100 at the four persona scales (launch a of the
// window-geometry captures, a profile whose main window was maximized): the
// outer window in device pixels, the content of the window in device pixels,
// and the innerWidth x innerHeight the page reads.

#include <cmath>
#include <iterator>

#include "StealthDeclarationGate.h"
#include "Units.h"
#include "gtest/gtest.h"
#include "mozilla/Services.h"
#include "nsCOMPtr.h"
#include "nsIObserverService.h"

using namespace mozilla;

namespace {

// The declared window frame of the four scales, device pixels (the same
// retail captures as TestStealthWindowGeometry.cpp: border, maximized UI, popup
// UI, popup client top).
struct Scale {
  float mScale;
  gfx::StealthWindowFrame mFrame;
  // screen.availWidth x availHeight, CSS pixels: the panel less the taskbar,
  // which is 48 CSS pixels at every scale (60, 72 and 96 device pixels at 1.25,
  // 1.5 and 2). A 1920x1080 panel at 1, 1.25 and 1.5 (CSS screens 1920x1080,
  // 1536x864, 1280x720), a 1600x1200 DEVICE panel at 2 (the CSS screen is
  // 800x600). The fresh profile's attribute depends on it; where the window
  // fits the work area the popup cells do not.
  CSSIntSize mAvail;
};

const Scale kScales[] = {
    {1.0f, {8, 85, 72, 31}, CSSIntSize(1920, 1032)},
    {1.25f, {9, 106, 89, 38}, CSSIntSize(1536, 816)},
    {1.5f, {11, 109, 106, 45}, CSSIntSize(1280, 672)},
    {2.0f, {13, 146, 140, 58}, CSSIntSize(800, 552)},
};

// The sizing input of a scale: the non-client area is the declared margin of a
// window without a custom titlebar, the toolbar is what the popup UI has below
// the client top (the height only).
gfx::StealthPopupSizingInput InputOf(const Scale& aScale,
                                     const CSSIntSize& aSpec) {
  const LayoutDeviceIntMargin margin =
      gfx::StealthDeclaredClientToWindowMargin(aScale.mFrame, false);
  gfx::StealthPopupSizingInput input;
  input.mScale = aScale.mScale;
  input.mAvailCss = aScale.mAvail;
  // The work area in device pixels: at these scales it is the CSS work area
  // times the scale, exactly (the taskbar is 48 CSS pixels at every one).
  input.mAvailDevice = LayoutDeviceIntSize(
      int32_t(std::lround(float(aScale.mAvail.width) * aScale.mScale)),
      int32_t(std::lround(float(aScale.mAvail.height) * aScale.mScale)));
  input.mNonClient =
      LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom());
  input.mToolbar = LayoutDeviceIntSize(
      0, aScale.mFrame.mPopupUi - aScale.mFrame.mPopupClientTop);
  input.mSpec = aSpec;
  return input;
}

// The non-client area of the main window (a custom titlebar has nothing above
// the client area): two borders wide, one border tall.
LayoutDeviceIntSize MainNonClientOf(const Scale& aScale) {
  const LayoutDeviceIntMargin margin =
      gfx::StealthDeclaredClientToWindowMargin(aScale.mFrame, true);
  return LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom());
}

// The size the window store holds at a scale: the main window's outer size, in
// CSS pixels.
CSSIntSize StoredSpecOf(const Scale& aScale) {
  return gfx::StealthStoredWindowOuterSize(
      aScale.mAvail, MainNonClientOf(aScale), aScale.mScale);
}

gfx::StealthPopupAsk AskWidth(int32_t aWidth) {
  gfx::StealthPopupAsk ask;
  ask.mWidth = Some(aWidth);
  return ask;
}

gfx::StealthPopupAsk AskHeight(int32_t aHeight) {
  gfx::StealthPopupAsk ask;
  ask.mHeight = Some(aHeight);
  return ask;
}

gfx::StealthPopupAsk Ask(int32_t aWidth, int32_t aHeight) {
  gfx::StealthPopupAsk ask;
  ask.mWidth = Some(aWidth);
  ask.mHeight = Some(aHeight);
  return ask;
}

LayoutDeviceIntSize InnerOf(const gfx::StealthPopupSizing& aSizing,
                            float aScale) {
  return LayoutDeviceIntSize(
      gfx::StealthCssOfDevice(aSizing.mContent.width, aScale),
      gfx::StealthCssOfDevice(aSizing.mContent.height, aScale));
}

}  // namespace

// browser-init.js:129-135 on the declared work area: the attribute is the
// double min(0.9 * avail, target), read as an integer, and the window is
// maximized only below both targets.
TEST(StealthPopupSizing, TheFreshProfileSizeIsBrowserInitsRule)
{
  const gfx::StealthFreshProfile at100 =
      gfx::StealthFreshProfileSize(CSSIntSize(1920, 1032));
  EXPECT_EQ(at100.mSize, CSSIntSize(1280, 928));
  EXPECT_FALSE(at100.mMaximized);

  // 125%: the width is capped at 1280 and the height is 0.9 * 816 = 734.4.
  const gfx::StealthFreshProfile at125 =
      gfx::StealthFreshProfileSize(CSSIntSize(1536, 816));
  EXPECT_EQ(at125.mSize, CSSIntSize(1280, 734));
  EXPECT_FALSE(at125.mMaximized);

  // 150% and 200%: both attributes are below their targets, the window is
  // maximized.
  const gfx::StealthFreshProfile at150 =
      gfx::StealthFreshProfileSize(CSSIntSize(1280, 672));
  EXPECT_EQ(at150.mSize, CSSIntSize(1152, 604));
  EXPECT_TRUE(at150.mMaximized);
  const gfx::StealthFreshProfile at200 =
      gfx::StealthFreshProfileSize(CSSIntSize(800, 552));
  EXPECT_EQ(at200.mSize, CSSIntSize(720, 496));
  EXPECT_TRUE(at200.mMaximized);

  // A work area that is large in both directions keeps the targets exactly.
  const gfx::StealthFreshProfile large =
      gfx::StealthFreshProfileSize(CSSIntSize(3840, 2100));
  EXPECT_EQ(large.mSize, CSSIntSize(1280, 1040));
  EXPECT_FALSE(large.mMaximized);
}

// The window browser-init sizes is R(NC / scale) added to the attribute, on
// each axis, with the main window's frame (two borders wide, one tall).
TEST(StealthPopupSizing, TheFreshWindowSpecIsTheAttributePlusTheRoundedFrame)
{
  const CSSIntSize want[] = {CSSIntSize(1296, 936), CSSIntSize(1294, 741),
                             CSSIntSize(1167, 611), CSSIntSize(733, 503)};
  for (size_t i = 0; i < std::size(kScales); i++) {
    SCOPED_TRACE(kScales[i].mScale);
    const LayoutDeviceIntSize nonClient = MainNonClientOf(kScales[i]);
    EXPECT_EQ(nonClient, LayoutDeviceIntSize(2 * kScales[i].mFrame.mBorder,
                                             kScales[i].mFrame.mBorder));
    EXPECT_EQ(gfx::StealthFreshPopupSpec(
                  gfx::StealthFreshProfileSize(kScales[i].mAvail).mSize,
                  nonClient, kScales[i].mScale),
              want[i]);
  }
}

// What a maximized main window stores with sizemode "maximized", 500 ms after
// the maximize (AppWindow.cpp WindowResized): its restored size, in outer CSS
// pixels, S = css(R((attr + R(NC / s)) * s) - NC) + R(NC / s). Retail Firefox
// 159 on Windows 11, measured: 1296x936 at scale 1 (1920x1080), 1294x741 at
// 1.25, 1168x611 at 1.5 and 733x504 at 2 (a 1600x1200 device screen). Every
// new window reads it back (AppWindow::GetPersistentValue).
TEST(StealthPopupSizing, TheStoredWindowIsTheMeasuredSizeAtTheFourScales)
{
  EXPECT_EQ(StoredSpecOf(kScales[0]), CSSIntSize(1296, 936));
  EXPECT_EQ(StoredSpecOf(kScales[1]), CSSIntSize(1294, 741));
  EXPECT_EQ(StoredSpecOf(kScales[2]), CSSIntSize(1168, 611));
  EXPECT_EQ(StoredSpecOf(kScales[3]), CSSIntSize(733, 504));
}

// R(d * apd / 60), apd = 60 / scale: what a page reads of a device size.
TEST(StealthPopupSizing, TheCssOfADeviceSizeIsRoundedHalfUp)
{
  EXPECT_EQ(gfx::StealthCssOfDevice(643, 1.25f), 514);
  EXPECT_EQ(gfx::StealthCssOfDevice(597, 1.25f), 478);
  EXPECT_EQ(gfx::StealthCssOfDevice(771, 1.5f), 514);
  EXPECT_EQ(gfx::StealthCssOfDevice(799, 2.0f), 400);  // 399.5 rounds up
  EXPECT_EQ(gfx::StealthCssOfDevice(1000, 2.0f), 500);
}

// window.open('', '', 'width=500,height=400') at each scale, from the stored
// window: retail Firefox 159 on Windows, measured (launch a). The page reads an
// inner size of 500x400 at every scale.
TEST(StealthPopupSizing, AStoredWindowsPopupIsTheMeasuredWindowAtTheFourScales)
{
  struct Cell {
    LayoutDeviceIntSize mWindow;
    LayoutDeviceIntSize mContent;
    LayoutDeviceIntSize mInner;
  };
  const Cell expected[] = {
      // 1920x1080 at 100%: 516x480, inner 500x400.
      {LayoutDeviceIntSize(516, 480), LayoutDeviceIntSize(500, 400),
       LayoutDeviceIntSize(500, 400)},
      // 125%: 643x598, the content is 500 device pixels tall.
      {LayoutDeviceIntSize(643, 598), LayoutDeviceIntSize(625, 500),
       LayoutDeviceIntSize(500, 400)},
      // 150%: 772x717.
      {LayoutDeviceIntSize(772, 717), LayoutDeviceIntSize(750, 600),
       LayoutDeviceIntSize(500, 400)},
      // 200%: 1026x952, the content is 799 device pixels tall (399.5 CSS),
      // inner 500x400.
      {LayoutDeviceIntSize(1026, 952), LayoutDeviceIntSize(1000, 799),
       LayoutDeviceIntSize(500, 400)},
  };
  for (size_t i = 0; i < std::size(kScales); i++) {
    SCOPED_TRACE(kScales[i].mScale);
    const gfx::StealthPopupSizing sizing = gfx::StealthPopupWindowSize(
        InputOf(kScales[i], StoredSpecOf(kScales[i])), Ask(500, 400));
    EXPECT_EQ(sizing.mWindow, expected[i].mWindow);
    EXPECT_EQ(sizing.mContent, expected[i].mContent);
    EXPECT_EQ(InnerOf(sizing, kScales[i].mScale), expected[i].mInner);
  }
}

// The popup_sizes rows of the same capture (retail Firefox 159 on Windows,
// measured, launch a): the inner size the page reads with one axis asked and
// with two other sizes asked, at the four scales.
TEST(StealthPopupSizing, ThePopupSizesAreTheMeasuredInnerSizesAtTheFourScales)
{
  struct Row {
    const char* mName;
    gfx::StealthPopupAsk mAsk;
    LayoutDeviceIntSize mInner[4];
  };
  const Row rows[] = {
      {"width=500",
       AskWidth(500),
       {LayoutDeviceIntSize(500, 856), LayoutDeviceIntSize(500, 662),
        LayoutDeviceIntSize(501, 533), LayoutDeviceIntSize(500, 428)}},
      {"height=400",
       AskHeight(400),
       {LayoutDeviceIntSize(1280, 400), LayoutDeviceIntSize(1280, 401),
        LayoutDeviceIntSize(1153, 400), LayoutDeviceIntSize(720, 400)}},
      {"width=300,height=200",
       Ask(300, 200),
       {LayoutDeviceIntSize(300, 200), LayoutDeviceIntSize(300, 200),
        LayoutDeviceIntSize(300, 200), LayoutDeviceIntSize(300, 200)}},
      {"width=800,height=600",
       Ask(800, 600),
       {LayoutDeviceIntSize(800, 600), LayoutDeviceIntSize(800, 600),
        LayoutDeviceIntSize(800, 594), LayoutDeviceIntSize(787, 476)}},
  };
  for (const Row& row : rows) {
    for (size_t i = 0; i < std::size(kScales); i++) {
      SCOPED_TRACE(row.mName);
      SCOPED_TRACE(kScales[i].mScale);
      const gfx::StealthPopupSizing sizing = gfx::StealthPopupWindowSize(
          InputOf(kScales[i], StoredSpecOf(kScales[i])), row.mAsk);
      EXPECT_EQ(InnerOf(sizing, kScales[i].mScale), row.mInner[i]);
    }
  }
}

// A popup the page gave no size and no position opens maximized, as the store
// of a maximized main window has it: the declared maximized window (the work
// area and a border on each side), and its content is that window less the
// popup's frame (a border on the sides and at the bottom, the popup UI on top).
// Retail Firefox 159 on Windows, measured: window.open('', '', 'popup') reads
// an inner size of 1920x968, 1536x752, 1280x609 and 800x489 and an outer size
// of 1936x1048, 1550x830, 1295x687 and 813x565 CSS pixels.
TEST(StealthPopupSizing, AMaximizedPopupOfNoSizeIsTheMeasuredWindowAtTheFourScales)
{
  const LayoutDeviceIntRect avail[] = {
      LayoutDeviceIntRect(0, 0, 1920, 1032),
      LayoutDeviceIntRect(0, 0, 1920, 1020),
      LayoutDeviceIntRect(0, 0, 1920, 1008),
      LayoutDeviceIntRect(0, 0, 1600, 1104),
  };
  const LayoutDeviceIntSize outer[] = {
      LayoutDeviceIntSize(1936, 1048), LayoutDeviceIntSize(1938, 1038),
      LayoutDeviceIntSize(1942, 1030), LayoutDeviceIntSize(1626, 1130)};
  const CSSIntSize outerCss[] = {CSSIntSize(1936, 1048), CSSIntSize(1550, 830),
                                 CSSIntSize(1295, 687), CSSIntSize(813, 565)};
  const CSSIntSize inner[] = {CSSIntSize(1920, 968), CSSIntSize(1536, 752),
                              CSSIntSize(1280, 609), CSSIntSize(800, 489)};
  for (size_t i = 0; i < std::size(kScales); i++) {
    SCOPED_TRACE(kScales[i].mScale);
    const gfx::StealthWindowFrame& f = kScales[i].mFrame;
    const float scale = kScales[i].mScale;
    EXPECT_TRUE(gfx::StealthPopupOpensMaximized(gfx::StealthPopupRequest()));
    EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(gfx::StealthPopupRequest(), f,
                                                 avail[i], scale),
              outer[i]);
    EXPECT_EQ(CSSIntSize(gfx::StealthCssOfDevice(outer[i].width, scale),
                         gfx::StealthCssOfDevice(outer[i].height, scale)),
              outerCss[i]);
    // The content: the window less a border on both sides, and less the popup
    // UI (which includes the top border) and the bottom border.
    const LayoutDeviceIntSize content(outer[i].width - 2 * f.mBorder,
                                      outer[i].height - f.mPopupUi - f.mBorder);
    EXPECT_EQ(CSSIntSize(gfx::StealthCssOfDevice(content.width, scale),
                         gfx::StealthCssOfDevice(content.height, scale)),
              inner[i]);
  }
}

// A popup with a position and no size is not maximized: it opens normal at the
// stored size S, and the page reads the born window (nothing asked). Retail
// Firefox 159 on Windows, measured, main window maximized with its state
// stored: window.open(url, '', 'left=100,top=100') reads an inner size of
// 1280x856, 1280x662, 1153x533 and 720x428 and an outer size of 1296x936,
// 1294x741, 1168x611 and 733x504 CSS pixels at the four scales (the native
// window is 1296x936, 1618x926, 1752x917 and 1466x1008 device pixels). The
// size is the same for 'left=5000,top=5000'.
TEST(StealthPopupSizing, APopupOfAPositionAndNoSizeIsTheMeasuredStoredWindowAtTheFourScales)
{
  const LayoutDeviceIntSize window[] = {
      LayoutDeviceIntSize(1296, 936), LayoutDeviceIntSize(1618, 926),
      LayoutDeviceIntSize(1752, 917), LayoutDeviceIntSize(1466, 1008)};
  const CSSIntSize outerCss[] = {CSSIntSize(1296, 936), CSSIntSize(1294, 741),
                                 CSSIntSize(1168, 611), CSSIntSize(733, 504)};
  const LayoutDeviceIntSize inner[] = {
      LayoutDeviceIntSize(1280, 856), LayoutDeviceIntSize(1280, 662),
      LayoutDeviceIntSize(1153, 533), LayoutDeviceIntSize(720, 428)};
  for (size_t i = 0; i < std::size(kScales); i++) {
    SCOPED_TRACE(kScales[i].mScale);
    const float scale = kScales[i].mScale;
    EXPECT_EQ(StoredSpecOf(kScales[i]), outerCss[i]);
    const gfx::StealthPopupSizing sizing = gfx::StealthPopupWindowSize(
        InputOf(kScales[i], StoredSpecOf(kScales[i])), gfx::StealthPopupAsk());
    EXPECT_EQ(sizing.mWindow, window[i]);
    EXPECT_EQ(CSSIntSize(gfx::StealthCssOfDevice(sizing.mWindow.width, scale),
                         gfx::StealthCssOfDevice(sizing.mWindow.height, scale)),
              outerCss[i]);
    EXPECT_EQ(InnerOf(sizing, scale), inner[i]);
  }
}

// A popup with a position or a size is not the maximized one: a size or a
// position the page gives restores the window and sizes it from the store.
TEST(StealthPopupSizing, OnlyARequestWithNoSizeAndNoPositionOpensMaximized)
{
  gfx::StealthPopupRequest left;
  left.mLeft = Some(10);
  EXPECT_FALSE(gfx::StealthPopupOpensMaximized(left));
  gfx::StealthPopupRequest top;
  top.mTop = Some(10);
  EXPECT_FALSE(gfx::StealthPopupOpensMaximized(top));
  gfx::StealthPopupRequest width;
  width.mWidth = Some(500);
  EXPECT_FALSE(gfx::StealthPopupOpensMaximized(width));
  gfx::StealthPopupRequest height;
  height.mHeight = Some(400);
  height.mHeightIsInner = true;
  EXPECT_FALSE(gfx::StealthPopupOpensMaximized(height));
}

// Other stored windows: the spec is the stored outer size, in CSS pixels, and
// the window that opens from it is the measured one. 125%, outer height 700 and
// 702 (the width of the stored window is the one the cells need, 1292).
TEST(StealthPopupSizing, AStoredWindowsPopupIsTheMeasuredWindowAtScale125)
{
  const gfx::StealthPopupSizing at700 = gfx::StealthPopupWindowSize(
      InputOf(kScales[1], CSSIntSize(1292, 700)), Ask(500, 400));
  EXPECT_EQ(at700.mWindow, LayoutDeviceIntSize(642, 597));
  EXPECT_EQ(InnerOf(at700, 1.25f), LayoutDeviceIntSize(499, 399));

  const gfx::StealthPopupSizing at702 = gfx::StealthPopupWindowSize(
      InputOf(kScales[1], CSSIntSize(1292, 702)), Ask(500, 400));
  EXPECT_EQ(at702.mWindow, LayoutDeviceIntSize(642, 598));
  EXPECT_EQ(InnerOf(at702, 1.25f), LayoutDeviceIntSize(499, 400));
}

// One axis asked: the window on that axis is R((A + ch) * scale), the other
// axis keeps the window it was born with. ch is the chrome in CSS pixels of the
// asked axis.
TEST(StealthPopupSizing, AskingOneAxisSizesThatAxisAndLeavesTheOther)
{
  const gfx::StealthPopupSizingInput input =
      InputOf(kScales[0], StoredSpecOf(kScales[0]));
  gfx::StealthPopupAsk width;
  width.mWidth = Some(500);
  const gfx::StealthPopupSizing w = gfx::StealthPopupWindowSize(input, width);
  EXPECT_EQ(w.mWindow, LayoutDeviceIntSize(516, 936));  // 500 + 16, born height
  EXPECT_EQ(w.mContent.width, 500);

  gfx::StealthPopupAsk height;
  height.mHeight = Some(400);
  const gfx::StealthPopupSizing h = gfx::StealthPopupWindowSize(input, height);
  EXPECT_EQ(h.mWindow, LayoutDeviceIntSize(1296, 480));  // born width, 400 + 80
  EXPECT_EQ(h.mContent.height, 400);
}

TEST(StealthPopupSizing, AskingNothingLeavesTheBornWindow)
{
  const gfx::StealthPopupSizing sizing = gfx::StealthPopupWindowSize(
      InputOf(kScales[0], StoredSpecOf(kScales[0])), gfx::StealthPopupAsk());
  EXPECT_EQ(sizing.mWindow, LayoutDeviceIntSize(1296, 936));
  EXPECT_EQ(sizing.mContent, LayoutDeviceIntSize(1280, 856));
}

// SizeOpenedWindow: a size the page gave is at least 100 CSS pixels, and the
// window is never larger than the work area.
TEST(StealthPopupSizing, TheAskedSizeIsAtLeast100AndTheWindowAtMostTheWorkArea)
{
  const gfx::StealthPopupSizingInput input =
      InputOf(kScales[0], StoredSpecOf(kScales[0]));
  const gfx::StealthPopupSizing tiny =
      gfx::StealthPopupWindowSize(input, Ask(10, 20));
  EXPECT_EQ(tiny.mContent, LayoutDeviceIntSize(100, 100));
  EXPECT_EQ(tiny.mWindow, LayoutDeviceIntSize(116, 180));

  const gfx::StealthPopupSizing large =
      gfx::StealthPopupWindowSize(input, Ask(5000, 5000));
  EXPECT_EQ(large.mWindow, LayoutDeviceIntSize(1920, 1032));
}

// 175%: apd is 34, not 34.3, so a window is sized at 60 / 34 = 1.7647 and a
// page reads 1600 device pixels as 907 CSS pixels. The cells are the retail
// Firefox 159 popup_sizes of capture r14 (RetailCaptures, branch
// capture/window-geometry-r14-20261220, captures/firefox-159.0/github-runner/
// 2026-12-20-window-geometry-r14/dpr1.75/1600x1200/a/raw.json): a 1600x1200
// device screen, a 1600x1116 work area (907x632 CSS pixels), the frame of
// those cells (border 12, client top 52, popup UI 124), and, per cell, the
// native window and client rect (the content is the client rect less the
// 72 pixels of the popup's toolbar) and the inner size the page reads.
namespace {

const Scale kScale175 = {1.75f, {12, 128, 124, 52}, CSSIntSize(907, 632)};

gfx::StealthPopupSizingInput Input175(const CSSIntSize& aSpec) {
  gfx::StealthPopupSizingInput input = InputOf(kScale175, aSpec);
  input.mAvailDevice = LayoutDeviceIntSize(1600, 1116);
  return input;
}

}  // namespace

// The window browser-init sizes and the store that a maximized main window
// leaves: the attribute is (816, 568) (0.9 x 907, 0.9 x 632), the frame adds
// win(24) = 14 and win(12) = 7 CSS pixels, the window is R(830 x 1.7647) x
// R(575 x 1.7647) = 1465x1015 device pixels and what is stored is that less the
// frame over the scale, plus the frame again: 831x575, which is the size every
// popup of the capture is born with (R(831 x 1.7647) = 1466 wide, R(575 x
// 1.7647) = 1015 tall: the windows of left=100 and height=400 below).
TEST(StealthPopupSizing, TheStoredWindowAtScale175IsTheWindowAPopupIsBornWith)
{
  const LayoutDeviceIntSize nonClient = MainNonClientOf(kScale175);
  EXPECT_EQ(nonClient, LayoutDeviceIntSize(24, 12));
  EXPECT_EQ(gfx::StealthFreshPopupSpec(
                gfx::StealthFreshProfileSize(kScale175.mAvail).mSize,
                nonClient, 1.75f),
            CSSIntSize(830, 575));
  EXPECT_EQ(StoredSpecOf(kScale175), CSSIntSize(831, 575));
  const gfx::StealthPopupSizing born = gfx::StealthPopupWindowSize(
      Input175(StoredSpecOf(kScale175)), gfx::StealthPopupAsk());
  EXPECT_EQ(born.mWindow, LayoutDeviceIntSize(1466, 1015));
  EXPECT_EQ(InnerOf(born, 1.75f), LayoutDeviceIntSize(817, 498));
}

TEST(StealthPopupSizing, ThePopupSizesAtScale175AreTheWindowsOfCaptureR14)
{
  struct Row {
    const char* mName;
    gfx::StealthPopupAsk mAsk;
    LayoutDeviceIntSize mWindow;   // native window_rect size
    LayoutDeviceIntSize mContent;  // native client_rect less the toolbar
    LayoutDeviceIntSize mInner;    // innerWidth x innerHeight
    // The window as SizeOpenedWindow clamps it (nsWindowWatcher.cpp:2299-2314
    // and 2467-2489). Not a retail reading: no capture of r14 holds it, the
    // column is those two Gecko formulas worked on the captured device sizes.
    LayoutDeviceIntSize mWindowCss;
  };
  const Row rows[] = {
      {"width=500,height=400", Ask(500, 400), LayoutDeviceIntSize(906, 842),
       LayoutDeviceIntSize(882, 706), LayoutDeviceIntSize(500, 400),
       LayoutDeviceIntSize(514, 477)},
      {"width=300,height=200", Ask(300, 200), LayoutDeviceIntSize(553, 489),
       LayoutDeviceIntSize(529, 353), LayoutDeviceIntSize(300, 200),
       LayoutDeviceIntSize(314, 277)},
      {"width=500", AskWidth(500), LayoutDeviceIntSize(907, 1015),
       LayoutDeviceIntSize(883, 879), LayoutDeviceIntSize(500, 498),
       LayoutDeviceIntSize(514, 575)},
      {"height=400", AskHeight(400), LayoutDeviceIntSize(1466, 842),
       LayoutDeviceIntSize(1442, 706), LayoutDeviceIntSize(817, 400),
       LayoutDeviceIntSize(831, 477)},
      // The window is 600 + 77 more than the 637.7 CSS pixels of the work
      // area over the nominal scale (not the 632 a page reads): the content
      // is cut to 560 and the window is 1124 tall; the position sees 677.
      {"width=800,height=600", Ask(800, 600), LayoutDeviceIntSize(1436, 1124),
       LayoutDeviceIntSize(1412, 988), LayoutDeviceIntSize(800, 560),
       LayoutDeviceIntSize(814, 677)},
  };
  for (const Row& row : rows) {
    SCOPED_TRACE(row.mName);
    const gfx::StealthPopupSizing sizing = gfx::StealthPopupWindowSize(
        Input175(StoredSpecOf(kScale175)), row.mAsk);
    EXPECT_EQ(sizing.mWindow, row.mWindow);
    EXPECT_EQ(sizing.mContent, row.mContent);
    EXPECT_EQ(InnerOf(sizing, 1.75f), row.mInner);
    EXPECT_EQ(LayoutDeviceIntSize(sizing.mWindowCss.width,
                                  sizing.mWindowCss.height),
              row.mWindowCss);
  }
}

// 225%: apd is 27 (60 / 2.25 = 26.7), a window is sized at 60 / 27 = 2.2222.
// No retail capture has this scale yet: the expected values are Gecko's
// formulas worked by hand (AppWindow.cpp:1272-1273, :1954, :379-383;
// nsWindowWatcher.cpp:2299-2314, :2467-2489), for the 2880x1620 device screen
// whose work area is 2880x1560 device pixels (1296x702 CSS pixels: 2880 x 27 /
// 60, 1560 x 27 / 60 = 702): the attribute is (1166, 631), the main frame of
// (34, 17) device pixels is win = 15 and 8 CSS pixels, so the spec is
// (1181, 639); the window is R(1181 x 2.2222) x R(639 x 2.2222) = 2624x1420;
// the stored size is win(2624 - 34) + 15 = 1166 + 15 and win(1420 - 17) + 8 =
// 631 + 8: 1181x639 again at this scale. The frame {17, 1, 180, 75} is not a
// retail capture either: it is `_frame(2.25)` of the core (invisible_core
// constants.py:148-153), built from the core's window-frame functions.
TEST(StealthPopupSizing, TheStoredWindowAtScale225IsTheFormulasValue)
{
  const Scale scale = {2.25f, {17, 1, 180, 75}, CSSIntSize(1296, 702)};
  const LayoutDeviceIntSize nonClient = MainNonClientOf(scale);
  EXPECT_EQ(nonClient, LayoutDeviceIntSize(34, 17));
  EXPECT_EQ(gfx::StealthFreshPopupSpec(
                gfx::StealthFreshProfileSize(scale.mAvail).mSize, nonClient,
                2.25f),
            CSSIntSize(1181, 639));
  EXPECT_EQ(StoredSpecOf(scale), CSSIntSize(1181, 639));
}

// What is declared about a window lasts as long as its browsing context. No
// context has the id used here, so the sweep that follows a discarded context
// drops it.
TEST(StealthPopupSizing, WhatIsKeptForAContextEndsWithTheContext)
{
  const uint64_t id = uint64_t(1) << 52;
  gfx::StealthDeclaredPopup popup;
  popup.mPosition = Some(LayoutDeviceIntPoint(30, 40));
  popup.mRestored = true;
  gfx::StealthKeepPopup(id, popup);
  EXPECT_EQ(gfx::StealthPopupOfContext(id).mPosition,
            Some(LayoutDeviceIntPoint(30, 40)));
  EXPECT_TRUE(gfx::StealthPopupOfContext(id).mRestored);

  nsCOMPtr<nsIObserverService> observers = services::GetObserverService();
  ASSERT_TRUE(observers);
  observers->NotifyObservers(nullptr, "browsing-context-discarded", nullptr);
  EXPECT_TRUE(gfx::StealthPopupOfContext(id).mPosition.isNothing());
  EXPECT_FALSE(gfx::StealthPopupOfContext(id).mRestored);
}
