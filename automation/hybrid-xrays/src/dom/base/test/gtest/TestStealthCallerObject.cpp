/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Who is handed the caller's view of an object in Rewrap
// (StealthPageViewOfCaller, js/xpconnect/wrappers/StealthHybridXray.cpp): the
// decision, called with no Realm.

#include "gtest/gtest.h"

namespace mozilla {
bool StealthCallerObjectDecision(bool aOriginHybrid, bool aTargetHybrid,
                                 bool aTargetWantsXrays, bool aTargetIsChrome,
                                 bool aTargetSubsumesOrigin);
}  // namespace mozilla

TEST(StealthCallerObject, TheDecisionIsTheCallersWorldReadByThePageItSubsumes)
{
  // Applies: the origin is a caller's world, the target is not, is not chrome,
  // subsumes the origin and does not force Xrays.
  EXPECT_TRUE(mozilla::StealthCallerObjectDecision(true, false, false, false, true));
  // Each of the five values, taken away alone, makes it not apply.
  EXPECT_FALSE(mozilla::StealthCallerObjectDecision(false, false, false, false, true));
  EXPECT_FALSE(mozilla::StealthCallerObjectDecision(true, true, false, false, true));
  EXPECT_FALSE(mozilla::StealthCallerObjectDecision(true, false, true, false, true));
  EXPECT_FALSE(mozilla::StealthCallerObjectDecision(true, false, false, true, true));
  EXPECT_FALSE(mozilla::StealthCallerObjectDecision(true, false, false, false, false));
}
