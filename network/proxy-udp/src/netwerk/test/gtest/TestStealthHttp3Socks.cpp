/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp)
//
// HTTP/3 through a SOCKS5 proxy: each function is the truth table of the Mozilla statement it wraps, with the SOCKS5 term added
// (StealthHttp3Socks.h). The control of every case is the same call with a proxy that is not SOCKS5 (HTTP, SOCKS4) or with no proxy at
// all, where the answer is Mozilla's own. The proxy infos come from the proxy service, as the session's filter makes them: a SOCKS5 proxy
// of a road whose UDP is whole has nsIProxyInfo::CARRIES_COHERENT_UDP ("Whole"), one of a road with no UDP has no flag ("NoUdp"), and HTTP/3
// goes behind the first only (StealthRoadCarriesHttp3); for DoH the same predicate answers in the two hooks of the TRR service.

#include "gtest/gtest.h"

#include "StealthHttp3Socks.h"
#include "mozilla/OriginAttributes.h"
#include "nsComponentManagerUtils.h"
#include "nsContentUtils.h"
#include "nsHttpConnectionInfo.h"
#include "nsIProtocolProxyService.h"
#include "nsIUDPSocket.h"
#include "nsNetCID.h"
#include "nsProxyInfo.h"
#include "nsServiceManagerUtils.h"
#include "nsSOCKSUDPIOLayer.h"
#include "nsTArray.h"
#include "prio.h"
#include "StealthPcUdpProxy.h"

namespace mozilla::net {
namespace {

const uint32_t kWhole = nsIProxyInfo::CARRIES_COHERENT_UDP;

// Holds what a test makes for as long as the test runs, so that the functions are given plain pointers.
struct Kit {
  nsTArray<RefPtr<nsProxyInfo>> mProxies;
  nsTArray<RefPtr<nsHttpConnectionInfo>> mConnections;

  nsProxyInfo* Proxy(const char* aType, uint32_t aFlags = 0) {
    nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    if (!ps) {
      return nullptr;
    }
    nsCOMPtr<nsIProxyInfo> info;
    nsresult rv = ps->NewProxyInfoWithAuth(nsDependentCString(aType), "gw.test"_ns, 1080, ""_ns, ""_ns, ""_ns, ""_ns, aFlags,
                                           UINT32_MAX, nullptr, getter_AddRefs(info));
    if (NS_FAILED(rv) || !info) {
      return nullptr;
    }
    mProxies.AppendElement(static_cast<nsProxyInfo*>(info.get()));
    return mProxies.LastElement();
  }

  nsHttpConnectionInfo* Conn(nsProxyInfo* aProxy, bool aHttp3) {
    mConnections.AppendElement(
        new nsHttpConnectionInfo("origin.test"_ns, 443, ""_ns, ""_ns, aProxy, OriginAttributes(), true, aHttp3));
    return mConnections.LastElement();
  }
};

TEST(StealthNsProxyInfoKinds, IsSOCKS5IsTrueForSocksAndSocks5Only)
{
  Kit k;
  EXPECT_TRUE(StealthIsSocks5(k.Proxy("socks")));
  nsProxyInfo* socks5 = k.Proxy("socks5");  // the same proxy said out loud; the service may not know the word
  if (socks5) {
    EXPECT_TRUE(StealthIsSocks5(socks5));
  }
  // The controls: the other kinds of proxy.
  EXPECT_FALSE(StealthIsSocks5(k.Proxy("socks4")));
  EXPECT_FALSE(StealthIsSocks5(k.Proxy("http")));
  EXPECT_FALSE(StealthIsSocks5(k.Proxy("https")));
}

TEST(StealthHttp3Socks, RoadCarriesHttp3OnlyWhenTheSocks5ProxyCarriesCoherentUdp)
{
  Kit k;
  EXPECT_TRUE(StealthRoadCarriesHttp3(k.Proxy("socks", kWhole), false));
  EXPECT_FALSE(StealthRoadCarriesHttp3(k.Proxy("socks"), false)) << "a road with no UDP does not carry HTTP/3";
  EXPECT_FALSE(StealthRoadCarriesHttp3(k.Proxy("socks"), true)) << "Mozilla's answer does not turn it back on behind SOCKS5";
  // The controls: whatever is not a SOCKS5 proxy keeps Mozilla's answer, flag or not.
  EXPECT_TRUE(StealthRoadCarriesHttp3(nullptr, true));
  EXPECT_FALSE(StealthRoadCarriesHttp3(nullptr, false));
  EXPECT_TRUE(StealthRoadCarriesHttp3(k.Proxy("http"), true));
  EXPECT_FALSE(StealthRoadCarriesHttp3(k.Proxy("http", kWhole), false));
  EXPECT_FALSE(StealthRoadCarriesHttp3(k.Proxy("socks4", kWhole), false));
}

// TRRServiceBase::CreateConnInfoHelper holds an nsIProxyInfo*: the entry gives, for every proxy info, the answer of the predicate with
// Mozilla's own expression (`pi ? pi->IsDirect() : true`).
TEST(StealthHttp3Socks, RoadCarriesHttp3OfTheNsIProxyInfo)
{
  Kit k;
  auto of = [](nsProxyInfo* aPi) { return StealthRoadCarriesHttp3Of(static_cast<nsIProxyInfo*>(aPi), aPi ? aPi->IsDirect() : true); };
  auto predicate = [](nsProxyInfo* aPi) { return StealthRoadCarriesHttp3(aPi, aPi ? aPi->IsDirect() : true); };
  nsProxyInfo* whole = k.Proxy("socks", kWhole);
  nsProxyInfo* noUdp = k.Proxy("socks");
  nsProxyInfo* direct = k.Proxy("direct");
  nsProxyInfo* http = k.Proxy("http");
  EXPECT_TRUE(of(whole));
  EXPECT_FALSE(of(noUdp)) << "a road with no UDP does not carry HTTP/3";
  // The controls: Mozilla's own answer for a direct proxy, no proxy info and an HTTP proxy.
  EXPECT_TRUE(of(direct));
  EXPECT_TRUE(of(nullptr));
  EXPECT_FALSE(of(http));
  for (nsProxyInfo* pi : {whole, noUdp, direct, http, static_cast<nsProxyInfo*>(nullptr)}) {
    EXPECT_EQ(of(pi), predicate(pi));
  }
}

// TRRServiceChannel::SetupTransaction sets NS_HTTP_DISALLOW_HTTP3 for a connection info "behind a proxy that is not direct": with the
// statement's own `useNonDirectProxy` as Mozilla's answer, the DoH channel is blocked behind a SOCKS5 proxy with no UDP and not behind
// one that carries it. TRRServiceBase::CreateConnInfoHelper reads the same predicate (TestStealthConnectTarget.cpp).
TEST(StealthHttp3Socks, TheDoHChannelIsNotBlockedFromHttp3BehindARoadThatCarriesIt)
{
  Kit k;
  auto blocked = [](nsProxyInfo* aPi) { return StealthRoadBlocksHttp3(aPi, aPi ? !aPi->IsDirect() : false); };
  EXPECT_FALSE(blocked(k.Proxy("socks", kWhole)));
  EXPECT_TRUE(blocked(k.Proxy("socks"))) << "no UDP on the road: HTTP/3 is not allowed";
  // The controls: Mozilla's own answer for every other proxy.
  EXPECT_FALSE(blocked(nullptr));
  EXPECT_FALSE(blocked(k.Proxy("direct")));
  EXPECT_TRUE(blocked(k.Proxy("http")));
  EXPECT_TRUE(blocked(k.Proxy("socks4", kWhole)));
}

TEST(StealthHttp3Socks, ProxyAllowsHttp3)
{
  Kit k;
  EXPECT_TRUE(StealthProxyAllowsHttp3(k.Proxy("socks", kWhole), false));
  EXPECT_FALSE(StealthProxyAllowsHttp3(k.Proxy("socks"), false)) << "a road with no UDP: the h3 alt-svc is ignored";
  // Mozilla's own answer (direct, an HTTP/3 proxy, no proxy info) is never turned off.
  EXPECT_TRUE(StealthProxyAllowsHttp3(k.Proxy("http"), true));
  EXPECT_TRUE(StealthProxyAllowsHttp3(nullptr, true));
  // The controls: any other proxy with Mozilla's answer false.
  EXPECT_FALSE(StealthProxyAllowsHttp3(k.Proxy("socks4"), false));
  EXPECT_FALSE(StealthProxyAllowsHttp3(k.Proxy("http"), false));
  EXPECT_FALSE(StealthProxyAllowsHttp3(nullptr, false));
}

TEST(StealthHttp3Socks, Http3ThroughSocks5)
{
  Kit k;
  EXPECT_TRUE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("socks", kWhole), true), false));
  EXPECT_FALSE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("socks"), true), false)) << "a road with no UDP";
  // HTTP/3 only: an HTTP/2 connection through the same proxy is not HTTP/3.
  EXPECT_FALSE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("socks", kWhole), false), false));
  EXPECT_FALSE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("http"), true), false));
  EXPECT_FALSE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("socks4"), true), false));
  // Mozilla's answer (an HTTP/3 proxy connection) stays.
  EXPECT_TRUE(StealthHttp3ThroughSocks5(k.Conn(k.Proxy("http"), false), true));
}

TEST(StealthHttp3Socks, SocksResolvesHost)
{
  Kit k;
  EXPECT_TRUE(StealthSocksResolvesHost(false, true));
  // An HTTP/3 connection through SOCKS5 resolves the name itself: the proxy does not.
  EXPECT_FALSE(StealthSocksResolvesHost(true, true));
  EXPECT_FALSE(StealthSocksResolvesHost(false, false));
  EXPECT_FALSE(StealthSocksResolvesHost(true, false));
}

TEST(StealthHttp3Socks, UseNsprForSocksUdp)
{
  Kit k;
  EXPECT_TRUE(StealthUseNsprForSocksUdp(k.Conn(k.Proxy("socks", kWhole), true), false));
  EXPECT_FALSE(StealthUseNsprForSocksUdp(k.Conn(k.Proxy("socks"), true), false)) << "a road with no UDP";
  EXPECT_TRUE(StealthUseNsprForSocksUdp(k.Conn(nullptr, true), true)) << "the pref or the tunnel";
  EXPECT_FALSE(StealthUseNsprForSocksUdp(k.Conn(k.Proxy("http"), true), false));
  EXPECT_FALSE(StealthUseNsprForSocksUdp(k.Conn(nullptr, true), false));
}

TEST(StealthHttp3Socks, SocksProxyIsHttp3Capable)
{
  Kit k;
  nsProxyInfo* socks = k.Proxy("socks", kWhole);
  nsProxyInfo* http = k.Proxy("http");
  EXPECT_TRUE(StealthSocksProxyIsHttp3Capable(socks, false));
  EXPECT_FALSE(StealthSocksProxyIsHttp3Capable(k.Proxy("socks"), false)) << "a road with no UDP";
  EXPECT_TRUE(StealthSocksProxyIsHttp3Capable(http, true)) << "an HTTP/3 proxy (Mozilla's answer)";
  EXPECT_FALSE(StealthSocksProxyIsHttp3Capable(http, false));
  EXPECT_FALSE(StealthSocksProxyIsHttp3Capable(nullptr, false));
}

// The socket takes the proxy only before it is opened: SetSocksProxy of an opened socket fails, and the function says so.
TEST(StealthHttp3Socks, SocksProxyOfUdpSocketFailed)
{
  Kit k;
  nsCOMPtr<nsIUDPSocket> opened = do_CreateInstance("@mozilla.org/network/udp-socket;1");
  ASSERT_TRUE(opened);
  ASSERT_TRUE(NS_SUCCEEDED(opened->Init(0, true, nsContentUtils::GetSystemPrincipal(), true, 1)));
  nsHttpConnectionInfo* socks = k.Conn(k.Proxy("socks", kWhole), true);
  nsHttpConnectionInfo* noUdp = k.Conn(k.Proxy("socks"), true);
  nsHttpConnectionInfo* http = k.Conn(k.Proxy("http"), true);
  EXPECT_TRUE(StealthSocksProxyOfUdpSocketFailed(socks, opened, false)) << "an opened socket refuses its proxy";
  // The controls: inside a tunnel, through a proxy that is not SOCKS5, with no proxy, nothing is asked of the socket.
  EXPECT_FALSE(StealthSocksProxyOfUdpSocketFailed(socks, opened, true));
  EXPECT_FALSE(StealthSocksProxyOfUdpSocketFailed(http, opened, false));
  EXPECT_FALSE(StealthSocksProxyOfUdpSocketFailed(k.Conn(nullptr, true), opened, false));
  // And a socket not opened yet takes it.
  nsCOMPtr<nsIUDPSocket> fresh = do_CreateInstance("@mozilla.org/network/udp-socket;1");
  ASSERT_TRUE(fresh);
  EXPECT_FALSE(StealthSocksProxyOfUdpSocketFailed(socks, fresh, false));
  // A connection behind a road with no UDP is not HTTP/3 and never gets here; if it did it must not leave direct: it fails, fresh socket or not.
  EXPECT_TRUE(StealthSocksProxyOfUdpSocketFailed(noUdp, fresh, false));
  opened->Close();
  fresh->Close();
}

// The layer of an HTTP/3 socket (nsUDPSocket::InitWithAddress): a socket with no proxy is left plain; one whose layer cannot be pushed is
// reported failed (the caller closes it); one with the layer gives no OS handle. A bound socket is the one that is born.
TEST(StealthSocksUdpLayer, ASocketWithNoProxyIsLeftPlainAndALayerThatCannotBePushedFailsTheSocket)
{
  Kit k;
  PRFileDesc* plain = PR_NewUDPSocket();
  ASSERT_TRUE(plain);
  EXPECT_FALSE(StealthSocksUdpLayerFailed(plain, nullptr)) << "no proxy: nothing is done";
  EXPECT_FALSE(StealthSocksUdpHasNoHandle(plain)) << "a plain socket has an OS handle";
  StealthSocksUdpBorn(plain);  // a socket with no layer: nothing happens
  PR_Close(plain);

  PRFileDesc* refused = PR_NewUDPSocket();
  ASSERT_TRUE(refused);
  nsSOCKSUDPIOLayerFailNextPushForTests(true);
  EXPECT_TRUE(StealthSocksUdpLayerFailed(refused, k.Proxy("socks"))) << "a layer that cannot be pushed fails the socket";
  nsSOCKSUDPIOLayerFailNextPushForTests(false);
  EXPECT_FALSE(StealthSocksUdpHasNoHandle(refused)) << "the refused socket got no layer";
  PR_Close(refused);

  PRFileDesc* layered = PR_NewUDPSocket();
  ASSERT_TRUE(layered);
  EXPECT_FALSE(StealthSocksUdpLayerFailed(layered, k.Proxy("socks")));
  EXPECT_TRUE(StealthSocksUdpHasNoHandle(layered)) << "what writes on the OS handle would go direct";
  PR_Close(layered);
}

}  // namespace
}  // namespace mozilla::net
