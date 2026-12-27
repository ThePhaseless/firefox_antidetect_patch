/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthGtkWindow_h
#define mozilla_widget_StealthGtkWindow_h

// What the declared window adds to a GTK nsWindow: one member that holds the
// state, and a friend that holds the behaviour (StealthFrameGtk.cpp,
// StealthFullscreenGtk.cpp). nsWindow.h carries only these two lines, so a
// change here does not touch Mozilla's class.

#include <gtk/gtk.h>

#include "Units.h"
#include "mozilla/Maybe.h"

class nsWindow;

struct StealthGtkWindowState {
  // The rectangle a maximize without a window manager returns to.
  mozilla::Maybe<mozilla::DesktopRect> mRestoreRect;
  // A maximize asked before the window was shown.
  bool mMaximizeOnShow = false;
  // Asked once and kept for the life of the window.
  mozilla::Maybe<bool> mNoWindowManager;
};

struct StealthGtkWindow {
  static bool StealthNoWindowManager(nsWindow* aSelf);
  static bool StealthFrameBounds(const nsWindow* aSelf,
                                 mozilla::DesktopIntRect* aClientArea);
  static void StealthMaximize(nsWindow* aSelf, GtkWindow* aWindow);
  static void StealthUnmaximize(nsWindow* aSelf, GtkWindow* aWindow);
  static bool StealthMaximizeWithoutWM(nsWindow* aSelf, bool aMaximize);
  static void StealthDeferredSizeMode(nsWindow* aSelf, bool aMove);
  static bool StealthPersistClientBounds(const nsWindow* aSelf,
                                         bool aMozillaAnswer);
  static bool StealthMakeFullScreenWithoutWM(nsWindow* aSelf, bool aFullScreen);
};

#endif  // mozilla_widget_StealthGtkWindow_h
