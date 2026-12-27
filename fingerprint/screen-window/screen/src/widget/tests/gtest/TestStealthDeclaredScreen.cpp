/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The Screen objects Mozilla builds from the host (ScreenHelperWin::
// RefreshScreens, ScreenHelperGTK) are answered by the declared screen
// (widget/StealthDeclaredScreen): the screen rectangle and the work area in
// device pixels, the CSS scale and the colour depth the core declares. What
// reads them is Mozilla's own code: the window.open clamp (SizeOpenedWindow),
// the real maximize, and what a page reads as screen.width, screen.availWidth
// and (device-width), through nsDeviceContext::GetRect and GetClientRect.
//
// The helpers of the platforms are not run here (they read the host); what they
// hand ScreenManager::Refresh is the function under test, called on a list that
// looks like a host's, and the primary screen of the ScreenManager is read back
// as the code of Mozilla reads it.

#include <algorithm>

#include "StealthDeclarationGate.h"
#include "Units.h"
#include "gtest/gtest.h"
#include "mozilla/AppUnits.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/widget/Screen.h"
#include "mozilla/widget/ScreenManager.h"
#include "mozilla/widget/StealthDeclaredScreen.h"
#include "nsMathUtils.h"

using namespace mozilla;

namespace {

const char* const kScreenPrefs[] = {
    "zoom.stealth.fpp.hw_seed",
    "zoom.stealth.screen.frame_border",
    "zoom.stealth.screen.maximized_ui",
    "zoom.stealth.screen.popup_ui",
    "zoom.stealth.screen.normal_ui",
    "zoom.stealth.screen.compact_ui",
    "zoom.stealth.screen.popup_client_top",
    "zoom.stealth.screen.min_track_width",
    "zoom.stealth.screen.min_track_height",
    "zoom.stealth.screen.avail_device_width",
    "zoom.stealth.screen.avail_device_height",
    "zoom.stealth.screen.device_width",
    "zoom.stealth.screen.device_height",
    "zoom.stealth.screen.width",
    "zoom.stealth.screen.height",
    "zoom.stealth.screen.taskbar_px",
    "zoom.stealth.screen.color_depth",
    "layout.css.devPixelsPerPx",
};

// One persona: the panel in device pixels, the scale, the taskbar in CSS pixels
// (48 at every scale), and what the core derives from them (invisible_core
// ScreenProfile: css_width, css_height, avail_device_height).
struct Persona {
  double mScale;
  int32_t mDeviceWidth;
  int32_t mDeviceHeight;
  int32_t mTaskbarCss;
  int32_t mAvailDeviceHeight;
  int32_t mCssWidth;
  int32_t mCssHeight;
};

const Persona kPersonas[] = {
    {1.0, 1920, 1080, 48, 1032, 1920, 1080},
    {1.25, 1920, 1080, 48, 1020, 1536, 864},
    {1.5, 3840, 2160, 48, 2088, 2560, 1440},
    {2.0, 1600, 1200, 48, 1104, 800, 600},
};

// The engine on, declaring one persona; everything back as it was at the end.
class ScreenDeclared {
 public:
  explicit ScreenDeclared(const Persona& aPersona) {
    Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
    Preferences::SetInt("zoom.stealth.screen.frame_border", 9);
    Preferences::SetInt("zoom.stealth.screen.maximized_ui", 106);
    Preferences::SetInt("zoom.stealth.screen.popup_ui", 89);
    Preferences::SetInt("zoom.stealth.screen.normal_ui", 106);
    Preferences::SetInt("zoom.stealth.screen.compact_ui", 91);
    Preferences::SetInt("zoom.stealth.screen.popup_client_top", 38);
    Preferences::SetInt("zoom.stealth.screen.min_track_width", 166);
    Preferences::SetInt("zoom.stealth.screen.min_track_height", 47);
    Preferences::SetInt("zoom.stealth.screen.avail_device_width",
                        aPersona.mDeviceWidth);
    Preferences::SetInt("zoom.stealth.screen.avail_device_height",
                        aPersona.mAvailDeviceHeight);
    Preferences::SetInt("zoom.stealth.screen.device_width",
                        aPersona.mDeviceWidth);
    Preferences::SetInt("zoom.stealth.screen.device_height",
                        aPersona.mDeviceHeight);
    Preferences::SetInt("zoom.stealth.screen.width", aPersona.mCssWidth);
    Preferences::SetInt("zoom.stealth.screen.height", aPersona.mCssHeight);
    Preferences::SetInt("zoom.stealth.screen.taskbar_px", aPersona.mTaskbarCss);
    Preferences::SetInt("zoom.stealth.screen.color_depth", 24);
    Preferences::SetFloat("layout.css.devPixelsPerPx", float(aPersona.mScale));
  }
  ~ScreenDeclared() {
    for (const char* pref : kScreenPrefs) {
      Preferences::ClearUser(pref);
    }
  }
};

// What a platform helper builds from the host: a 1920x1080 monitor at 100%,
// whose work area is 1040 device pixels high (a host the persona is not).
nsTArray<RefPtr<widget::Screen>> HostScreens(float aContentsScale = 1.0f) {
  nsTArray<RefPtr<widget::Screen>> screens;
  screens.AppendElement(MakeRefPtr<widget::Screen>(
      LayoutDeviceIntRect(0, 0, 1920, 1080),
      LayoutDeviceIntRect(0, 0, 1920, 1040), 24, 24, 60,
      DesktopToLayoutDeviceScale(aContentsScale), CSSToLayoutDeviceScale(1.0),
      96.0f,
      widget::Screen::IsPseudoDisplay::No, widget::Screen::IsHDR::No, 80.0f,
      80.0f));
  return screens;
}

// The screen manager's list put back as it was at the end of a test.
class RestoreScreens {
 public:
  RestoreScreens()
      : mSaved(widget::ScreenManager::GetSingleton().CurrentScreenList().Clone()) {}
  ~RestoreScreens() { widget::ScreenManager::Refresh(std::move(mSaved)); }

 private:
  nsTArray<RefPtr<widget::Screen>> mSaved;
};

// nsDeviceContext::GetRect / GetClientRect turned into the CSS rectangle
// nsScreen::GetRect / GetAvailRect return (CSSIntRect::FromAppUnitsRounded), at
// the app units per device pixel nsDeviceContext::SetDPI computes from the
// scale at a page zoom of 1.
CSSIntRect CssRectOf(const LayoutDeviceIntRect& aRect, double aScale) {
  const int32_t appUnitsPerDevPixel =
      std::max(1, NSToIntRound(float(AppUnitsPerCSSPixel()) / float(aScale)));
  return CSSIntRect::FromAppUnitsRounded(
      LayoutDeviceIntRect::ToAppUnits(aRect, appUnitsPerDevPixel));
}

}  // namespace

// With the engine off the screens are the host's: a bare binary is stock
// Firefox.
TEST(StealthDeclaredScreen, TheEngineOffKeepsMozillasScreens)
{
  for (const char* pref : kScreenPrefs) {
    Preferences::ClearUser(pref);
  }
  nsTArray<RefPtr<widget::Screen>> host = HostScreens();
  const widget::Screen* hostScreen = host[0];
  nsTArray<RefPtr<widget::Screen>> answered =
      widget::StealthDeclaredScreens(std::move(host));
  ASSERT_EQ(answered.Length(), 1u);
  EXPECT_EQ(answered[0].get(), hostScreen);
  EXPECT_EQ(answered[0]->GetRect(), LayoutDeviceIntRect(0, 0, 1920, 1080));
  EXPECT_EQ(answered[0]->GetAvailRect(), LayoutDeviceIntRect(0, 0, 1920, 1040));
}

// RED on the old code, where the screens were the host's: the primary screen of
// the screen manager, once the helper has handed it its list, is the declared
// device screen and the declared work area, 1600x1200 and 1600x1104 at 200%,
// and its CSS scale is the declared one. The unit between a desktop and a
// device pixel is declared, 1 as ScreenHelperWin has it at every DPI, whatever
// the host's first screen has (a HiDPI GTK host: 2 here, RED on the old code).
TEST(StealthDeclaredScreen, ThePrimaryScreenIsTheDeclaredScreen)
{
  const RestoreScreens restore;
  const ScreenDeclared declared(kPersonas[3]);

  widget::ScreenManager::Refresh(HostScreens(2.0f));
  RefPtr<widget::Screen> primary =
      widget::ScreenManager::GetSingleton().GetPrimaryScreen();
  ASSERT_TRUE(primary);
  EXPECT_EQ(widget::ScreenManager::GetSingleton().CurrentScreenList().Length(),
            1u);
  EXPECT_EQ(primary->GetRect(), LayoutDeviceIntRect(0, 0, 1600, 1200));
  EXPECT_EQ(primary->GetAvailRect(), LayoutDeviceIntRect(0, 0, 1600, 1104));
  EXPECT_EQ(
      primary->GetCSSToLayoutDeviceScale(widget::Screen::IncludeOSZoom::No)
          .scale,
      2.0f);
  EXPECT_EQ(primary->GetDesktopToLayoutDeviceScale().scale, 1.0);
  int32_t depth = 0;
  primary->GetColorDepth(&depth);
  EXPECT_EQ(depth, 24);
  primary->GetPixelDepth(&depth);
  EXPECT_EQ(depth, 24);
}

// RED on the old code: SizeOpenedWindow clamps a window a page opens to the
// available rectangle of the screen in CSS pixels (nsWindowWatcher.cpp:2370-2379:
// GetAvailRectDisplayPix over GetCSSToDesktopScale). On the host's screen at
// 200% that is 1920x1040 over 2, 960x520, so window.open(800x600) was cut to 460
// high; on the declared screen it is 800x552, as retail's.
TEST(StealthDeclaredScreen, TheWindowOpenClampReadsTheDeclaredWorkArea)
{
  const RestoreScreens restore;
  const ScreenDeclared declared(kPersonas[3]);

  // The host's own screen, at the scale the page reads through (the pref).
  const nsTArray<RefPtr<widget::Screen>> hostList = HostScreens();
  const RefPtr<widget::Screen> host = hostList[0];
  // Read through nsIScreen, as nsWindowWatcher::SizeOpenedWindow does: Screen
  // declares the out-parameter GetAvailRectDisplayPix, which hides nsIScreen's
  // overload that returns the rectangle.
  nsIScreen* hostScreen = host.get();
  const CSSSize hostCss = hostScreen->GetAvailRectDisplayPix().Size() /
                          hostScreen->GetCSSToDesktopScale();
  EXPECT_FLOAT_EQ(hostCss.width, 960);
  EXPECT_FLOAT_EQ(hostCss.height, 520);

  widget::ScreenManager::Refresh(HostScreens());
  RefPtr<widget::Screen> primary =
      widget::ScreenManager::GetSingleton().GetPrimaryScreen();
  ASSERT_TRUE(primary);
  nsIScreen* primaryScreen = primary.get();
  const CSSSize declaredCss = primaryScreen->GetAvailRectDisplayPix().Size() /
                              primaryScreen->GetCSSToDesktopScale();
  EXPECT_FLOAT_EQ(declaredCss.width, 800);
  EXPECT_FLOAT_EQ(declaredCss.height, 552);
}

// What nsScreen reads through the Screen is the CSS screen the core declares
// (zoom.stealth.screen.width/height, what the page hooks of nsScreen and of the
// device-width media feature answered): the screen rectangle over the scale is
// the declared CSS size, and the work area over the scale is the CSS height
// less the declared taskbar, at the four scales of the personas.
TEST(StealthDeclaredScreen, TheScreenOverTheScaleIsTheDeclaredCssScreen)
{
  for (const Persona& persona : kPersonas) {
    SCOPED_TRACE(persona.mScale);
    const RestoreScreens restore;
    const ScreenDeclared declared(persona);

    widget::ScreenManager::Refresh(HostScreens());
    RefPtr<widget::Screen> primary =
        widget::ScreenManager::GetSingleton().GetPrimaryScreen();
    ASSERT_TRUE(primary);
    const double scale =
        primary->GetCSSToLayoutDeviceScale(widget::Screen::IncludeOSZoom::No)
            .scale;
    EXPECT_EQ(scale, persona.mScale);
    EXPECT_EQ(CssRectOf(primary->GetRect(), scale),
              CSSIntRect(0, 0, persona.mCssWidth, persona.mCssHeight));
    EXPECT_EQ(CssRectOf(primary->GetAvailRect(), scale),
              CSSIntRect(0, 0, persona.mCssWidth,
                         persona.mCssHeight - persona.mTaskbarCss));
  }
}

// A half declaration is not answered: a scale that is not above zero (the
// host's own, -1) leaves Mozilla's screens, and the gate that refuses an
// incomplete declaration at launch has the last word.
TEST(StealthDeclaredScreen, ANonPositiveScaleLeavesMozillasScreens)
{
  const ScreenDeclared declared(kPersonas[3]);
  Preferences::SetFloat("layout.css.devPixelsPerPx", -1.0f);
  nsTArray<RefPtr<widget::Screen>> host = HostScreens();
  const widget::Screen* hostScreen = host[0];
  nsTArray<RefPtr<widget::Screen>> answered =
      widget::StealthDeclaredScreens(std::move(host));
  ASSERT_EQ(answered.Length(), 1u);
  EXPECT_EQ(answered[0].get(), hostScreen);
}

// Not asked to refresh: the engine is off in this process, so nothing happens
// and the screens are the ones they were.
TEST(StealthDeclaredScreen, TheRefreshDoesNothingWithTheEngineOff)
{
  for (const char* pref : kScreenPrefs) {
    Preferences::ClearUser(pref);
  }
  const nsTArray<RefPtr<widget::Screen>> before =
      widget::ScreenManager::GetSingleton().CurrentScreenList().Clone();
  widget::StealthRefreshScreensFromDeclaration();
  EXPECT_FALSE(gfx::StealthEngineActive());
  EXPECT_EQ(widget::ScreenManager::GetSingleton().CurrentScreenList(), before);
}
