/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthFrameGtk_h
#define mozilla_widget_StealthFrameGtk_h

// The frame of a GTK window on a display where nobody draws one is the
// declared Windows frame (widget/StealthDeclaredFrame.h): the display the core
// started itself (zoom.stealth.display.core_owned, an Xvfb: the way the engine
// runs on Linux servers), and an X display without a window manager that the
// user started (headless=False under Xvfb). The X window IS the window and all
// of it is client area, so the margin from the window to its client area was
// zero for every window, a popup's size was derived from a frame of zero, and
// a maximize request went to a window manager that does not exist: the window
// stayed smaller than the declared one, and a page read the difference. Here
// the window's bounds are the window (a frame of the declared size inside it)
// and the widget's getters answer the client area, the client offset and the
// normal size mode margin from the declared frame. The bounds are the X window
// with a margin of zero (StealthGtkWindow::StealthFrameBounds), so the
// decoration of a window manager that starts later is not part of them. With
// the engine off, on a display with a window manager that the core does not
// own, and for a window that has no frame (a popup, a child), each answer is
// Mozilla's. Included by nsWindow.cpp.

#include "Units.h"
#include "mozilla/widget/StealthDeclaredFrame.h"

class nsWindow;

namespace mozilla::widget {

// Whether no window manager runs on the display, so a window is exactly what was
// asked of the X server.
bool StealthDisplayHasNoWindowManager();

// Whether the declared frame answers for aWindow: the engine is on, the window
// is a top-level window or a dialog, and nobody else draws its frame
// (StealthDisplayIsCoreOwned, or StealthGtkWindow::StealthNoWindowManager, settled for the
// life of the window).
bool StealthGtkHasDeclaredFrame(nsWindow* aWindow);

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthFrameGtk_h
