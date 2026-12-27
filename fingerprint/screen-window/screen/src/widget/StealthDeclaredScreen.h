/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthDeclaredScreen_h
#define mozilla_widget_StealthDeclaredScreen_h

// The screen Mozilla's own code reads is the declared screen, on every
// platform. Mozilla builds its Screen objects (the ScreenManager list) from the
// host: ScreenHelperWin from the monitor, ScreenHelperGTK from the GDK monitor
// and its work area. Everything that sizes or places a window then ran on the
// host's monitor: SizeOpenedWindow's clamp of window.open (ScreenForRect, the
// CSS to desktop scale, the available rectangle), the real maximize, AppWindow's
// centering and constraining, and, through nsDeviceContext, what a page reads as
// screen.width, screen.availWidth and device-width. Here the list of the
// platform helper is answered by one Screen built from three declared values:
// the screen rectangle and the available rectangle in device pixels
// (zoom.stealth.screen.device_width/device_height, avail_device_width/
// avail_device_height) and the CSS scale (layout.css.devPixelsPerPx), with the
// declared colour depth. The unit between a desktop pixel and a device pixel
// (the Screen's contents scale) is declared as 1, what ScreenHelperWin gives at
// every DPI, and never read from the host's first screen.
//
// With the engine off the list is Mozilla's: a bare binary is stock Firefox.

#include "mozilla/RefPtr.h"
#include "nsTArray.h"

namespace mozilla::widget {

class Screen;

// The screens a platform helper has just built from the host, answered by the
// declared screen: the one Screen of the declaration when the engine is on and
// the screen, the work area and the scale are declared; otherwise aMozilla
// unchanged. Called by ScreenManager::Refresh on the list a platform helper
// hands it, before the list is stored and sent to the content processes.
nsTArray<RefPtr<Screen>> StealthDeclaredScreens(
    nsTArray<RefPtr<Screen>>&& aMozilla);

// The helper builds its first list in nsAppShell::Init, before the user
// preferences (and so the declaration) are read, and builds it again only when
// the host's monitors change. Called right after they are read: asks the
// platform helper for its list again, which StealthDeclaredScreens answers.
// Nothing happens in a process that is not the parent, with the engine off, or
// on a widget toolkit whose helper we do not ask.
void StealthRefreshScreensFromDeclaration();

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthDeclaredScreen_h
