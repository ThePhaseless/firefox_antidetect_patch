/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// With zoom.stealth.focus.ignore_os_deactivation the front window of this
// session is active, whatever else is on the screen. Two places ask the screen
// instead, and a page reads the answer:
//  - nsWindow::CanTakeFocus: with another application's window in front, a new
//    window is shown with SW_SHOWNOACTIVATE. The popup of a window.open hears no
//    focus and its document.hasFocus() is false, and the opener hears no blur;
//  - Windows, when the active window goes: it activates the next window of the
//    screen, which can be another application's. The opener of a popup that has
//    closed never hears the focus come back.
// Here the window that has been shown is activated, and after the active one has
// been hidden the next window of this session is. ::SetFocus activates inside
// this thread also when the foreground of the screen is another application's,
// which keeps it. When Windows has done it already, nothing happens here.
// (GTK: widget/gtk/StealthWindowFocusGtk.h)

#ifndef STEALTH_WINDOW_FOCUS_WIN_H_
#define STEALTH_WINDOW_FOCUS_WIN_H_

#include <windows.h>

#include "WinUtils.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "nsWindow.h"

// The windows ::ShowWindow(SW_SHOWNORMAL) activates: not a menu or a tooltip.
inline bool StealthIsActivated(const nsIWidget* aWindow) {
  return aWindow->GetWindowType() == mozilla::widget::WindowType::TopLevel ||
         aWindow->GetWindowType() == mozilla::widget::WindowType::Dialog;
}

// EnumThreadWindows goes from the top of the screen down: the first window a
// person would see in front, not a minimized one, nor one a dialog has disabled,
// nor one that is always on top (Picture-in-Picture).
inline BOOL CALLBACK StealthIsNextInFront(HWND aWnd, LPARAM aNext) {
  const nsWindow* window = mozilla::widget::WinUtils::GetNSWindowPtr(aWnd);
  if (!window || !StealthIsActivated(window) || !::IsWindowVisible(aWnd) ||
      !::IsWindowEnabled(aWnd) || ::IsIconic(aWnd) ||
      (::GetWindowLongPtrW(aWnd, GWL_EXSTYLE) & WS_EX_TOPMOST)) {
    return TRUE;
  }
  *reinterpret_cast<HWND*>(aNext) = aWnd;
  return FALSE;
}

// nsWindow::Show, its last statement.
inline void StealthFocusAtShow(nsWindow& aWindow, bool aShown,
                               bool aAlwaysOnTop,
                               mozilla::widget::PiPType aPiPType,
                               bool aIsAlert) {
  if (!mozilla::StaticPrefs::zoom_stealth_focus_ignore_os_deactivation() ||
      !StealthIsActivated(&aWindow)) {
    return;
  }
  const HWND active = ::GetActiveWindow();
  HWND front = nullptr;
  if (!aShown) {
    if (active && ::IsWindowVisible(active)) {
      return;
    }
    ::EnumThreadWindows(::GetCurrentThreadId(), StealthIsNextInFront,
                        reinterpret_cast<LPARAM>(&front));
  } else if (!aIsAlert &&
             (!aAlwaysOnTop ||
              aPiPType == mozilla::widget::PiPType::DocumentPiP)) {
    front = aWindow.GetWindowHandle();
  }
  if (front && front != active && !::IsIconic(front)) {
    ::SetFocus(front);
  }
}

#endif  // STEALTH_WINDOW_FOCUS_WIN_H_
