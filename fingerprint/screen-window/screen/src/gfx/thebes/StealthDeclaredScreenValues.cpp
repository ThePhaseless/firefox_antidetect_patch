/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclarationGate.h"

#include "mozilla/StaticPrefs_zoom.h"

namespace mozilla {
namespace gfx {

Maybe<LayoutDeviceIntRect> StealthDeclaredAvailDeviceRect() {
  const Maybe<StealthWindowFrame> frame = StealthDeclaredWindowFrame();
  if (frame.isNothing()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_avail_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_avail_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(LayoutDeviceIntRect(0, 0, w, h));
}

Maybe<LayoutDeviceIntRect> StealthDeclaredScreenDeviceRect() {
  if (!StealthEngineActive()) {
    return Nothing();
  }
  const int32_t w = StaticPrefs::zoom_stealth_screen_device_width();
  const int32_t h = StaticPrefs::zoom_stealth_screen_device_height();
  if (w < 320 || h < 240) {
    StealthAssertDeclarationsComplete();
    return Nothing();
  }
  return Some(LayoutDeviceIntRect(0, 0, w, h));
}

int32_t StealthDeclaredPixelDepth() {
  const int32_t declared = StaticPrefs::zoom_stealth_screen_color_depth();
  return declared > 0 ? declared : 0;
}

}  // namespace gfx
}  // namespace mozilla
