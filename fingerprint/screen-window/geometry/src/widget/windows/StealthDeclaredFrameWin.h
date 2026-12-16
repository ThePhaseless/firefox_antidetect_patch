/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthDeclaredFrameWin_h
#define mozilla_widget_StealthDeclaredFrameWin_h

// The frame of a real Windows window is the declared frame
// (widget/StealthDeclaredFrame.h), not the host's. The product runs
// a real window on a hidden desktop, so the client area, the frame and the
// maximized rectangle of every popup and every window came from the host: from
// DefWindowProc's WM_NCCALCSIZE, from AdjustWindowRectEx and
// GetSystemMetricsForDpi at the host's DPI, and from the host's work area in
// WM_GETMINMAXINFO. Each function here stands where nsWindow reads one of them
// and answers the declared value for a top-level window or a dialog that has a
// frame; with the engine off, or for any other window, it is the call it
// replaces. Included by nsWindow.cpp.

#include <windows.h>

#include "Units.h"

class nsIWidget;

namespace mozilla::widget {

// nsWindow::DefaultResizeMargins and nsWindow::UpdateNonClientMargins read the
// resize border (SM_CXFRAME, SM_CYFRAME, SM_CXPADDEDBORDER) and the caption
// (SM_CYCAPTION) of a window with a custom titlebar through this. Declared: the
// border is the whole resize margin (the padded border is none), the caption is
// the popup's client top minus the border. Any other metric is
// WinUtils::GetSystemMetricsForDpi.
int StealthGetSystemMetricsForDpi(int aIndex, UINT aDpi);

// nsWindow::DefaultResizeMargins: with a declared frame the resize margin is the
// declared border on both axes (the padded border is none), whatever the DPI.
// StealthHasDeclaredResizeBorder is whether there is one.
// nsWindow::ResizeMargins is private to nsWindow, so StealthDeclaredResizeMargins
// answers a StealthResizeMargins, which converts to that type (and to any
// aggregate of two margins) where the guard returns it.
bool StealthHasDeclaredResizeBorder();

struct StealthResizeMargins {
  int mHorizontal;
  int mVertical;
  template <typename T>
  operator T() const {
    return T{mHorizontal, mVertical};
  }
};
StealthResizeMargins StealthDeclaredResizeMargins();

// nsWindow::NormalSizeModeClientToWindowMargin, a window that is not a popup and
// has no custom titlebar (aCustomNonClient is nsWindow's own state), whose style
// aStyle gives it a caption or a sizing border: the declared margin
// (StealthDeclaredNormalMargin) is the one the window has. For any other window
// StealthHasDeclaredNormalMargin is false and the margin is Mozilla's.
bool StealthHasDeclaredNormalMargin(nsIWidget* aWidget, bool aCustomNonClient,
                                    DWORD aStyle);
LayoutDeviceIntMargin StealthDeclaredNormalMargin(nsIWidget* aWidget);

// WM_NCCALCSIZE of a window that has no custom titlebar (nsWindow leaves that
// message to DefWindowProc for it): the client rectangle is the proposed window
// rectangle deflated by the declared margin, and the message is answered 0.
// Returns true when it answered; aHandled (nsWindow's own result so far) comes
// back otherwise. aWParam and aLParam are the message's.
bool StealthDeclaredNonClientCalcSize(nsIWidget& aWidget, WPARAM aWParam,
                                      LPARAM aLParam, LRESULT* aRetValue,
                                      bool aCustomNonClient, bool aHandled);

// WM_GETMINMAXINFO: the largest size the window may take grows to the declared
// maximized window (StealthDeclaredMaximizedWindow: the declared work area plus
// a border on each side), so a declared area larger than the host's fits. The
// maximized size and position it answers are the window's smallest size and the
// system's, never a size that covers a work area: the window manager replaces
// the maximized rectangle with the host's own when the size answered covers the
// host's work area on both axes, so the declared rectangle is written only by
// StealthHoldDeclaredMaximized. aLParam is the message's: a MINMAXINFO*.
void StealthDeclaredMaximizedTrackSize(nsIWidget& aWidget, LPARAM aLParam);

// WM_WINDOWPOSCHANGING of a window that is zoomed (::IsZoomed: the native
// state, read from the window itself): the position and size the window manager chose are the declared
// maximized window (StealthDeclaredMaximizedWindow). The window manager does
// not always keep the MINMAXINFO of StealthDeclaredMaximizedTrackSize: at 96 DPI
// on a 1920x1080 host the window asked for 1936x1048 at (-8, -8) and became
// 1936x1056, the host's work area height plus the border (candidate 46711902888,
// StealthFrame log). This function does not depend on why: it runs after the
// window manager's
// adjustment, on the WINDOWPOS that is about to be applied. It changes nothing
// when the engine is off, when the window has no declared frame, when it is not
// zoomed, when it is fullscreen (StealthHoldDeclaredFullscreen holds that), or
// when aPos has SWP_NOMOVE or SWP_NOSIZE. aPos is the message's lParam.
void StealthHoldDeclaredMaximized(nsIWidget& aWidget, WINDOWPOS* aPos);

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthDeclaredFrameWin_h
