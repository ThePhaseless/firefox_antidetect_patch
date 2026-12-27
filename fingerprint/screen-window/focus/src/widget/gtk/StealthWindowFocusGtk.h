/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// With zoom.stealth.focus.ignore_os_deactivation, GTK activates a window this
// session raises at once, as ::SetFocus does on Windows and HeadlessWidget
// does, not when X answers: input sent right after window.focus() finds the
// window active. The focus-in that arrives later finds it active already.

#ifndef STEALTH_WINDOW_FOCUS_GTK_H_
#define STEALTH_WINDOW_FOCUS_GTK_H_

#include "mozilla/StaticPrefs_zoom.h"
#include "nsFocusManager.h"
#include "nsIBaseWindow.h"
#include "nsIDocShell.h"
#include "nsIWidget.h"
#include "nsPIDOMWindow.h"
#include "nsWindow.h"

// The widget of the window the focus manager holds as active, or null.
inline already_AddRefed<nsIWidget> StealthActiveWidget() {
  nsFocusManager* fm = nsFocusManager::GetFocusManager();
  nsCOMPtr<nsPIDOMWindowOuter> active = fm ? fm->GetActiveWindow() : nullptr;
  if (!active) {
    return nullptr;
  }
  nsCOMPtr<nsIBaseWindow> base = do_QueryInterface(active->GetDocShell());
  if (!base) {
    return nullptr;
  }
  return base->GetMainWidget();
}

// nsWindow::SetFocus(Raise::Yes): a shown top-level window that is not the
// active one is activated now, its menus rolled up first.
struct StealthFocusAccess {
  static void ActivateAtRaise(nsWindow* aToplevel) {
    if (!mozilla::StaticPrefs::zoom_stealth_focus_ignore_os_deactivation() ||
        !aToplevel->IsVisible() || !aToplevel->IsTopLevelWidget()) {
      return;
    }
    nsCOMPtr<nsIWidget> active = StealthActiveWidget();
    if (active == aToplevel) {
      return;
    }
    aToplevel->RollupAllMenus();
    aToplevel->DispatchActivateEvent();
  }
};

// nsWindow::OnContainerFocusOutEvent, around "roll the menus up": false for the
// late focus-out of a window whose activation has already moved to another one,
// which rolled the menus up then: a menu opened since in the new window stays
// open.
inline bool StealthRollupAtFocusOut(nsIWidget* aLeft, bool aShouldRollupMenus) {
  if (!aShouldRollupMenus ||
      !mozilla::StaticPrefs::zoom_stealth_focus_ignore_os_deactivation()) {
    return aShouldRollupMenus;
  }
  nsCOMPtr<nsIWidget> active = StealthActiveWidget();
  return !active || active == aLeft;
}

// nsWindow::Show: the window that has just been shown takes the focus here when
// no window manager does it, with zoom.stealth.focus.ignore_os_deactivation.
// ::ShowWindow(SW_SHOWNORMAL) on Windows activates every dialog and top-level
// window it shows, a popup of window.open among them; not a menu or a tooltip
// (WindowType::Popup), an always-on-top window (but for Document
// Picture-in-Picture) or an alert.
inline void StealthFocusAtShow(nsIWidget* aWindow, bool aShown,
                               bool aAlwaysOnTop,
                               mozilla::widget::PiPType aPiPType, bool aIsAlert,
                               bool aNoWindowManager) {
  if (!aShown || !aNoWindowManager || aIsAlert ||
      (aAlwaysOnTop && aPiPType != mozilla::widget::PiPType::DocumentPiP) ||
      !mozilla::StaticPrefs::zoom_stealth_focus_ignore_os_deactivation()) {
    return;
  }
  if (aWindow->GetWindowType() == mozilla::widget::WindowType::TopLevel ||
      aWindow->GetWindowType() == mozilla::widget::WindowType::Dialog) {
    aWindow->SetFocus(nsIWidget::Raise::Yes, mozilla::dom::CallerType::System);
  }
}

#endif  // STEALTH_WINDOW_FOCUS_GTK_H_
