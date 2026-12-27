/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(fingerprint/webrtc/declared-network)
//
// The IPv6 host address of a PeerConnection is the IPv6 address of its exit that the road of its context carries (the token
// v6:<address> of network.trr.stealth.roads, born once in the core's measurement of the exit), never declared by the launch and
// never drawn (StealthExitReflex.cpp): the declaration has a placeholder for it (the unspecified address), and the context that
// gathers puts the address of its road in its place, before nICEr's filter judges the list. Everything here is asserted on the real
// functions of a real NrIceCtx (nr_ice_set_local_addresses, the function the guard is the first statement of), with the proxy of
// the PeerConnection made as the PeerConnection makes it (StealthTestProxyKit):
//
//   the pool         the key of the pool of a SOCKS5 relay tells relays apart by host, port, user and password;
//   the host address the host IPv6 address of the list is the address of the road of the context of the PeerConnection, and the
//                    filter judges that address;
//   the road         whether the list has an IPv6 host address is a fact of the road of the context of the PeerConnection, not of
//                    the launch's list: a road with IPv6 gives the list the address it carries when the launch declared none, a
//                    road without IPv6 takes it away when the launch declared one, a context with no road of its own follows the
//                    launch for the family and the entry "*" for the address, and a family with no address gives none;
//   no UDP           an exit that carries no UDP has the same host IPv6 address as one that does.

#include "gtest/gtest.h"

#include <string.h>

#include <memory>
#include <string>
#include <utility>
#include <vector>

// nICEr is C++: its headers are not wrapped in extern "C".
// clang-format off
#include "nr_stealth_nicer_config.h"
#include <csi_platform.h>
#include "nr_api.h"
#include "registry.h"
#include "transport_addr.h"
#include "local_addr.h"
#include "nr_socket.h"
#include "ice_ctx.h"
#include "nr_stealth_addrs.h"
// clang-format on

#include "StealthExitFamily.h"
#include "StealthPcUdpProxy.h"
#include "StealthTestProxyKit.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "nr_socket_proxy_config.h"
#include "nr_stealth_network.h"
#include "nricectx.h"
#include "nsSOCKSUDPIOLayer.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "nss.h"

namespace mozilla {
namespace {

const char kDual[] = "v4=192.168.1.23;v6=1";
const char kV4Only[] = "v4=192.168.1.23;v6=0";
const char kV4[] = "192.168.1.23";
const char kExitV6[] = "2a01:e0a:1f2:3450:1c5a:3790:e24b:8d1";
const char kOtherV6[] = "2606:4700:4700::1111";
const char kLinkLocalV6[] = "fe80::1";

nr_transport_addr UdpAddr(const char* aIp, uint16_t aPort) {
  nr_transport_addr a;
  EXPECT_EQ(0, nr_str_port_to_transport_addr(aIp, nullptr, aPort, IPPROTO_UDP, &a));
  return a;
}

std::string IpOf(const nr_transport_addr& aAddr) {
  char ip[64];
  EXPECT_EQ(0, nr_transport_addr_get_addrstring(&aAddr, ip, sizeof(ip)));
  return ip;
}

// An NrIceCtx made as the browser makes one, and closed at the end of the scope.
struct IceCtx {
  RefPtr<NrIceCtx> mCtx;

  explicit IceCtx(const char* aName) {
    if (!NSS_IsInitialized()) {
      NSS_NoDB_Init(nullptr);
    }
    NrIceCtx::InitializeGlobals(NrIceCtx::GlobalConfig());
    mCtx = NrIceCtx::Create(aName);
  }
  ~IceCtx() {
    if (mCtx) {
      mCtx->Destroy();
    }
  }
  explicit operator bool() const { return !!mCtx; }
};

// A pref put back as it was.
struct PrefSaved {
  const char* mName;
  nsCString mOld;
  bool mHad;
  explicit PrefSaved(const char* aName) : mName(aName), mHad(NS_SUCCEEDED(Preferences::GetCString(aName, mOld))) {}
  ~PrefSaved() {
    if (mHad) {
      Preferences::SetCString(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }
};

// Whether the browser context of the PeerConnection (the default one, id 0) has IPv6 on its exit, and which address: a context with
// a proxy of its own (an entry of network.trr.stealth.roads) has IPv6 when its entry has the token v6:<address>, and that address is
// the one of its exit (netwerk/base/StealthExitFamily.h).
class ContextWithOrWithoutIPv6 {
 public:
  explicit ContextWithOrWithoutIPv6(bool aHasIPv6, const char* aAddress = kExitV6) {
    nsAutoCString roads("0=socks5,name,address,v4");
    if (aHasIPv6) {
      roads.AppendLiteral(",v6:");
      roads.Append(aAddress);
    }
    EXPECT_EQ(NS_OK, Preferences::SetCString("network.trr.stealth.roads", roads));
  }

 private:
  PrefSaved mRoads{"network.trr.stealth.roads"};
};

// A browser context with no proxy of its own (no entry of its id in network.trr.stealth.roads): its IPv6 family is the launch's
// fact, and its address the one of the entry "*", the road of the browser, when that has one.
class ContextWithNoRoadOfItsOwn {
 public:
  explicit ContextWithNoRoadOfItsOwn(const char* aBrowserAddress = nullptr) {
    nsAutoCString roads("*=socks5,name,address,v4");
    if (aBrowserAddress) {
      roads.AppendLiteral(",v6:");
      roads.Append(aBrowserAddress);
    }
    EXPECT_EQ(NS_OK, Preferences::SetCString("network.trr.stealth.roads", roads));
  }

 private:
  PrefSaved mRoads{"network.trr.stealth.roads"};
};

// The proxy config a PeerConnection of the system principal has, given to the context as MediaTransportImplNicer::SetProxyConfig does.
bool GiveTheProxyConfig(NrIceCtx* aIce) {
  std::shared_ptr<NrSocketProxyConfig> config = stealthtest::MakeConfigAfterTheLookup();
  if (!config) {
    ADD_FAILURE() << "no proxy config: the lookup of the proxy did not answer";
    return false;
  }
  return NS_SUCCEEDED(aIce->SetProxyConfig(std::move(*config)));
}

struct Gathered {
  int mStatus = -1;
  std::vector<std::string> mV4;
  std::vector<std::string> mV6;
  bool mV6Temporary = false;
  bool mAnyUnspecified = false;
};

// What nr_ice_set_local_addresses leaves as the local addresses of the context, for the declaration aDecl (parsed as the parent does).
Gathered Gather(NrIceCtx* aIce, const char* aDecl) {
  Gathered out;
  nr_ice_ctx* ctx = aIce->ctx();
  nr_local_addr declared[4];
  memset(declared, 0, sizeof(declared));
  int count = 0;
  EXPECT_EQ(0, nr_stealth_parse_network(aDecl, declared, 4, &count));
  out.mStatus = nr_ice_set_local_addresses(ctx, declared, count);
  for (int i = 0; i < ctx->local_addr_ct; ++i) {
    const nr_local_addr& addr = ctx->local_addrs[i];
    out.mAnyUnspecified = out.mAnyUnspecified || nr_stealth_addr_is_wildcard_ip(&addr.addr);
    if (addr.addr.ip_version == NR_IPV4) {
      out.mV4.push_back(IpOf(addr.addr));
    } else {
      out.mV6.push_back(IpOf(addr.addr));
      out.mV6Temporary = out.mV6Temporary || (addr.flags & NR_ADDR_FLAG_TEMPORARY);
    }
  }
  return out;
}

}  // namespace

TEST(StealthExitReflex, TheKeyOfAPoolTellsRelaysApartByHostPortUserAndPassword)
{
  net::PcUdpSocks5Info a;
  a.mHost = "203.0.113.5"_ns;
  a.mPort = 1080;
  a.mUser = "user"_ns;
  a.mPass = "pass"_ns;
  const nsCString key = a.ToString();
  EXPECT_FALSE(key.IsEmpty());
  EXPECT_EQ(key, a.ToString());
  // Two relays share a pool exactly when they share: host, port, user and password (SocksUdpPool's key).
  net::PcUdpSocks5Info other = a;
  other.mHost = "203.0.113.6"_ns;
  EXPECT_NE(key, other.ToString());
  other = a;
  other.mPort = 1081;
  EXPECT_NE(key, other.ToString());
  other = a;
  other.mUser = "other"_ns;
  EXPECT_NE(key, other.ToString());
  other = a;
  other.mPass = "other"_ns;
  EXPECT_NE(key, other.ToString());
  // The fields cannot be told apart by moving a character between them.
  net::PcUdpSocks5Info x, y;
  x.mHost = "h"_ns;
  x.mUser = "ab"_ns;
  x.mPass = "c"_ns;
  y.mHost = "h"_ns;
  y.mUser = "a"_ns;
  y.mPass = "bc"_ns;
  EXPECT_NE(x.ToString(), y.ToString());
}

TEST(StealthExitReflex, TheHostIPv6AddressIsTheOneTheRoadOfTheContextCarries)
{
  ContextWithOrWithoutIPv6 context(true);
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-direct");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));

  Gathered got = Gather(ice.mCtx.get(), kDual);
  EXPECT_EQ(0, got.mStatus);
  EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4);
  EXPECT_EQ(std::vector<std::string>{kExitV6}, got.mV6) << "the host IPv6 address is not the address the road carries";
  EXPECT_TRUE(got.mV6Temporary) << "the host IPv6 address of a retail Windows PC is a temporary one";
  EXPECT_FALSE(got.mAnyUnspecified) << "the placeholder reached the list";

  // The next road the context has is the next connection's host address.
  {
    ContextWithOrWithoutIPv6 next(true, kOtherV6);
    EXPECT_EQ(std::vector<std::string>{kOtherV6}, Gather(ice.mCtx.get(), kDual).mV6);
  }

  // Control: a context whose road has no IPv6 never gets one, whatever the declaration says.
  ContextWithOrWithoutIPv6 without(false);
  for (const char* decl : {kDual, kV4Only}) {
    Gathered v4Only = Gather(ice.mCtx.get(), decl);
    EXPECT_EQ(0, v4Only.mStatus) << decl;
    EXPECT_TRUE(v4Only.mV6.empty()) << decl;
    EXPECT_EQ(std::vector<std::string>{kV4}, v4Only.mV4) << decl;
  }
}

TEST(StealthExitReflex, AContextWhoseRoadHasIPv6HasTheHostIPv6AddressOfItsExitWhateverTheLaunchDeclared)
{
  ContextWithOrWithoutIPv6 context(true);
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-road-v6");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));

  // The launch declared no IPv6 and the road of the context has it: the list has the address of the exit, as with a launch that has it.
  Gathered got = Gather(ice.mCtx.get(), kV4Only);
  EXPECT_EQ(0, got.mStatus);
  EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4);
  EXPECT_EQ(std::vector<std::string>{kExitV6}, got.mV6) << "the road has IPv6 and the list has no IPv6 host address";
  EXPECT_TRUE(got.mV6Temporary) << "the host IPv6 address of a retail Windows PC is a temporary one";
  EXPECT_FALSE(got.mAnyUnspecified);

  // The list the launch declared with IPv6 gives the same set: one fact, whichever list the context started from.
  Gathered declared = Gather(ice.mCtx.get(), kDual);
  EXPECT_EQ(got.mV4, declared.mV4);
  EXPECT_EQ(got.mV6, declared.mV6);
  EXPECT_EQ(got.mV6Temporary, declared.mV6Temporary);
}

TEST(StealthExitReflex, AContextWithNoRoadOfItsOwnHasTheIPv6FamilyOfTheLaunchAndTheAddressOfTheRoadOfTheBrowser)
{
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-no-road");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));

  // The family is the launch's, which the environment of this process holds once; the list the launch declares is the same one
  // (the parser's own answer), so the two lists below are one with the launch's fact and one against it. The address is the one of
  // the entry "*", the road of the browser.
  const bool launchHasIPv6 = net::StealthLaunchExitHasIPv6();
  {
    ContextWithNoRoadOfItsOwn context(kExitV6);
    const std::vector<std::string> expected = launchHasIPv6 ? std::vector<std::string>{kExitV6} : std::vector<std::string>{};
    for (const char* decl : {kDual, kV4Only}) {
      Gathered got = Gather(ice.mCtx.get(), decl);
      EXPECT_EQ(0, got.mStatus) << decl;
      EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4) << decl;
      EXPECT_EQ(expected, got.mV6) << decl << ": the context has no road of its own and its IPv6 host addresses are not those of the launch"
                                   << " (IPv6 of the launch: " << launchHasIPv6 << ")";
      EXPECT_FALSE(got.mAnyUnspecified) << decl;
    }
  }
  {
    // Control: the road of the browser has no address (its exit has no IPv6, or the core could not measure one): an address is never
    // made up, whatever the launch says, and the connection gathers on IPv4 alone.
    ContextWithNoRoadOfItsOwn context;
    for (const char* decl : {kDual, kV4Only}) {
      Gathered got = Gather(ice.mCtx.get(), decl);
      EXPECT_EQ(0, got.mStatus) << decl;
      EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4) << decl;
      EXPECT_TRUE(got.mV6.empty()) << decl << ": an IPv6 host address was made up for a road that carries none";
      EXPECT_FALSE(got.mAnyUnspecified) << decl;
    }
  }
}

TEST(StealthExitReflex, AnAddressTheFilterOfMozillaDropsLeavesTheConnectionIPv4OnlyAndTheGuardEnds)
{
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-road-filtered");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));

  // The address of the road the filter of Mozilla drops: the list that came out has no IPv6 and the guard ended too. A guard that
  // called nr_ice_set_local_addresses on such a list again would never end.
  {
    ContextWithOrWithoutIPv6 context(true, kLinkLocalV6);
    for (const char* decl : {kDual, kV4Only}) {
      Gathered got = Gather(ice.mCtx.get(), decl);
      EXPECT_EQ(0, got.mStatus) << decl;
      EXPECT_TRUE(got.mV6.empty()) << decl;
      EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4) << decl;
    }
  }

  // The sign of the guard's own call does not outlive that call: the next gathering, on a road with a global address, has it.
  ContextWithOrWithoutIPv6 context(true);
  for (const char* decl : {kDual, kV4Only}) {
    EXPECT_EQ(std::vector<std::string>{kExitV6}, Gather(ice.mCtx.get(), decl).mV6) << decl;
  }
}

// The exit of the PeerConnection carries no UDP (the proxy is an HTTP one): the road has IPv6 and its address, and the list the
// guard gives nICEr has the IPv6 host entry with that address, after the IPv4 one.
TEST(StealthExitReflex, AnExitThatCarriesNoUDPHasTheHostIPv6AddressItsRoadCarries)
{
  PrefSaved roadsSaved("network.trr.stealth.roads");
  ASSERT_EQ(NS_OK, Preferences::SetCString("network.trr.stealth.roads", "0=socks5,name,address,v4,v6:2001:db8::1"_ns));
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::HttpWithoutUdp);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-blocked");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));
  EXPECT_EQ(net::PcUdpProxy::Kind::Blocked, ice.mCtx->GetProxyConfig()->UdpProxy()->GetKind());

  for (const char* decl : {kDual, kV4Only}) {
    Gathered got = Gather(ice.mCtx.get(), decl);
    EXPECT_EQ(0, got.mStatus) << decl;
    EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4) << decl;
    EXPECT_EQ(std::vector<std::string>{"2001:db8::1"}, got.mV6) << decl << ": the connection has no IPv6 host address of its road";
    EXPECT_FALSE(got.mAnyUnspecified) << decl;
  }
  // Control: the same exit and the same context, once the road has no IPv6, has no IPv6 host address.
  ASSERT_EQ(NS_OK, Preferences::SetCString("network.trr.stealth.roads", "0=socks5,name,address,v4"_ns));
  for (const char* decl : {kDual, kV4Only}) {
    EXPECT_TRUE(Gather(ice.mCtx.get(), decl).mV6.empty()) << decl;
  }
}

TEST(StealthExitReflex, AContextWithoutIPv6HasNoIPv6HostAddress)
{
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-context");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));
  {
    // The exit of this context has no IPv6 (its proxy gives none).
    ContextWithOrWithoutIPv6 without(false);
    Gathered got = Gather(ice.mCtx.get(), kDual);
    EXPECT_EQ(0, got.mStatus);
    EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4);
    EXPECT_TRUE(got.mV6.empty()) << "a context whose exit has no IPv6 has an IPv6 host address";
    EXPECT_FALSE(got.mAnyUnspecified);
  }
  {
    // Control: the same context on an exit that has IPv6 has the address of its road.
    ContextWithOrWithoutIPv6 with(true);
    EXPECT_EQ(std::vector<std::string>{kExitV6}, Gather(ice.mCtx.get(), kDual).mV6);
  }
}

TEST(StealthExitReflex, ARelayedConnectionTakesTheAddressOfItsRoad)
{
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::Socks5CarryingUdp, 1080);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-relay");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));
  ASSERT_EQ(net::PcUdpProxy::Kind::Socks5, ice.mCtx->GetProxyConfig()->UdpProxy()->GetKind());
  {
    ContextWithOrWithoutIPv6 context(true);
    Gathered got = Gather(ice.mCtx.get(), kDual);
    EXPECT_EQ(0, got.mStatus);
    EXPECT_EQ(std::vector<std::string>{kExitV6}, got.mV6) << "a relayed connection took an address the road does not carry";
    EXPECT_TRUE(got.mV6Temporary);
    EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4);
  }

  // Control: a road with no IPv6 has none.
  ContextWithOrWithoutIPv6 without(false);
  Gathered none = Gather(ice.mCtx.get(), kDual);
  EXPECT_EQ(0, none.mStatus);
  EXPECT_TRUE(none.mV6.empty()) << "a relayed connection has an IPv6 host address on a road with none";
  EXPECT_EQ(std::vector<std::string>{kV4}, none.mV4);
}

TEST(StealthExitReflex, TheFilterOfMozillaJudgesTheTrueAddress)
{
  // The substitution comes before nICEr's filter: an address that the filter drops (link-local) is dropped, where the
  // placeholder (the unspecified address) would have passed it and been replaced after.
  stealthtest::SessionProxyScope scope(stealthtest::ProxyOfTheSession::None);
  ASSERT_TRUE(scope.Ok());
  IceCtx ice("stealth-exit-filter");
  ASSERT_TRUE(ice);
  ASSERT_TRUE(GiveTheProxyConfig(ice.mCtx.get()));
  {
    ContextWithOrWithoutIPv6 context(true, kLinkLocalV6);
    Gathered got = Gather(ice.mCtx.get(), kDual);
    EXPECT_EQ(0, got.mStatus);
    EXPECT_TRUE(got.mV6.empty()) << "the filter did not judge the address of the exit";
    EXPECT_EQ(std::vector<std::string>{kV4}, got.mV4);
  }

  // Control: a global address passes the same filter.
  ContextWithOrWithoutIPv6 context(true);
  EXPECT_EQ(std::vector<std::string>{kExitV6}, Gather(ice.mCtx.get(), kDual).mV6);
}

}  // namespace mozilla
