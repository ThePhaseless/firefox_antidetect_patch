/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHPOPUPARITHMETIC_H
#define GFX_STEALTHPOPUPARITHMETIC_H

#include "StealthWindowArithmetic.h"
#include "Units.h"
#include "mozilla/Maybe.h"
#include "mozilla/Span.h"
#include "nsPoint.h"

namespace mozilla {
namespace gfx {

/**
 * Where a popup is declared to sit at birth, in DEVICE pixels, computed from
 * declared inputs only (the work area, the frame, the scale, the positions the
 * other browser windows are declared at). Retail's rule, read in the 159
 * source and measured in round 5 (RetailCaptures popup-frame): the markup's
 * position, the stagger, the constrain; then SizeOpenedWindow's clamp. Every
 * constant below is Firefox's own, with its line; none is a pref.
 */

// browser.xhtml:17, screenX="4" screenY="4" on the root, applied by
// AppWindow::LoadPositionFromXUL (AppWindow.cpp:1126-1199) to a popup too.
constexpr int32_t kStealthPopupXulPosition = 4;
// AppWindow::StaggerPosition: the step and the slop,
// in CSS pixels, turned into device pixels with the screen's scale.
// STEALTH-MIRROR(appwindow-stagger-position) AppWindow::StaggerPosition of
// AppWindow.cpp at FIREFOX_159_0_RELEASE.
constexpr int32_t kStealthPopupStaggerOffsetCss = 22;
constexpr int32_t kStealthPopupStaggerSlopCss = 4;
// SizeOpenedWindow: a size the page gave is
// at least 100 CSS pixels.
// STEALTH-MIRROR(sizeopenedwindow-size) SizeOpenedWindow of nsWindowWatcher.cpp
// at FIREFOX_159_0_RELEASE.
constexpr int32_t kStealthPopupMinContentCss = 100;

/**
 * SizeOpenedWindow's clamp of one axis (nsWindowWatcher.cpp): when
 * the window ends past aAvailEnd it is moved back so it ends there, then it
 * does not start before aAvailStart. Device pixels.
 *
 * A copy of Mozilla's arithmetic, kept only for the declared position and the
 * gtests: the source is SizeOpenedWindow (nsWindowWatcher.cpp), which
 * also clamps the real popup window to the work area (the work area of the screen the
 * window is on) right after our hook. At every port,
 * compare this function with those lines: if Mozilla's clamp changes, this copy
 * changes with it, and the gtest
 * TheRealPopupIsAskedForTheDeclaredPositionAndMozillasClampLeavesIt is red
 * until it does.
 *
 * STEALTH-MIRROR(popup-clamp-axis) SizeOpenedWindow, nsWindowWatcher.cpp at FIREFOX_159_0_RELEASE
 */
int32_t StealthClampPopupAxis(int32_t aPosition, int32_t aWindowSize,
                              int32_t aAvailStart, int32_t aAvailEnd);

/**
 * AppWindow::StaggerPosition (AppWindow.cpp:1347-1470) on the declared
 * positions of the other browser windows (aOthers: the maximized main window
 * at (-border, -border), other popups at their declared position, never their
 * real one). The window is aWindowSize device pixels, the screen is aAvail.
 * Returns aStart when nothing collides.
 */
LayoutDeviceIntPoint StealthStaggerPopupPosition(
    const LayoutDeviceIntPoint& aStart, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers,
    const LayoutDeviceIntSize& aWindowSize, const LayoutDeviceIntRect& aAvail);

/**
 * nsWindow::ConstrainPosition on Windows (nsWindow.cpp:2318-2381) with
 * nsIWidget::ConstrainPositionToBounds (nsIWidget.cpp:1724-1755): the work
 * area inflated by the resize border (aBorder: left, right and bottom), the
 * window kept inside it; a window at (0, 0) is left alone.
 */
LayoutDeviceIntPoint StealthConstrainPopupPosition(
    const LayoutDeviceIntPoint& aPoint, const LayoutDeviceIntSize& aWindowSize,
    const LayoutDeviceIntRect& aAvail, int32_t aBorder);

/**
 * Where the REAL popup window is asked to go: the declared position. Mozilla's
 * own conversion is real desktop = declared device /
 * DevicePixelsPerDesktopPixel(), which is 1 on a real window on Windows and on
 * Xvfb, so a declared device position and a desktop position are the same
 * number and nothing is converted. SizeOpenedWindow's own clamp
 * (nsWindowWatcher.cpp:2434-2452) then runs against the declared work area and
 * leaves a popup the declared rule already placed inside it.
 */
DesktopIntPoint StealthRealPopupPosition(const LayoutDeviceIntPoint& aDeclared);

/**
 * What the page asked for in window.open's features, as SizeOpenedWindow sees
 * it. Left and top are device pixels (CalcSizeSpec's desktop pixels, which are
 * device pixels on Windows); width and height are CSS pixels.
 */
struct StealthPopupRequest {
  Maybe<int32_t> mLeft;
  Maybe<int32_t> mTop;
  // The width and height the page gave, outer or inner; Nothing() when it gave
  // none, and the popup is then the initial window.
  Maybe<int32_t> mWidth;
  Maybe<int32_t> mHeight;
  // True when the size is the content's (innerWidth / width), so the chrome is
  // added to it; false for an outer size.
  bool mWidthIsInner = false;
  bool mHeightIsInner = false;
};

/**
 * Does a window the page opens stay as the window store made it? Retail
 * Firefox on Windows with a maximized main window stores sizemode "maximized"
 * (StealthStoredWindowOuterSize is the size it stores with it); every new
 * popup's browser.xhtml reads that store and maximizes, and SizeOpenedWindow
 * then neither sizes nor moves a popup the page gave no size and no position
 * (nsWindowWatcher.cpp, the SetPositionDesktopPix and the SetSize at the end
 * of SizeOpenedWindow). True when the request has none of the four: such a
 * popup is the declared maximized window (StealthDeclaredMaximizedWindow). A
 * popup with a size or a position is restored to normal by that request and
 * is sized from the stored window.
 */
bool StealthPopupOpensMaximized(const StealthPopupRequest& aRequest);

/**
 * The declared device position of a popup at birth; a popup that opens
 * maximized (StealthPopupOpensMaximized) is at (-border, -border). aFrame is the declared
 * window frame (only the border and the popup UI are read), aAvail the
 * declared work area, aScale layout.css.devPixelsPerPx, aOthers the declared
 * positions of the other navigator:browser windows.
 *
 * The base is the markup's position, staggered and constrained with the size
 * the popup's XUL window has then, the stored size of the main window
 * (AppWindow::SizeShell calls LoadPositionFromXUL with it); an axis the
 * page gave replaces it; then the clamp of SizeOpenedWindow keeps the window
 * inside the work area, on both axes, with the window's size as Firefox
 * computes it: the CSS size (max(100, height) + chrome, the 100 only when the
 * page gave a size, as it is before the work area cuts it) times the screen's
 * nominal scale, rounded (nsWindowWatcher.cpp:2430-2433).
 */
LayoutDeviceIntPoint StealthDeclaredPopupPosition(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale,
    Span<const LayoutDeviceIntPoint> aOthers);

/**
 * The declared outer size of a popup at birth, device pixels: the window the
 * sizing arithmetic (StealthPopupWindowSize) makes of the page's features on the
 * declared frame and work area, with the stored window's size as the spec
 * (StealthStoredWindowOuterSize). It is the size the position's clamp needs
 * before the window is sized; the window a page reads is the real one, which
 * Mozilla's own arithmetic sizes on the same inputs. An inner size goes through
 * the model; an outer size (SizeOpenedWindow sets it as it is) is at least
 * kStealthPopupMinContentCss and at most the work area; a popup with no size
 * and no position (StealthPopupOpensMaximized) is the declared maximized
 * window, the work area plus a border on each side; a popup with a position
 * but no size is the stored window.
 */
LayoutDeviceIntSize StealthDeclaredPopupOuterSize(
    const StealthPopupRequest& aRequest, const StealthWindowFrame& aFrame,
    const LayoutDeviceIntRect& aAvail, float aScale);

/**
 * The window a page's window.open(..., 'width=W,height=H') makes, with Mozilla's
 * sizing arithmetic (browser-init.js, AppWindow's SizeShell, SizeOpenedWindow,
 * SizeShellToWithLimit) on declared inputs, in device pixels. The model of the
 * real sequence that the headless widget runs on the declared screen and
 * frame, so a gtest can pin it to retail's cells (Firefox 159 on Windows 11).
 *
 *   R(x) = floor(x + 0.5); apd = app units per device pixel at the nominal
 *   scale s, round(60 / s); the scale a window is sized at is L = 60 / apd, not
 *   s (nsIBaseWindow::UnscaledDevicePixelsPerCSSPixel). css(d) = R(d * apd /
 *   60), what a page reads of a device size; win(d) = R(d / L), what Mozilla's
 *   window code makes of one (AppWindow, nsWindowWatcher).
 *   spec: the window's outer size in CSS pixels when it is born: the stored
 *     outer size of the main window (StealthStoredWindowOuterSize).
 *   W0 = R(min(spec, avail) * L), the born window, device pixels.
 *   C0 = W0 - NC - T, the content it had (T is the popup's toolbar height, on
 *     the height only).
 *   E = R(css(C0) * L), the content as the element's client size gives it back.
 *   ch = win(W0) - win(E), the chrome in CSS pixels, on an axis the page asked.
 *   The asked size A (CSS pixels, at least 100) is cut when A + ch is more than
 *     the work area over the nominal scale (device avail / s, not rounded) to
 *     the whole number of that less ch; the position clamp reads A + ch before
 *     the cut (StealthPopupSizing::mWindowCss).
 *   Both axes asked: window = W0 + R(A * L) - E, content = R(A * L) + C0 - E
 *     (device pixels).
 *   One axis asked: window = R((A + ch) * L) on it; the other keeps W0.
 *   Neither asked: the window stays W0.
 */
struct StealthPopupSizingInput {
  // The nominal scale (layout.css.devPixelsPerPx); the scale a window is sized
  // at comes from it (see above).
  float mScale = 1.0f;
  // screen.availWidth/availHeight, CSS pixels (integers, as nsScreen answers).
  CSSIntSize mAvailCss;
  // The work area, device pixels: SizeOpenedWindow cuts a window by it over
  // the nominal scale, not by the CSS pixels a page reads.
  LayoutDeviceIntSize mAvailDevice;
  // Window minus client area, device pixels (StealthDeclaredClientToWindowMargin).
  LayoutDeviceIntSize mNonClient;
  // Client area minus content, device pixels (the popup's toolbar: height only).
  LayoutDeviceIntSize mToolbar;
  // The window's outer size when born, CSS pixels.
  CSSIntSize mSpec;
};

struct StealthPopupSizing {
  // The outer window and its content, device pixels.
  LayoutDeviceIntSize mWindow;
  LayoutDeviceIntSize mContent;
  // The window in CSS pixels as SizeOpenedWindow keeps it for the position
  // clamp: the asked size plus the chrome before the work area cuts it, and on
  // an axis not asked the born window.
  CSSIntSize mWindowCss;
};

// The inner size the page asked for in window.open's features, CSS pixels.
// Nothing() on an axis it did not ask.
struct StealthPopupAsk {
  Maybe<int32_t> mWidth;
  Maybe<int32_t> mHeight;
};

StealthPopupSizing StealthPopupWindowSize(const StealthPopupSizingInput& aInput,
                                          const StealthPopupAsk& aAsk);

// The outer size, CSS pixels, that browser-init sizes a window to: the
// browser-init attribute (client size) plus win(NC) on each axis.
CSSIntSize StealthFreshPopupSpec(const CSSIntSize& aAttribute,
                                 const LayoutDeviceIntSize& aNonClient,
                                 float aScale);

/**
 * The outer size, CSS pixels, that retail stores for a maximized main window
 * (AppWindow::MaybeSavePersistentPositionAndSize 500 ms after the maximize:
 * the restored size, which is the window browser-init sized before it was
 * maximized) and that every new window reads back: the fresh profile's
 * attribute (StealthFreshProfileSize on the work area aAvailCss) plus win(NC)
 * is the outer size the window is sized to, in device pixels R(spec * L), and
 * the stored value is that window less the non-client area aNonClient (the
 * main window's: StealthDeclaredClientToWindowMargin with a custom titlebar),
 * turned into CSS pixels by the window code (AppWindow.cpp:1954), plus
 * win(NC) again (L and win are in StealthPopupSizingInput):
 *
 *   S = win(R((attr + win(NC)) * L) - NC) + win(NC)
 *
 * Measured on retail Firefox 159 on Windows 11: 1296x936 at scale 1, 1294x741
 * at 1.25, 1168x611 at 1.5 and 733x504 at 2 (a 1600x1200 device screen). At
 * 1.75 (the same screen, work area 1600x1116) S is 831x575, and a popup is
 * born as a 1466x1015 window, as capture r14 (cell a, popup_sizes) measures.
 */
CSSIntSize StealthStoredWindowOuterSize(const CSSIntSize& aAvailCss,
                                        const LayoutDeviceIntSize& aNonClient,
                                        float aScale);

/**
 * The window store of a maximized main window, as AppWindow::GetPersistentValue
 * reads it for the browser window's main-window entry: sizemode "maximized",
 * the outer size StealthStoredWindowOuterSize in CSS pixels, and the position
 * kStealthPopupXulPosition (browser.xhtml's own screenX="4" screenY="4", the
 * position a window restored from the maximized state returns to). The
 * engine's main window is always declared maximized, so this is what retail
 * stores for it. Nothing() when the engine is off or the declaration (work
 * area, frame, scale) is missing: Mozilla's value is then the answer.
 */
struct StealthStoredWindow {
  CSSIntSize mOuter;
  int32_t mScreenX;
  int32_t mScreenY;
};
Maybe<StealthStoredWindow> StealthStoredMainWindow();

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHPOPUPARITHMETIC_H
