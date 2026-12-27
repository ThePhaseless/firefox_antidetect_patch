/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The frame of a REAL Windows window (nsWindow, not HeadlessWidget) is the
// declared frame (widget/windows/StealthDeclaredFrameWin, the shared margin in
// widget/StealthDeclaredFrame). The product never creates a HeadlessWidget:
// headless is a real window on a hidden desktop, so a popup's client area, its
// frame and the maximized rectangle came from the HOST (DefWindowProc's
// WM_NCCALCSIZE, AdjustWindowRectEx and GetSystemMetricsForDpi at the host's
// DPI, the host's work area in WM_GETMINMAXINFO). Every test here creates the
// window with nsIWidget::CreateTopLevelWindow, the call AppWindow makes, and
// reads it through the widget's own getters.
//
// The frame is the one retail Firefox has at 125%: border 9, popup client top
// 38, on a declared 1920x1080 screen with a 1920x1020 work area (the declared
// taskbar is 48 CSS pixels, 60 device pixels at 125%).
//
// Each test is RED on the code before the hooks: the client area, the margin and
// the maximized rectangle were the host's, which depend on the machine's DPI
// and theme and are never (38, 9, 9, 9) around a 1618x926 window.

#include <windows.h>

#include <iterator>

#include "StealthGfxFeatureStatus.h"
#include "StealthTestDeclarations.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/widget/InitData.h"
#include "nsCOMPtr.h"
#include "nsIWidget.h"
#include "nsPrintfCString.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "windows/StealthDeclaredFrameWin.h"

using namespace mozilla;

namespace {

// Every pref `Declared` sets, in the order it sets them (the seed last). Each
// is cleared at the end, and by the tests that run with the engine off.
const char* const kPrefs[] = {
    "zoom.stealth.gfx.feature_status",
    "zoom.stealth.text.system_quality",
    "gfx.font_rendering.cleartype_params.gamma",
    "gfx.font_rendering.cleartype_params.enhanced_contrast",
    "gfx.font_rendering.cleartype_params.cleartype_level",
    "gfx.font_rendering.cleartype_params.pixel_structure",
    "gfx.font_rendering.cleartype_params.rendering_mode",
    "zoom.stealth.screen.color_depth",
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
    "layout.css.devPixelsPerPx",
    "zoom.stealth.fpp.hw_seed",
};

// The declared screen, in device pixels, and the scale it is declared at: the
// panel (device), the work area (avail) and layout.css.devPixelsPerPx. The
// defaults are the 125% persona the tests below share; a test about the real
// window of a host of any size passes its own. A valid declaration has the
// panel at least as large as the work area, and the work area at least 320x240
// (StealthDeclaredAvailDeviceRect, StealthDeclaredScreenDeviceRect).
struct DeclaredScreen {
  int32_t mAvailWidth = 1920;
  int32_t mAvailHeight = 1020;
  int32_t mDeviceWidth = 1920;
  int32_t mDeviceHeight = 1080;
  float mScale = 1.25f;
};

// The engine on, declaring everything the path a shown window takes reads. Show
// of a top-level window paints at once (WM_PAINT is sent synchronously), the
// paint creates the compositor (nsWindow::GetWindowRenderer, CreateCompositor),
// and with the engine on that path reads, and refuses without:
//  - zoom.stealth.gfx.feature_status: every nsIGfxInfo::GetFeatureStatus the
//    platform init, the compositor and WebRender ask, answered by
//    StealthGfxDeclaredStatus (gfx/thebes/StealthGfxFeatureStatus.cpp), which
//    refuses when the pref is not a valid declaration; the retail one for an
//    Intel UHD 620 (StealthTestDeclarations.h);
//  - zoom.stealth.text.system_quality, read by the Windows platform's font init
//    (gfxDWriteFont::InitDWriteSupport -> GetSystemTextQuality ->
//    StealthDeclaredTextQuality, gfx/thebes/StealthTextQuality.h:55), with the
//    ClearType parameters beside it (gfxDWriteFont::UpdateClearTypeVars), as
//    invisible_core declares them for an untuned Windows 11 machine: ClearType
//    quality, gamma 1.8, contrast 1.0, level 1.0, RGB, rendering mode DEFAULT;
//  - the screen (ScreenHelperWin::RefreshScreens -> StealthDeclaredScreens): by
//    default a 1920x1080 panel at 24 bits, a 1920x1020 work area at 125%
//    (aScreen), and the window frame (StealthDeclaredWindowFrame), border
//    aBorder and popup client top aPopupClientTop.
// The graphics table is dropped when this is made and when it ends, so the next
// reader parses the pref as it then stands; every pref is back as it was at the
// end. The seed is set last and cleared first: no reader sees the engine on with
// part of the declaration missing.
class Declared {
 public:
  Declared(int32_t aBorder, int32_t aPopupClientTop,
           const DeclaredScreen& aScreen = DeclaredScreen()) {
    gfx::StealthResetGfxFeatureStatusForTesting();
    Preferences::SetCString("zoom.stealth.gfx.feature_status",
                            nsDependentCString(stealth_test::kUhd620));
    Preferences::SetInt("zoom.stealth.text.system_quality", 5);
    Preferences::SetInt("gfx.font_rendering.cleartype_params.gamma", 1800);
    Preferences::SetInt("gfx.font_rendering.cleartype_params.enhanced_contrast",
                        100);
    Preferences::SetInt("gfx.font_rendering.cleartype_params.cleartype_level",
                        100);
    Preferences::SetInt("gfx.font_rendering.cleartype_params.pixel_structure",
                        1);
    Preferences::SetInt("gfx.font_rendering.cleartype_params.rendering_mode",
                        0);
    Preferences::SetInt("zoom.stealth.screen.color_depth", 24);
    Preferences::SetInt("zoom.stealth.screen.frame_border", aBorder);
    Preferences::SetInt("zoom.stealth.screen.maximized_ui", 106);
    Preferences::SetInt("zoom.stealth.screen.popup_ui", 89);
    Preferences::SetInt("zoom.stealth.screen.normal_ui", 106);
    Preferences::SetInt("zoom.stealth.screen.compact_ui", 91);
    Preferences::SetInt("zoom.stealth.screen.popup_client_top",
                        aPopupClientTop);
    Preferences::SetInt("zoom.stealth.screen.min_track_width", 166);
    Preferences::SetInt("zoom.stealth.screen.min_track_height", 47);
    Preferences::SetInt("zoom.stealth.screen.avail_device_width",
                        aScreen.mAvailWidth);
    Preferences::SetInt("zoom.stealth.screen.avail_device_height",
                        aScreen.mAvailHeight);
    Preferences::SetInt("zoom.stealth.screen.device_width",
                        aScreen.mDeviceWidth);
    Preferences::SetInt("zoom.stealth.screen.device_height",
                        aScreen.mDeviceHeight);
    Preferences::SetFloat("layout.css.devPixelsPerPx", aScreen.mScale);
    Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  }
  ~Declared() {
    for (size_t i = std::size(kPrefs); i > 0; --i) {
      Preferences::ClearUser(kPrefs[i - 1]);
    }
    gfx::StealthResetGfxFeatureStatusForTesting();
  }
};

// A top-level window as AppWindow makes it: the widget the platform gives
// nsIWidget::CreateTopLevelWindow (an nsWindow), created with the default
// border style, resizable.
already_AddRefed<nsIWidget> CreateTopLevel() {
  nsCOMPtr<nsIWidget> window = nsIWidget::CreateTopLevelWindow();
  if (!window) {
    return nullptr;
  }
  widget::InitData init;
  init.mWindowType = widget::WindowType::TopLevel;
  init.mResizable = true;
  if (NS_FAILED(window->Create(nullptr, LayoutDeviceIntRect(100, 100, 800, 600),
                               init))) {
    return nullptr;
  }
  return window.forget();
}

HWND NativeWindow(nsIWidget* aWindow) {
  return static_cast<HWND>(aWindow->GetNativeData(NS_NATIVE_WINDOW));
}

// The window rectangle in DEVICE pixels, exactly: the widget's own Resize goes
// through the desktop scale and its rounding; a test about the frame wants the
// pixels. The message the window gets is the one every resize sends.
void SetWindowRect(nsIWidget* aWindow, int aX, int aY, int aWidth,
                   int aHeight) {
  ASSERT_TRUE(::SetWindowPos(NativeWindow(aWindow), nullptr, aX, aY, aWidth,
                             aHeight, SWP_NOZORDER | SWP_NOACTIVATE));
}


// The WINDOWPOS the window manager hands WM_WINDOWPOSCHANGING of a window it
// maximized on a 1920x1080 host whose work area is 1040 high: the host's work
// area plus a border of 8 on each side (1936x1056 at (-8, -8)), which is not the
// declared maximized window (1938x1038 at (-9, -9)).
WINDOWPOS StealthHoldMaxHostPos(UINT aFlags) {
  WINDOWPOS pos = {};
  pos.x = -8;
  pos.y = -8;
  pos.cx = 1936;
  pos.cy = 1056;
  pos.flags = aFlags;
  return pos;
}

// A maximized top-level window (the native state is zoomed).
already_AddRefed<nsIWidget> StealthHoldMaxZoomedWindow() {
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  if (!window) {
    return nullptr;
  }
  window->Show(true);
  window->SetSizeMode(nsSizeMode_Maximized);
  return window.forget();
}

// Whether Windows replaces a maximized window's rectangle (x, y, cx, cy) with
// the work area aWork inflated by the frame. This is the rule of win32kfull
// CheckFullScreen transcribed from the decompilation, written here on its own
// so that the test does not call the product's copy of it: the rectangle is
// kept when work.left < x || work.top < y || cx < work.width ||
// cy < work.height, and replaced otherwise. Source: win32kfull.sys
// 10.0.26100.9974, sha256
// 0bac0db1c1e79880770bfcce4379799855f2fca47f04c042203a1823aad6700c,
// CheckFullScreen at 0x1401fe830, called by xxxCalcValidRects
// (invisible_WindowMaximize,
// analysis/win32kfull-10.0.26100.9974/CheckFullScreen-0x1401fe830.c and
// notes/maximized-rect-fixup.md). It compares the position and the SIZE; the
// edges (right = x + cx, bottom = y + cy) are not what it reads.
bool WindowsReplacesTheMaximizedRect(int aX, int aY, int aCx, int aCy,
                                     const RECT& aWork) {
  const bool kept = aWork.left < aX || aWork.top < aY ||
                    aCx < aWork.right - aWork.left ||
                    aCy < aWork.bottom - aWork.top;
  return !kept;
}

// The extended style bits the hold of a maximized window adds.
constexpr LONG_PTR kToolWindowBits = WS_EX_TOOLWINDOW | WS_EX_APPWINDOW;

LONG_PTR ExStyle(nsIWidget* aWindow) {
  return ::GetWindowLongPtrW(NativeWindow(aWindow), GWL_EXSTYLE);
}

// The monitor of the primary screen of the host.
MONITORINFO PrimaryMonitor() {
  MONITORINFO monitor = {sizeof(monitor)};
  ::GetMonitorInfoW(
      ::MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY), &monitor);
  return monitor;
}

// A declared screen whose work area is the host's width by the host's height
// less 18: with a border of 9 the declared maximized window is (-9, -9,
// W + 18, H), which reaches the host's work area by SIZE on every host.
DeclaredScreen ScreenReachingTheWorkArea(const MONITORINFO& aMonitor) {
  DeclaredScreen screen;
  screen.mAvailWidth = aMonitor.rcWork.right - aMonitor.rcWork.left;
  screen.mAvailHeight = aMonitor.rcWork.bottom - aMonitor.rcWork.top - 18;
  screen.mDeviceWidth = aMonitor.rcMonitor.right - aMonitor.rcMonitor.left;
  screen.mDeviceHeight = aMonitor.rcMonitor.bottom - aMonitor.rcMonitor.top;
  return screen;
}

}  // namespace

// The smallest window is the declared one in both directions from the host's
// minimum track size (136x39 on a runner at 96 dpi): a resize to 50x20 gives
// the declared size, whether it is above the host's or below it. Windows does
// not add its own floor: nsWindow answers WM_WINDOWPOSCHANGING itself, so
// DefWindowProc never clamps the rectangle. RED on the old code: the minimum
// was the host's, and both resizes ended at 136x39 on that runner.
TEST(StealthDeclaredFrameWin, TheSmallestWindowIsTheDeclaredMinimumTrackSize)
{
  const LayoutDeviceIntSize minimums[] = {{258, 71}, {100, 30}};
  for (const LayoutDeviceIntSize& minimum : minimums) {
    SCOPED_TRACE(minimum.width);
    const Declared declared(9, 38);
    Preferences::SetInt("zoom.stealth.screen.min_track_width", minimum.width);
    Preferences::SetInt("zoom.stealth.screen.min_track_height",
                        minimum.height);
    nsCOMPtr<nsIWidget> window = CreateTopLevel();
    ASSERT_TRUE(window);
    window->SetSizeConstraints(widget::SizeConstraints());

    window->Resize(DesktopSize(50, 20), false);

    RECT rect = {};
    ASSERT_TRUE(::GetWindowRect(NativeWindow(window), &rect));
    EXPECT_EQ(rect.right - rect.left, minimum.width);
    EXPECT_EQ(rect.bottom - rect.top, minimum.height);

    window->Destroy();
  }
}

// A popup-style window (no custom titlebar) at the 1.25 frame: resized to
// 1618x926 it reports a 1600x879 client area and a (38, 9, 9, 9) margin, the
// widget's two answers that SizeShell and SizeOpenedWindow derive a popup's size
// from. RED on the old code: WM_NCCALCSIZE went to DefWindowProc and the margin
// to AdjustWindowRectEx, both the host's frame.
TEST(StealthDeclaredFrameWin, APopupStyleWindowHasTheDeclaredClientAndMargin)
{
  const Declared declared(9, 38);
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  ASSERT_TRUE(window);

  SetWindowRect(window, 100, 100, 1618, 926);
  EXPECT_EQ(window->GetScreenBounds().Size(), LayoutDeviceIntSize(1618, 926));
  EXPECT_EQ(window->GetClientBounds().Size(), LayoutDeviceIntSize(1600, 879));
  EXPECT_EQ(window->NormalSizeModeClientToWindowMargin(),
            LayoutDeviceIntMargin(38, 9, 9, 9));
  // The client origin is the screen origin of the client area the same margin
  // gives: the same area, whoever asks.
  EXPECT_EQ(window->WidgetToScreenOffset(),
            LayoutDeviceIntPoint(100 + 9, 100 + 38));

  window->Destroy();
}

// Maximized, the window has the size of the declared maximized window: the
// declared work area (1920x1020) inflated by the border on every side, as a
// maximized Windows window is, whatever the host's work area is. Its client
// area is that minus the popup margin, which is the same in both size modes.
// RED on the old code: WM_GETMINMAXINFO gave the host's work area (and its
// largest track size, which a host smaller than the declared screen would
// clamp), and then Windows replaced the declared rectangle with the host's work
// area inflated by the host's frame (run 47209890618: 1040x736 on a 1024x720
// work area).
// Its position is the declared one too, (-border, -border), also where the
// declared rectangle reaches the work area of the host's monitor, by the rule
// of win32kfull CheckFullScreen. RED on the old code there: the real window
// started one pixel below the top of the host's work area.
TEST(StealthDeclaredFrameWin, AMaximizedWindowIsTheDeclaredWorkAreaInflated)
{
  const Declared declared(9, 38);
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  ASSERT_TRUE(window);

  window->Show(true);
  window->SetSizeMode(nsSizeMode_Maximized);
  ASSERT_EQ(window->SizeMode(), nsSizeMode_Maximized);
  const LayoutDeviceIntRect bounds = window->GetScreenBounds();
  EXPECT_EQ(bounds.Size(), LayoutDeviceIntSize(1938, 1038));
  EXPECT_EQ(bounds.X(), -9);
  EXPECT_EQ(bounds.Y(), -9);
  EXPECT_EQ(window->GetClientBounds().Size(),
            LayoutDeviceIntSize(1938 - 18, 1038 - 38 - 9));
  // The margin the widget answers for sizing is still the normal one.
  EXPECT_EQ(window->NormalSizeModeClientToWindowMargin(),
            LayoutDeviceIntMargin(38, 9, 9, 9));

  window->Destroy();
}

// A window with the custom titlebar, as browser.xhtml asks for: no caption on
// top, the border on the other three sides, from the declared border and not
// from SM_CXFRAME at the host's DPI. A frame of 7 and a client top of 33 is no
// host's frame (the host's is 8 or more), so the test cannot pass by the host
// coinciding with the declaration. RED on the old code: DefaultResizeMargins
// read the host's metrics.
TEST(StealthDeclaredFrameWin, ACustomTitlebarWindowHasTheDeclaredBorder)
{
  const Declared declared(7, 33);
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  ASSERT_TRUE(window);
  window->SetCustomTitlebar(true);

  SetWindowRect(window, 100, 100, 1000, 700);
  EXPECT_EQ(window->NormalSizeModeClientToWindowMargin(),
            LayoutDeviceIntMargin(0, 7, 7, 7));
  EXPECT_EQ(window->GetClientBounds().Size(),
            LayoutDeviceIntSize(1000 - 14, 700 - 7));

  window->Destroy();
}

// The engine off is stock Firefox: the margin is what AdjustWindowRectEx gives
// for the window's own style.
TEST(StealthDeclaredFrameWin, TheEngineOffLeavesTheHostsFrame)
{
  for (const char* pref : kPrefs) {
    Preferences::ClearUser(pref);
  }
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  ASSERT_TRUE(window);
  const HWND wnd = NativeWindow(window);

  RECT host = {200, 200, 400, 400};
  ::AdjustWindowRectEx(&host, ::GetWindowLongPtr(wnd, GWL_STYLE), FALSE,
                       ::GetWindowLongPtr(wnd, GWL_EXSTYLE));
  const LayoutDeviceIntMargin hostMargin(200 - host.top, host.right - 400,
                                         host.bottom - 400, 200 - host.left);
  EXPECT_EQ(window->NormalSizeModeClientToWindowMargin(), hostMargin);

  window->Destroy();
}

// The frame metrics Windows code asks for at a DPI are the declared frame at
// every DPI: the border for SM_CXFRAME and SM_CYFRAME, the client top less the
// border for SM_CYCAPTION, and no padded border. The host's own DPI (96, 120,
// 144 or 192 on a machine at 100, 125, 150 or 200%) never reaches the frame: a
// window of the 125% persona has the same frame on a host at 144 dpi as on one
// at 96. RED on the host path (WinUtils::GetSystemMetricsForDpi), which gives
// SM_CXFRAME 11 at 144 dpi and 8 at 96.
TEST(StealthDeclaredFrameWin, TheFrameDoesNotDependOnTheHostDpi)
{
  const Declared declared(9, 38);
  for (const UINT dpi : {96u, 120u, 144u, 192u}) {
    SCOPED_TRACE(dpi);
    EXPECT_EQ(widget::StealthGetSystemMetricsForDpi(SM_CXFRAME, dpi), 9);
    EXPECT_EQ(widget::StealthGetSystemMetricsForDpi(SM_CYFRAME, dpi), 9);
    EXPECT_EQ(widget::StealthGetSystemMetricsForDpi(SM_CYCAPTION, dpi), 38 - 9);
    EXPECT_EQ(widget::StealthGetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi), 0);
  }
}

// WM_WINDOWPOSCHANGING of a zoomed window with a declared frame: the position
// and size the window manager chose (the host's work area plus a border, 1936x1056
// at (-8, -8)) become the declared maximized window, the declared work area
// 1920x1020 inflated by the border 9: 1938x1038 at (-9, -9). RED without the
// hold: WINDOWPOS kept the host's work area height. Not changed when the message
// moves or sizes nothing (SWP_NOMOVE, SWP_NOSIZE), when the window is not zoomed
// and with the engine off (stock Firefox).
// On a host whose work area that rectangle reaches (the 1024x768 gtest runner
// of run 47365181687), Windows would replace it with the host's work area
// (win32kfull CheckFullScreen: invisible_WindowMaximize,
// notes/maximized-rect-fixup.md), which it never does for a tool window
// (notes/toolwindow-maximize.md): the hold leaves the window a tool window for
// the change, with the declared position, and takes the bits off after it. A
// message that neither moves nor sizes keeps its rectangle and is held the same
// way, since Windows replaces the rectangle at that change too. RED on the old
// code: y was one pixel below the top of the work area.
TEST(StealthDeclaredFrameWin, TheWindowPositionOfAZoomedWindowIsTheDeclaredMaximizedWindow)
{
  const Declared declared(9, 38);
  nsCOMPtr<nsIWidget> window = StealthHoldMaxZoomedWindow();
  ASSERT_TRUE(window);
  ASSERT_TRUE(::IsZoomed(NativeWindow(window)));

  NS_ProcessPendingEvents(nullptr);
  const LONG_PTR style = ExStyle(window);
  const RECT declaredRect = {-9, -9, -9 + 1938, -9 + 1038};
  MONITORINFO monitor = {sizeof(monitor)};
  ASSERT_TRUE(::GetMonitorInfoW(
      ::MonitorFromRect(&declaredRect, MONITOR_DEFAULTTONEAREST), &monitor));
  const bool declaredReachesWork =
      WindowsReplacesTheMaximizedRect(-9, -9, 1938, 1038, monitor.rcWork);
  const LONG_PTR held = declaredReachesWork ? style | kToolWindowBits : style;

  WINDOWPOS pos = StealthHoldMaxHostPos(SWP_NOZORDER | SWP_NOACTIVATE);
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  EXPECT_EQ(pos.x, -9);
  EXPECT_EQ(pos.y, -9);
  EXPECT_EQ(pos.cx, 1938);
  EXPECT_EQ(pos.cy, 1038);
  EXPECT_EQ(ExStyle(window), held);
  NS_ProcessPendingEvents(nullptr);
  EXPECT_EQ(ExStyle(window), style);

  // A message that does not size, or does not move, keeps its rectangle.
  for (const UINT flag : {UINT(SWP_NOSIZE), UINT(SWP_NOMOVE)}) {
    SCOPED_TRACE(flag);
    WINDOWPOS kept = StealthHoldMaxHostPos(flag);
    widget::StealthHoldDeclaredMaximized(*window, &kept);
    const WINDOWPOS host = StealthHoldMaxHostPos(flag);
    EXPECT_EQ(kept.x, host.x);
    EXPECT_EQ(kept.y, host.y);
    EXPECT_EQ(kept.cx, host.cx);
    EXPECT_EQ(kept.cy, host.cy);
    EXPECT_EQ(ExStyle(window), held);
    NS_ProcessPendingEvents(nullptr);
    EXPECT_EQ(ExStyle(window), style);
  }

  // A change that changes nothing sends no WM_WINDOWPOSCHANGED: the bits come
  // off all the same, from the event queue.
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  NS_ProcessPendingEvents(nullptr);
  EXPECT_EQ(ExStyle(window), style);

  // The window goes away while it is held.
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  window->Destroy();
  NS_ProcessPendingEvents(nullptr);
}

// The same through the window procedure (nsWindow::ProcessMessageInternal): the
// window manager takes the rectangle of a maximized window after it has sent
// WM_WINDOWPOSCHANGED too, so the bits the hold added are still there when that
// message has been handled and come off in the next turn of the event loop.
// RED on the old code: the window procedure took them off at that message.
TEST(StealthDeclaredFrameWin, TheChangedPositionMessageLeavesTheStyleToTheEventQueue)
{
  // A declared screen larger than any monitor of a runner: its maximized window
  // reaches the work area of the host, so the hold always adds the bits.
  const Declared declared(9, 38, DeclaredScreen{7680, 4320, 7680, 4320, 1.25f});
  nsCOMPtr<nsIWidget> window = StealthHoldMaxZoomedWindow();
  ASSERT_TRUE(window);
  ASSERT_TRUE(::IsZoomed(NativeWindow(window)));

  NS_ProcessPendingEvents(nullptr);
  const LONG_PTR style = ExStyle(window);

  WINDOWPOS pos = StealthHoldMaxHostPos(SWP_NOZORDER | SWP_NOACTIVATE);
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  // Without the bits there is nothing to give back.
  ASSERT_EQ(ExStyle(window), style | kToolWindowBits);
  ::SendMessageW(NativeWindow(window), WM_WINDOWPOSCHANGED, 0,
                 reinterpret_cast<LPARAM>(&pos));
  EXPECT_EQ(ExStyle(window), style | kToolWindowBits);
  NS_ProcessPendingEvents(nullptr);
  EXPECT_EQ(ExStyle(window), style);
  window->Destroy();
}

// The rule by which Windows takes the rectangle of a maximized window, on
// rectangles and work areas of the test's own, so no host decides the result:
// the product's function gives what win32kfull CheckFullScreen gives (position
// and size; win32kfull.sys 10.0.26100.9974, CheckFullScreen at 0x1401fe830,
// invisible_WindowMaximize, notes/maximized-rect-fixup.md). The first case is
// the one the runner showed: the declared 1938x1038 at (-9, -9) over a
// 1920x1032 work area, which Windows takes by size (1038 >= 1032) and the rule
// of the edges did not (bottom edge 1029 < 1032); the third is the same split
// at 2560x1516. The function did not exist before the fix; the rule of the
// edges the hold used answers false for those two, and this table says true.
TEST(StealthDeclaredFrameWin, TheWindowManagerTakesAMaximizedRectByPositionAndSize)
{
  struct Case {
    const char* mName;
    WINDOWPOS mPos;
    RECT mWork;
    bool mTaken;
  };
  const auto pos = [](int aX, int aY, int aCx, int aCy) {
    WINDOWPOS p = {};
    p.x = aX;
    p.y = aY;
    p.cx = aCx;
    p.cy = aCy;
    return p;
  };
  const Case cases[] = {
      {"the runner: the size reaches the work area, the bottom edge does not",
       pos(-9, -9, 1938, 1038), {0, 0, 1920, 1032}, true},
      {"a work area taller than the rectangle",
       pos(-9, -9, 1938, 1038), {0, 0, 1920, 1040}, false},
      {"a 2560x1516 work area",
       pos(-8, -8, 2576, 1520), {0, 0, 2560, 1516}, true},
      {"one pixel below the top of the work area",
       pos(-9, 1, 1938, 1038), {0, 0, 1920, 1032}, false},
      {"one pixel narrower than the work area",
       pos(-9, -9, 1919, 1038), {0, 0, 1920, 1032}, false},
  };
  for (const Case& c : cases) {
    SCOPED_TRACE(c.mName);
    EXPECT_EQ(widget::StealthWindowManagerTakesMaximizedRect(c.mPos, c.mWork),
              c.mTaken);
  }
}

// The messages a window receives while recorded, each with the window as it
// is when the message arrives: what a failure of the rectangle prints, so that
// it names the change of position that took it.
struct Recorder {
  Recorder(HWND aWnd, nsIWidget* aWidget) : mWnd(aWnd), mWidget(aWidget) {
    sActive = this;
    mOriginal = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(
        mWnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Recorder::Proc)));
  }
  ~Recorder() {
    ::SetWindowLongPtrW(mWnd, GWLP_WNDPROC,
                        reinterpret_cast<LONG_PTR>(mOriginal));
    sActive = nullptr;
  }

  void Note(const char* aWhat) {
    RECT r = {};
    ::GetWindowRect(mWnd, &r);
    mTrace.Append(nsPrintfCString(
        "%s | rect %ld,%ld %ldx%ld style %08lx ex %08lx zoomed %d mode %d\n",
        aWhat, r.left, r.top, r.right - r.left, r.bottom - r.top,
        static_cast<unsigned long>(::GetWindowLongPtrW(mWnd, GWL_STYLE)),
        static_cast<unsigned long>(::GetWindowLongPtrW(mWnd, GWL_EXSTYLE)),
        ::IsZoomed(mWnd) ? 1 : 0, static_cast<int>(mWidget->SizeMode())));
  }

  static LRESULT CALLBACK Proc(HWND aWnd, UINT aMsg, WPARAM aWParam,
                               LPARAM aLParam) {
    Recorder* self = sActive;
    const bool changing = aMsg == WM_WINDOWPOSCHANGING;
    if (changing || aMsg == WM_WINDOWPOSCHANGED) {
      const WINDOWPOS* pos = reinterpret_cast<const WINDOWPOS*>(aLParam);
      self->Note(nsPrintfCString("%s flags %04x pos %d,%d %dx%d",
                                 changing ? "changing" : "changed", pos->flags,
                                 pos->x, pos->y, pos->cx, pos->cy)
                     .get());
    } else if (aMsg == WM_STYLECHANGED || aMsg == WM_SHOWWINDOW ||
               aMsg == WM_SIZE || aMsg == WM_NCCALCSIZE ||
               aMsg == WM_SETTINGCHANGE || aMsg == WM_DISPLAYCHANGE) {
      self->Note(nsPrintfCString("message %04x", aMsg).get());
    }
    const LRESULT result =
        ::CallWindowProcW(self->mOriginal, aWnd, aMsg, aWParam, aLParam);
    if (changing) {
      const WINDOWPOS* pos = reinterpret_cast<const WINDOWPOS*>(aLParam);
      self->Note(nsPrintfCString("answered pos %d,%d %dx%d", pos->x, pos->y,
                                 pos->cx, pos->cy)
                     .get());
    }
    return result;
  }

  static inline Recorder* sActive = nullptr;
  HWND mWnd;
  nsIWidget* mWidget;
  WNDPROC mOriginal = nullptr;
  nsCString mTrace;
};

// The real window: a maximized window whose declared rectangle reaches the
// work area of the host's monitor by SIZE and not by edge stays the declared
// one through every change of its position, and its extended style is the one
// it had. The test reads the declared screen from the host, so it holds for
// every host.
// RED on the old code: the window started one pixel below the top of the work
// area, and a change that neither moved nor sized it let Windows replace the
// rectangle with the work area plus the host's frame.
TEST(StealthDeclaredFrameWin, ARealMaximizedWindowThatReachesTheWorkAreaBySizeIsKept)
{
  const MONITORINFO monitor = PrimaryMonitor();
  const int workWidth = monitor.rcWork.right - monitor.rcWork.left;
  const int workHeight = monitor.rcWork.bottom - monitor.rcWork.top;
  ASSERT_GE(workWidth, 320);
  ASSERT_GE(workHeight - 18, 240);
  const Declared declared(9, 38, ScreenReachingTheWorkArea(monitor));

  // With and without a window that already has WS_EX_APPWINDOW, which it keeps.
  for (const LONG_PTR own : {LONG_PTR(0), LONG_PTR(WS_EX_APPWINDOW)}) {
    SCOPED_TRACE(own);
    nsCOMPtr<nsIWidget> window = CreateTopLevel();
    ASSERT_TRUE(window);
    window->Show(true);
    const HWND wnd = NativeWindow(window);
    ::SetWindowLongPtrW(wnd, GWL_EXSTYLE, ExStyle(window) | own);
    const LONG_PTR style = ExStyle(window) & kToolWindowBits;

    const auto expectStyle = [&](const char* aStep) {
      NS_ProcessPendingEvents(nullptr);
      EXPECT_EQ(ExStyle(window) & kToolWindowBits, style) << aStep;
    };
    const auto expectDeclared = [&](const char* aStep) {
      expectStyle(aStep);
      RECT real = {};
      ASSERT_TRUE(::GetWindowRect(wnd, &real));
      EXPECT_EQ(real.left, -9) << aStep;
      EXPECT_EQ(real.top, -9) << aStep;
      EXPECT_EQ(real.right - real.left, workWidth + 18) << aStep;
      EXPECT_EQ(real.bottom - real.top, workHeight) << aStep;
    };
    const auto setPos = [&](UINT aFlags) {
      ASSERT_TRUE(::SetWindowPos(wnd, nullptr, -9, -9, workWidth + 18,
                                 workHeight,
                                 aFlags | SWP_NOZORDER | SWP_NOACTIVATE));
    };

    window->SetSizeMode(nsSizeMode_Maximized);
    ASSERT_TRUE(::IsZoomed(wnd));
    expectDeclared("maximized");
    setPos(0);
    expectDeclared("the same position and size");
    setPos(SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE);
    expectDeclared("the frame alone");
    setPos(SWP_NOMOVE | SWP_NOSIZE);
    expectDeclared("nothing");
    window->SetSizeMode(nsSizeMode_Minimized);
    expectStyle("minimized");
    window->SetSizeMode(nsSizeMode_Maximized);
    expectDeclared("maximized again");
    {
      Recorder recorder(wnd, window);
      window->MakeFullScreen(true);
      recorder.Note("entered");
      expectStyle("fullscreen");
      recorder.Note("fullscreen, events run");
      window->MakeFullScreen(false);
      recorder.Note("left");
      SCOPED_TRACE(recorder.mTrace.get());
      expectDeclared("out of fullscreen");
    }
    window->SetSizeMode(nsSizeMode_Normal);
    expectStyle("restored");

    window->Destroy();
  }
}

// A declared maximized window that does not reach the host's work area is kept
// by Windows as it is: the style is never touched.
TEST(StealthDeclaredFrameWin, AMaximizedWindowSmallerThanTheWorkAreaIsNoToolWindow)
{
  const MONITORINFO monitor = PrimaryMonitor();
  ASSERT_GT(monitor.rcWork.right - monitor.rcWork.left, 658);
  ASSERT_GT(monitor.rcWork.bottom - monitor.rcWork.top, 498);
  DeclaredScreen screen;
  screen.mAvailWidth = 640;
  screen.mAvailHeight = 480;
  const Declared declared(9, 38, screen);
  nsCOMPtr<nsIWidget> window = StealthHoldMaxZoomedWindow();
  ASSERT_TRUE(window);
  NS_ProcessPendingEvents(nullptr);
  const LONG_PTR style = ExStyle(window);

  WINDOWPOS pos = StealthHoldMaxHostPos(SWP_NOZORDER | SWP_NOACTIVATE);
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  EXPECT_EQ(ExStyle(window), style);
  EXPECT_EQ(pos.y, -9);

  window->Destroy();
}

// A window that is not zoomed keeps the position it is given.
TEST(StealthDeclaredFrameWin, TheWindowPositionOfANormalWindowIsLeftAlone)
{
  const Declared declared(9, 38);
  nsCOMPtr<nsIWidget> window = CreateTopLevel();
  ASSERT_TRUE(window);
  ASSERT_FALSE(::IsZoomed(NativeWindow(window)));

  WINDOWPOS pos = StealthHoldMaxHostPos(SWP_NOZORDER | SWP_NOACTIVATE);
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  EXPECT_EQ(pos.x, -8);
  EXPECT_EQ(pos.y, -8);
  EXPECT_EQ(pos.cx, 1936);
  EXPECT_EQ(pos.cy, 1056);

  window->Destroy();
}

// The engine off is stock Firefox: a zoomed window keeps the position the window
// manager chose.
TEST(StealthDeclaredFrameWin, TheEngineOffLeavesTheZoomedWindowPosition)
{
  for (const char* pref : kPrefs) {
    Preferences::ClearUser(pref);
  }
  nsCOMPtr<nsIWidget> window = StealthHoldMaxZoomedWindow();
  ASSERT_TRUE(window);
  ASSERT_TRUE(::IsZoomed(NativeWindow(window)));

  WINDOWPOS pos = StealthHoldMaxHostPos(SWP_NOZORDER | SWP_NOACTIVATE);
  widget::StealthHoldDeclaredMaximized(*window, &pos);
  EXPECT_EQ(pos.x, -8);
  EXPECT_EQ(pos.y, -8);
  EXPECT_EQ(pos.cx, 1936);
  EXPECT_EQ(pos.cy, 1056);

  window->Destroy();
}
