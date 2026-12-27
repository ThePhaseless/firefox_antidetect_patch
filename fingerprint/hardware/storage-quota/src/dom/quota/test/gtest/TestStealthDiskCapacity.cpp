/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared volume size the quota manager starts from (../../
// StealthDiskCapacity.h): the pref in KiB when it is set, the host's volume
// otherwise.

#include "StealthDiskCapacity.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"

using mozilla::Preferences;
using mozilla::dom::quota::kStealthDiskCapacityPref;
using mozilla::dom::quota::StealthDiskCapacity;

namespace {
constexpr int64_t kHost = 123456789;
}

TEST(StealthDiskCapacity, TheDeclaredSizeInBytes)
{
  Preferences::SetInt(kStealthDiskCapacityPref, 488000000);
  EXPECT_EQ(StealthDiskCapacity(kHost), int64_t(488000000) * 1024);
  Preferences::ClearUser(kStealthDiskCapacityPref);
}

TEST(StealthDiskCapacity, UnsetPrefKeepsTheHostsVolume)
{
  Preferences::ClearUser(kStealthDiskCapacityPref);
  EXPECT_EQ(StealthDiskCapacity(kHost), kHost);
}
