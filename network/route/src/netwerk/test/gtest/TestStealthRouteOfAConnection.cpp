/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The route of a connection, read from the registry of the roads (StealthRouteOfConnection, StealthConnectTarget.h). The Kit and the
// guard of a pref are the ones of TestStealthConnectTarget.cpp (StealthConnectTestKit.h).

#include "gtest/gtest.h"

#include "StealthConnectTarget.h"
#include "StealthConnectTestKit.h"
#include "StealthExitFamily.h"
#include "StealthRoute.h"
#include "nsHttpConnectionInfo.h"
#include "nsString.h"

using namespace mozilla;
using namespace mozilla::net;
using namespace stealth_connect_test;

// The route of a connection, read from the registry: the destination of the connection (a name, an address literal, the DoH server by its
// flag) and the road of its user context, the one rule asked as StealthRouteFor asks it. The control of each row is its sibling.
// Red on the old code: StealthRouteOfConnection does not exist.
TEST(StealthConnectTarget, TheRouteOfAConnectionIsTheRoadOfItsContextForItsDestination)
{
  PrefGuard roads("network.trr.stealth.roads",
                  nsDependentCString("1=http,name,v4;"
                                     "2=socks5,name,address,v4,v6:2001:db8::1;"
                                     "3=socks4,v4;"
                                     "4=v4"));
  Kit k;
  // A name through an HTTP proxy on a names-only road: held, and told the name.
  StealthRoute name = StealthRouteOfConnection(k.ConnInContext(k.Proxy("http"), "origin.test", 1));
  EXPECT_TRUE(name.mHoldForLookup);
  EXPECT_TRUE(name.mNameToProxy);
  EXPECT_FALSE(name.mAddressV4);
  // The same road and a literal in the URL: nothing is looked up, nothing is named.
  StealthRoute literal = StealthRouteOfConnection(k.ConnInContext(k.Proxy("http"), "198.51.100.4", 1));
  EXPECT_FALSE(literal.mHoldForLookup);
  EXPECT_FALSE(literal.mNameToProxy);
  // The same road and the DoH server, by the flag of its connection info: not held, named.
  StealthRoute server = StealthRouteOfConnection(k.TrrServerInContext(k.Proxy("https"), "doh.test", 1));
  EXPECT_FALSE(server.mHoldForLookup);
  EXPECT_TRUE(server.mNameToProxy);
  // A SOCKS5 road with the address: not held, the address goes; the DoH server goes by its IPv4 literal.
  StealthRoute socks = StealthRouteOfConnection(k.ConnInContext(k.Proxy("socks"), "origin.test", 2));
  EXPECT_FALSE(socks.mHoldForLookup);
  EXPECT_FALSE(socks.mNameToProxy);
  EXPECT_TRUE(socks.mAddressV4);
  EXPECT_TRUE(socks.mAddressV6);
  EXPECT_FALSE(StealthRouteOfConnection(k.TrrServerInContext(k.Proxy("socks"), "doh.test", 2)).mNameToProxy);
  // SOCKS4: never a name, the IPv4 address.
  StealthRoute socks4 = StealthRouteOfConnection(k.ConnInContext(k.Proxy("socks4"), "origin.test", 3));
  EXPECT_FALSE(socks4.mHoldForLookup);
  EXPECT_FALSE(socks4.mNameToProxy);
  EXPECT_TRUE(socks4.mAddressV4);
  // An entry with no kind: the direct line, with the families the entry says. No entry and no "*": the direct line too, with the families of
  // the context (the launch's). The system resolves and nothing waits.
  StealthRoute entryWithNoKind = StealthRouteOfConnection(k.ConnInContext(k.Proxy("http"), "origin.test", 4));
  EXPECT_FALSE(entryWithNoKind.mHoldForLookup);
  EXPECT_FALSE(entryWithNoKind.mNameToProxy);
  EXPECT_FALSE(entryWithNoKind.mFamilyV6);
  StealthRoute noRoad = StealthRouteOfConnection(k.ConnInContext(k.Proxy("http"), "origin.test", 9));
  EXPECT_FALSE(noRoad.mHoldForLookup);
  EXPECT_FALSE(noRoad.mNameToProxy);
  EXPECT_EQ(noRoad.mFamilyV6, StealthContextHasIPv6(9));
  // A malformed registry is the unmeasured road of the kind of the proxy of the connection info, with the families of the launch.
  PrefGuard malformed("network.trr.stealth.roads", "0=garbage"_ns);
  struct Row {
    const char* mType;
    bool mHold;
    bool mNameToProxy;
  };
  for (const Row& row : {Row{"http", true, true}, Row{"https", true, true}, Row{"socks", true, true}, Row{"socks4", false, false}}) {
    StealthRoute route = StealthRouteOfConnection(k.Conn(k.Proxy(row.mType), "origin.test"));
    EXPECT_EQ(route.mHoldForLookup, row.mHold) << row.mType;
    EXPECT_EQ(route.mNameToProxy, row.mNameToProxy) << row.mType;
    EXPECT_EQ(route.mFamilyV6, StealthContextHasIPv6(0)) << row.mType;
  }
}

// The ECH configuration a connection info keeps, written and read as Mozilla does (Mutate().SetEchConfig, GetEchConfig): none through a
// proxy on a road the session declared; kept through a proxy with no declared road (the engine off), on a direct connection and on a host
// left out of the proxy (a connection info with no proxy). The same test reads the engine on and off.
// Red on the old code: without the hook every row keeps it; with the hook that asked UsingProxy alone the rows of the engine off lose it.
TEST(StealthConnectTarget, AProxiedConnectionOnADeclaredRoadKeepsNoEchConfiguration)
{
  Kit k;
  auto kept = [](nsHttpConnectionInfo* aCi) {
    RefPtr<nsHttpConnectionInfo> ci = aCi->Mutate().SetEchConfig("config"_ns).Finalize();
    return ci->GetEchConfig().EqualsLiteral("config");
  };
  {
    PrefGuard roads("network.trr.stealth.roads", "1=socks5,name,address,v4;2=v4"_ns);
    // A road of the session with a proxy.
    EXPECT_FALSE(kept(k.ConnInContext(k.Proxy("socks"), "origin.test", 1)));
    EXPECT_FALSE(kept(k.ConnInContext(k.Proxy("http"), "origin.test", 1)));
    // A host the proxy settings leave out of the same context, and an entry with no kind (the direct line).
    EXPECT_TRUE(kept(k.ConnInContext(nullptr, "intranet.test", 1)));
    EXPECT_TRUE(kept(k.ConnInContext(nullptr, "origin.test", 2)));
    // A proxy in a context the session declared no road for.
    EXPECT_TRUE(kept(k.ConnInContext(k.Proxy("socks"), "origin.test", 9)));
  }
  {
    // The engine off: nothing declared.
    PrefGuard roads("network.trr.stealth.roads", ""_ns);
    EXPECT_TRUE(kept(k.ConnInContext(k.Proxy("socks"), "origin.test", 1)));
    EXPECT_TRUE(kept(k.ConnInContext(nullptr, "origin.test", 1)));
  }
  {
    // A malformed registry counts as a proxy for every context.
    PrefGuard roads("network.trr.stealth.roads", "0=garbage"_ns);
    EXPECT_FALSE(kept(k.ConnInContext(k.Proxy("http"), "origin.test", 0)));
    EXPECT_TRUE(kept(k.ConnInContext(nullptr, "origin.test", 0)));
  }
}
