/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHDECLAREDSCREENVALUES_H
#define GFX_STEALTHDECLAREDSCREENVALUES_H

#include "Units.h"
#include "mozilla/Maybe.h"

namespace mozilla {
namespace gfx {

/**
 * The declared work area in device pixels: {0, 0, avail_device_width,
 * avail_device_height}. The maximized window is this plus a border on each side
 * (StealthDeclaredMaximizedWindow). Nothing() when the engine is off.
 */
Maybe<LayoutDeviceIntRect> StealthDeclaredAvailDeviceRect();

/**
 * The declared screen in DEVICE pixels: {0, 0, device_width, device_height}
 * from zoom.stealth.screen.device_width/device_height (the core declares them,
 * the panel the persona has, at its scale). The declared Screen of the real
 * screen helpers is built from it (widget/StealthDeclaredScreen), so the screen
 * the widgets and layout read is the declared one and not the host's. Nothing()
 * when the engine is off.
 */
Maybe<LayoutDeviceIntRect> StealthDeclaredScreenDeviceRect();

/**
 * The colour depth the persona declares (zoom.stealth.screen.color_depth), or 0
 * when none is declared, in which case the caller carries on as stock Firefox.
 *
 * Read where the Screen objects are built (widget/StealthDeclaredScreen), so
 * nsDeviceContext::GetDepth(), which nsScreen::PixelDepth and the colour media
 * feature read, answers it and not the display the user actually has, which is
 * a host value inside a persona that claims to be a particular Windows machine.
 *
 * It survived every cross-OS comparison we ran, and the reason is worth
 * keeping: both development machines are 24-bit, so the field AGREED across
 * platforms and looked declared. Agreement is not declaration - an absence of
 * difference is not evidence of a shared source, and this is the field that
 * proved it. Found by the field-by-field declaration audit,
 * which asks for the source in the code rather than for equality in the
 * measurement.
 */
int32_t StealthDeclaredPixelDepth();

}  // namespace gfx
}  // namespace mozilla

#endif  // GFX_STEALTHDECLAREDSCREENVALUES_H
