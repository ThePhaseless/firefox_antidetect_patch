/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthFrameGtk_h
#define mozilla_widget_StealthFrameGtk_h

// The frame of a GTK window on the display the core started itself
// (zoom.stealth.display.core_owned, an Xvfb: the way the engine runs on Linux
// servers) is the declared Windows frame (widget/StealthDeclaredFrame.h). The
// core says so; the widget does not look at the display for a window manager,
// which would be reading the host. Nobody draws a frame there: the X window IS
// the window and all of it is client area, so the margin from the window to its
// client area was zero for every window, a popup's size was derived from a frame
// of zero, and a maximize request went to a window manager that does not exist.
// Here the window's bounds are the window (a frame of the declared size inside
// it) and the widget's getters answer the client
// area, the client offset and the normal size mode margin from the declared
// frame. With the engine off, on a display the core does not own, and for a window that has
// no frame (a popup, a child), each answer is Mozilla's. Included by nsWindow.cpp.

#include "Units.h"
#include "mozilla/widget/StealthDeclaredFrame.h"

class nsWindow;

namespace mozilla::widget {

// Whether the declared frame answers for aWindow: the engine is on, the window
// is a top-level window or a dialog, and the core declared the display its own
// (StealthDisplayIsCoreOwned).
bool StealthGtkHasDeclaredFrame(nsWindow* aWindow);

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthFrameGtk_h
