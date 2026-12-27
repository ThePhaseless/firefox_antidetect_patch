/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclarationGate.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include "mozilla/AppUnits.h"
#include "mozilla/StaticPrefs_layout.h"
#include "mozilla/StaticPrefs_zoom.h"

namespace mozilla {
namespace gfx {

namespace {

// The scale a window is sized at: nsIBaseWindow::
// UnscaledDevicePixelsPerCSSPixel, the
// widget's scale through the whole app units per device pixel, 60 / apd, as
// the float that CSSToLayoutDeviceScale holds. That is the whole scale only
// while the system zoom of LookAndFeel::SystemZoomSettings is 1: the zoom is
// the text scale factor, which the core
// declares as 100 (invisible_core/_fpforge/profile.py, text_scale), and a
// declared text size above 100 would multiply it. AppWindow and
// nsWindowWatcher::SizeOpenedWindow convert CSS to device pixels and back with
// it, so every conversion of the window arithmetic below goes through this one
// formula; the nominal scale is only what Mozilla itself takes from the screen
// (Screen::GetCSSToDesktopScale), and it is named where that is the case.
// STEALTH-MIRROR(widget-css-to-device-scale)
// nsIBaseWindow::UnscaledDevicePixelsPerCSSPixel of nsIBaseWindow.cpp at
// FIREFOX_159_0_RELEASE.
float LivedScale(float aScale) {
  return float(double(AppUnitsPerCSSPixel()) /
               double(AppUnitsPerDevPixelAt(aScale)));
}

// CSS to device pixels the way AppWindow::SizeShell and SizeOpenedWindow do:
// RoundedToInt(CSSIntSize * scale) and
// (CSSCoord(width) * scale).Rounded(), the
// product in float, rounded half up.
// STEALTH-MIRROR(appwindow-size-shell) AppWindow::SizeShell of AppWindow.cpp at
// FIREFOX_159_0_RELEASE.
// STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of nsWindowWatcher.cpp
// at FIREFOX_159_0_RELEASE.
int32_t WindowDeviceOfCss(int32_t aCss, float aScale) {
  return int32_t(std::floor(double(float(aCss) * LivedScale(aScale)) + 0.5));
}

// Device to CSS pixels the way AppWindow and SizeOpenedWindow do:
// RoundedToInt(LayoutDeviceIntSize / scale) and NSToIntRound(inner /
// scale.scale) of the persisted size, the quotient
// in float, rounded half up. A page does not read a window through this: it
// reads it through the app units of its presentation (StealthCssOfDevice).
// STEALTH-MIRROR(appwindow-size-shell) AppWindow::SizeShell of AppWindow.cpp at
// FIREFOX_159_0_RELEASE.
// STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of nsWindowWatcher.cpp
// at FIREFOX_159_0_RELEASE.
int32_t WindowCssOfDevice(int32_t aDevice, float aScale) {
  return int32_t(std::floor(float(aDevice) / LivedScale(aScale) + 0.5f));
}

// CSS to device pixels at the NOMINAL scale of the declared screen, which is
// what Mozilla's own code takes from the Screen: (CSSCoord(n) *
// screen->GetCSSToDesktopScale()).Rounded() (AppWindow.cpp:1391-1395,
// nsWindowWatcher.cpp:2377, :2430-2433). The declared Screen holds
// layout.css.devPixelsPerPx as it is (widget/StealthDeclaredScreen.cpp:42-50),
// as the retail Screen holds the widget's scale, and the desktop pixel of a
// Windows window is its device pixel.
int32_t ScreenDeviceOfCss(int32_t aCss, float aNominalScale) {
  return int32_t(std::floor(double(float(aCss) * aNominalScale) + 0.5));
}

// The work area in CSS pixels as nsWindowWatcher::SizeOpenedWindow clamps a
// window with it: the device work area over the screen's nominal scale, a
// float that is not rounded. It is not what a
// page reads of screen.availWidth (StealthCssOfDevice): at 1.75 a 1116 pixel
// work area is 637.7 here and 632 there.
// STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of nsWindowWatcher.cpp
// at FIREFOX_159_0_RELEASE.
float ScreenCssSize(int32_t aAvailDevice, float aNominalScale) {
  return float(aAvailDevice) / aNominalScale;
}

}  // namespace

int32_t StealthClampPopupAxis(int32_t aPosition, int32_t aWindowSize,
                              int32_t aAvailStart, int32_t aAvailEnd) {
  // nsWindowWatcher.cpp, the same order: the end first, then the
  // start, so a window larger than the work area keeps its start on screen.
  // STEALTH-MIRROR(popup-clamp-axis) SizeOpenedWindow of nsWindowWatcher.cpp at
  // FIREFOX_159_0_RELEASE.
  int32_t position = aPosition;
  if (int64_t(position) + int64_t(aWindowSize) > int64_t(aAvailEnd)) {
    position = aAvailEnd - aWindowSize;
  }
  if (position < aAvailStart) {
    position = aAvailStart;
  }
  return position;
}

LayoutDeviceIntPoint StealthStaggerPopupPosition(
    const LayoutDeviceIntPoint& aStart, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers,
    const LayoutDeviceIntSize& aWindowSize, const LayoutDeviceIntRect& aAvail) {
  // AppWindow::StaggerPosition. The constants are
  // CSS pixels turned into device pixels with the screen's scale, the nominal
  // one, (CSSCoord(n) * screen->GetCSSToDesktopScale()).Rounded(); the window's
  // size is the CSS size
  // LoadPositionFromXUL gives it, RoundedToInt(devRect.Size() / scale) at the
  // scale the window is sized at, and is turned
  // into desktop pixels with the screen's scale again.
  // STEALTH-MIRROR(appwindow-stagger-position) AppWindow::StaggerPosition of
  // AppWindow.cpp at FIREFOX_159_0_RELEASE.
  const int32_t kOffset =
      ScreenDeviceOfCss(kStealthPopupStaggerOffsetCss, aScale);
  const int32_t kSlop = ScreenDeviceOfCss(kStealthPopupStaggerSlopCss, aScale);
  if (kOffset < 1) {
    // Firefox would never leave its loop; no declared scale gets here.
    return aStart;
  }
  const int32_t specWidth =
      ScreenDeviceOfCss(WindowCssOfDevice(aWindowSize.width, aScale), aScale);
  const int32_t specHeight =
      ScreenDeviceOfCss(WindowCssOfDevice(aWindowSize.height, aScale), aScale);

  int32_t x = aStart.x;
  int32_t y = aStart.y;
  int bouncedX = 0;  // bounced off the vertical edge of the screen
  int bouncedY = 0;  // bounced off the horizontal edge
  bool keepTrying;
  // Firefox's loop ends by its bounces; the count only bounds a work area too
  // small for the window.
  int guard = 10000;
  do {
    keepTrying = false;
    for (const LayoutDeviceIntPoint& other : aOthers) {
      if (std::abs(other.x - x) <= kSlop && std::abs(other.y - y) <= kSlop) {
        // Collision: offset and start over.
        if (bouncedX & 0x1) {
          x -= kOffset;
        } else {
          x += kOffset;
        }
        y += kOffset;

        // Moving right and past the edge: bounce.
        if (!(bouncedX & 0x1) && (x + specWidth) > aAvail.XMost()) {
          x = aAvail.XMost() - specWidth;
          ++bouncedX;
        }
        // Moving left and past the edge: bounce.
        if ((bouncedX & 0x1) && x < aAvail.X()) {
          x = aAvail.X();
          ++bouncedX;
        }
        // At the bottom: back to the top.
        if (y + specHeight > aAvail.YMost()) {
          y = aAvail.Y();
          ++bouncedY;
        }
        keepTrying = bouncedX < 2 || bouncedY == 0;
        break;
      }
    }
  } while (keepTrying && --guard > 0);
  return LayoutDeviceIntPoint(x, y);
}

LayoutDeviceIntPoint StealthConstrainPopupPosition(
    const LayoutDeviceIntPoint& aPoint, const LayoutDeviceIntSize& aWindowSize,
    const LayoutDeviceIntRect& aAvail, int32_t aBorder) {
  // nsWindow::ConstrainPosition: a window at (0, 0)
  // is left alone; the work area is inflated by the resize border on the
  // left, right and bottom; ConstrainPositionToBounds
  // keeps the window in it, the end first and then the start.
  // STEALTH-MIRROR(nswindow-constrain-position) nsWindow::ConstrainPosition of
  // nsWindow.cpp at FIREFOX_159_0_RELEASE.
  // STEALTH-MIRROR(nsiwidget-constrain-to-bounds)
  // nsIWidget::ConstrainPositionToBounds of nsIWidget.cpp at
  // FIREFOX_159_0_RELEASE.
  if (aPoint.x == 0 && aPoint.y == 0) {
    return aPoint;
  }
  const LayoutDeviceIntRect screen(aAvail.X() - aBorder, aAvail.Y(),
                                   aAvail.Width() + 2 * aBorder,
                                   aAvail.Height() + aBorder);
  const int32_t width = std::max(aWindowSize.width, 1);
  const int32_t height = std::max(aWindowSize.height, 1);
  const int32_t maxX = screen.XMost() - width;
  const int32_t maxY = screen.YMost() - height;
  LayoutDeviceIntPoint point = aPoint;
  if (point.x >= maxX) {
    point.x = maxX;
  }
  if (point.x < screen.X()) {
    point.x = screen.X();
  }
  if (point.y >= maxY) {
    point.y = maxY;
  }
  if (point.y < screen.Y()) {
    point.y = screen.Y();
  }
  return point;
}

bool StealthPopupOpensMaximized(const StealthPopupRequest& aRequest) {
  return aRequest.mLeft.isNothing() && aRequest.mTop.isNothing() &&
         aRequest.mWidth.isNothing() && aRequest.mHeight.isNothing();
}

namespace {

// The popup the model sizes: the outer window in device pixels, and the size
// in CSS pixels that SizeOpenedWindow clamps its position with.
struct DeclaredPopupWindow {
  LayoutDeviceIntSize mOuter;
  CSSIntSize mWindowCss;
};

// The size a popup is born with from the window store, which a maximized main
// window filled with its restored size (StealthStoredWindowOuterSize).
CSSIntSize DeclaredPopupSpec(const StealthWindowFrame& aFrame,
                             const CSSIntSize& aAvailCss, float aScale) {
  const LayoutDeviceIntMargin mainMargin =
      StealthDeclaredClientToWindowMargin(aFrame, true);
  return StealthStoredWindowOuterSize(
      aAvailCss,
      LayoutDeviceIntSize(mainMargin.LeftRight(), mainMargin.TopBottom()),
      aScale);
}

DeclaredPopupWindow DeclaredPopupWindowOf(const StealthPopupRequest& aRequest,
                                          const StealthWindowFrame& aFrame,
                                          const LayoutDeviceIntRect& aAvail,
                                          float aScale) {
  // The maximized window: the work area and a border on each side.
  if (StealthPopupOpensMaximized(aRequest)) {
    const LayoutDeviceIntSize maximized(aAvail.Width() + 2 * aFrame.mBorder,
                                        aAvail.Height() + 2 * aFrame.mBorder);
    return DeclaredPopupWindow{
        maximized, CSSIntSize(WindowCssOfDevice(maximized.width, aScale),
                              WindowCssOfDevice(maximized.height, aScale))};
  }
  // The work area in CSS pixels, as screen.availWidth/availHeight answer it
  // (nsScreen, app units).
  const CSSIntSize availCss(StealthCssOfDevice(aAvail.Width(), aScale),
                            StealthCssOfDevice(aAvail.Height(), aScale));
  const LayoutDeviceIntMargin margin =
      StealthDeclaredClientToWindowMargin(aFrame, false);
  StealthPopupSizingInput input;
  input.mScale = aScale;
  input.mAvailCss = availCss;
  input.mAvailDevice = aAvail.Size();
  input.mNonClient =
      LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom());
  // The popup's toolbar: from the client top to the content top.
  input.mToolbar =
      LayoutDeviceIntSize(0, aFrame.mPopupUi - aFrame.mPopupClientTop);
  input.mSpec = DeclaredPopupSpec(aFrame, availCss, aScale);

  // An inner size is the model's. An outer size is the window itself
  // (SizeOpenedWindow sets it as it is, nsWindowWatcher.cpp:2467-2489): at
  // least 100, and, when that is more than the work area is in CSS pixels
  // (ScreenCssSize), the work area cut to a whole number (:2399-2407); the
  // position clamp reads the size before that cut.
  StealthPopupAsk ask;
  if (aRequest.mWidth && aRequest.mWidthIsInner) {
    ask.mWidth = aRequest.mWidth;
  }
  if (aRequest.mHeight && aRequest.mHeightIsInner) {
    ask.mHeight = aRequest.mHeight;
  }
  const StealthPopupSizing sizing = StealthPopupWindowSize(input, ask);
  struct Axis {
    int32_t mOuter;
    int32_t mWindowCss;
  };
  const auto axis = [&](const Maybe<int32_t>& aGiven, bool aInner,
                        int32_t aModel, int32_t aModelCss,
                        int32_t aAvailDevice) -> Axis {
    if (!aGiven || aInner) {
      return Axis{aModel, aModelCss};
    }
    const int32_t asked = std::max(*aGiven, kStealthPopupMinContentCss);
    const float availCss = ScreenCssSize(aAvailDevice, aScale);
    const int32_t sized = float(asked) > availCss ? int32_t(availCss) : asked;
    return Axis{WindowDeviceOfCss(sized, aScale), asked};
  };
  const Axis x = axis(aRequest.mWidth, aRequest.mWidthIsInner,
                      sizing.mWindow.width, sizing.mWindowCss.width,
                      aAvail.Width());
  const Axis y = axis(aRequest.mHeight, aRequest.mHeightIsInner,
                      sizing.mWindow.height, sizing.mWindowCss.height,
                      aAvail.Height());
  return DeclaredPopupWindow{LayoutDeviceIntSize(x.mOuter, y.mOuter),
                             CSSIntSize(x.mWindowCss, y.mWindowCss)};
}

}  // namespace

LayoutDeviceIntSize StealthDeclaredPopupOuterSize(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale) {
  return DeclaredPopupWindowOf(aRequest, aFrame, aAvail, aScale).mOuter;
}

CSSIntSize StealthFreshPopupSpec(const CSSIntSize& aAttribute,
                                 const LayoutDeviceIntSize& aNonClient,
                                 float aScale) {
  // The outer size plus the outer-to-inner difference, which Mozilla reads
  // back as RoundedToInt(difference / scale)
  // (GetOuterToInnerSizeDifferenceInCSSPixels, AppWindow.cpp:379-383).
  return CSSIntSize(
      aAttribute.width + WindowCssOfDevice(aNonClient.width, aScale),
      aAttribute.height + WindowCssOfDevice(aNonClient.height, aScale));
}

CSSIntSize StealthStoredWindowOuterSize(const CSSIntSize& aAvailCss,
                                        const LayoutDeviceIntSize& aNonClient,
                                        float aScale) {
  // The window browser-init sizes (the attribute is the client size, so the
  // outer size is the attribute plus the rounded frame), in device pixels
  // (AppWindow::SizeShell); what is stored is its
  // client size over the scale, NSToIntRound(inner / scale)
  // (MaybeSavePersistentPositionAndSize), and the
  // rounded frame is added again when the next window reads it.
  // STEALTH-MIRROR(appwindow-saved-size)
  // AppWindow::MaybeSavePersistentPositionAndSize of AppWindow.cpp at
  // FIREFOX_159_0_RELEASE.
  const CSSIntSize spec = StealthFreshPopupSpec(
      StealthFreshProfileSize(aAvailCss).mSize, aNonClient, aScale);
  const auto stored = [&](int32_t aSpec, int32_t aNonClientDevice) {
    const int32_t window = WindowDeviceOfCss(aSpec, aScale);
    return WindowCssOfDevice(window - aNonClientDevice, aScale) +
           WindowCssOfDevice(aNonClientDevice, aScale);
  };
  return CSSIntSize(stored(spec.width, aNonClient.width),
                    stored(spec.height, aNonClient.height));
}

Maybe<StealthStoredWindow> StealthStoredMainWindow() {
  if (!StealthEngineActive()) {
    return Nothing();
  }
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  const Maybe<LayoutDeviceIntRect> avail = StealthDeclaredAvailDeviceRect();
  const float scale = StaticPrefs::layout_css_devPixelsPerPx();
  if (frame.isNothing() || avail.isNothing() || !(scale > 0.0f)) {
    return Nothing();
  }
  // browser-init reads screen.availWidth/availHeight: what a page reads.
  const CSSIntSize availCss(StealthCssOfDevice(avail->Width(), scale),
                            StealthCssOfDevice(avail->Height(), scale));
  const LayoutDeviceIntMargin margin =
      StealthDeclaredClientToWindowMargin(*frame, true);
  return Some(StealthStoredWindow{
      StealthStoredWindowOuterSize(
          availCss, LayoutDeviceIntSize(margin.LeftRight(), margin.TopBottom()),
          scale),
      kStealthPopupXulPosition, kStealthPopupXulPosition});
}

StealthPopupSizing StealthPopupWindowSize(const StealthPopupSizingInput& aInput,
                                          const StealthPopupAsk& aAsk) {
  const float scale = aInput.mScale;
  // One axis. aSpec and aAvail are CSS pixels (aAvail what a page reads of
  // the work area), aAvailDevice the work area in device pixels, aNonClient
  // and aToolbar device pixels; aBoth says whether both axes were asked.
  struct Axis {
    int32_t mWindow;
    int32_t mContent;
    int32_t mWindowCss;
  };
  const auto axis = [&](const Maybe<int32_t>& aAsked, int32_t aSpec,
                        int32_t aAvail, int32_t aAvailDevice,
                        int32_t aNonClient, int32_t aToolbar,
                        bool aBoth) -> Axis {
    // AppWindow::SetSpecifiedSize cuts the spec to screen.availWidth and
    // SizeShell turns it into device pixels.
    // STEALTH-MIRROR(appwindow-specified-size) AppWindow::SetSpecifiedSize of
    // AppWindow.cpp at FIREFOX_159_0_RELEASE.
    const int32_t w0 = WindowDeviceOfCss(std::min(aSpec, aAvail), scale);
    const int32_t c0 = w0 - aNonClient - aToolbar;
    if (!aAsked) {
      return Axis{w0, c0, WindowCssOfDevice(w0, scale)};
    }
    // The content as Mozilla reads it back: the element's client size (a whole
    // number of CSS pixels, what the page reads) in device pixels
    // (GetPrimaryRemoteTabSize, AppWindow.cpp:2080-2090).
    const int32_t contentDevice =
        WindowDeviceOfCss(StealthCssOfDevice(c0, scale), scale);
    // The chrome in CSS pixels, each term rounded on its own.
    // STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of
    // nsWindowWatcher.cpp at FIREFOX_159_0_RELEASE.
    const int32_t ch =
        WindowCssOfDevice(w0, scale) - WindowCssOfDevice(contentDevice, scale);
    // SizeOpenedWindow: at least 100, and when the window is more than the
    // work area in CSS pixels, the content is the work area less the chrome,
    // cut to a whole number. The position
    // clamp reads the window before that cut.
    // STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of
    // nsWindowWatcher.cpp at FIREFOX_159_0_RELEASE.
    int32_t asked = std::max(*aAsked, kStealthPopupMinContentCss);
    const int32_t windowCss = asked + ch;
    const float availCss = ScreenCssSize(aAvailDevice, scale);
    if (float(asked + ch) > availCss) {
      asked = int32_t(availCss - float(ch));
    }
    if (!aBoth) {
      const int32_t window = WindowDeviceOfCss(asked + ch, scale);
      return Axis{window, window - aNonClient - aToolbar, windowCss};
    }
    const int32_t askedDevice = WindowDeviceOfCss(asked, scale);
    return Axis{w0 + askedDevice - contentDevice,
                askedDevice + c0 - contentDevice, windowCss};
  };
  const bool both = aAsk.mWidth && aAsk.mHeight;
  const Axis x = axis(aAsk.mWidth, aInput.mSpec.width, aInput.mAvailCss.width,
                      aInput.mAvailDevice.width, aInput.mNonClient.width,
                      aInput.mToolbar.width, both);
  const Axis y = axis(aAsk.mHeight, aInput.mSpec.height, aInput.mAvailCss.height,
                      aInput.mAvailDevice.height, aInput.mNonClient.height,
                      aInput.mToolbar.height, both);
  return StealthPopupSizing{LayoutDeviceIntSize(x.mWindow, y.mWindow),
                            LayoutDeviceIntSize(x.mContent, y.mContent),
                            CSSIntSize(x.mWindowCss, y.mWindowCss)};
}

LayoutDeviceIntPoint StealthDeclaredPopupPosition(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers) {
  const int32_t border = aFrame.mBorder;
  if (StealthPopupOpensMaximized(aRequest)) {
    return StealthMaximizedWindowTopLeft(aFrame);
  }
  const CSSIntSize spec = DeclaredPopupSpec(
      aFrame,
      CSSIntSize(StealthCssOfDevice(aAvail.Width(), aScale),
                 StealthCssOfDevice(aAvail.Height(), aScale)),
      aScale);
  const LayoutDeviceIntSize born(WindowDeviceOfCss(spec.width, aScale),
                                 WindowDeviceOfCss(spec.height, aScale));

  // Where the window is when the page's features reach SizeOpenedWindow: the
  // markup's position, staggered, constrained (LoadPositionFromXUL).
  const LayoutDeviceIntPoint base = StealthConstrainPopupPosition(
      StealthStaggerPopupPosition(
          LayoutDeviceIntPoint(kStealthPopupXulPosition,
                               kStealthPopupXulPosition),
          aScale, aOthers, born, aAvail),
      born, aAvail, border);

  // The window's size the clamp of SizeOpenedWindow reads: its CSS size, as the
  // page asked for it plus the chrome, before the work area cuts the content,
  // in desktop pixels at the screen's nominal scale (nsWindowWatcher.cpp:2430-
  // 2433), not the window the model sizes: at 1.75 a 1466 pixel window is
  // clamped as 831 CSS pixels, 1454 pixels (capture r14: left=5000 reads 146).
  const CSSIntSize windowCss =
      DeclaredPopupWindowOf(aRequest, aFrame, aAvail, aScale).mWindowCss;
  const int32_t windowWidth = ScreenDeviceOfCss(windowCss.width, aScale);
  const int32_t windowHeight = ScreenDeviceOfCss(windowCss.height, aScale);

  return LayoutDeviceIntPoint(
      StealthClampPopupAxis(aRequest.mLeft ? *aRequest.mLeft : base.x.value,
                            windowWidth, aAvail.X(), aAvail.XMost()),
      StealthClampPopupAxis(aRequest.mTop ? *aRequest.mTop : base.y.value,
                            windowHeight, aAvail.Y(), aAvail.YMost()));
}

DesktopIntPoint StealthRealPopupPosition(
    const LayoutDeviceIntPoint& aDeclared) {
  // The identity: a real window's desktop to device scale is 1 (the gtest
  // ARealWindowsDesktopPixelIsItsDevicePixel... holds it).
  return DesktopIntPoint(aDeclared.x.value, aDeclared.y.value);
}

}  // namespace gfx
}  // namespace mozilla
