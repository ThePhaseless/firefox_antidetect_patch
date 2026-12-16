/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclaredScreen.h"

#include "StealthDeclarationGate.h"
// Undefined first, as Mozilla does where X11 and its own enums meet: Screen.h
// uses hal::ScreenOrientation::None.
#include "X11UndefineNone.h"
#include "gfxPlatform.h"
#include "mozilla/StaticPrefs_layout.h"
#include "mozilla/widget/Screen.h"
#include "nsXULAppAPI.h"
#if defined(XP_WIN)
#  include "ScreenHelperWin.h"
#elif defined(MOZ_WIDGET_GTK)
#  include <gdk/gdk.h>

#  include "ScreenHelperGTK.h"
#endif

namespace mozilla::widget {

// STEALTH-MIRROR(headlessscreenhelper-ctor) HeadlessScreenHelper::HeadlessScreenHelper, HeadlessScreenHelper.cpp:30-39 at FIREFOX_159_0_RELEASE
// Mozilla's headless helper builds its one Screen from the widget's rectangle
// (twice: screen and available), a colour depth of 24, no refresh rate, the
// default scales, a DPI of 96 and no HDR. Ours builds it the same way from the
// declared screen rectangle, the declared work area, the declared colour depth
// and the declared CSS scale; the unit between a desktop and a device pixel (the
// Screen's contents scale) is declared too: 1, what ScreenHelperWin gives at
// every DPI (ScreenHelperWin.cpp:100, contentsScaleFactor(1.0)), never the
// host's first screen, which on a HiDPI GTK host is its own scale.
// The screen answers only the declaration, or nothing: a half declared screen
// (a scale or a depth that is not above zero) leaves Mozilla's, and the gate
// that refuses an incomplete declaration at launch has the last word.
nsTArray<RefPtr<Screen>> StealthDeclaredScreens(
    nsTArray<RefPtr<Screen>>&& aMozilla) {
  const Maybe<LayoutDeviceIntRect> rect =
      gfx::StealthDeclaredScreenDeviceRect();
  const Maybe<LayoutDeviceIntRect> avail = gfx::StealthDeclaredAvailDeviceRect();
  const float dpr = StaticPrefs::layout_css_devPixelsPerPx();
  const int32_t depth = gfx::StealthDeclaredPixelDepth();
  if (!rect || !avail || !(dpr > 0.0f) || depth <= 0) {
    return std::move(aMozilla);
  }
  const DesktopToLayoutDeviceScale contentsScale(1.0f);
  nsTArray<RefPtr<Screen>> declared;
  declared.AppendElement(MakeRefPtr<Screen>(
      *rect, *avail, depth, depth, 0, contentsScale, CSSToLayoutDeviceScale(dpr),
      96.0f, Screen::IsPseudoDisplay::No, Screen::IsHDR::No, 80.0f, 1000.0f));
  return declared;
}

void StealthRefreshScreensFromDeclaration() {
  if (!XRE_IsParentProcess() || !gfx::StealthEngineActive() ||
      gfxPlatform::IsHeadless()) {
    return;
  }
#if defined(XP_WIN)
  ScreenHelperWin::RefreshScreens();
#elif defined(MOZ_WIDGET_GTK)
  if (gdk_screen_get_default()) {
    ScreenHelperGTK::RequestRefreshScreens();
  }
#endif
}

}  // namespace mozilla::widget
