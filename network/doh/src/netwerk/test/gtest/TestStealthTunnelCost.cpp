/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The record of the cost of a tunnel (StealthTunnelCost.h). Who reads it, and where it is 0, is in TestStealthConnectTarget.cpp. The one delay it
// gives Happy Eyeballs is the one between any two attempts, so it holds for QUIC followed by TCP as for two addresses. The record is of the
// process, so each test uses proxies that no other test names.

#include "../../protocol/http/StealthTunnelCost.h"

#include "gtest/gtest.h"
#include "nsString.h"

using namespace mozilla::net;

TEST(StealthTunnelCost, TheCostOfAProxyIsTheLargestOfItsLastEightDurations)
{
  EXPECT_EQ(StealthTunnelCostOf("eight.cost.test"_ns, 1080, "user"_ns), 0u) << "no duration yet";
  StealthTunnelCostRecord("eight.cost.test"_ns, 1080, "user"_ns, 90);
  EXPECT_EQ(StealthTunnelCostOf("eight.cost.test"_ns, 1080, "user"_ns), 90u);
  for (uint32_t i = 1; i <= 7; ++i) {
    StealthTunnelCostRecord("eight.cost.test"_ns, 1080, "user"_ns, i);
    EXPECT_EQ(StealthTunnelCostOf("eight.cost.test"_ns, 1080, "user"_ns), 90u) << "still one of the last eight";
  }
  StealthTunnelCostRecord("eight.cost.test"_ns, 1080, "user"_ns, 8);
  EXPECT_EQ(StealthTunnelCostOf("eight.cost.test"_ns, 1080, "user"_ns), 8u) << "the ninth pushed the first out";
}

TEST(StealthTunnelCost, AProxyIsItsHostItsPortAndItsUser)
{
  StealthTunnelCostRecord("one.cost.test"_ns, 1080, "user"_ns, 40);
  EXPECT_EQ(StealthTunnelCostOf("one.cost.test"_ns, 1080, "user"_ns), 40u);
  EXPECT_EQ(StealthTunnelCostOf("two.cost.test"_ns, 1080, "user"_ns), 0u);
  EXPECT_EQ(StealthTunnelCostOf("one.cost.test"_ns, 1081, "user"_ns), 0u);
  EXPECT_EQ(StealthTunnelCostOf("one.cost.test"_ns, 1080, "other"_ns), 0u);
  EXPECT_EQ(StealthTunnelCostOf("one.cost.test"_ns, 1080, ""_ns), 0u);
}

TEST(StealthTunnelCost, TheRecordHoldsAFixedNumberOfProxiesAndIsEmptiedPastIt)
{
  // The record is of the process and the tests before this one left proxies in it, so fill until the first of these is gone.
  StealthTunnelCostRecord("cap.cost.test"_ns, 1080, "first"_ns, 70);
  uint32_t added = 0;
  while (StealthTunnelCostOf("cap.cost.test"_ns, 1080, "first"_ns) == 70u && added <= kStealthTunnelCostProxies) {
    StealthTunnelCostRecord("cap.cost.test"_ns, 2000 + static_cast<int32_t>(added++), "user"_ns, 1);
  }
  EXPECT_LE(added, kStealthTunnelCostProxies) << "the record grew past its cap";
  EXPECT_EQ(StealthTunnelCostOf("cap.cost.test"_ns, 1080, "first"_ns), 0u);
  EXPECT_EQ(StealthTunnelCostOf("cap.cost.test"_ns, 2000 + static_cast<int32_t>(added - 1), "user"_ns), 1u) << "the one that emptied it is in";
}
