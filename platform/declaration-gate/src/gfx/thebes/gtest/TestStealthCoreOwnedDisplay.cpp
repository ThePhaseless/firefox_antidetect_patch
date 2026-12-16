/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// StealthDisplayIsCoreOwned answers zoom.stealth.display.core_owned and nothing
// else: false by default (stock Firefox), true exactly when the core writes it.

#include "StealthCoreOwnedDisplay.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"

using namespace mozilla;

static const char kPref[] = "zoom.stealth.display.core_owned";

TEST(StealthCoreOwnedDisplay, FollowsThePrefInBothStates)
{
  EXPECT_FALSE(Preferences::GetBool(kPref, true));
  EXPECT_FALSE(StealthDisplayIsCoreOwned());

  Preferences::SetBool(kPref, true);
  EXPECT_TRUE(StealthDisplayIsCoreOwned());

  Preferences::SetBool(kPref, false);
  EXPECT_FALSE(StealthDisplayIsCoreOwned());

  Preferences::ClearUser(kPref);
  EXPECT_FALSE(StealthDisplayIsCoreOwned());
}
