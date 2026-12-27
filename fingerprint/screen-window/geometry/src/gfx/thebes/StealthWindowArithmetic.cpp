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

// Gecko's nsDeviceContext::ComputeAppUnitsPerDevPixelForWidgetScale
// (gfx/src/nsDeviceContext.cpp): the number of app units one device pixel
// spans, a whole number, so the scale a page lives at is
// AppUnitsPerCSSPixel() / this, not the nominal scale.
int32_t AppUnitsPerDevPixelAt(float aScale) {
  return std::max(1, int32_t(std::lround(float(AppUnitsPerCSSPixel()) / aScale)));
}

Maybe<StealthWindowFrame> StealthDeclaredWindowFrame() {
  if (!StealthEngineActive()) {
    // Stock Firefox. Not an incomplete declaration, the absence of one.
    return Nothing();
  }
  const StealthWindowFrame frame{
      StaticPrefs::zoom_stealth_screen_frame_border(),
      StaticPrefs::zoom_stealth_screen_maximized_ui(),
      StaticPrefs::zoom_stealth_screen_popup_ui(),
      StaticPrefs::zoom_stealth_screen_popup_client_top(),
      StaticPrefs::zoom_stealth_screen_min_track_width(),
      StaticPrefs::zoom_stealth_screen_min_track_height(),
      StaticPrefs::zoom_stealth_screen_normal_ui(),
      StaticPrefs::zoom_stealth_screen_compact_ui(),
      StaticPrefs::layout_css_devPixelsPerPx()};
  if (frame.mBorder < 0 || frame.mNormalUi < 1 || frame.mCompactUi < 1 || frame.mMaximizedUi < 1 || frame.mPopupUi < 1 ||
      frame.mPopupClientTop < 1 || frame.mMinTrackWidth < 1 ||
      frame.mMinTrackHeight < 1) {
    // Unreachable in practice: the gate refuses at launch in the parent, so a
    // process that is serving pages has these. Kept as a refusal rather than a
    // fallback, because the day it becomes reachable the right behaviour is
    // still to stop, not to answer with the machine's real window.
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(frame);
}

StealthFreshProfile StealthFreshProfileSize(const CSSIntSize& aAvailCss) {
  // browser-init.js:129-135. The attribute is the double min(avail * 0.9,
  // target), and Firefox reads an attribute as an integer.
  constexpr double kTargetWidth = 1280;
  constexpr double kTargetHeight = 1040;
  const double width = std::min(double(aAvailCss.width) * 0.9, kTargetWidth);
  const double height = std::min(double(aAvailCss.height) * 0.9, kTargetHeight);
  return StealthFreshProfile{CSSIntSize(int32_t(width), int32_t(height)),
                             width < kTargetWidth && height < kTargetHeight};
}

LayoutDeviceIntMargin StealthDeclaredClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar) {
  // LayoutDeviceIntMargin is (top, right, bottom, left).
  return LayoutDeviceIntMargin(aCustomTitlebar ? 0 : aFrame.mPopupClientTop,
                               aFrame.mBorder, aFrame.mBorder, aFrame.mBorder);
}

LayoutDeviceIntMargin StealthDeclaredMaximizedClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar) {
  // The window is a border off the screen on every side, so a window with a
  // custom titlebar has the border on top too; a popup keeps its caption.
  return LayoutDeviceIntMargin(
      aCustomTitlebar ? aFrame.mBorder : aFrame.mPopupClientTop, aFrame.mBorder,
      aFrame.mBorder, aFrame.mBorder);
}

Maybe<LayoutDeviceIntRect> StealthDeclaredMaximizedWindow() {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_avail_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_avail_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  const int32_t b = frame->mBorder;
  const LayoutDeviceIntPoint topLeft = StealthMaximizedWindowTopLeft(*frame);
  return Some(LayoutDeviceIntRect(topLeft.x, topLeft.y, w + 2 * b, h + 2 * b));
}

LayoutDeviceIntPoint StealthMaximizedWindowTopLeft(
    const StealthWindowFrame& aFrame) {
  return LayoutDeviceIntPoint(-aFrame.mBorder, -aFrame.mBorder);
}

LayoutDeviceIntPoint StealthDeclaredContentOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen) {
  // A fullscreen window's content is the screen; the maximized window's
  // starts at the screen's left edge, the UI height below its top; a popup's
  // starts a border in and the popup UI down from wherever the popup really is.
  return aFullscreen ? LayoutDeviceIntPoint(0, 0)
         : aPopupWindowOrigin
             ? *aPopupWindowOrigin +
                   LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mPopupUi)
             : LayoutDeviceIntPoint(0, aFrame.mMaximizedUi);
}

LayoutDeviceIntPoint StealthDeclaredClientOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen) {
  if (aFullscreen) {
    return LayoutDeviceIntPoint(0, 0);
  }
  if (aPopupWindowOrigin) {
    return *aPopupWindowOrigin +
           LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mPopupClientTop);
  }
  return StealthMaximizedWindowTopLeft(aFrame) +
         LayoutDeviceIntPoint(aFrame.mBorder, aFrame.mBorder);
}

namespace {

// R(x), the rounding of Gecko's NSToIntRound.
int32_t RoundHalfUp(double aValue) {
  return int32_t(std::floor(aValue + 0.5));
}

}  // namespace

int32_t StealthCssOfDevice(int32_t aDevice, float aScale) {
  return RoundHalfUp(double(aDevice) * double(AppUnitsPerDevPixelAt(aScale)) /
                     double(AppUnitsPerCSSPixel()));
}

LayoutDeviceIntSize StealthRequestedOuterSize(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntSize& aDeclaredOuter) {
  return LayoutDeviceIntSize(aRequest.mWidth.valueOr(aDeclaredOuter.width),
                             aRequest.mHeight.valueOr(aDeclaredOuter.height));
}

LayoutDeviceIntSize StealthOuterSizeAfterInnerRequest(
    const StealthOuterRequest& aInnerRequest,
    const LayoutDeviceIntSize& aDeclaredOuter,
    const LayoutDeviceIntSize& aTopInner) {
  // The inner size is the same on both sides, so the declared window grows by
  // what the inner size grows by and keeps its declared frame.
  return LayoutDeviceIntSize(
      aDeclaredOuter.width +
          (aInnerRequest.mWidth ? *aInnerRequest.mWidth - aTopInner.width : 0),
      aDeclaredOuter.height +
          (aInnerRequest.mHeight ? *aInnerRequest.mHeight - aTopInner.height
                                 : 0));
}

// browser.js gUIDensity makes a window compact when
// AUTO_COMPACT_REFERENCE_TABSTRIP_HEIGHT / innerHeight exceeds
// browser.compactmode.auto.threshold (firefox.js): 36 / H > 0.05, so H = 720
// CSS px is the lowest normal one. A fresh profile has no browser.uidensity.
static constexpr int32_t kStealthNormalDensityMinInnerCss = 36 * 100 / 5;

bool StealthOuterSizeIsDeclared(const LayoutDeviceIntSize& aRealOuter) {
  return aRealOuter.width != 0 || aRealOuter.height != 0;
}

StealthDeclaredDimensions StealthDeclaredWindowDimensions(
    const StealthWindowFrame& aFrame, const LayoutDeviceIntRect& aMaximized,
    const LayoutDeviceIntSize& aScreen, const StealthDeclaredWindowState& aState) {
  // f(0x0) = 0x0: a window that has no size yet stays empty, with no offsets.
  if (!StealthOuterSizeIsDeclared(aState.mRealOuter)) {
    return StealthDeclaredDimensions{};
  }
  // The popup's position: declared at birth (StealthPlacePopup stores it for
  // every popup whose window it can see), or, as a guard, Firefox's own
  // markup position with no other window to stagger from. Never a position
  // that anything real decided.
  const Maybe<LayoutDeviceIntPoint> popup =
      aState.mPopup
          ? Some(aState.mPopupPosition.valueOr(LayoutDeviceIntPoint(
                kStealthPopupXulPosition, kStealthPopupXulPosition)))
          : Nothing();
  LayoutDeviceIntPoint client =
      StealthDeclaredClientOrigin(aFrame, popup, aState.mFullscreen);
  LayoutDeviceIntPoint content =
      StealthDeclaredContentOrigin(aFrame, popup, aState.mFullscreen);
  LayoutDeviceIntRect rect;
  if (aState.mFullscreen) {
    rect = LayoutDeviceIntRect(LayoutDeviceIntPoint(0, 0), aScreen);
  } else if (popup) {
    // The outer size declared at birth (StealthDeclaredPopupOuterSize), or, as
    // a guard, the top's inner size plus the declared frame.
    const LayoutDeviceIntSize framed =
        aState.mTopInner +
        LayoutDeviceIntSize(2 * aFrame.mBorder,
                            aFrame.mPopupUi + aFrame.mBorder);
    LayoutDeviceIntSize outer = aState.mPopupOuter.valueOr(framed);
    // What a page asked for is not always a size the window can take: Windows
    // gives no caption window less than its minimum track size, and no window
    // is smaller than the client area it shows plus its frame (the XUL minimum
    // of browser.xhtml). Retail Firefox 159 on Windows answers 136x134 to
    // resizeTo(1, 1) on a popup at scale 1.
    outer.width =
        std::max({outer.width, aFrame.mMinTrackWidth, framed.width});
    outer.height =
        std::max({outer.height, aFrame.mMinTrackHeight, framed.height});
    rect = LayoutDeviceIntRect(*popup, outer);
  } else if (aState.mRestored) {
    // The window restored from the maximized state, at the position it was
    // born with, around the content the client's viewport gave it. Firefox
    // picks the density of a restored window from its own inner height, which
    // is the content plus the bar it shows at that moment: where the two
    // densities both fit the content, the window keeps the one it had.
    const int32_t innerCss = StealthCssOfDevice(
        aState.mTopInner.height +
            (aState.mWasCompact ? aFrame.mCompactUi : aFrame.mNormalUi),
        aFrame.mScale);
    const int32_t ui = innerCss >= kStealthNormalDensityMinInnerCss
                           ? aFrame.mNormalUi
                           : aFrame.mCompactUi;
    rect = LayoutDeviceIntRect(
        LayoutDeviceIntPoint(kStealthPopupXulPosition,
                             kStealthPopupXulPosition),
        aState.mTopInner +
            LayoutDeviceIntSize(2 * aFrame.mBorder, ui + aFrame.mBorder));
    client = rect.TopLeft() + LayoutDeviceIntPoint(aFrame.mBorder, 0);
    content = rect.TopLeft() + LayoutDeviceIntPoint(aFrame.mBorder, ui);
  } else {
    rect = aMaximized;
  }
  return StealthDeclaredDimensions{
      rect, client - rect.TopLeft(),
      aState.mBridged ? LayoutDeviceIntPoint() : content - client};
}

Maybe<StealthDeclaredDimensions> StealthDeclaredWindowDimensionsNow(
    const StealthDeclaredWindowState& aState) {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  // The same guard StealthOuterSize had: a declaration that is incomplete
  // refuses here, before a value is handed back.
  StealthAssertDeclarationsComplete();
  const Maybe<LayoutDeviceIntRect> maximized = StealthDeclaredMaximizedWindow();
  // The screen in device pixels is declared (zoom.stealth.screen.device_*), and
  // a fullscreen window is that rect: not the CSS screen times a scale, which
  // is not the declared pixels at a scale whose app units per device pixel are
  // rounded (907 x 1.75 = 1587 for a 1600 pixel screen).
  const Maybe<LayoutDeviceIntRect> screen = StealthDeclaredScreenDeviceRect();
  if (maximized.isNothing() || screen.isNothing()) {
    // Unreachable: the gate refuses at launch without the declaration.
    return Nothing();
  }
  return Some(StealthDeclaredWindowDimensions(*frame, *maximized,
                                              screen->Size(), aState));
}

StealthOuterRequest StealthRealOuterRequest(
    const StealthOuterRequest& aRequest, const LayoutDeviceIntRect& aDeclared,
    const LayoutDeviceIntRect& aReal) {
  const auto toReal = [](const Maybe<int32_t>& aValue, int32_t aDeclaredValue,
                         int32_t aRealValue) -> Maybe<int32_t> {
    return aValue ? Some(aRealValue + (*aValue - aDeclaredValue)) : Nothing();
  };
  return StealthOuterRequest{
      toReal(aRequest.mX, aDeclared.x, aReal.x),
      toReal(aRequest.mY, aDeclared.y, aReal.y),
      toReal(aRequest.mWidth, aDeclared.width, aReal.width),
      toReal(aRequest.mHeight, aDeclared.height, aReal.height)};
}

Maybe<LayoutDeviceIntPoint> StealthRequestedPosition(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntPoint& aDeclaredPosition) {
  if (!aRequest.mX && !aRequest.mY) {
    return Nothing();
  }
  return Some(LayoutDeviceIntPoint(aRequest.mX.valueOr(aDeclaredPosition.x),
                                   aRequest.mY.valueOr(aDeclaredPosition.y)));
}

}  // namespace gfx
}  // namespace mozilla
