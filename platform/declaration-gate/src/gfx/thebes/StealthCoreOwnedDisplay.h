/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHCOREOWNEDDISPLAY_H
#define GFX_STEALTHCOREOWNEDDISPLAY_H

namespace mozilla {

// Whether the engine runs on the hidden display the core started itself (a
// Linux Xvfb, a Windows private desktop), declared by
// zoom.stealth.display.core_owned. No host input exists on that display, so
// whatever the widget layer reads from it (the pointer's crossing and motion,
// the window manager's frame) is host state and not a user's. False is stock
// Firefox. Any thread.
bool StealthDisplayIsCoreOwned();

}  // namespace mozilla

#endif  // GFX_STEALTHCOREOWNEDDISPLAY_H
