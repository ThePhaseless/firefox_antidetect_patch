/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHWINDOWARITHMETIC_H
#define GFX_STEALTHWINDOWARITHMETIC_H

#include "Units.h"
#include "mozilla/Maybe.h"

namespace mozilla {
namespace gfx {

// Also read by the gate and the popup arithmetic.
int32_t AppUnitsPerDevPixelAt(float aScale);

/**
 * The window frame and the maximized window, in DEVICE pixels.
 *
 * One function per fact, read by everyone who can be asked it, instead of each
 * caller reading the prefs for itself. That is not tidiness. On 2026-08-09 three
 * DOM getters were moved onto the declaration - screenX/screenY,
 * mozInnerScreenX and mozInnerScreenY - and the event path was not, because
 * nothing connected the two in the source. The result was a contradiction a
 * page reads with one subtraction:
 *
 *     event.screenX - event.clientX === window.mozInnerScreenX
 *
 * holds on every real Firefox, because both sides come from the same widget.
 * With the geometry declared in one place and the events still asking the
 * widget, it held on NONE of 45 events on Windows and none of 20 on Linux,
 * against 0 failures out of 6 on stock.
 *
 * DEVICE pixels since firefox-38 (known bugs B258, B261). The previous
 * declaration was four CSS integers - a window at (0, 0), no side border, the
 * content 85 below - read the same for every window. Retail Firefox 151 on
 * Windows 11, measured at the four persona scales, says otherwise: a maximized
 * window sits a resize border OFF the screen on three sides (-8 at 100%) and is
 * two borders wider than the work area; its content starts 85 device pixels
 * below the screen top at 100% and 107 at 125%, i.e. 85.6 CSS, a value no CSS
 * integer can carry; and a popup has its own frame and its own position. In
 * device pixels that is one rule, and each reader converts with its window's
 * own scale and Gecko's rounding, as it does for the real values.
 *
 * Nothing() when the engine is off, which is stock Firefox and not an
 * incomplete declaration. When the engine is on they never fall back: a missing
 * declaration goes to StealthAssertDeclarationsComplete(), and the gate has
 * already refused at launch in the parent.
 */
struct StealthWindowFrame {
  // Invisible resize border, on the left, right and bottom of every window and
  // on the top of a popup.
  int32_t mBorder;
  // A maximized window: from the screen top to the content top.
  int32_t mMaximizedUi;
  // A popup: from the window top (border included) to the content top.
  int32_t mPopupUi;
  // A popup: from the window top (border included) to the top of its client
  // area. An out-of-process frame that has not received its first matrix reads
  // the client origin: the popup's position plus (mBorder, mPopupClientTop).
  int32_t mPopupClientTop;
  // The smallest window with a caption Windows allows, the outer size
  // (SM_CXMINTRACK, SM_CYMINTRACK at the declared scale). The real window is
  // clamped to it on every platform, and a popup's declared outer size too.
  int32_t mMinTrackWidth = 0;
  int32_t mMinTrackHeight = 0;
  // A restored main window: from the window top to the content top, at the
  // normal and at the compact UI density, and the scale (CSS to device) the
  // density rule reads its height at.
  int32_t mNormalUi = 0;
  int32_t mCompactUi = 0;
  float mScale = 1.0f;
};
Maybe<StealthWindowFrame> StealthDeclaredWindowFrame();

/**
 * The maximized main window: (-border, -border), the work area plus a border on
 * each side. Device pixels; the caller divides by its window's scale.
 */
Maybe<LayoutDeviceIntRect> StealthDeclaredMaximizedWindow();

/**
 * The top-left of the maximized main window: (-border, -border). Pure: the one
 * place the maximized window's position is written, read by
 * StealthDeclaredMaximizedWindow and StealthDeclaredClientOrigin.
 */
LayoutDeviceIntPoint StealthMaximizedWindowTopLeft(
    const StealthWindowFrame& aFrame);

/**
 * The declared content origin D on screen, in device pixels: (0, 0) in
 * fullscreen; a popup's position plus (border, popup UI); the maximized
 * window's content (0, maximized UI) otherwise. Pure. The one place D is
 * written: the chrome offset of a declared window is D minus the client origin.
 */
LayoutDeviceIntPoint StealthDeclaredContentOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen);

/**
 * The declared CLIENT origin on screen, in device pixels: the top-left of the
 * top-level window's client area, which is where an out-of-process iframe that
 * has laid out but has not received its first matrix reads mozInnerScreenX/Y
 * (round 7 of the retail captures, WINDOW_GEOMETRY_FRAME_EARLY.csv: Mozilla's
 * matrix is then Translation(0), so the frame reads the window's client
 * origin). Fullscreen: (0, 0), the content is the screen. A popup (its declared
 * position in aPopupWindowOrigin): that position plus (border, popup client
 * top). The maximized main window: the declared maximized window's top-left
 * plus (border, border), which is (0, 0). Pure.
 */
LayoutDeviceIntPoint StealthDeclaredClientOrigin(
    const StealthWindowFrame& aFrame,
    const Maybe<LayoutDeviceIntPoint>& aPopupWindowOrigin, bool aFullscreen);

/**
 * The size a window a profile has never stored gets from browser-init.js
 * (onBeforeInitialXULLayout, :129-135), on the declared work area in CSS
 * pixels: the width attribute is min(0.9 * availWidth, 1280) and the height
 * min(0.9 * availHeight, 1040), both read as integers (truncated), and the
 * window is maximized only when the width is below 1280 AND the height is
 * below 1040 (compared before the truncation, as the script does).
 */
struct StealthFreshProfile {
  CSSIntSize mSize;
  bool mMaximized;
};
StealthFreshProfile StealthFreshProfileSize(const CSSIntSize& aAvailCss);

/**
 * The margins from the client area to the window of a top-level window in its
 * normal size mode, as Windows 11 builds them (nsWindow::
 * NormalSizeModeClientToWindowMargin), from the declared frame. A window
 * without a custom titlebar (a popup a page opens) has the resize border on
 * the left, right and bottom and, on top, the declared client top (border and
 * caption, mPopupClientTop). A window with a custom titlebar (the main
 * window) has the border on the left, right and bottom and nothing on top: the
 * titlebar is the page's own (DefaultMargins() minus NormalWindowNonClientOffset()
 * is zero on top). Pure.
 */
LayoutDeviceIntMargin StealthDeclaredClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar);

/**
 * The same margins for a window in the maximized size mode: the window sits a
 * resize border off the screen on every side (StealthDeclaredMaximizedWindow),
 * so the client area is the window less a border on the left, right and bottom
 * and, on top, the border for a window with a custom titlebar (the page's own
 * titlebar starts at the screen top) or the declared client top for a popup
 * (its caption). A maximized popup of no size is the work area plus a border
 * on each side, and its client area the work area less the caption. Pure.
 */
LayoutDeviceIntMargin StealthDeclaredMaximizedClientToWindowMargin(
    const StealthWindowFrame& aFrame, bool aCustomTitlebar);

// What the page reads of a device size, CSS pixels: R(device * apd / 60), apd
// the app units per device pixel at aScale (nsDeviceContext, as
// CSSIntRect::FromAppUnitsRounded); at 1.75 apd is 34, so 1600 reads 907.
int32_t StealthCssOfDevice(int32_t aDevice, float aScale);

/**
 * Does a window answer the DECLARED outer size, or its own real one?
 *
 * The declaration stands in for a real window that exists. In a content
 * process the outer size of an out-of-process iframe is whatever the parent
 * last sent (BrowserChild::RecvUpdateDimensions); until the first message the
 * rect is empty, and retail answers outerWidth/outerHeight 0x0 together with
 * innerWidth/innerHeight 0x0. aRealOuter is that real size (the tree owner's
 * GetSize(), device pixels). 0x0 is "the window has no size yet": a real 0
 * stays 0, as on retail, and the declared window is not put over it - a page
 * would read an outer window of 1936x1048 around an inner one of 0x0, which
 * no retail window is. Any other real size is replaced by the declaration,
 * unchanged.
 */
bool StealthOuterSizeIsDeclared(const LayoutDeviceIntSize& aRealOuter);

/**
 * The state of the top-level window that the declared window is built from.
 * Everything in it is the top's DECLARED state, except the top's real inner
 * size, which only sizes a popup (layout depends on it, so it stays real) and
 * the real outer size, which only says whether a window has a size yet.
 */
struct StealthDeclaredWindowState {
  // Was the top-level window opened as a popup (window.open with features)?
  bool mPopup = false;
  // The popup's declared position, device px; Nothing() until it is declared
  // (the guard: Firefox's markup position, kStealthPopupXulPosition).
  Maybe<LayoutDeviceIntPoint> mPopupPosition;
  // The popup's declared outer size, device px; Nothing() until it is declared
  // (the guard: the top's inner size plus the declared frame).
  Maybe<LayoutDeviceIntSize> mPopupOuter;
  // Was the browser window restored from the maximized state? Read for a main
  // window only: a popup has a declared rect of its own.
  bool mRestored = false;
  // The bar the restored window showed before the client's content: compact?
  bool mWasCompact = false;
  // Is the top-level window in fullscreen (the top-level widget's size mode)?
  bool mFullscreen = false;
  // The top's real inner size, device px. Read for a popup and for a restored
  // main window.
  LayoutDeviceIntSize mTopInner;
  // The real outer size of the window being declared, device px. 0x0 is a
  // window that has not been sized yet (StealthOuterSizeIsDeclared).
  LayoutDeviceIntSize mRealOuter;
  // Is the window an out-of-process frame in the top-level one? Its chrome
  // offset is 0 (BrowserChild asserts it): the frame's place in the top
  // document is in the matrix it receives, and the top's chrome offset is
  // carried by the top tab alone.
  bool mBridged = false;
};

/**
 * What the parent sends a content process in a DimensionInfo about the window,
 * declared: the outer rect (position and size), the client offset (the window
 * origin W is rect.TopLeft() + clientOffset) and the chrome offset.
 */
struct StealthDeclaredDimensions {
  LayoutDeviceIntRect mRect;
  LayoutDeviceIntPoint mClientOffset;
  LayoutDeviceIntPoint mChromeOffset;
};

/**
 * The declared window of a top-level window, device pixels. Pure: the declared
 * frame, the declared maximized window and the declared screen are arguments.
 * It never reads the real position of anything, so it gives the same answer
 * whatever real rect it is asked about.
 *
 *   maximized: rect = aMaximized; client offset = client origin - rect origin
 *     = (border, border); chrome offset (0, maximized UI).
 *   restored: rect = ((4, 4), top inner + (2 border, ui + border)), where ui
 *     is the normal one when (top inner height + normal ui), in CSS px, is at
 *     least 720, the compact one below (browser.js gUIDensity, 36 / H > 0.05);
 *     client offset (border, 0), the custom titlebar leaving no top margin;
 *     chrome offset (0, ui).
 *   popup: rect = (declared position, declared outer size (the guard: top
 *     inner + (2 border, popup UI + border))); client offset (border, client top); chrome offset
 *     (0, popup UI - client top).
 *   fullscreen: rect = (0, 0, aScreen); both offsets 0.
 *
 * A window with no real size yet (mRealOuter 0x0) stays empty: f(0x0) = 0x0,
 * and its offsets are 0, as on retail before the first layout.
 */
StealthDeclaredDimensions StealthDeclaredWindowDimensions(
    const StealthWindowFrame& aFrame, const LayoutDeviceIntRect& aMaximized,
    const LayoutDeviceIntSize& aScreen, const StealthDeclaredWindowState& aState);

/**
 * StealthDeclaredWindowDimensions with the declared frame, maximized window
 * and screen of the prefs; the screen is the declared one in device pixels
 * (StealthDeclaredScreenDeviceRect), never the CSS screen times a scale.
 * Nothing() when the engine is off.
 */
Maybe<StealthDeclaredDimensions> StealthDeclaredWindowDimensionsNow(
    const StealthDeclaredWindowState& aState);

/**
 * A window.moveTo/moveBy/resizeTo/resizeBy request, in declared space, as the
 * content process sends it: each coordinate is absolute, device px, and only
 * the ones the page changed are present.
 */
struct StealthOuterRequest {
  Maybe<int32_t> mX;
  Maybe<int32_t> mY;
  Maybe<int32_t> mWidth;
  Maybe<int32_t> mHeight;
};

/**
 * The same request for the real window. The page sees the declared outer rect
 * aDeclared and the window really has aReal, so a coordinate the page moves by
 * d moves the real window by d: real = aReal + (request - aDeclared), on each
 * axis. For the size that is the request, minus the declared frame, plus the
 * real frame, when the inner size is the same on both sides. Pure.
 */
StealthOuterRequest StealthRealOuterRequest(
    const StealthOuterRequest& aRequest, const LayoutDeviceIntRect& aDeclared,
    const LayoutDeviceIntRect& aReal);

/**
 * The popup's new declared outer size after an OUTER request (resizeTo,
 * resizeBy): the requested sides over the current ones.
 */
LayoutDeviceIntSize StealthRequestedOuterSize(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntSize& aDeclaredOuter);

/**
 * The same after an INNER request: the declared window grows by what the inner
 * size grows by (aTopInner is the inner size before the request).
 */
LayoutDeviceIntSize StealthOuterSizeAfterInnerRequest(
    const StealthOuterRequest& aInnerRequest,
    const LayoutDeviceIntSize& aDeclaredOuter,
    const LayoutDeviceIntSize& aTopInner);

/**
 * The popup's new declared position after a request: the requested
 * coordinates over the current declared position. Nothing() when the request
 * moves nothing.
 */
Maybe<LayoutDeviceIntPoint> StealthRequestedPosition(
    const StealthOuterRequest& aRequest,
    const LayoutDeviceIntPoint& aDeclaredPosition);

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHWINDOWARITHMETIC_H
