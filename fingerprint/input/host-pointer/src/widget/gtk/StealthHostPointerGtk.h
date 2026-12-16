/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthHostPointerGtk_h
#define mozilla_widget_StealthHostPointerGtk_h

// On the display the core started itself (zoom.stealth.display.core_owned) the
// X server puts a pointer at the screen centre when the window maps, and sends
// EnterNotify for it. nsWindow::OnEnterNotifyEvent turns that into
// eMouseEnterIntoWidget, PresShell::RecordPointerLocation stores the point and
// synthesizes a move, and every page gets trusted pointerover, pointerenter,
// mouseover and mouseenter at the screen centre with no input at all. Our own
// input (Juggler) never passes through X, so on that display every crossing and
// motion the widget reads is host state. nsWindow's enter, leave and motion
// handlers return before reading the event; all three or none, because an enter
// without its leave, or the reverse, leaves pointer state behind
// (PresShell::RecordPointerLocation, ClearMouseCapture and the leave path).
// Anywhere else Mozilla's handlers run unchanged. Included by nsWindow.cpp.

#include "StealthCoreOwnedDisplay.h"

namespace mozilla::widget {

inline bool StealthIgnoresHostPointer() { return StealthDisplayIsCoreOwned(); }

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthHostPointerGtk_h
