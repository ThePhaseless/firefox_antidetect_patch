/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared window: its outer rect, client offset and chrome offset, and the
// request that a declared-space moveTo/resizeTo stands for. Pure functions of
// the window arithmetic (gfx/thebes/StealthWindowArithmetic), fed the DECLARED values of the
// window frame as inputs, with the retail measurements of Firefox 159.0 on
// Windows 11 build 26100 as expected values (RetailCaptures,
// WINDOW_GEOMETRY_POPUP_FRAME.csv and WINDOW_GEOMETRY_FRAME_EARLY.csv, run
// 2026-11-27-window-geometry-r5, r6 and r7 read the same).

#include <cmath>
#include <iterator>

#include "StealthDeclarationGate.h"
#include "StealthTestWholeDeclaration.h"
#include "Units.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/widget/InitData.h"
#include "nsCOMPtr.h"
#include "nsTArray.h"
#include "nsIWidget.h"

using namespace mozilla;

namespace {

const char* const kPrefs[] = {
    "zoom.stealth.fpp.hw_seed",           "zoom.stealth.screen.frame_border",
    "zoom.stealth.screen.maximized_ui",   "zoom.stealth.screen.popup_ui",
    "zoom.stealth.screen.normal_ui",      "zoom.stealth.screen.compact_ui",
    "zoom.stealth.screen.popup_client_top", "zoom.stealth.screen.min_track_width",
    "zoom.stealth.screen.min_track_height",
};

}  // namespace

// The engine off is stock Firefox: nothing is declared, Mozilla's DimensionInfo
// goes out as it is.
TEST(StealthWindowGeometry, TheEngineOffDeclaresNothing)
{
  auto restore = MakeScopeExit([] {
    for (const char* pref : kPrefs) {
      Preferences::ClearUser(pref);
    }
  });
  for (const char* pref : kPrefs) {
    Preferences::ClearUser(pref);
  }
  gfx::StealthDeclaredWindowState state;
  state.mRealOuter = LayoutDeviceIntSize(1280, 1024);
  EXPECT_TRUE(gfx::StealthDeclaredWindowDimensionsNow(state).isNothing());
}

// An out-of-process iframe that starts before the parent sent its dimensions
// has a real outer size of 0x0, and inner 0x0 with it. Retail answers 0x0 for
// outerWidth/outerHeight there; the declared window (1936x1048) only stands in
// for a real window that has a size. Before this the declaration was put over
// the 0x0, and a page read outer 1936x1048 around inner 0x0.
TEST(StealthWindowGeometry, ARealZeroOuterSizeStaysZero)
{
  EXPECT_FALSE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(0, 0)));
}

TEST(StealthWindowGeometry, AnyOtherRealOuterSizeIsStillDeclared)
{
  // The states outside the zero one are unchanged: the declaration replaces
  // the real size, whatever it is (a headless widget, a popup, a main window).
  EXPECT_TRUE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(1280, 1024)));
  EXPECT_TRUE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(500, 400)));
  EXPECT_TRUE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(1, 1)));
  EXPECT_TRUE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(0, 600)));
  EXPECT_TRUE(gfx::StealthOuterSizeIsDeclared(LayoutDeviceIntSize(800, 0)));
}

namespace {

// The window frame that retail Firefox 159.0 on Windows 11 build 26100 shows at
// the four persona scales, in device pixels: WINDOW_GEOMETRY_POPUP_FRAME.csv of
// the RetailCaptures repo, run 2026-11-27-window-geometry-r5 (r6 and r7 read
// the same). The border is the popup's left offset in the client origin, the
// client top is client_top_offset, the popup UI is content_top_minus_window_top
// and the maximized UI is the parent's mozInnerScreenY of the maximized frame
// rows (iframes_max) times the scale.
struct RetailFrame {
  double mScale;
  int32_t mBorder;
  int32_t mMaximizedUi;
  int32_t mPopupUi;
  int32_t mClientTop;
};

const RetailFrame kRetailFrames[] = {
    {1.0, 8, 85, 72, 31},
    {1.25, 9, 106, 89, 38},
    {1.5, 11, 109, 106, 45},
    {2.0, 13, 146, 140, 58},
};

gfx::StealthWindowFrame FrameOf(const RetailFrame& aRetail) {
  // A popup opened without left/top is at (4, 4) device px at every scale
  // (the popup rows: window_left, window_top): Firefox's markup position, in
  // the engine and not in the frame.
  return gfx::StealthWindowFrame{aRetail.mBorder, aRetail.mMaximizedUi,
                                 aRetail.mPopupUi, aRetail.mClientTop};
}

}  // namespace

// A GTK window under the declared frame has no non-client border: the real
// window goes to the declared client origin (StealthRealWindowOrigin), which
// is the declared outer top-left plus the declared margin, (0, 0) for the
// maximized window. At the 4 retail scales.
TEST(StealthWindowGeometry, TheFramelessRealWindowGoesToTheDeclaredInnerOrigin)
{
  for (const RetailFrame& retail : kRetailFrames) {
    SCOPED_TRACE(retail.mScale);
    const gfx::StealthWindowFrame frame = FrameOf(retail);
    const auto inner = [](const LayoutDeviceIntPoint& aOuter,
                          const LayoutDeviceIntMargin& aMargin) {
      return aOuter + LayoutDeviceIntPoint(aMargin.left, aMargin.top);
    };
    const LayoutDeviceIntPoint maximized =
        gfx::StealthMaximizedWindowTopLeft(frame);
    EXPECT_EQ(inner(maximized,
                    gfx::StealthDeclaredMaximizedClientToWindowMargin(frame,
                                                                      true)),
              gfx::StealthDeclaredClientOrigin(frame, Nothing(), false));
    EXPECT_EQ(gfx::StealthDeclaredClientOrigin(frame, Nothing(), false),
              LayoutDeviceIntPoint(0, 0));
    const LayoutDeviceIntPoint popup(100, 80);
    EXPECT_EQ(
        inner(popup, gfx::StealthDeclaredClientToWindowMargin(frame, false)),
        gfx::StealthDeclaredClientOrigin(frame, Some(popup), false));
    EXPECT_EQ(inner(maximized,
                    gfx::StealthDeclaredMaximizedClientToWindowMargin(frame,
                                                                      false)),
              gfx::StealthDeclaredClientOrigin(frame, Some(maximized), false));
  }
}

// The declared client origin of the top-level window, at the 4 scales: (0, 0)
// for the maximized window, the popup's position plus (border, client top) for
// a popup, (0, 0) in fullscreen. Expected: client_origin_x/y of the popup rows
// of the capture named above, (12, 35), (13, 42), (15, 49), (17, 62) for the
// popup at (4, 4) and (108, 111) at scale 1 for the popup at (100, 80).
TEST(StealthWindowGeometry, TheDeclaredClientOriginIsTheWindowsClientAreaTopLeft)
{
  const LayoutDeviceIntPoint expectedAtDefault[] = {
      LayoutDeviceIntPoint(12, 35), LayoutDeviceIntPoint(13, 42),
      LayoutDeviceIntPoint(15, 49), LayoutDeviceIntPoint(17, 62)};
  for (size_t i = 0; i < std::size(kRetailFrames); i++) {
    SCOPED_TRACE(kRetailFrames[i].mScale);
    const gfx::StealthWindowFrame frame = FrameOf(kRetailFrames[i]);
    EXPECT_EQ(gfx::StealthDeclaredClientOrigin(frame, Nothing(), false),
              LayoutDeviceIntPoint(0, 0));
    EXPECT_EQ(gfx::StealthDeclaredClientOrigin(
                  frame, Some(LayoutDeviceIntPoint(4, 4)), false),
              expectedAtDefault[i]);
    // Fullscreen, main or popup: the content is the screen.
    EXPECT_EQ(gfx::StealthDeclaredClientOrigin(frame, Nothing(), true),
              LayoutDeviceIntPoint(0, 0));
    EXPECT_EQ(gfx::StealthDeclaredClientOrigin(
                  frame, Some(LayoutDeviceIntPoint(100, 80)), true),
              LayoutDeviceIntPoint(0, 0));
  }
  EXPECT_EQ(gfx::StealthDeclaredClientOrigin(
                FrameOf(kRetailFrames[0]),
                Some(LayoutDeviceIntPoint(100, 80)), false),
            LayoutDeviceIntPoint(108, 111));
}

// The declared content origin D, at the 4 scales, from the same capture: the
// maximized window (0, maximized UI) is the parent's mozInnerScreenY of the
// maximized rows times the scale (85, 84.8 * 1.25, 72.667 * 1.5, 73 * 2); a
// popup at (4, 4) has its content at (border + 4, popup UI + 4), the
// mozInnerScreen of the popup rows times the scale (12/76, 13/93, 15/110,
// 17/144). The chrome offset T = D - client origin is 0 + maximized UI for the
// main window, and the toolbar part of a popup, 41/51/61/82.
TEST(StealthWindowGeometry, TheDeclaredChromeOffsetIsTheContentOriginMinusTheClientOrigin)
{
  const LayoutDeviceIntPoint popupContent[] = {
      LayoutDeviceIntPoint(12, 76), LayoutDeviceIntPoint(13, 93),
      LayoutDeviceIntPoint(15, 110), LayoutDeviceIntPoint(17, 144)};
  const int32_t popupChromeY[] = {41, 51, 61, 82};
  for (size_t i = 0; i < std::size(kRetailFrames); i++) {
    SCOPED_TRACE(kRetailFrames[i].mScale);
    const gfx::StealthWindowFrame frame = FrameOf(kRetailFrames[i]);
    const Maybe<LayoutDeviceIntPoint> popup = Some(LayoutDeviceIntPoint(4, 4));
    EXPECT_EQ(gfx::StealthDeclaredContentOrigin(frame, Nothing(), false),
              LayoutDeviceIntPoint(0, kRetailFrames[i].mMaximizedUi));
    EXPECT_EQ(gfx::StealthDeclaredContentOrigin(frame, popup, false),
              popupContent[i]);
    EXPECT_EQ(gfx::StealthDeclaredContentOrigin(frame, popup, false) -
                  gfx::StealthDeclaredClientOrigin(frame, popup, false),
              LayoutDeviceIntPoint(0, popupChromeY[i]));
    EXPECT_EQ(gfx::StealthDeclaredContentOrigin(frame, Nothing(), false) -
                  gfx::StealthDeclaredClientOrigin(frame, Nothing(), false),
              LayoutDeviceIntPoint(0, kRetailFrames[i].mMaximizedUi));
    // In fullscreen D is the client origin: nothing above the content.
    EXPECT_EQ(gfx::StealthDeclaredContentOrigin(frame, Nothing(), true) -
                  gfx::StealthDeclaredClientOrigin(frame, Nothing(), true),
              LayoutDeviceIntPoint(0, 0));
  }
}

namespace {

// What a page reads from a declared outer rect: Firefox's own conversion, the
// device value over the window's scale, rounded (nsGlobalWindowOuter's
// RoundedToInt(windowPos / scale) and RoundedToInt(outer / scale)).
int32_t Css(int32_t aDevice, float aScale) {
  return int32_t(floorf(float(aDevice) / aScale + 0.5f));
}

// One persona scale: the declared maximized window (the work area plus a border
// on each side) and the popup the retail captures opened at that scale. Every
// number is a row of WINDOW_GEOMETRY_POPUP_FRAME.csv, run
// 2026-11-27-window-geometry-r5, launch a:
//   - mMaximized: the iframes_max rows, outerWidth/outerHeight (CSS) times the
//     scale and screenX/screenY; the work area is the device screen minus the
//     taskbar (1920x1080 at 1, 1.25 and 1.5; 1600x1200 at 2, a taskbar of 96).
//   - mInner: the popup's inner size, innerWidth x innerHeight (500x400 CSS)
//     times the scale, and 799 high at scale 2: retail rounds the chrome height
//     to whole CSS pixels, and window_h 952 minus the popup UI 140 and the
//     border 13 leaves 799 device pixels.
//   - mDefaultPopup and mExplicitPopup: window_left/window_top and
//     window_w/window_h of the popup rows `popup` (no left/top) and `popup_pos`
//     (left=100,top=80), and the client_origin_x/y of each.
struct RetailScale {
  float mScale;
  gfx::StealthWindowFrame mFrame;
  LayoutDeviceIntRect mMaximized;
  LayoutDeviceIntSize mInner;
  LayoutDeviceIntRect mDefaultPopup;
  LayoutDeviceIntPoint mDefaultClientOrigin;
  LayoutDeviceIntRect mExplicitPopup;
  LayoutDeviceIntPoint mExplicitClientOrigin;
};

const RetailScale kRetail[] = {
    {1.0f,
     {8, 85, 72, 31, 0, 0, 85, 73},
     LayoutDeviceIntRect(-8, -8, 1936, 1048),
     LayoutDeviceIntSize(500, 400),
     LayoutDeviceIntRect(4, 4, 516, 480),
     LayoutDeviceIntPoint(12, 35),
     LayoutDeviceIntRect(100, 80, 516, 480),
     LayoutDeviceIntPoint(108, 111)},
    {1.25f,
     {9, 106, 89, 38, 0, 0, 106, 91},
     LayoutDeviceIntRect(-9, -9, 1938, 1038),
     LayoutDeviceIntSize(625, 500),
     LayoutDeviceIntRect(4, 4, 643, 598),
     LayoutDeviceIntPoint(13, 42),
     LayoutDeviceIntRect(125, 100, 643, 598),
     LayoutDeviceIntPoint(134, 138)},
    {1.5f,
     {11, 109, 106, 45, 0, 0, 127, 109},
     LayoutDeviceIntRect(-11, -11, 1942, 1030),
     LayoutDeviceIntSize(750, 600),
     LayoutDeviceIntRect(4, 4, 772, 717),
     LayoutDeviceIntPoint(15, 49),
     LayoutDeviceIntRect(150, 120, 772, 717),
     LayoutDeviceIntPoint(161, 165)},
    {2.0f,
     {13, 146, 140, 58, 0, 0, 170, 146},
     LayoutDeviceIntRect(-13, -13, 1626, 1130),
     LayoutDeviceIntSize(1000, 799),
     LayoutDeviceIntRect(4, 4, 1026, 952),
     LayoutDeviceIntPoint(17, 62),
     LayoutDeviceIntRect(200, 152, 1026, 952),
     LayoutDeviceIntPoint(213, 210)},
};

// The retail readings of the maximized window, CSS px: outerWidth/outerHeight
// and screenX/screenY of the iframes_max rows, and the parent's
// mozInnerScreenY of the same rows (what the declared chrome offset reads).
struct MaximizedReading {
  int32_t mOuterWidth;
  int32_t mOuterHeight;
  int32_t mScreen;
  float mInnerScreenY;
};

const MaximizedReading kMaximizedReading[] = {
    {1936, 1048, -8, 85.0f},
    {1550, 830, -7, 84.80000305175781f},
    {1295, 687, -7, 72.66666412353516f},
    {813, 565, -6, 73.0f},
};

// The device screen of the runs: 1920x1080, and 1600x1200 at scale 2.
const LayoutDeviceIntSize kScreenDevice[] = {
    LayoutDeviceIntSize(1920, 1080), LayoutDeviceIntSize(1920, 1080),
    LayoutDeviceIntSize(1920, 1080), LayoutDeviceIntSize(1600, 1200)};

gfx::StealthDeclaredWindowState Sized(const LayoutDeviceIntSize& aInner) {
  gfx::StealthDeclaredWindowState state;
  state.mTopInner = aInner;
  // Any real outer size but 0x0: the declaration does not read its value.
  state.mRealOuter = LayoutDeviceIntSize(1280, 1024);
  return state;
}

gfx::StealthDeclaredDimensions Declared(const RetailScale& aRetail,
                                        const gfx::StealthDeclaredWindowState& aState,
                                        size_t aIndex) {
  return gfx::StealthDeclaredWindowDimensions(
      aRetail.mFrame, aRetail.mMaximized, kScreenDevice[aIndex], aState);
}

// The window origin W the content process computes from a DimensionInfo:
// PuppetWidget::GetWindowPosition, the outer rect's origin plus the client
// offset.
LayoutDeviceIntPoint WindowOrigin(const gfx::StealthDeclaredDimensions& aDim) {
  return aDim.mRect.TopLeft() + aDim.mClientOffset;
}

}  // namespace

// The declared position of a popup at birth (gfx::StealthDeclaredPopupPosition).
// The expected values are retail Firefox 159 on Windows, round 5
// (RetailCaptures captures/WINDOW_GEOMETRY_POPUP_FRAME.csv, run 45952171443):
// window.open('', '', 'width=500,height=400') opened from the maximized window,
// with and without left=100,top=80. The declared inputs are written out, never
// recomputed: the frame (border, popup UI), the work area, the scale, and the
// maximized opener's declared position (-border, -border).
//
// A second unpositioned popup staggers to (26, 26) at scale 1 by the source
// (AppWindow.cpp:1347); no retail run has measured it, so that case has no
// expected value here. The test is added from capture round 8.
namespace {

struct PopupCase {
  float mScale;
  int32_t mBorder;
  int32_t mPopupUi;
  int32_t mClientTop;          // window top to client top, border included
  LayoutDeviceIntRect mAvail;  // the declared work area
  int32_t mLeft;               // left=100 in device px at this scale
  int32_t mTop;                // top=80 in device px at this scale
  LayoutDeviceIntPoint mUnpositioned;  // measured window_left, window_top
  LayoutDeviceIntPoint mPositioned;    // measured window_left, window_top
};

const PopupCase kPopupCases[] = {
    {1.0f, 8, 72, 31, LayoutDeviceIntRect(0, 0, 1920, 1032), 100, 80,
     LayoutDeviceIntPoint(4, 4), LayoutDeviceIntPoint(100, 80)},
    {1.25f, 9, 89, 38, LayoutDeviceIntRect(0, 0, 1920, 1020), 125, 100,
     LayoutDeviceIntPoint(4, 4), LayoutDeviceIntPoint(125, 100)},
    {1.5f, 11, 106, 45, LayoutDeviceIntRect(0, 0, 1920, 1008), 150, 120,
     LayoutDeviceIntPoint(4, 4), LayoutDeviceIntPoint(150, 120)},
    // At 2x the 952-device-pixel window (476 CSS) does not fit under the work area's
    // top edge: 160 + 952 > 1104, so the top is 1104 - 952 = 152.
    {2.0f, 13, 140, 58, LayoutDeviceIntRect(0, 0, 1600, 1104), 200, 160,
     LayoutDeviceIntPoint(4, 4), LayoutDeviceIntPoint(200, 152)},
};

gfx::StealthWindowFrame FrameOf(const PopupCase& aCase) {
  // maximized_ui is not read by the popup rule.
  return gfx::StealthWindowFrame{aCase.mBorder, 1, aCase.mPopupUi,
                                 aCase.mClientTop};
}

}  // namespace

// The maximized main window, at the 4 scales: the rect is the declared
// maximized window, the client offset is the border on both axes (W = (0, 0),
// the client area starts at the screen corner), the chrome offset is the
// maximized UI. A page reads outerWidth/outerHeight and screenX/screenY of the
// retail rows, and mozInnerScreenY = (W + chrome offset) / scale.
TEST(StealthWindowGeometry, TheMaximizedWindowIsDeclaredAtTheFourScales)
{
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    const MaximizedReading& want = kMaximizedReading[i];
    SCOPED_TRACE(r.mScale);
    const gfx::StealthDeclaredDimensions d =
        Declared(r, Sized(LayoutDeviceIntSize(1280, 800)), i);
    EXPECT_EQ(d.mRect, r.mMaximized);
    EXPECT_EQ(d.mClientOffset,
              LayoutDeviceIntPoint(r.mFrame.mBorder, r.mFrame.mBorder));
    EXPECT_EQ(d.mChromeOffset, LayoutDeviceIntPoint(0, r.mFrame.mMaximizedUi));
    EXPECT_EQ(WindowOrigin(d), LayoutDeviceIntPoint(0, 0));
    EXPECT_EQ(Css(d.mRect.width, r.mScale), want.mOuterWidth);
    EXPECT_EQ(Css(d.mRect.height, r.mScale), want.mOuterHeight);
    EXPECT_EQ(Css(d.mRect.x, r.mScale), want.mScreen);
    EXPECT_EQ(Css(d.mRect.y, r.mScale), want.mScreen);
    EXPECT_FLOAT_EQ(float((WindowOrigin(d) + d.mChromeOffset).y) / r.mScale,
                    want.mInnerScreenY);
  }
}

// The popup, at the 4 scales, opened without left/top and with left=100,top=80:
// the rect is the declared position and the top's inner size plus the frame
// (2 border, popup UI + border), W is the retail client origin, the chrome
// offset is the toolbar part of the popup (popup UI - client top).
TEST(StealthWindowGeometry, ThePopupIsDeclaredAtTheFourScales)
{
  const int32_t toolbar[] = {41, 51, 61, 82};
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    SCOPED_TRACE(r.mScale);
    gfx::StealthDeclaredWindowState state = Sized(r.mInner);
    state.mPopup = true;

    // No position declared yet: the declared default stands in.
    const gfx::StealthDeclaredDimensions byDefault = Declared(r, state, i);
    EXPECT_EQ(byDefault.mRect, r.mDefaultPopup);
    EXPECT_EQ(WindowOrigin(byDefault), r.mDefaultClientOrigin);
    EXPECT_EQ(byDefault.mClientOffset,
              LayoutDeviceIntPoint(r.mFrame.mBorder, r.mFrame.mPopupClientTop));
    EXPECT_EQ(byDefault.mChromeOffset, LayoutDeviceIntPoint(0, toolbar[i]));

    // The same position declared.
    state.mPopupPosition = Some(LayoutDeviceIntPoint(4, 4));
    EXPECT_EQ(Declared(r, state, i).mRect, r.mDefaultPopup);

    // left=100,top=80: the declared position is round(100 s), round(80 s),
    // clamped into the work area (152 at scale 2).
    state.mPopupPosition = Some(r.mExplicitPopup.TopLeft());
    const gfx::StealthDeclaredDimensions explicitPos = Declared(r, state, i);
    EXPECT_EQ(explicitPos.mRect, r.mExplicitPopup);
    EXPECT_EQ(WindowOrigin(explicitPos), r.mExplicitClientOrigin);
    EXPECT_EQ(explicitPos.mChromeOffset, LayoutDeviceIntPoint(0, toolbar[i]));
  }
  // What the page reads at scale 1.25 for the default popup: the retail row
  // says outerWidth 514, outerHeight 478, screenX/screenY 3.
  gfx::StealthDeclaredWindowState at125 = Sized(kRetail[1].mInner);
  at125.mPopup = true;
  const gfx::StealthDeclaredDimensions d = Declared(kRetail[1], at125, 1);
  EXPECT_EQ(Css(d.mRect.width, 1.25f), 514);
  EXPECT_EQ(Css(d.mRect.height, 1.25f), 478);
  EXPECT_EQ(Css(d.mRect.x, 1.25f), 3);
  EXPECT_EQ(Css(d.mRect.y, 1.25f), 3);
}

// Fullscreen, main window or popup: the window is the declared screen at the
// origin and the content is the screen, so both offsets are 0. (No retail row:
// the fullscreen reading is the declared screen itself, round 8 of the
// captures measures it.)
TEST(StealthWindowGeometry, FullscreenIsTheDeclaredScreen)
{
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    SCOPED_TRACE(r.mScale);
    for (const bool popup : {false, true}) {
      gfx::StealthDeclaredWindowState state = Sized(r.mInner);
      state.mPopup = popup;
      state.mPopupPosition = Some(LayoutDeviceIntPoint(100, 80));
      state.mFullscreen = true;
      const gfx::StealthDeclaredDimensions d = Declared(r, state, i);
      EXPECT_EQ(d.mRect, LayoutDeviceIntRect(LayoutDeviceIntPoint(0, 0),
                                             kScreenDevice[i]));
      EXPECT_EQ(d.mClientOffset, LayoutDeviceIntPoint(0, 0));
      EXPECT_EQ(d.mChromeOffset, LayoutDeviceIntPoint(0, 0));
    }
  }
}

// Fullscreen at 175% of a 1600x1200 screen: the window is the declared device
// screen, 1600x1200 (RetailCaptures r14 dpr1.75/1600x1200/a, fullscreen_max_in:
// window_rect [0, 0, 1600, 1200]; the page reads 907x680). This is the function
// StealthDeclaredWindowDimensionsNow hands the declared screen to
// (StealthDeclaredScreenValues.cpp, StealthDeclaredScreenDeviceRect()->Size()).
// The old Now passed it the CSS screen times the nominal scale, 907 x 1.75 =
// 1587 and 680 x 1.75 = 1190, so a window declared 1587x1190. This function
// itself was not wrong and its signature is the same on the old code, so this
// test holds the contract Now now feeds (a device screen, never CSS x scale)
// and does not fail on the old code. The two tests at the end of this file
// read Now on the whole declaration (Gate StealthAssertDeclarationsComplete).
// The 1587x1190 is not reachable through Now on the old code: its gate asks
// the CSS screen times the nominal scale to be the work area (907 x 1.75 is
// 1587, not 1600) and refuses that declaration, so the 175% test stops there
// (run 50696491381, crash in StealthAssertDeclarationsComplete); the 150% test
// is red on the old code by the value of the rect (2561).
// The frame is the one of the 175% stagger cell (r14 a); the maximized rect is
// not read in fullscreen.
TEST(StealthWindowGeometry, FullscreenAt175IsTheDeclaredDeviceScreenNot1587x1190)
{
  const gfx::StealthWindowFrame frame{12, 1, 124, 52};
  const LayoutDeviceIntRect maximized(-12, -12, 1624, 1140);
  gfx::StealthDeclaredWindowState state;
  state.mFullscreen = true;
  state.mTopInner = LayoutDeviceIntSize(1600, 1200);
  state.mRealOuter = LayoutDeviceIntSize(1280, 1024);
  const gfx::StealthDeclaredDimensions d = gfx::StealthDeclaredWindowDimensions(
      frame, maximized, LayoutDeviceIntSize(1600, 1200), state);
  EXPECT_EQ(d.mRect, LayoutDeviceIntRect(0, 0, 1600, 1200));
  EXPECT_EQ(d.mClientOffset, LayoutDeviceIntPoint(0, 0));
  EXPECT_EQ(d.mChromeOffset, LayoutDeviceIntPoint(0, 0));
}

// An out-of-process frame: the rect and the client offset are the top's, and
// the chrome offset is 0 (BrowserChild asserts it): before its first matrix
// the frame reads the declared client origin, retail's round 7 value.
TEST(StealthWindowGeometry, ABridgedFrameHasNoChromeOffset)
{
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    SCOPED_TRACE(r.mScale);
    gfx::StealthDeclaredWindowState top = Sized(r.mInner);
    gfx::StealthDeclaredWindowState frame = top;
    frame.mBridged = true;
    EXPECT_EQ(Declared(r, frame, i).mRect, Declared(r, top, i).mRect);
    EXPECT_EQ(Declared(r, frame, i).mClientOffset,
              Declared(r, top, i).mClientOffset);
    EXPECT_EQ(Declared(r, frame, i).mChromeOffset, LayoutDeviceIntPoint());
    // The frame before its first matrix: W + Translation(0) is the client
    // origin of the retail rows: (0, 0) maximized, the popup's client_origin.
    EXPECT_EQ(WindowOrigin(Declared(r, frame, i)), LayoutDeviceIntPoint(0, 0));
    top.mPopup = frame.mPopup = true;
    EXPECT_EQ(WindowOrigin(Declared(r, frame, i)), r.mDefaultClientOrigin);
    EXPECT_EQ(Declared(r, frame, i).mChromeOffset, LayoutDeviceIntPoint());
    EXPECT_NE(Declared(r, top, i).mChromeOffset, LayoutDeviceIntPoint());
  }
}

// f(0x0) = 0x0: a window that has no size yet is declared empty, in every
// state, as on retail before the first layout; any other real size is replaced
// by the declaration.
TEST(StealthWindowGeometry, AWindowWithNoSizeYetStaysEmpty)
{
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    SCOPED_TRACE(r.mScale);
    for (const bool popup : {false, true}) {
      for (const bool fullscreen : {false, true}) {
        for (const bool bridged : {false, true}) {
          gfx::StealthDeclaredWindowState state = Sized(r.mInner);
          state.mPopup = popup;
          state.mFullscreen = fullscreen;
          state.mBridged = bridged;
          state.mRealOuter = LayoutDeviceIntSize(0, 0);
          const gfx::StealthDeclaredDimensions d = Declared(r, state, i);
          EXPECT_EQ(d.mRect, LayoutDeviceIntRect());
          EXPECT_EQ(d.mClientOffset, LayoutDeviceIntPoint());
          EXPECT_EQ(d.mChromeOffset, LayoutDeviceIntPoint());
          // One real side of the size is enough.
          state.mRealOuter = LayoutDeviceIntSize(0, 600);
          EXPECT_NE(Declared(r, state, i).mRect, LayoutDeviceIntRect());
          state.mRealOuter = LayoutDeviceIntSize(800, 0);
          EXPECT_NE(Declared(r, state, i).mRect, LayoutDeviceIntRect());
        }
      }
    }
  }
}

// Idempotence: the declaration is the same whether it is asked about the real
// window or about the declared one (the bridged path alternates between the
// real rect and the embedder's declared one). Nothing of the real rect but its
// emptiness is read, so the output fed back as the real outer size changes
// nothing, and so does any other real size.
TEST(StealthWindowGeometry, TheDeclarationDoesNotDependOnTheRealRect)
{
  for (size_t i = 0; i < std::size(kRetail); i++) {
    const RetailScale& r = kRetail[i];
    SCOPED_TRACE(r.mScale);
    for (const bool popup : {false, true}) {
      gfx::StealthDeclaredWindowState real = Sized(r.mInner);
      real.mPopup = popup;
      real.mPopupPosition = Some(LayoutDeviceIntPoint(100, 80));
      real.mRealOuter = LayoutDeviceIntSize(1317, 911);  // some host's window
      const gfx::StealthDeclaredDimensions once = Declared(r, real, i);
      gfx::StealthDeclaredWindowState declaredInput = real;
      declaredInput.mRealOuter = once.mRect.Size();
      const gfx::StealthDeclaredDimensions twice =
          Declared(r, declaredInput, i);
      EXPECT_EQ(once.mRect, twice.mRect);
      EXPECT_EQ(once.mClientOffset, twice.mClientOffset);
      EXPECT_EQ(once.mChromeOffset, twice.mChromeOffset);
    }
  }
}

// The request conversion, window.resizeBy / resizeTo / moveBy / moveTo of a
// popup whose real window is not where or what the declaration says (a Linux
// WM frame): the page computes from the declared rect, and the real window
// moves and resizes by the same amounts. Declared: the retail popup at scale 1,
// (4, 4, 516, 480). Real: a window at (30, 50), 700 x 640.
TEST(StealthWindowGeometry, ADeclaredRequestMovesAndResizesTheRealWindowByTheSameAmounts)
{
  const LayoutDeviceIntRect declared(4, 4, 516, 480);
  const LayoutDeviceIntRect real(30, 50, 700, 640);

  // resizeBy(0, 0) asks for the declared size: the real window keeps its own.
  const gfx::StealthOuterRequest same = gfx::StealthRealOuterRequest(
      {Nothing(), Nothing(), Some(516), Some(480)}, declared, real);
  EXPECT_EQ(same.mWidth, Some(700));
  EXPECT_EQ(same.mHeight, Some(640));
  EXPECT_TRUE(same.mX.isNothing());
  EXPECT_TRUE(same.mY.isNothing());

  // resizeBy(100, 50): the inner size grows by (100, 50) on both sides.
  const gfx::StealthOuterRequest bigger = gfx::StealthRealOuterRequest(
      {Nothing(), Nothing(), Some(616), Some(530)}, declared, real);
  EXPECT_EQ(bigger.mWidth, Some(800));
  EXPECT_EQ(bigger.mHeight, Some(690));

  // moveBy(10, -4): the real window moves by (10, -4), not to (14, 0).
  const gfx::StealthOuterRequest moved = gfx::StealthRealOuterRequest(
      {Some(14), Some(0), Nothing(), Nothing()}, declared, real);
  EXPECT_EQ(moved.mX, Some(40));
  EXPECT_EQ(moved.mY, Some(46));
  EXPECT_TRUE(moved.mWidth.isNothing());

  // The window where the declaration says it is: the request goes as it is.
  const gfx::StealthOuterRequest asIs = gfx::StealthRealOuterRequest(
      {Some(14), Some(0), Some(616), Some(530)}, declared, declared);
  EXPECT_EQ(asIs.mX, Some(14));
  EXPECT_EQ(asIs.mY, Some(0));
  EXPECT_EQ(asIs.mWidth, Some(616));
  EXPECT_EQ(asIs.mHeight, Some(530));

  // Maximized main window, scale 1: the declared rect is (-8, -8, 1936, 1048),
  // the real one a headless 1280 x 1024 window at (0, 0). resizeTo(1900, 1000)
  // asks for 36 less in width and 48 less in height than the declared window,
  // and the real window gets the same.
  const gfx::StealthOuterRequest main = gfx::StealthRealOuterRequest(
      {Nothing(), Nothing(), Some(1900), Some(1000)},
      LayoutDeviceIntRect(-8, -8, 1936, 1048),
      LayoutDeviceIntRect(0, 0, 1280, 1024));
  EXPECT_EQ(main.mWidth, Some(1244));
  EXPECT_EQ(main.mHeight, Some(976));
}

// A popup's new declared position is the requested one, over the current one
// on the axis the page did not touch (screenX = n sets only X).
TEST(StealthWindowGeometry, ARequestedPositionIsTheNewDeclaredPosition)
{
  const LayoutDeviceIntPoint current(4, 4);
  EXPECT_EQ(gfx::StealthRequestedPosition(
                {Some(100), Some(80), Nothing(), Nothing()}, current),
            Some(LayoutDeviceIntPoint(100, 80)));
  EXPECT_EQ(gfx::StealthRequestedPosition(
                {Some(100), Nothing(), Nothing(), Nothing()}, current),
            Some(LayoutDeviceIntPoint(100, 4)));
  EXPECT_EQ(gfx::StealthRequestedPosition(
                {Nothing(), Some(80), Nothing(), Nothing()}, current),
            Some(LayoutDeviceIntPoint(4, 80)));
  // A resize moves nothing.
  EXPECT_TRUE(gfx::StealthRequestedPosition(
                  {Nothing(), Nothing(), Some(616), Some(530)}, current)
                  .isNothing());
}

// A sized popup with no left and no top: the markup's position (4, 4), at every
// scale (retail Firefox 159 on Windows, measured).
TEST(StealthWindowGeometry, UnpositionedPopupIsBornAtTheMarkupPosition)
{
  for (const PopupCase& c : kPopupCases) {
    gfx::StealthPopupRequest request;
    request.mWidth = Some(500);
    request.mHeight = Some(400);
    request.mWidthIsInner = true;
    request.mHeightIsInner = true;
    const LayoutDeviceIntPoint maximizedOpener(-c.mBorder, -c.mBorder);
    EXPECT_EQ(gfx::StealthDeclaredPopupPosition(
                  request, FrameOf(c), c.mAvail, c.mScale,
                  Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1)),
              c.mUnpositioned)
        << "scale " << c.mScale;
  }
}

// A popup the page gave no size and no position (window.open('', '', 'popup'))
// opens maximized, as the store of a maximized main window has it: it is the
// maximized window itself, at (-border, -border), the work area plus a border
// on each side. Retail Firefox 159 on Windows, measured: outerWidth x
// outerHeight 1936x1048, 1550x830, 1295x687 and 813x565 CSS pixels, at the
// four scales, and the declared window of a popup is the declared maximized
// one.
TEST(StealthWindowGeometry, AMaximizedPopupOfNoSizeIsTheMaximizedWindow)
{
  const int32_t wantCssWidth[] = {1936, 1550, 1295, 813};
  const int32_t wantCssHeight[] = {1048, 830, 687, 565};
  size_t i = 0;
  for (const PopupCase& c : kPopupCases) {
    SCOPED_TRACE(c.mScale);
    const RetailScale& r = kRetail[i];
    const LayoutDeviceIntPoint maximizedOpener(-c.mBorder, -c.mBorder);
    const LayoutDeviceIntPoint position = gfx::StealthDeclaredPopupPosition(
        gfx::StealthPopupRequest(), FrameOf(c), c.mAvail, c.mScale,
        Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1));
    const LayoutDeviceIntSize outer = gfx::StealthDeclaredPopupOuterSize(
        gfx::StealthPopupRequest(), FrameOf(c), c.mAvail, c.mScale);
    EXPECT_EQ(position, LayoutDeviceIntPoint(-c.mBorder, -c.mBorder));
    EXPECT_EQ(LayoutDeviceIntRect(position, outer), r.mMaximized);
    EXPECT_EQ(gfx::StealthCssOfDevice(outer.width, c.mScale),
              wantCssWidth[i]);
    EXPECT_EQ(gfx::StealthCssOfDevice(outer.height, c.mScale),
              wantCssHeight[i]);

    // Declared as a popup, the window the page reads is the maximized one.
    gfx::StealthDeclaredWindowState state = Sized(LayoutDeviceIntSize(1000, 800));
    state.mPopup = true;
    state.mPopupPosition = Some(position);
    state.mPopupOuter = Some(outer);
    EXPECT_EQ(Declared(r, state, i).mRect, r.mMaximized);
    i++;
  }
}

// The store a maximized main window leaves, read through the prefs of the
// declaration: sizemode maximized, the restored size S and the position (4, 4);
// nothing with the engine off. Retail Firefox 159 on Windows, measured: S is
// 1296x936 at scale 1 (1920x1080), 1294x741 at 1.25, 1168x611 at 1.5 and
// 733x504 at 2 (a 1600x1200 device screen).
TEST(StealthWindowGeometry, TheStoredMainWindowIsTheMeasuredStoreAtTheFourScales)
{
  const char* const prefs[] = {
      "zoom.stealth.fpp.hw_seed",
      "zoom.stealth.screen.frame_border",
      "zoom.stealth.screen.maximized_ui",
      "zoom.stealth.screen.popup_ui",
      "zoom.stealth.screen.normal_ui",
      "zoom.stealth.screen.compact_ui",
      "zoom.stealth.screen.popup_client_top",
      "zoom.stealth.screen.min_track_width",
      "zoom.stealth.screen.min_track_height",
      "zoom.stealth.screen.avail_device_width",
      "zoom.stealth.screen.avail_device_height",
      "layout.css.devPixelsPerPx",
  };
  auto restore = MakeScopeExit([&] {
    for (const char* pref : prefs) {
      Preferences::ClearUser(pref);
    }
  });
  for (const char* pref : prefs) {
    Preferences::ClearUser(pref);
  }
  EXPECT_TRUE(gfx::StealthStoredMainWindow().isNothing());

  const CSSIntSize want[] = {CSSIntSize(1296, 936), CSSIntSize(1294, 741),
                             CSSIntSize(1168, 611), CSSIntSize(733, 504)};
  const LayoutDeviceIntSize availDevice[] = {
      LayoutDeviceIntSize(1920, 1032), LayoutDeviceIntSize(1920, 1020),
      LayoutDeviceIntSize(1920, 1008), LayoutDeviceIntSize(1600, 1104)};
  for (size_t i = 0; i < std::size(kRetail); i++) {
    SCOPED_TRACE(kRetail[i].mScale);
    const gfx::StealthWindowFrame& f = kRetail[i].mFrame;
    Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
    Preferences::SetInt("zoom.stealth.screen.frame_border", f.mBorder);
    Preferences::SetInt("zoom.stealth.screen.maximized_ui", f.mMaximizedUi);
    Preferences::SetInt("zoom.stealth.screen.popup_ui", f.mPopupUi);
    Preferences::SetInt("zoom.stealth.screen.normal_ui", f.mNormalUi);
    Preferences::SetInt("zoom.stealth.screen.compact_ui", f.mCompactUi);
    Preferences::SetInt("zoom.stealth.screen.popup_client_top",
                        f.mPopupClientTop);
    Preferences::SetInt("zoom.stealth.screen.min_track_width", 136);
    Preferences::SetInt("zoom.stealth.screen.min_track_height", 39);
    Preferences::SetInt("zoom.stealth.screen.avail_device_width",
                        availDevice[i].width);
    Preferences::SetInt("zoom.stealth.screen.avail_device_height",
                        availDevice[i].height);
    Preferences::SetFloat("layout.css.devPixelsPerPx", kRetail[i].mScale);
    const Maybe<gfx::StealthStoredWindow> stored =
        gfx::StealthStoredMainWindow();
    ASSERT_TRUE(stored.isSome());
    EXPECT_EQ(stored->mOuter, want[i]);
    EXPECT_EQ(stored->mScreenX, 4);
    EXPECT_EQ(stored->mScreenY, 4);
  }
}

// The same store at 175%, on the 1600x1200 device screen of capture r14 with a
// work area of 1600x1116 (a page reads 907x632 CSS pixels of it, not the
// 914x638 of a division by 1.75): the attribute is 0.9 x that, the window is
// sized and stored at the scale the page lives at (60 / 34), and the store
// reads 831x575, the window that every popup of the capture is born with
// (1466x1015 device pixels, RetailCaptures r14 dpr1.75/1600x1200/a, popup_sizes
// height=400 and left=100,top=100).
TEST(StealthWindowGeometry, TheStoredMainWindowAtScale175IsThePopupsBornWindow)
{
  const char* const prefs[] = {
      "zoom.stealth.fpp.hw_seed",
      "zoom.stealth.screen.frame_border",
      "zoom.stealth.screen.maximized_ui",
      "zoom.stealth.screen.popup_ui",
      "zoom.stealth.screen.normal_ui",
      "zoom.stealth.screen.compact_ui",
      "zoom.stealth.screen.popup_client_top",
      "zoom.stealth.screen.min_track_width",
      "zoom.stealth.screen.min_track_height",
      "zoom.stealth.screen.avail_device_width",
      "zoom.stealth.screen.avail_device_height",
      "layout.css.devPixelsPerPx",
  };
  auto restore = MakeScopeExit([&] {
    for (const char* pref : prefs) {
      Preferences::ClearUser(pref);
    }
  });
  Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  Preferences::SetInt("zoom.stealth.screen.frame_border", 12);
  Preferences::SetInt("zoom.stealth.screen.maximized_ui", 128);
  Preferences::SetInt("zoom.stealth.screen.popup_ui", 124);
  Preferences::SetInt("zoom.stealth.screen.normal_ui", 149);
  Preferences::SetInt("zoom.stealth.screen.compact_ui", 128);
  Preferences::SetInt("zoom.stealth.screen.popup_client_top", 52);
  Preferences::SetInt("zoom.stealth.screen.min_track_width", 232);
  Preferences::SetInt("zoom.stealth.screen.min_track_height", 64);
  Preferences::SetInt("zoom.stealth.screen.avail_device_width", 1600);
  Preferences::SetInt("zoom.stealth.screen.avail_device_height", 1116);
  Preferences::SetFloat("layout.css.devPixelsPerPx", 1.75f);
  const Maybe<gfx::StealthStoredWindow> stored = gfx::StealthStoredMainWindow();
  ASSERT_TRUE(stored.isSome());
  EXPECT_EQ(stored->mOuter, CSSIntSize(831, 575));
  EXPECT_EQ(stored->mScreenX, 4);
  EXPECT_EQ(stored->mScreenY, 4);
}

TEST(StealthWindowGeometry, PopupWithLeftAndTopIsClampedIntoTheWorkArea)
{
  for (const PopupCase& c : kPopupCases) {
    gfx::StealthPopupRequest request;
    request.mLeft = Some(c.mLeft);
    request.mTop = Some(c.mTop);
    request.mWidth = Some(500);
    request.mHeight = Some(400);
    request.mWidthIsInner = true;
    request.mHeightIsInner = true;
    const LayoutDeviceIntPoint maximizedOpener(-c.mBorder, -c.mBorder);
    EXPECT_EQ(gfx::StealthDeclaredPopupPosition(
                  request, FrameOf(c), c.mAvail, c.mScale,
                  Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1)),
              c.mPositioned)
        << "scale " << c.mScale;
  }
}

// A popup with a position and no size, opened from a maximized main window
// whose state is stored: it opens NORMAL (not maximized) at the stored size S
// (1296x936, 1294x741, 1168x611 and 733x504 CSS pixels at the four scales), at
// the page's position kept inside the work area (SizeOpenedWindow's clamp).
// Retail Firefox 159 on Windows, measured (a 1920x1080 screen at 1, 1.25 and
// 1.5, a 1600x1200 device screen at 2). The request's left and top are device
// pixels (the CSS value times the scale). The expected values are written out:
// the native window (x, y, w, h), and what the page reads of it (outerWidth,
// outerHeight, screenX, screenY, innerWidth, innerHeight).
namespace {

struct PositionOnlyCell {
  LayoutDeviceIntRect mNear;  // left=100,top=100: native window
  CSSIntPoint mNearScreen;    // screenX, screenY
  LayoutDeviceIntRect mFar;   // left=5000,top=5000: native window
  CSSIntPoint mFarScreen;
  CSSIntSize mOuterCss;       // outerWidth, outerHeight
  CSSIntSize mInnerCss;       // innerWidth, innerHeight
};

const PositionOnlyCell kPositionOnly[] = {
    {LayoutDeviceIntRect(100, 96, 1296, 936), CSSIntPoint(100, 96),
     LayoutDeviceIntRect(624, 96, 1296, 936), CSSIntPoint(624, 96),
     CSSIntSize(1296, 936), CSSIntSize(1280, 856)},
    {LayoutDeviceIntRect(125, 94, 1618, 926), CSSIntPoint(100, 75),
     LayoutDeviceIntRect(302, 94, 1618, 926), CSSIntPoint(242, 75),
     CSSIntSize(1294, 741), CSSIntSize(1280, 662)},
    {LayoutDeviceIntRect(150, 91, 1752, 917), CSSIntPoint(100, 61),
     LayoutDeviceIntRect(168, 91, 1752, 917), CSSIntPoint(112, 61),
     CSSIntSize(1168, 611), CSSIntSize(1153, 533)},
    {LayoutDeviceIntRect(134, 96, 1466, 1008), CSSIntPoint(67, 48),
     LayoutDeviceIntRect(134, 96, 1466, 1008), CSSIntPoint(67, 48),
     CSSIntSize(733, 504), CSSIntSize(720, 428)},
};

// One request of a position and no size, at one scale: the declared window.
LayoutDeviceIntRect PositionOnlyWindow(const PopupCase& aCase, int32_t aLeft,
                                       int32_t aTop) {
  gfx::StealthPopupRequest request;
  request.mLeft = Some(aLeft);
  request.mTop = Some(aTop);
  const LayoutDeviceIntPoint maximizedOpener(-aCase.mBorder, -aCase.mBorder);
  EXPECT_FALSE(gfx::StealthPopupOpensMaximized(request));
  return LayoutDeviceIntRect(
      gfx::StealthDeclaredPopupPosition(
          request, FrameOf(aCase), aCase.mAvail, aCase.mScale,
          Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1)),
      gfx::StealthDeclaredPopupOuterSize(request, FrameOf(aCase), aCase.mAvail,
                                         aCase.mScale));
}

}  // namespace

TEST(StealthWindowGeometry, APopupOfAPositionAndNoSizeIsTheStoredWindowKeptInsideTheWorkAreaAtTheFourScales)
{
  for (size_t i = 0; i < std::size(kPopupCases); i++) {
    const PopupCase& c = kPopupCases[i];
    const PositionOnlyCell& want = kPositionOnly[i];
    SCOPED_TRACE(c.mScale);
    // left=100,top=100.
    const int32_t at100 = int32_t(floorf(100.0f * c.mScale + 0.5f));
    const LayoutDeviceIntRect window = PositionOnlyWindow(c, at100, at100);
    EXPECT_EQ(window, want.mNear);
    EXPECT_EQ(CSSIntPoint(Css(window.X(), c.mScale), Css(window.Y(), c.mScale)),
              want.mNearScreen);
    EXPECT_EQ(CSSIntSize(gfx::StealthCssOfDevice(window.Width(), c.mScale),
                         gfx::StealthCssOfDevice(window.Height(), c.mScale)),
              want.mOuterCss);
  }
}

// The same request far beyond the work area: the window keeps the stored size,
// moves to the right edge of the work area and has the same top as when it was
// asked for (100, 100).
TEST(StealthWindowGeometry, APopupOfAFarPositionAndNoSizeIsMovedToTheRightEdgeAtTheFourScales)
{
  for (size_t i = 0; i < std::size(kPopupCases); i++) {
    const PopupCase& c = kPopupCases[i];
    const PositionOnlyCell& want = kPositionOnly[i];
    SCOPED_TRACE(c.mScale);
    const int32_t at5000 = int32_t(floorf(5000.0f * c.mScale + 0.5f));
    const LayoutDeviceIntRect window = PositionOnlyWindow(c, at5000, at5000);
    EXPECT_EQ(window, want.mFar);
    // The right edge of the work area, and the top of the near request.
    EXPECT_EQ(window.XMost(), c.mAvail.XMost());
    EXPECT_EQ(window.Y(), want.mNear.Y());
    EXPECT_EQ(CSSIntPoint(Css(window.X(), c.mScale), Css(window.Y(), c.mScale)),
              want.mFarScreen);
  }
}

TEST(StealthWindowGeometry, PopupClampKeepsTheWindowInsideTheWorkArea)
{
  // The end first, then the start (nsWindowWatcher.cpp:2434-2452).
  EXPECT_EQ(gfx::StealthClampPopupAxis(160, 952, 0, 1104), 152);
  EXPECT_EQ(gfx::StealthClampPopupAxis(80, 480, 0, 1032), 80);
  // A window larger than the work area keeps its start on screen.
  EXPECT_EQ(gfx::StealthClampPopupAxis(50, 2000, 0, 1104), 0);
  EXPECT_EQ(gfx::StealthClampPopupAxis(-30, 480, 0, 1032), 0);
}

TEST(StealthWindowGeometry, MaximizedOpenerDoesNotStaggerAPopup)
{
  // The maximized window sits at (-border, -border), more than the stagger's
  // slop (round(4 * scale)) from the markup position (4, 4).
  for (const PopupCase& c : kPopupCases) {
    const LayoutDeviceIntPoint maximizedOpener(-c.mBorder, -c.mBorder);
    EXPECT_EQ(gfx::StealthStaggerPopupPosition(
                  LayoutDeviceIntPoint(4, 4), c.mScale,
                  Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1),
                  LayoutDeviceIntSize(615, 480), c.mAvail),
              LayoutDeviceIntPoint(4, 4))
        << "scale " << c.mScale;
  }
}

// The REAL popup window goes to the declared position, unconverted: the headless
// screen is the declared screen and its desktop pixel is its device pixel. The
// clamp of SizeOpenedWindow (nsWindowWatcher.cpp:2434-2452, the lines that
// follow the StealthPlacePopupAtDefault hook; nsWindow::ConstrainPosition is not
// on this path, AppWindow::MoveResize does not call it) then runs against the
// declared work area and leaves a popup the declared rule placed inside it. That
// code is inline in a static function and cannot be called from a gtest, so the
// test pins our input to it and applies StealthClampPopupAxis, which is that
// clamp's arithmetic, to the declared work area.
TEST(StealthWindowGeometry, TheRealPopupIsAskedForTheDeclaredPositionAndMozillasClampLeavesIt)
{
  const LayoutDeviceIntRect declaredAvail(0, 0, 2560, 1392);
  const gfx::StealthWindowFrame frame{8, 1, 72, 0};

  // The page asks for left=2000, top=800, 500x400 (CSS, inner) at scale 1.
  // The outer window is 500 + 2 * 8 = 516 wide and 72 + 400 + 8 = 480 tall
  // in device pixels, and fits the declared work area (2000 + 516 = 2516 <=
  // 2560 and 800 + 480 = 1280 <= 1392).
  gfx::StealthPopupRequest request;
  request.mLeft = Some(2000);
  request.mTop = Some(800);
  request.mWidth = Some(500);
  request.mHeight = Some(400);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  const LayoutDeviceIntPoint maximizedOpener(-8, -8);
  const LayoutDeviceIntPoint declared = gfx::StealthDeclaredPopupPosition(
      request, frame, declaredAvail, 1.0f,
      Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1));
  EXPECT_EQ(declared, LayoutDeviceIntPoint(2000, 800));

  // The input to Mozilla's clamp is the same two numbers.
  const DesktopIntPoint real = gfx::StealthRealPopupPosition(declared);
  EXPECT_EQ(real, DesktopIntPoint(2000, 800));

  // The clamp leaves it: the real window (516 x 480 device px) is inside the
  // declared work area, so the position the page reads is the real one.
  const int32_t x = gfx::StealthClampPopupAxis(
      real.x.value, 516, declaredAvail.X(), declaredAvail.XMost());
  const int32_t y = gfx::StealthClampPopupAxis(
      real.y.value, 480, declaredAvail.Y(), declaredAvail.YMost());
  EXPECT_EQ(x, declared.x.value);
  EXPECT_EQ(y, declared.y.value);
  EXPECT_TRUE(declaredAvail.Contains(LayoutDeviceIntRect(x, y, 516, 480)));
}

// Windows only: the test creates a real top-level window, which a Linux gtest
// cannot. gtest forces MOZ_HEADLESS=1 (toolkit/xre/nsAppRunner.cpp:4534-4547)
// and runs before gdk_display_open (nsAppRunner.cpp:5315-5323 against :5420),
// so GTK's CreateWindow finds neither an X11 nor a Wayland display and
// nsIWidget::CreateTopLevelWindow returns null (widget/gtk/nsWindow.cpp:7281-7298).
#ifdef XP_WIN
// The number the real popup window is asked for is the declared device position
// as Mozilla converts it: real desktop = declared device / the window's
// desktop-to-device scale (nsWindow::DevicePixelsToDesktopPixels on a real
// window, what DevicePixelsPerDesktopPixel() answers). A real top-level window,
// the widget AppWindow creates, has that scale 1 (Windows: nsIWidget.h's
// default, nsWindow.cpp:1919-1947 call it "always 1"; GTK: the display's scale,
// 1 on Xvfb), so StealthRealPopupPosition, which hands the declared position
// over as it is, is that conversion. RED the day a real window has another
// scale, with the position then wrong by that factor.
TEST(StealthWindowGeometry, ARealWindowsDesktopPixelIsItsDevicePixelAndTheRealPopupPositionIsTheConversion)
{
  nsCOMPtr<nsIWidget> window = nsIWidget::CreateTopLevelWindow();
  ASSERT_TRUE(window);
  widget::InitData init;
  init.mWindowType = widget::WindowType::TopLevel;
  init.mResizable = true;
  ASSERT_TRUE(NS_SUCCEEDED(
      window->Create(nullptr, LayoutDeviceIntRect(100, 100, 800, 600), init)));

  const DesktopToLayoutDeviceScale scale = window->GetDesktopToDeviceScale();
  EXPECT_EQ(scale.scale, 1.0f);
  for (const LayoutDeviceIntPoint declared :
       {LayoutDeviceIntPoint(4, 4), LayoutDeviceIntPoint(2000, 800),
        LayoutDeviceIntPoint(-9, -9), LayoutDeviceIntPoint(287, 1)}) {
    EXPECT_EQ(gfx::StealthRealPopupPosition(declared),
              DesktopIntPoint::Round(declared / scale));
  }
  window->Destroy();
}
#endif  // XP_WIN

// A page position beyond the DECLARED work area is moved by Firefox's own rule
// (the clamp of SizeOpenedWindow, nsWindowWatcher.cpp:2430-2452: if
// position + size > end then position = end - size; then if position < start
// then position = start) onto the declared work area. Request: left=2000,
// top=1200, 500x400 inner at scale 1, so the outer window is 516 x 480 device
// px and the declared work area is 0,0 2560x1392. x: 2000 + 516 = 2516 <= 2560
// stays 2000. y: 1200 + 480 = 1680 > 1392, so y = 1392 - 480 = 912 (>= 0).
TEST(StealthWindowGeometry, APopupBeyondTheDeclaredScreenIsClampedOntoTheDeclaredScreen)
{
  const LayoutDeviceIntRect declaredAvail(0, 0, 2560, 1392);
  const gfx::StealthWindowFrame frame{8, 1, 72, 0};

  gfx::StealthPopupRequest request;
  request.mLeft = Some(2000);
  request.mTop = Some(1200);
  request.mWidth = Some(500);
  request.mHeight = Some(400);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  const LayoutDeviceIntPoint maximizedOpener(-8, -8);
  EXPECT_EQ(gfx::StealthDeclaredPopupPosition(
                request, frame, declaredAvail, 1.0f,
                Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1)),
            LayoutDeviceIntPoint(2000, 1392 - 480));
}

// An unpositioned popup that staggers: the real window goes to the staggered
// position too, not to the markup's 4 (the removed pref's value). Retail's
// second popup at scale 1 is (26, 26); round 8 of the captures measures it.
TEST(StealthWindowGeometry, TheRealPopupFollowsTheStaggeredDeclaredPosition)
{
  const LayoutDeviceIntRect avail(0, 0, 1920, 1032);
  const gfx::StealthWindowFrame frame{8, 1, 72, 0};
  const LayoutDeviceIntPoint others[] = {LayoutDeviceIntPoint(4, 4)};
  gfx::StealthPopupRequest request;
  request.mWidth = Some(500);
  request.mHeight = Some(400);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  const LayoutDeviceIntPoint declared = gfx::StealthDeclaredPopupPosition(
      request, frame, avail, 1.0f, Span<const LayoutDeviceIntPoint>(others, 1));
  EXPECT_NE(declared, LayoutDeviceIntPoint(4, 4));
  EXPECT_EQ(gfx::StealthRealPopupPosition(declared),
            DesktopIntPoint(declared.x.value, declared.y.value));
}

// The declared outer size of a popup is the sizing arithmetic on the declared
// frame and work area (gfx::StealthPopupWindowSize, pinned to the cells of
// retail in TestStealthPopupSizing.cpp), the size the position's clamp needs
// before the window is sized. window.open('', '', 'width=500,height=400') on
// retail 159 reads outerWidth x outerHeight 516x480, 514x478, 515x478, 513x476
// at the four scales (the windows are 516x480, 643x598, 772x717 and 1026x952
// device pixels; measured, from the window store of a maximized main window).
// The work areas are the core's: the panel less a taskbar of 48 CSS pixels.
TEST(StealthWindowGeometry, PopupOuterSizeIsBornFromTheSizingArithmeticAtTheFourScales)
{
  const int32_t wantCssWidth[] = {516, 514, 515, 513};
  const int32_t wantCssHeight[] = {480, 478, 478, 476};
  const int32_t wantDeviceWidth[] = {516, 643, 772, 1026};
  const int32_t wantDeviceHeight[] = {480, 598, 717, 952};
  size_t i = 0;
  for (const PopupCase& c : kPopupCases) {
    SCOPED_TRACE(c.mScale);
    gfx::StealthPopupRequest request;
    request.mWidth = Some(500);
    request.mHeight = Some(400);
    request.mWidthIsInner = true;
    request.mHeightIsInner = true;
    const LayoutDeviceIntSize outer = gfx::StealthDeclaredPopupOuterSize(
        request, FrameOf(c), c.mAvail, c.mScale);
    EXPECT_EQ(outer.width, wantDeviceWidth[i]);
    EXPECT_EQ(outer.height, wantDeviceHeight[i]);
    EXPECT_EQ(gfx::StealthCssOfDevice(outer.width, c.mScale), wantCssWidth[i]);
    EXPECT_EQ(gfx::StealthCssOfDevice(outer.height, c.mScale),
              wantCssHeight[i]);
    i++;
  }
}

// 175%, a scale whose app units per device pixel are rounded (60 / 1.75 = 34.3,
// so apd is 34 and a window is sized at 60 / 34 = 1.7647, never at 1.75): the
// windows that retail Firefox 159 on Windows 11 makes of window.open at a
// 1600x1200 device screen with a 1600x1116 work area (RetailCaptures, branch
// capture/window-geometry-r14-20261220, captures/firefox-159.0/github-runner/
// 2026-12-20-window-geometry-r14/dpr1.75/1600x1200/a/raw.json: popup_sizes,
// popup_pos, popup_second). The frame is the one the same cells show: border
// 12 (window_rect left -12 when maximized, client_origin x 16 at x 4), client
// top 52 (client_origin y 56 at y 4) and popup UI 124 (mozInnerScreenY 72.53
// CSS pixels x 1.7647 = 128, less the 4 of the window's top). The expected
// values are the native window_rect (device pixels) of each cell, and the
// outerWidth x outerHeight the page reads of it.
namespace {

struct Cell175 {
  const char* mFeatures;
  Maybe<int32_t> mWidth;   // inner, CSS pixels
  Maybe<int32_t> mHeight;
  Maybe<int32_t> mLeft;    // device pixels, as CalcSizeSpec made them
  Maybe<int32_t> mTop;
  LayoutDeviceIntRect mWindow;  // window_rect of the cell: x, y, width, height
  CSSIntSize mOuterCss;         // outerWidth, outerHeight
};

const Cell175 kCells175[] = {
    {"width=500,height=400", Some(500), Some(400), Nothing(), Nothing(),
     LayoutDeviceIntRect(4, 4, 906, 842), CSSIntSize(513, 477)},
    {"width=300,height=200", Some(300), Some(200), Nothing(), Nothing(),
     LayoutDeviceIntRect(4, 4, 553, 489), CSSIntSize(313, 277)},
    {"width=500", Some(500), Nothing(), Nothing(), Nothing(),
     LayoutDeviceIntRect(4, 4, 907, 1015), CSSIntSize(514, 575)},
    {"height=400", Nothing(), Some(400), Nothing(), Nothing(),
     LayoutDeviceIntRect(4, 4, 1466, 842), CSSIntSize(831, 477)},
    // 600 + the chrome of 77 is more than the work area, 637.7 CSS pixels
    // (1116 / 1.75, not the 632 a page reads): the content is cut to the 560
    // that is left, the window is 1124 tall and, as asked for 677 CSS pixels
    // (1185 device pixels), it is put at the top of the work area.
    {"width=800,height=600", Some(800), Some(600), Nothing(), Nothing(),
     LayoutDeviceIntRect(4, 0, 1436, 1124), CSSIntSize(814, 637)},
    // left=100,top=100 are 176 device pixels (100 x 1.7647); the stored window
    // (831x575 CSS pixels) is clamped as 1454x1006 (x 1.75): 1600 - 1454 = 146
    // and 1116 - 1006 = 110, although the window is 1466x1015.
    {"left=100,top=100", Nothing(), Nothing(), Some(176), Some(176),
     LayoutDeviceIntRect(146, 110, 1466, 1015), CSSIntSize(831, 575)},
    {"left=5000,top=5000", Nothing(), Nothing(), Some(8824), Some(8824),
     LayoutDeviceIntRect(146, 110, 1466, 1015), CSSIntSize(831, 575)},
    {"left=100,top=80,width=500,height=400", Some(500), Some(400), Some(176),
     Some(141), LayoutDeviceIntRect(176, 141, 906, 842), CSSIntSize(513, 477)},
};

}  // namespace

TEST(StealthWindowGeometry, PopupsAtScale175AreTheWindowsOfCaptureR14)
{
  const LayoutDeviceIntRect avail(0, 0, 1600, 1116);
  const gfx::StealthWindowFrame frame{12, 1, 124, 52};
  const LayoutDeviceIntPoint maximizedOpener(-12, -12);
  for (const Cell175& cell : kCells175) {
    SCOPED_TRACE(cell.mFeatures);
    gfx::StealthPopupRequest request;
    request.mLeft = cell.mLeft;
    request.mTop = cell.mTop;
    request.mWidth = cell.mWidth;
    request.mHeight = cell.mHeight;
    request.mWidthIsInner = cell.mWidth.isSome();
    request.mHeightIsInner = cell.mHeight.isSome();
    const LayoutDeviceIntSize outer =
        gfx::StealthDeclaredPopupOuterSize(request, frame, avail, 1.75f);
    const LayoutDeviceIntPoint position = gfx::StealthDeclaredPopupPosition(
        request, frame, avail, 1.75f,
        Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1));
    EXPECT_EQ(LayoutDeviceIntRect(position, outer), cell.mWindow);
    EXPECT_EQ(CSSIntSize(gfx::StealthCssOfDevice(outer.width, 1.75f),
                         gfx::StealthCssOfDevice(outer.height, 1.75f)),
              cell.mOuterCss);
  }
}

// The scales that divide 60 (1.25: apd 48, 1.5: apd 40): the page's scale 60 /
// apd is the nominal scale there, and three readings changed when the window
// arithmetic took the scale Mozilla's own window code uses at each site
// (nsWindowWatcher::SizeOpenedWindow). All three move toward Mozilla's rows.
// No capture holds these cases: the expected values are Gecko's formulas worked
// by hand on the declared inputs, never read back from the code under test,
// and each comment gives the value the code before the change gave (the
// position clamp read the sized window, and the cut read the work area
// rounded to whole CSS pixels).
//
// Mozilla's rows: the content is cut to the work area over the screen's scale,
// a float, truncated (nsWindowWatcher.cpp:2377-2382, :2399-2407); the clamp
// reads the window as asked, before that cut (winWidth/winHeight are not
// updated, :2430-2452), in desktop pixels, (CSSCoord(win) * scale).Rounded().
//
// 1920x1080 at 125%: work area 1920x1020 device pixels (1536x816 CSS), frame
// {9, 106, 89, 38} (the retail frame of the scale, kRetail above).
//
// B. A request larger than the work area: width=5000,height=5000. The window
// is 1921x1019 either way (the content is cut to 1522x737 CSS pixels, and
// 737 + 79 = 816 is the work area). The clamp reads the window as asked, 5014 x
// 5079 CSS pixels, 6268 x 6349 desktop pixels, which no position fits: the
// top is 1020 - 6349 < 0, so 0. The code before read the sized window instead,
// 1019 tall: 1020 - 1019 = 1, one pixel below the top where Mozilla's window is
// at the top (screenY read 1, Mozilla 0).
TEST(StealthWindowGeometry, ARequestLargerThanTheWorkAreaAt125IsAtTheTopOfTheWorkArea)
{
  const LayoutDeviceIntRect avail(0, 0, 1920, 1020);
  const gfx::StealthWindowFrame frame{9, 106, 89, 38};
  const LayoutDeviceIntPoint maximizedOpener(-9, -9);
  gfx::StealthPopupRequest request;
  request.mWidth = Some(5000);
  request.mHeight = Some(5000);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(request, frame, avail, 1.25f),
            LayoutDeviceIntSize(1921, 1019));
  const LayoutDeviceIntPoint position = gfx::StealthDeclaredPopupPosition(
      request, frame, avail, 1.25f,
      Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1));
  EXPECT_EQ(position, LayoutDeviceIntPoint(0, 0));  // before: (0, 1)
  // What a page reads: screenY is the position over the scale, 0 (before: 1).
  EXPECT_EQ(gfx::StealthCssOfDevice(position.y.value, 1.25f), 0);
}

// C. Two measures asked and a position past the work area: left=3000,top=3000
// (3750 device pixels), width=500,height=400. The window is 643x598 device
// pixels; as asked it is 514 x 479 CSS pixels (500 + 14, 400 + 79), 643 x 599
// desktop pixels (642.5 and 598.75, rounded), so the clamp puts it at 1920 -
// 643 = 1277 and 1020 - 599 = 421. The code before clamped the sized window,
// 598 tall: the top was 1020 - 598 = 422 (screenY 338, Mozilla 337).
TEST(StealthWindowGeometry, AClampedPopupAt125IsClampedAsMozillaClampsIt)
{
  const LayoutDeviceIntRect avail(0, 0, 1920, 1020);
  const gfx::StealthWindowFrame frame{9, 106, 89, 38};
  const LayoutDeviceIntPoint maximizedOpener(-9, -9);
  gfx::StealthPopupRequest request;
  request.mLeft = Some(3750);
  request.mTop = Some(3750);
  request.mWidth = Some(500);
  request.mHeight = Some(400);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(request, frame, avail, 1.25f),
            LayoutDeviceIntSize(643, 598));
  const LayoutDeviceIntPoint position = gfx::StealthDeclaredPopupPosition(
      request, frame, avail, 1.25f,
      Span<const LayoutDeviceIntPoint>(&maximizedOpener, 1));
  EXPECT_EQ(position, LayoutDeviceIntPoint(1277, 421));  // before: (1277, 422)
  EXPECT_EQ(gfx::StealthCssOfDevice(position.y.value, 1.25f), 337);  // before 338
}

// A. The cut of a content wider than the work area when the work area over the
// scale has a fraction of 0.5 or more. 2560x1440 at 150%: work area 2560x1368
// device pixels, 1706.67 CSS pixels over the screen's scale (1707 as a page
// reads it), frame {11, 109, 106, 45}; width=3000 (inner) on a stored window
// of 1296 CSS pixels: the chrome is 15, the window as asked 3015 > 1706.67, so
// the content is int32_t(1706.67 - 15) = 1691 (truncated, nsWindowWatcher.cpp:
// 2399-2407) and the window is R((1691 + 15) x 1.5) = 2559 device pixels, 1706
// CSS pixels outerWidth. The code before rounded the work area first, 1707,
// and cut to 1692: 2561 device pixels, outerWidth 1707.
TEST(StealthWindowGeometry, TheCutOfAWideRequestAt150TruncatesTheWorkAreaAsMozillaDoes)
{
  const LayoutDeviceIntRect avail(0, 0, 2560, 1368);
  const gfx::StealthWindowFrame frame{11, 109, 106, 45};
  gfx::StealthPopupRequest request;
  request.mWidth = Some(3000);
  request.mWidthIsInner = true;
  const LayoutDeviceIntSize outer =
      gfx::StealthDeclaredPopupOuterSize(request, frame, avail, 1.5f);
  EXPECT_EQ(outer.width, 2559);  // before: 2561
  EXPECT_EQ(gfx::StealthCssOfDevice(outer.width, 1.5f), 1706);  // before 1707
}

// A second popup staggers from the first by the screen's scale (the nominal
// one, 22 CSS pixels x scale, rounded): retail's second popup is at (26, 26) at
// scale 1 and (37, 37) at 1.5 (RetailCaptures r14, dpr1/1366x768/a and
// dpr1.5/1600x1200/a, popup_second) and (43, 43) at 1.75 (dpr1.75/1600x1200/a:
// 22 x 1.75 = 38.5 rounds to 39, the page's 1.7647 would not tell).
TEST(StealthWindowGeometry, TheSecondPopupStaggersByTheScreensScale)
{
  struct Cell {
    float mScale;
    gfx::StealthWindowFrame mFrame;
    LayoutDeviceIntRect mAvail;
    LayoutDeviceIntPoint mSecond;
  };
  const Cell cells[] = {
      {1.0f, {8, 85, 72, 31}, LayoutDeviceIntRect(0, 0, 1366, 720),
       LayoutDeviceIntPoint(26, 26)},
      // No retail cell for these two (1.25 and 2.0): the offset is the
      // kOffset = 22 CSS pixels of AppWindow::StaggerPosition
      // (AppWindow.cpp:1354) x scale rounded (28 and 44) added to 4, as the
      // cells at 1 and 1.5 show it is.
      {1.25f, {9, 106, 89, 38}, LayoutDeviceIntRect(0, 0, 1920, 1020),
       LayoutDeviceIntPoint(32, 32)},
      {1.5f, {11, 109, 106, 45}, LayoutDeviceIntRect(0, 0, 1600, 1128),
       LayoutDeviceIntPoint(37, 37)},
      {2.0f, {13, 146, 140, 58}, LayoutDeviceIntRect(0, 0, 1600, 1104),
       LayoutDeviceIntPoint(48, 48)},
      {1.75f, {12, 1, 124, 52}, LayoutDeviceIntRect(0, 0, 1600, 1116),
       LayoutDeviceIntPoint(43, 43)},
  };
  for (const Cell& c : cells) {
    SCOPED_TRACE(c.mScale);
    gfx::StealthPopupRequest request;
    request.mWidth = Some(500);
    request.mHeight = Some(400);
    request.mWidthIsInner = true;
    request.mHeightIsInner = true;
    const LayoutDeviceIntPoint others[] = {
        LayoutDeviceIntPoint(-c.mFrame.mBorder, -c.mFrame.mBorder),
        LayoutDeviceIntPoint(4, 4)};
    EXPECT_EQ(gfx::StealthDeclaredPopupPosition(
                  request, c.mFrame, c.mAvail, c.mScale,
                  Span<const LayoutDeviceIntPoint>(others, 2)),
              c.mSecond);
  }
}

// Six popups kept open, one after the other: each staggers past the ones before
// it, and the position is constrained with the size the popup's XUL window has
// then, the stored main window (AppWindow::SizeShell), so the sixth wraps to
// the top of the work area. Retail Firefox 159 on Windows 1920x1080 at scale 1
// (test_popups_opened_together_sit_where_retail_puts_them_e2e, run
// 51460697411): (4,4) (26,26) (48,48) (70,70) (92,92) (114,0).
TEST(StealthWindowGeometry, SixPopupsKeptOpenSitWhereRetailPutsThem)
{
  const gfx::StealthWindowFrame frame{8, 1, 72, 31};
  const LayoutDeviceIntRect avail(0, 0, 1920, 1032);
  const LayoutDeviceIntPoint retail[] = {
      LayoutDeviceIntPoint(4, 4),   LayoutDeviceIntPoint(26, 26),
      LayoutDeviceIntPoint(48, 48), LayoutDeviceIntPoint(70, 70),
      LayoutDeviceIntPoint(92, 92), LayoutDeviceIntPoint(114, 0)};
  gfx::StealthPopupRequest request;
  request.mWidth = Some(500);
  request.mHeight = Some(400);
  request.mWidthIsInner = true;
  request.mHeightIsInner = true;
  nsTArray<LayoutDeviceIntPoint> others;
  others.AppendElement(LayoutDeviceIntPoint(-8, -8));
  for (size_t i = 0; i < std::size(retail); i++) {
    SCOPED_TRACE(i + 1);
    const LayoutDeviceIntPoint position = gfx::StealthDeclaredPopupPosition(
        request, frame, avail, 1.0f,
        Span<const LayoutDeviceIntPoint>(others.Elements(), others.Length()));
    EXPECT_EQ(position, retail[i]);
    others.AppendElement(position);
  }
}

// With no size and no position the popup is the maximized window (the work
// area and a border on each side: 1626x1130 at 2x). A height alone sizes that
// axis only and the width stays the stored window's (R(733 * 2) = 1466 at 2x);
// a position alone (left or top, no size) leaves the stored window's size on
// both axes (1466x1008 at 2x): the case no retail run has measured, the model's
// value.
TEST(StealthWindowGeometry, PopupOuterSizeWithoutAGivenSizeIsTheStoredOrTheMaximizedWindow)
{
  const LayoutDeviceIntRect avail(0, 0, 1600, 1104);
  const gfx::StealthWindowFrame frame{13, 1, 140, 58};
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(gfx::StealthPopupRequest(),
                                               frame, avail, 2.0f),
            LayoutDeviceIntSize(1626, 1130));
  gfx::StealthPopupRequest heightOnly;
  heightOnly.mHeight = Some(400);
  heightOnly.mHeightIsInner = true;
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(heightOnly, frame, avail, 2.0f),
            LayoutDeviceIntSize(1466, 952));
  gfx::StealthPopupRequest positionOnly;
  positionOnly.mLeft = Some(100);
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(positionOnly, frame, avail, 2.0f),
            LayoutDeviceIntSize(1466, 1008));
}

TEST(StealthWindowGeometry, PopupOuterSizeIsAtLeast100AndAtMostTheWorkArea)
{
  const LayoutDeviceIntRect avail(0, 0, 1920, 1032);
  const gfx::StealthWindowFrame frame{8, 1, 72, 31};
  gfx::StealthPopupRequest tiny;
  tiny.mWidth = Some(10);
  tiny.mHeight = Some(10);
  tiny.mWidthIsInner = true;
  tiny.mHeightIsInner = true;
  // 100 + chrome (16, 80) at scale 1.
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(tiny, frame, avail, 1.0f),
            LayoutDeviceIntSize(116, 180));
  gfx::StealthPopupRequest huge;
  huge.mWidth = Some(5000);
  huge.mHeight = Some(5000);
  huge.mWidthIsInner = true;
  huge.mHeightIsInner = true;
  // The inner size is cut so that the window is the work area.
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(huge, frame, avail, 1.0f),
            LayoutDeviceIntSize(1920, 1032));
  // An outer size is the window as it is, at least 100 CSS pixels.
  gfx::StealthPopupRequest outer;
  outer.mWidth = Some(50);
  outer.mHeight = Some(700);
  EXPECT_EQ(gfx::StealthDeclaredPopupOuterSize(outer, frame, avail, 1.0f),
            LayoutDeviceIntSize(100, 700));
}

// The declared outer of a popup is the stored one; the inner size stays real.
TEST(StealthWindowGeometry, ADeclaredPopupOuterSizeIsWhatTheWindowAnswers)
{
  const RetailScale& r = kRetail[3];  // scale 2
  // The client area retail has in this outer size, 1000x799: a window is never
  // smaller than its client area plus its frame.
  gfx::StealthDeclaredWindowState state = Sized(r.mInner);
  state.mPopup = true;
  state.mPopupPosition = Some(LayoutDeviceIntPoint(4, 4));
  state.mPopupOuter = Some(LayoutDeviceIntSize(1026, 952));
  const gfx::StealthDeclaredDimensions d = Declared(r, state, 3);
  EXPECT_EQ(d.mRect, LayoutDeviceIntRect(4, 4, 1026, 952));
  EXPECT_EQ(Css(d.mRect.height, 2.0f), 476);
  // A different real inner size changes nothing of the declared outer size.
  state.mTopInner = LayoutDeviceIntSize(990, 790);
  EXPECT_EQ(Declared(r, state, 3).mRect, d.mRect);
}

// resizeBy(0, 0) asks the declared size: the declared outer size and the real
// window stay as they are. A real window one pixel taller than the declared one
// (953 against 952) stays so.
TEST(StealthWindowGeometry, ResizeByZeroLeavesTheDeclaredOuterAndTheRealWindow)
{
  const LayoutDeviceIntSize declared(1026, 952);
  const LayoutDeviceIntRect declaredRect(4, 4, 1026, 952);
  const LayoutDeviceIntRect real(4, 4, 1026, 953);
  const gfx::StealthOuterRequest zero{Nothing(), Nothing(), Some(1026),
                                      Some(952)};
  EXPECT_EQ(gfx::StealthRequestedOuterSize(zero, declared), declared);
  const gfx::StealthOuterRequest asReal =
      gfx::StealthRealOuterRequest(zero, declaredRect, real);
  EXPECT_EQ(asReal.mWidth, Some(1026));
  EXPECT_EQ(asReal.mHeight, Some(953));

  // resizeBy(100, 50): the declared outer grows by (100, 50), so does the real.
  const gfx::StealthOuterRequest bigger{Nothing(), Nothing(), Some(1126),
                                        Some(1002)};
  EXPECT_EQ(gfx::StealthRequestedOuterSize(bigger, declared),
            LayoutDeviceIntSize(1126, 1002));
  const gfx::StealthOuterRequest biggerReal =
      gfx::StealthRealOuterRequest(bigger, declaredRect, real);
  EXPECT_EQ(biggerReal.mWidth, Some(1126));
  EXPECT_EQ(biggerReal.mHeight, Some(1003));

  // A request that leaves a side out keeps it.
  const gfx::StealthOuterRequest heightOnly{Nothing(), Nothing(), Nothing(),
                                            Some(900)};
  EXPECT_EQ(gfx::StealthRequestedOuterSize(heightOnly, declared),
            LayoutDeviceIntSize(1026, 900));

  // An inner request (the inner size is the same on both sides): the declared
  // outer grows by what the inner size grows by.
  const gfx::StealthOuterRequest inner{Nothing(), Nothing(), Some(1100),
                                       Some(900)};
  EXPECT_EQ(gfx::StealthOuterSizeAfterInnerRequest(
                inner, declared, LayoutDeviceIntSize(1000, 800)),
            LayoutDeviceIntSize(1126, 1052));
  const gfx::StealthOuterRequest same{Nothing(), Nothing(), Some(1000),
                                      Some(800)};
  EXPECT_EQ(gfx::StealthOuterSizeAfterInnerRequest(
                same, declared, LayoutDeviceIntSize(1000, 800)),
            declared);
}

// ---------------------------------------------------------------------------
// The fullscreen window through StealthDeclaredWindowDimensionsNow, on the
// whole declaration.
//
// Now refuses a declaration that is not complete (StealthAssertDeclarationsComplete,
// in the parent process, the first time the engine is on), so a test that
// calls it declares everything that gate reads: the strings (any text, but the
// GPU one, which wants a renderer and a vendor, and the branding one, which is
// a zip with files at its root), the integers above their floors, the
// rasterisation integers, and the scale the declaration was made at
// (StealthScaleMatchesDeclaration). The values are those of the persona of the
// cell, the others are placeholders the gate only tests for being there.
//
// Now has a scale argument on the code before (the nominal scale of the
// browser, which it multiplied by the CSS screen) and none after (it reads the
// declared device screen), so the call goes through the overload the code has.
namespace {

template <typename State>
auto StealthTestDeclaredNowOf(
    [[maybe_unused]] float aNominalScale, const State& aState, int)
    -> decltype(gfx::StealthDeclaredWindowDimensionsNow(aState)) {
  return gfx::StealthDeclaredWindowDimensionsNow(aState);
}

template <typename State>
auto StealthTestDeclaredNowOf(float aNominalScale, const State& aState, long)
    -> decltype(gfx::StealthDeclaredWindowDimensionsNow(
        CSSToLayoutDeviceScale(aNominalScale), aState)) {
  return gfx::StealthDeclaredWindowDimensionsNow(
      CSSToLayoutDeviceScale(aNominalScale), aState);
}

}  // namespace

// Fullscreen at 175% on a 1600x1200 screen (capture r14 dpr1.75/1600x1200/a,
// fullscreen_max_in: window_rect [0, 0, 1600, 1200]): Now hands the window the
// declared device screen. The CSS screen is 907x680 (what a page reads, 1600
// over 60 / 34 app units), and the code before took it times the nominal scale,
// RoundedToInt(907 x 1.75, 680 x 1.75) = 1587x1190: the window declared
// 1587x1190 inside a screen of 1600x1200. Expected values are the capture's
// window and the declared screen, written out. The old gate refuses this
// declaration (907 x 1.75 is not the 1600 work area), so on the old code the
// test stops at the gate and the red of the value is the one at 150%.
TEST(StealthWindowGeometry, TheFullscreenWindowAt175IsTheDeclaredDeviceScreenNowHandsOver)
{
  gfx::StealthTestWholeDeclaration declared(1.75f, 907, 680, 1600,
                                           1200, 1600, 1116);
  gfx::StealthDeclaredWindowState state;
  state.mFullscreen = true;
  state.mTopInner = LayoutDeviceIntSize(1600, 1200);
  state.mRealOuter = LayoutDeviceIntSize(1280, 1024);
  const Maybe<gfx::StealthDeclaredDimensions> d =
      StealthTestDeclaredNowOf(1.75f, state, 0);
  ASSERT_TRUE(d.isSome());
  EXPECT_EQ(d->mRect, LayoutDeviceIntRect(0, 0, 1600, 1200));  // before: 1587x1190, if the gate had let it in
}

// Fullscreen at 150% on a 2560x1440 screen (apd 40, a page reads 1707x960): the
// window is the declared 2560x1440, as the retail window fills the monitor
// (widget/nsIWidget.cpp:869). The code before took 1707 x 1.5 = 2560.5, which
// RoundedToInt makes 2561: a window one pixel wider than the screen.
TEST(StealthWindowGeometry, TheFullscreenWindowAt150IsTheDeclaredDeviceScreenNowHandsOver)
{
  gfx::StealthTestWholeDeclaration declared(1.5f, 1707, 960, 2560,
                                           1440, 2560, 1368);
  gfx::StealthDeclaredWindowState state;
  state.mFullscreen = true;
  state.mTopInner = LayoutDeviceIntSize(2560, 1440);
  state.mRealOuter = LayoutDeviceIntSize(1280, 1024);
  const Maybe<gfx::StealthDeclaredDimensions> d =
      StealthTestDeclaredNowOf(1.5f, state, 0);
  ASSERT_TRUE(d.isSome());
  EXPECT_EQ(d->mRect, LayoutDeviceIntRect(0, 0, 2560, 1440));  // before: 2561x1440
}

// No popup is smaller than the smallest window Windows lets a caption window
// be, nor than the client area it shows plus its frame, whatever the page asked
// for. The minimum is SM_CXMINTRACK x SM_CYMINTRACK at the five scales
// (win32kfull 10.0.26100.9974); at scale 1 retail Firefox 159 on Windows reads
// 136x180 after window.open(1x1) and 136x134 after resizeTo(1, 1).
TEST(StealthWindowGeometry, APopupIsNeverSmallerThanWindowsAllows)
{
  const struct {
    int32_t mBorder;
    int32_t mPopupUi;
    int32_t mClientTop;
    int32_t mMinTrackWidth;
    int32_t mMinTrackHeight;
  } cases[] = {{8, 72, 31, 136, 39},
               {9, 89, 38, 166, 47},
               {11, 106, 45, 198, 56},
               {12, 124, 52, 232, 64},
               {13, 140, 58, 258, 71}};
  const LayoutDeviceIntRect maximized(-8, -8, 1936, 1048);
  const LayoutDeviceIntSize screen(1920, 1080);
  for (const auto& c : cases) {
    SCOPED_TRACE(c.mMinTrackWidth);
    const gfx::StealthWindowFrame frame{
        c.mBorder,    1, c.mPopupUi, c.mClientTop, c.mMinTrackWidth,
        c.mMinTrackHeight};
    gfx::StealthDeclaredWindowState state = Sized(LayoutDeviceIntSize(0, 0));
    state.mPopup = true;
    state.mPopupPosition = Some(LayoutDeviceIntPoint(4, 4));
    state.mPopupOuter = Some(LayoutDeviceIntSize(1, 1));
    const LayoutDeviceIntSize chrome(2 * c.mBorder, c.mPopupUi + c.mBorder);
    // No client area yet: the track size, and the frame where it is taller.
    EXPECT_EQ(
        gfx::StealthDeclaredWindowDimensions(frame, maximized, screen, state)
            .mRect.Size(),
        LayoutDeviceIntSize(c.mMinTrackWidth,
                            std::max(c.mMinTrackHeight, chrome.height)));
  }
  // Scale 1, the client area the XUL minimum of browser.xhtml leaves.
  const gfx::StealthWindowFrame frame{8, 1, 72, 31, 136, 39};
  gfx::StealthDeclaredWindowState state = Sized(LayoutDeviceIntSize(120, 100));
  state.mPopup = true;
  state.mPopupOuter = Some(LayoutDeviceIntSize(116, 180));
  EXPECT_EQ(
      gfx::StealthDeclaredWindowDimensions(frame, maximized, screen, state)
          .mRect.Size(),
      LayoutDeviceIntSize(136, 180));
  state.mTopInner = LayoutDeviceIntSize(120, 54);
  state.mPopupOuter = Some(LayoutDeviceIntSize(100, 100));
  EXPECT_EQ(
      gfx::StealthDeclaredWindowDimensions(frame, maximized, screen, state)
          .mRect.Size(),
      LayoutDeviceIntSize(136, 134));
}

// The main window restored from the maximized state (the client chose a
// viewport), around that content. Retail Firefox 159 on Windows, a new profile
// (RetailCaptures run 51382518687, restored-window): outer 1296x936 around
// 1280x843 at scale 1, 1294x741 around 1280x649 at 1.25, 1167x611 around
// 1153x531 at 1.5, 993x514 around 979x435 at 1.75, in CSS px. The bar above
// the content is the normal one in the first two and the compact one, which
// Firefox picks for a short window, in the last two.
namespace {

struct RestoredReading {
  float mScale;
  int32_t mBorder;
  int32_t mNormalUi;
  int32_t mCompactUi;
  LayoutDeviceIntSize mInner;  // the content, device px
  int32_t mUi;                 // the bar retail shows
  int32_t mOuterCssWidth;
  int32_t mOuterCssHeight;
};

const RestoredReading kRestored[] = {
    {1.0f, 8, 85, 73, LayoutDeviceIntSize(1280, 843), 85, 1296, 936},
    {1.25f, 9, 106, 91, LayoutDeviceIntSize(1600, 811), 106, 1294, 741},
    {1.5f, 11, 127, 109, LayoutDeviceIntSize(1729, 797), 109, 1167, 611},
    {1.75f, 12, 149, 128, LayoutDeviceIntSize(1728, 767), 128, 993, 514},
};

gfx::StealthWindowFrame RestoredFrameOf(const RestoredReading& aReading) {
  // maximized_ui and the popup values are not read by the restored rule.
  return gfx::StealthWindowFrame{aReading.mBorder,    1,
                                 1,                   1,
                                 1,                   1,
                                 aReading.mNormalUi,  aReading.mCompactUi,
                                 aReading.mScale};
}

gfx::StealthDeclaredDimensions RestoredDimensions(
    const gfx::StealthWindowFrame& aFrame,
    const gfx::StealthDeclaredWindowState& aState) {
  return gfx::StealthDeclaredWindowDimensions(
      aFrame, LayoutDeviceIntRect(-8, -8, 1936, 1048),
      LayoutDeviceIntSize(1920, 1080), aState);
}

}  // namespace

TEST(StealthWindowGeometry, TheRestoredWindowIsRetailsAtTheFourScales)
{
  for (const RestoredReading& r : kRestored) {
    SCOPED_TRACE(r.mScale);
    gfx::StealthDeclaredWindowState state = Sized(r.mInner);
    state.mRestored = true;
    const gfx::StealthDeclaredDimensions d =
        RestoredDimensions(RestoredFrameOf(r), state);
    EXPECT_EQ(d.mRect.TopLeft(), LayoutDeviceIntPoint(4, 4));
    EXPECT_EQ(d.mRect.Size(),
              r.mInner + LayoutDeviceIntSize(2 * r.mBorder, r.mUi + r.mBorder));
    EXPECT_EQ(gfx::StealthCssOfDevice(d.mRect.Width(), r.mScale),
              r.mOuterCssWidth);
    EXPECT_EQ(gfx::StealthCssOfDevice(d.mRect.Height(), r.mScale),
              r.mOuterCssHeight);
    EXPECT_EQ(d.mClientOffset, LayoutDeviceIntPoint(r.mBorder, 0));
    EXPECT_EQ(d.mChromeOffset, LayoutDeviceIntPoint(0, r.mUi));
  }
}

// gUIDensity compacts a window when 36 / innerHeight > 0.05: 720 CSS px of
// content plus normal bar is normal, one less is compact.
TEST(StealthWindowGeometry, TheRestoredDensityTurnsAt720CssPx)
{
  const gfx::StealthWindowFrame frame = RestoredFrameOf(kRestored[0]);
  gfx::StealthDeclaredWindowState state =
      Sized(LayoutDeviceIntSize(1280, 720 - 85));
  state.mRestored = true;
  EXPECT_EQ(RestoredDimensions(frame, state).mChromeOffset.y.value, 85);
  state.mTopInner.height -= 1;
  EXPECT_EQ(RestoredDimensions(frame, state).mChromeOffset.y.value, 73);
}

// 640 CSS px of content fits both densities: 725 with the normal bar, 713 with
// the compact one. The window keeps the bar it had, as Firefox does from the
// inner height it reads, and leaves it only when the content no longer fits.
TEST(StealthWindowGeometry, TheRestoredDensityInTheBandIsTheOneTheWindowHad)
{
  const gfx::StealthWindowFrame frame = RestoredFrameOf(kRestored[0]);
  gfx::StealthDeclaredWindowState state =
      Sized(LayoutDeviceIntSize(1280, 640));
  state.mRestored = true;
  EXPECT_EQ(RestoredDimensions(frame, state).mChromeOffset.y.value, 85);
  state.mWasCompact = true;
  EXPECT_EQ(RestoredDimensions(frame, state).mChromeOffset.y.value, 73);
  state.mTopInner.height = 720 - 73;
  EXPECT_EQ(RestoredDimensions(frame, state).mChromeOffset.y.value, 85);
}

// The restored state is the browser window's: a popup keeps its own declared
// rect, fullscreen is the screen, and an out-of-process frame has no chrome
// offset.
TEST(StealthWindowGeometry, TheRestoredStateLeavesPopupsFullscreenAndFrames)
{
  const gfx::StealthWindowFrame frame = RestoredFrameOf(kRestored[0]);
  gfx::StealthDeclaredWindowState state = Sized(kRestored[0].mInner);
  state.mRestored = true;

  gfx::StealthDeclaredWindowState bridged = state;
  bridged.mBridged = true;
  EXPECT_EQ(RestoredDimensions(frame, bridged).mChromeOffset,
            LayoutDeviceIntPoint(0, 0));

  gfx::StealthDeclaredWindowState fullscreen = state;
  fullscreen.mFullscreen = true;
  EXPECT_EQ(RestoredDimensions(frame, fullscreen).mRect,
            LayoutDeviceIntRect(0, 0, 1920, 1080));

  gfx::StealthDeclaredWindowState popup = state;
  popup.mPopup = true;
  gfx::StealthDeclaredWindowState notRestored = popup;
  notRestored.mRestored = false;
  EXPECT_EQ(RestoredDimensions(frame, popup).mRect,
            RestoredDimensions(frame, notRestored).mRect);
}

