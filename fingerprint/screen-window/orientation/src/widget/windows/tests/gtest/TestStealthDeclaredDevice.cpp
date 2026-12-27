/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The device states a declared machine never reads from the host: tablet mode
// and the screen orientation lock.

#include <windows.h>

#include "StealthOrientationLock.h"
#include "StealthTabletMode.h"
#include "WindowsUIUtils.h"
#include "gtest/gtest.h"
#include "mozilla/Hal.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/WindowsVersion.h"
#include "nsThreadUtils.h"
#include "nsWindowsDllInterceptor.h"

using namespace mozilla;

namespace {
enum class TabletState { Unknown, Off, On };
const char* const kSeed = "zoom.stealth.fpp.hw_seed";

// A double of what Windows answers on a machine with a rotation sensor: the runner has none, and there the lock of Mozilla
// refuses on its own. Active only while sRotationDouble is set; otherwise the system answers.
bool sRotationDouble = false;
MOZ_RUNINIT mozilla::WindowsDllInterceptor sUser32Intercept;
mozilla::WindowsDllInterceptor::FuncHookType<BOOL(WINAPI*)(PAR_STATE)> sGetAutoRotationState;
mozilla::WindowsDllInterceptor::FuncHookType<BOOL(WINAPI*)(ORIENTATION_PREFERENCE)> sSetRotationPreferences;

BOOL WINAPI FakeGetAutoRotationState(PAR_STATE aState) {
  if (!sRotationDouble) {
    return sGetAutoRotationState(aState);
  }
  *aState = AR_ENABLED;
  return TRUE;
}

BOOL WINAPI FakeSetDisplayAutoRotationPreferences(ORIENTATION_PREFERENCE aOrientation) {
  if (!sRotationDouble) {
    return sSetRotationPreferences(aOrientation);
  }
  return TRUE;
}

bool PutRotationDouble() {
  static const bool sPut = [] {
    sUser32Intercept.Init("user32.dll");
    return sGetAutoRotationState.Set(sUser32Intercept, "GetAutoRotationState", &FakeGetAutoRotationState) &&
           sSetRotationPreferences.Set(sUser32Intercept, "SetDisplayAutoRotationPreferences",
                                       &FakeSetDisplayAutoRotationPreferences);
  }();
  return sPut;
}

// NS_OK when the lock was taken, else what it was refused with.
nsresult LockLandscape() {
  bool done = false;
  nsresult result = NS_ERROR_UNEXPECTED;
  hal::LockScreenOrientation(hal::ScreenOrientation::LandscapePrimary)
      ->Then(
          GetMainThreadSerialEventTarget(), __func__,
          [&](bool) {
            result = NS_OK;
            done = true;
          },
          [&](nsresult aRefusal) {
            result = aRefusal;
            done = true;
          });
  SpinEventLoopUntil("TestStealthDeclaredDevice"_ns, [&] { return done; });
  return result;
}
}  // namespace

TEST(StealthTabletMode, ADeclaredMachineIsNotInTabletMode)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeed); });
  Preferences::SetInt(kSeed, 7);
  TabletState state = TabletState::On;
  EXPECT_TRUE(widget::StealthTabletModeDeclared(state));
  EXPECT_EQ(state, TabletState::Off);
}

TEST(StealthTabletMode, TheEngineOffLeavesTheHostAnswer)
{
  Preferences::ClearUser(kSeed);
  TabletState state = TabletState::Unknown;
  EXPECT_FALSE(widget::StealthTabletModeDeclared(state));
  EXPECT_EQ(state, TabletState::Unknown);
}

TEST(StealthOrientationLock, ADeclaredMachineRefusesTheLock)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeed); });
  Preferences::SetInt(kSeed, 7);
  EXPECT_TRUE(hal_impl::StealthOrientationLockRefused());
}

TEST(StealthOrientationLock, TheEngineOffLeavesTheHostAnswer)
{
  Preferences::ClearUser(kSeed);
  EXPECT_FALSE(hal_impl::StealthOrientationLockRefused());
}

// The paths that ask Windows, not only the functions they call: a runner is a desktop, where Windows 11 answers
// SM_CONVERTIBLESLATEMODE 0, which reads as tablet mode to a machine taken as capable of it. A notification makes it so, once
// Mozilla has judged the machine: the first call of UpdateInWin11TabletMode in a process runs the capability heuristic, and
// where that answers no (a runner) it leaves the state off; a later notification reverses the answer (WindowsUIUtils.cpp).
// So the machine is judged first, whatever ran before in the process.
TEST(StealthTabletMode, ANotificationOfTheHostDoesNotPutADeclaredMachineInTabletMode)
{
  ASSERT_TRUE(IsWin11OrLater());
  ASSERT_EQ(0, ::GetSystemMetrics(SM_CONVERTIBLESLATEMODE));
  auto restore = MakeScopeExit([] {
    Preferences::SetInt(kSeed, 7);
    WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::Notification);
    Preferences::ClearUser(kSeed);
  });
  Preferences::ClearUser(kSeed);
  WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::LazyQuery);
  WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::Notification);
  ASSERT_TRUE(WindowsUIUtils::GetInWin11TabletMode()) << "with the engine off the host path does not reach tablet mode";
  Preferences::SetInt(kSeed, 7);
  WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::Notification);
  EXPECT_FALSE(WindowsUIUtils::GetInWin11TabletMode());
}

// The Windows 10 entry of the same notification: on a Windows 11 runner Mozilla returns from it at once, so the
// state left by the host path is still on unless the declaration answers first.
TEST(StealthTabletMode, TheWindows10NotificationPathAnswersADeclaredMachineToo)
{
  ASSERT_TRUE(IsWin11OrLater());
  auto restore = MakeScopeExit([] {
    Preferences::SetInt(kSeed, 7);
    WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::Notification);
    Preferences::ClearUser(kSeed);
  });
  Preferences::ClearUser(kSeed);
  WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::LazyQuery);
  WindowsUIUtils::UpdateInWin11TabletMode(WindowsUIUtils::TabletModeUpdateReason::Notification);
  ASSERT_TRUE(WindowsUIUtils::GetInWin11TabletMode()) << "with the engine off the host path does not reach tablet mode";
  Preferences::SetInt(kSeed, 7);
  WindowsUIUtils::UpdateInWin10TabletMode();
  EXPECT_FALSE(WindowsUIUtils::GetInWin11TabletMode());
}

TEST(StealthOrientationLock, ADeclaredMachineDoesNotTakeTheLockOfAHostThatCanRotate)
{
  ASSERT_TRUE(PutRotationDouble());
  sRotationDouble = true;
  auto restore = MakeScopeExit([] {
    sRotationDouble = false;
    Preferences::ClearUser(kSeed);
  });
  Preferences::ClearUser(kSeed);
  ASSERT_EQ(NS_OK, LockLandscape()) << "the double of a host that can rotate is not what the lock asks";
  Preferences::SetInt(kSeed, 7);
  EXPECT_EQ(NS_ERROR_DOM_NOT_SUPPORTED_ERR, LockLandscape());
}
