/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The tunnel (CONNECT) of an HTTP or HTTPS proxy goes to the address the browser resolved, and everything that names the origin stays
// the name (StealthConnectTarget.h). What is run here is the real request writer of HTTP/1.1 (nsHttpConnection::MakeConnectString,
// the function the hook of the CONNECT line sits in) on a connection info that carries the resolved literal, read back as the proxy
// reads it; the control of every case is the same call without the literal, where the line is the name, as in Firefox. The HTTP/2
// tunnel writes the same host from the same function (StealthConnectHostOf) and is checked by its source in
// juggler/tests/the_connect_of_a_proxied_tunnel_names_the_address_the_browser_resolved.test.mjs. The lookup runs on the real DNS
// service, with network.dns.forceResolve standing for the DoH answer. The RFC1918 ban of the speculative
// connection judges the site, never the proxy (StealthConnectSiteHost, StealthConnectDisablesRfc1918, StealthConnectLiteralIsRefused and
// the guard that calls it): run here on connection infos and a speculative transaction made with no network.

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <initializer_list>
#include <type_traits>

#include "gtest/gtest.h"
#include "mozilla/Atomics.h"

#include "AlternateServices.h"
#include "HttpTrafficAnalyzer.h"
#include "NullHttpTransaction.h"
#include "SpeculativeTransaction.h"
#include "StealthConnectTarget.h"
#include "StealthConnectTestKit.h"
#include "StealthExitFamily.h"
#include "StealthRoute.h"
#include "StealthTunnelSpeculation.h"
#include "TRRService.h"
#include "TRRServiceBase.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/Maybe.h"
#include "mozilla/Monitor.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/StoragePrincipalHelper.h"
#include "mozilla/gtest/MozAssertions.h"
#include "mozilla/net/ClassOfService.h"
#include "mozilla/net/DNSPacket.h"
#include "mozilla/net/DashboardTypes.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsComponentManagerUtils.h"
#include "nsContentUtils.h"
#include "nsDNSPrefetch.h"
#include "nsHttp.h"
#include "nsHttpConnection.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpConnectionMgr.h"
#include "nsHttpHandler.h"
#include "nsHttpRequestHead.h"
#include "nsHttpTransaction.h"
#include "nsICancelable.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsIDNSService.h"
#include "nsIHttpChannelInternal.h"
#include "nsILoadInfo.h"
#include "nsINativeDNSResolverOverride.h"
#include "nsIProtocolHandler.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsIProxiedChannel.h"
#include "nsIProxiedProtocolHandler.h"
#include "nsIRequest.h"
#include "nsIThread.h"
#include "nsIStreamListener.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsProxyInfo.h"
#include "nsReadableUtils.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "nsWeakReference.h"
#include "prinrval.h"
#include "prio.h"
#include "prnetdb.h"

using namespace mozilla;
using namespace mozilla::net;
using namespace stealth_connect_test;

namespace {

// The CONNECT request of the tunnel of aCi, as nsHttpConnection::MakeConnectString writes it for the proxy.
struct ConnectRequest {
  nsCString mLine;  // the request line, without the end of line
  nsCString mHost;  // the Host header of the CONNECT request
};

ConnectRequest ConnectOf(nsHttpConnectionInfo* aCi) {
  ConnectRequest request;
  // The HTTP handler is the one that gives the request its version and its user agent.
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && http);
  RefPtr<NullHttpTransaction> trans = new NullHttpTransaction(aCi, nullptr, 0, false);
  nsHttpRequestHead head;
  nsAutoCString text;
  rv = nsHttpConnection::MakeConnectString(trans, &head, text, false);
  EXPECT_TRUE(NS_SUCCEEDED(rv));
  int32_t end = text.Find("\r\n");
  EXPECT_NE(end, kNotFound);
  request.mLine = Substring(text, 0, end == kNotFound ? text.Length() : end);
  EXPECT_TRUE(NS_SUCCEEDED(head.GetHeader(nsHttp::Host, request.mHost)));
  return request;
}

nsIDNSService::DNSFlags Flags(std::initializer_list<nsIDNSService::DNSFlags> aFlags) {
  uint32_t all = 0;
  for (auto flag : aFlags) {
    all |= flag;
  }
  return static_cast<nsIDNSService::DNSFlags>(all);
}

// An unsigned pref set for the length of a test and given back to what it was.
class UintPrefGuard {
 public:
  UintPrefGuard(const char* aName, uint32_t aValue) : mName(aName), mHad(Preferences::HasUserValue(aName)), mOld(Preferences::GetUint(aName)) {
    EXPECT_EQ(Preferences::SetUint(aName, aValue), NS_OK);
  }
  ~UintPrefGuard() {
    if (mHad) {
      Preferences::SetUint(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  bool mHad;
  uint32_t mOld;
};

// A stand-in for a transaction: what the list holds is an ARefBase, and what is asked of it is to be answered once.
class Waiter final : public ARefBase {
 public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Waiter, override)
  int mResumed = 0;
  int mClosed = 0;
  nsresult mCloseError = NS_OK;
  nsresult mResumeResult = NS_OK;

 private:
  ~Waiter() = default;
};

// What the guard does with the answer of a lookup, with the stand-ins: the same function, the same two answers.
void FinishWith(nsHttpConnectionInfo* aCi, nsresult aStatus) {
  StealthConnectFinish(
      aCi, aStatus,
      [](ARefBase* aWaiter) {
        auto* waiter = static_cast<Waiter*>(aWaiter);
        ++waiter->mResumed;
        return waiter->mResumeResult;
      },
      [](ARefBase* aWaiter, nsresult aError) {
        auto* waiter = static_cast<Waiter*>(aWaiter);
        ++waiter->mClosed;
        waiter->mCloseError = aError;
      });
}

}  // namespace

TEST(StealthConnectTarget, OnlyANameThroughAnHttpOrHttpsProxyNeedsATarget)
{
  // The road of a connection is the registry's, not the type of its proxy: context 0 has an HTTP proxy that accepts addresses (a name is held
  // through it on every road), context 5 a SOCKS5 one that accepts addresses (nothing is held, the transport resolves).
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4;5=socks5,name,address,v4"_ns);
  Kit k;
  // A tunnel to a name through an HTTP proxy and through an HTTPS proxy.
  EXPECT_TRUE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "origin.test")));
  EXPECT_TRUE(StealthConnectNeedsTarget(k.Conn(k.Proxy("https"), "origin.test")));
  // The controls. The plain-text request through an HTTP proxy is no CONNECT: it keeps the absolute URI, the proxy resolves.
  EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "origin.test", false)));
  // SOCKS is sent the address by the socket transport already; no proxy at all connects to the host.
  EXPECT_FALSE(StealthConnectNeedsTarget(k.ConnInContext(k.Proxy("socks"), "origin.test", 5)));
  EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(nullptr, "origin.test")));
  // An origin that is an address has no name to resolve.
  EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "198.51.100.4")));
  EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "2001:db8::4")));
  // The wildcard connection info of an HTTP/2 proxy has no origin.
  EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("https"), "*")));
  EXPECT_FALSE(StealthConnectNeedsTarget(nullptr));
}

TEST(StealthConnectTarget, ALiteralIsAnIPv4OrIPv6AddressWithoutBrackets)
{
  EXPECT_TRUE(StealthConnectIsLiteral("203.0.113.7"_ns));
  EXPECT_TRUE(StealthConnectIsLiteral("2001:db8::7"_ns));
  EXPECT_TRUE(StealthConnectIsLiteral("::1"_ns));
  EXPECT_FALSE(StealthConnectIsLiteral("origin.test"_ns));
  EXPECT_FALSE(StealthConnectIsLiteral("[2001:db8::7]"_ns));
  EXPECT_FALSE(StealthConnectIsLiteral(""_ns));
}

TEST(StealthConnectTarget, TheLookupAsksWhatTheConnectionAsksOfTheHostResolver)
{
  const auto kIgnoreSocks = nsIDNSService::RESOLVE_IGNORE_SOCKS_DNS;
  // The same flags DnsAndConnectSocket::SetupDnsFlags gives the lookup of a host of the same transaction.
  EXPECT_EQ(StealthConnectDnsFlags(0, false, false), kIgnoreSocks);
  EXPECT_EQ(StealthConnectDnsFlags(NS_HTTP_REFRESH_DNS, false, false), Flags({nsIDNSService::RESOLVE_BYPASS_CACHE, kIgnoreSocks}));
  EXPECT_EQ(StealthConnectDnsFlags(NS_HTTP_DISABLE_IPV4, false, false), Flags({nsIDNSService::RESOLVE_DISABLE_IPV4, kIgnoreSocks}));
  EXPECT_EQ(StealthConnectDnsFlags(NS_HTTP_DISABLE_IPV6, false, false), Flags({nsIDNSService::RESOLVE_DISABLE_IPV6, kIgnoreSocks}));
  EXPECT_EQ(StealthConnectDnsFlags(0, false, true), Flags({nsIDNSService::RESOLVE_DISABLE_IPV6, kIgnoreSocks}));
  // Never both families off.
  EXPECT_EQ(StealthConnectDnsFlags(NS_HTTP_DISABLE_IPV4 | NS_HTTP_DISABLE_IPV6, true, true),
            Flags({nsIDNSService::RESOLVE_DISABLE_IPV4, kIgnoreSocks}));
  // The TRR mode of the transaction travels in its two bits.
  EXPECT_EQ(StealthConnectDnsFlags(NS_HTTP_TRR_FLAGS_FROM_MODE(nsIRequest::TRR_ONLY_MODE), false, false),
            Flags({nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE), kIgnoreSocks}));
}

// The control and the case in one: with no literal the CONNECT names the origin, as in Firefox; with the literal it names the
// address, and everything else of the connection info is still the name.
TEST(StealthConnectTarget, TheConnectNamesTheLiteralTheNameStaysEverywhereElse)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");

  ConnectRequest before = ConnectOf(ci);
  EXPECT_TRUE(StringBeginsWith(before.mLine, "CONNECT origin.test:443 HTTP/"_ns)) << before.mLine.get();
  EXPECT_STREQ(before.mHost.get(), "origin.test:443");

  StealthConnectSettle(ci, "203.0.113.7"_ns);
  ConnectRequest after = ConnectOf(ci);
  EXPECT_TRUE(StringBeginsWith(after.mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns)) << after.mLine.get();
  EXPECT_STREQ(after.mHost.get(), "203.0.113.7:443");

  // The name is still where the SNI, the certificate check and the Host of the request inside the tunnel read it.
  EXPECT_STREQ(ci->Origin(), "origin.test");
  EXPECT_STREQ(ci->GetOrigin().get(), "origin.test");
  EXPECT_EQ(ci->OriginPort(), 443);
}

TEST(StealthConnectTarget, AnIPv6LiteralIsBracketedInTheConnect)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, "CONNECT origin.test:443 HTTP/"_ns));

  StealthConnectSettle(ci, "2001:db8::7"_ns);
  ConnectRequest request = ConnectOf(ci);
  EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT [2001:db8::7]:443 HTTP/"_ns)) << request.mLine.get();
  EXPECT_STREQ(request.mHost.get(), "[2001:db8::7]:443");
  EXPECT_STREQ(ci->Origin(), "origin.test");
}

TEST(StealthConnectTarget, TheHostOfAConnectIsTheOriginUnlessALiteralIsSettled)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");
  const char* origin = ci->Origin();

  EXPECT_EQ(StealthConnectHostOf(ci, origin), origin) << "not asked yet";
  EXPECT_EQ(StealthConnectHostOf(nullptr, origin), origin);

  StealthConnectSettle(ci, ""_ns);
  EXPECT_EQ(StealthConnectHostOf(ci, origin), origin) << "settled with nothing: the CONNECT names the origin";

  StealthConnectSettle(ci, "203.0.113.7"_ns);
  EXPECT_STREQ(StealthConnectHostOf(ci, origin), "203.0.113.7");
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);

  // A literal that was not settled (a lookup that ended in an error) is not used.
  nsHttpConnectionInfo* failed = k.Conn(k.Proxy("http"), "other.test");
  failed->StealthConnectLiteralOf().mHost = "203.0.113.8"_ns;
  EXPECT_EQ(StealthConnectHostOf(failed, failed->Origin()), failed->Origin());
}

// The lookup, on the real DNS service. network.dns.forceResolve stands for the answer of DoH: every name resolves to it.
TEST(StealthConnectTarget, TheLookupSettlesTheAddressOfTheName)
{
  // A road that accepts addresses: the CONNECT names the address the lookup gave (a road that sends the name is the next tests').
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  PrefGuard force("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");

  bool done = false;
  nsresult status = NS_ERROR_FAILURE;
  ASSERT_EQ(StealthConnectResolve(ci, 0, [&](nsresult aStatus) {
              status = aStatus;
              done = true;
            }),
            NS_OK);
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving);
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; }));

  EXPECT_EQ(status, NS_OK);
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_STREQ(ci->StealthConnectLiteralOf().mHost.get(), "203.0.113.7");
  EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns));
  EXPECT_STREQ(ci->Origin(), "origin.test");
}

// The lookup of the origin of aCi, run to its end: the status it ends with.
static nsresult RunTheLookupOf(nsHttpConnectionInfo* aCi) {
  bool done = false;
  nsresult status = NS_ERROR_FAILURE;
  nsresult started = StealthConnectResolve(aCi, 0, [&](nsresult aStatus) {
    status = aStatus;
    done = true;
  });
  if (NS_FAILED(started)) {
    return started;
  }
  return SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; }) ? status : NS_ERROR_ABORT;
}

// doh: the CONNECT names an address of a family the exit has. The lookup asks for A and AAAA as the retail does, so the record of a
// name can hold both, and the tunnel goes to the first address, in the order of the record, of a family the exit of the context has.
// The record is the answer of the native resolver (the resolver override of the tests, which gives the addresses in the order they are
// added; network.trr.mode off makes every lookup native, also the one of a context the session proxies). Context 6 has an exit without
// IPv6 (its entry has no v6 token), context 7 has one with it.
TEST(StealthConnectTarget, TheConnectOfATunnelNamesAnAddressOfAFamilyTheExitHas)
{
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
  PrefGuard roads("network.trr.stealth.roads", "6=socks5,name,address,v4;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  UintPrefGuard trrMode("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRROFF));
  const uint32_t kContextWithoutIPv6 = 6;
  const uint32_t kContextWithIPv6 = 7;
  ASSERT_FALSE(StealthContextHasIPv6(kContextWithoutIPv6));
  ASSERT_TRUE(StealthContextHasIPv6(kContextWithIPv6));

  nsCOMPtr<nsINativeDNSResolverOverride> dnsOverride = do_GetService("@mozilla.org/network/native-dns-override;1");
  ASSERT_TRUE(dnsOverride);
  // A name with an AAAA record first and an A record after it, a name with an A record first and an AAAA record after it, and a
  // name that has only an AAAA record.
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride("six-first.family.test"_ns, "2001:db8::7"_ns));
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride("six-first.family.test"_ns, "203.0.113.7"_ns));
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride("four-first.family.test"_ns, "203.0.113.8"_ns));
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride("four-first.family.test"_ns, "2001:db8::8"_ns));
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride("six-only.family.test"_ns, "2001:db8::9"_ns));

  Kit k;
  // The exit without IPv6: the first IPv4 address, wherever it is in the record.
  nsHttpConnectionInfo* six = k.ConnInContext(k.Proxy("http"), "six-first.family.test", kContextWithoutIPv6);
  EXPECT_NS_SUCCEEDED(RunTheLookupOf(six));
  EXPECT_EQ(six->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_STREQ(six->StealthConnectLiteralOf().mHost.get(), "203.0.113.7");
  EXPECT_TRUE(StringBeginsWith(ConnectOf(six).mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns)) << ConnectOf(six).mLine.get();
  EXPECT_STREQ(six->Origin(), "six-first.family.test");

  nsHttpConnectionInfo* four = k.ConnInContext(k.Proxy("https"), "four-first.family.test", kContextWithoutIPv6);
  EXPECT_NS_SUCCEEDED(RunTheLookupOf(four));
  EXPECT_STREQ(four->StealthConnectLiteralOf().mHost.get(), "203.0.113.8");

  // A name with only an AAAA record: the connection is refused, as the retail refuses it on a host with no IPv6, and no literal is
  // settled (the CONNECT would name the origin, and the transaction is closed with the error before it is written).
  nsHttpConnectionInfo* sixOnly = k.ConnInContext(k.Proxy("http"), "six-only.family.test", kContextWithoutIPv6);
  EXPECT_EQ(RunTheLookupOf(sixOnly), NS_ERROR_CONNECTION_REFUSED);
  EXPECT_EQ(sixOnly->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
  EXPECT_TRUE(sixOnly->StealthConnectLiteralOf().mHost.IsEmpty());

  // The controls: the exit with IPv6 takes the first address of the record, whatever its family, and the name with only an AAAA
  // record is not refused.
  nsHttpConnectionInfo* sixWith = k.ConnInContext(k.Proxy("http"), "six-first.family.test", kContextWithIPv6);
  EXPECT_NS_SUCCEEDED(RunTheLookupOf(sixWith));
  EXPECT_STREQ(sixWith->StealthConnectLiteralOf().mHost.get(), "2001:db8::7");
  EXPECT_TRUE(StringBeginsWith(ConnectOf(sixWith).mLine, "CONNECT [2001:db8::7]:443 HTTP/"_ns)) << ConnectOf(sixWith).mLine.get();
  nsHttpConnectionInfo* fourWith = k.ConnInContext(k.Proxy("http"), "four-first.family.test", kContextWithIPv6);
  EXPECT_NS_SUCCEEDED(RunTheLookupOf(fourWith));
  EXPECT_STREQ(fourWith->StealthConnectLiteralOf().mHost.get(), "203.0.113.8");
  nsHttpConnectionInfo* sixOnlyWith = k.ConnInContext(k.Proxy("http"), "six-only.family.test", kContextWithIPv6);
  EXPECT_NS_SUCCEEDED(RunTheLookupOf(sixOnlyWith));
  EXPECT_STREQ(sixOnlyWith->StealthConnectLiteralOf().mHost.get(), "2001:db8::9");

  dnsOverride->ClearHostOverride("six-first.family.test"_ns);
  dnsOverride->ClearHostOverride("four-first.family.test"_ns);
  dnsOverride->ClearHostOverride("six-only.family.test"_ns);
}

// A name that does not resolve ends the lookup with the error and leaves nothing settled, so the transaction fails the way a
// connection to a name that does not resolve fails, and never goes on with the name.
TEST(StealthConnectTarget, ANameThatDoesNotResolveSettlesNothing)
{
  Kit k;
  // ".onion" is refused by the DNS service itself (network.dns.blockDotOnion), with no network and no answer to wait for.
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "hidden.onion");
  bool done = false;
  nsresult status = NS_OK;
  nsresult started = StealthConnectResolve(ci, 0, [&](nsresult aStatus) {
    status = aStatus;
    done = true;
  });
  if (NS_SUCCEEDED(started)) {
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; }));
    EXPECT_TRUE(NS_FAILED(status));
  }
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty());
  EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, "CONNECT hidden.onion:443 HTTP/"_ns));
}

// The DoH server is not resolved by DoH: its CONNECT goes to network.trr.bootstrapAddr when the service has one for it.
TEST(StealthConnectTarget, TheDohServerGoesToTheBootstrapAddress)
{
  EXPECT_STREQ(StealthConnectTrrLiteral(true, "203.0.113.9"_ns).get(), "203.0.113.9");
  EXPECT_STREQ(StealthConnectTrrLiteral(true, "2001:db8::9"_ns).get(), "2001:db8::9");
  // No bootstrap address for this server, or a value that is no address: the CONNECT names the server, as before.
  EXPECT_TRUE(StealthConnectTrrLiteral(false, "203.0.113.9"_ns).IsEmpty());
  EXPECT_TRUE(StealthConnectTrrLiteral(true, ""_ns).IsEmpty());
  EXPECT_TRUE(StealthConnectTrrLiteral(true, "doh-alt.test"_ns).IsEmpty());

  Kit k;
  nsHttpConnectionInfo* plain = k.Conn(k.Proxy("https"), "doh.test");
  RefPtr<nsHttpConnectionInfo> trr = plain->Mutate().SetIsTrrServiceChannel(true).Finalize();
  ASSERT_TRUE(trr->GetIsTrrServiceChannel());
  EXPECT_TRUE(StealthConnectNeedsTarget(trr));
  EXPECT_TRUE(StringBeginsWith(ConnectOf(trr).mLine, "CONNECT doh.test:443 HTTP/"_ns)) << "control: nothing settled";

  StealthConnectSettle(trr, StealthConnectTrrLiteral(true, "203.0.113.9"_ns));
  ConnectRequest request = ConnectOf(trr);
  EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT 203.0.113.9:443 HTTP/"_ns)) << request.mLine.get();
  EXPECT_STREQ(trr->Origin(), "doh.test");

  // A connection made by the service settles by itself and is not refused: it has no lookup behind it.
  RefPtr<nsHttpConnectionInfo> speculative = plain->Mutate().SetIsTrrServiceChannel(true).Finalize();
  bool resumed = false;
  EXPECT_FALSE(StealthConnectHoldSpeculation(speculative, 0, [&](nsresult) { resumed = true; }, [&](nsresult aStatus) { FinishWith(speculative, aStatus); }));
  EXPECT_FALSE(resumed);
  EXPECT_EQ(speculative->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
}

// The address of network.trr.bootstrapAddr is an IPv4 address (the DoH server is reached by it before any name resolves), and an exit
// with no IPv4 cannot reach it: the CONNECT to the server of the DoH of a context whose exit has no IPv4 names the server, and the
// proxy resolves it. Context 6 has a proxy of its own and is on the list of the exits without IPv4, context 7 has a proxy of its own and
// an exit with both families. The two settle the connection to the DoH server (StealthConnectSettleTrrServer): 7 takes the bootstrap
// address as before, 6 has no literal, and the state is kDone for both (nothing is left to look up). The assertions on context 7 are the
// negative control, green on the code that does not know the list; those on context 6 (no literal, false) are red on it, which takes
// the bootstrap address for the exit with no IPv4 too.
TEST(StealthConnectTarget, TheDohServerOfAnExitWithoutIPv4IsNamedInTheConnectNotTakenFromTheBootstrapAddress)
{
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
  PrefGuard roads("network.trr.stealth.roads", "6=socks5,name,address,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  PrefGuard bootstrap("network.trr.bootstrapAddr", "203.0.113.9"_ns);
  // TRR-only: MaybeBootstrap wants any mode but off, and the confirmation of
  // the server, which TRR-first would start on the change of the pref and of the
  // URI, is disabled, so no request goes to the address of the bootstrap.
  UintPrefGuard trrMode("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY));
  nsAutoCString oldUri;
  dns->GetCurrentTrrURI(oldUri);
  ASSERT_NS_SUCCEEDED(dns->SetDetectedTrrURI("https://doh.stealth-connect.example/dns-query"_ns));

  Kit k;
  // The control: the exit with both families takes the bootstrap address, as before.
  nsHttpConnectionInfo* with = k.TrrServerInContext(k.Proxy("https"), "doh.stealth-connect.example", 7);
  EXPECT_TRUE(StealthConnectSettleTrrServer(with));
  EXPECT_STREQ(with->StealthConnectLiteralOf().mHost.get(), "203.0.113.9");
  EXPECT_EQ(with->StealthConnectLiteralOf().mState, StealthConnectState::kDone);

  // The exit with no IPv4: no literal, the CONNECT names the server.
  nsHttpConnectionInfo* without = k.TrrServerInContext(k.Proxy("https"), "doh.stealth-connect.example", 6);
  EXPECT_FALSE(StealthConnectSettleTrrServer(without));
  EXPECT_TRUE(without->StealthConnectLiteralOf().mHost.IsEmpty());
  EXPECT_EQ(without->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_TRUE(StringBeginsWith(ConnectOf(without).mLine, "CONNECT doh.stealth-connect.example:443 HTTP/"_ns))
      << ConnectOf(without).mLine.get();

  // The same context with IPv4 in its entry is the control again: the bootstrap address.
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  nsHttpConnectionInfo* back = k.TrrServerInContext(k.Proxy("https"), "doh.stealth-connect.example", 6);
  EXPECT_TRUE(StealthConnectSettleTrrServer(back));
  EXPECT_STREQ(back->StealthConnectLiteralOf().mHost.get(), "203.0.113.9");

  dns->SetDetectedTrrURI(oldUri);
}

// A speculative connection to a name behind an HTTP or HTTPS proxy takes the way of a transaction: it waits for the lookup of the
// origin, and is made again (the guard calls DoSpeculativeConnection) once the literal is in the connection info.
TEST(StealthConnectTarget, ASpeculativeTunnelToANameIsHeldForTheLookupAndRepeated)
{
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  PrefGuard force("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  int resumed = 0;
  nsresult status = NS_ERROR_FAILURE;
  auto onEnd = [ci](nsresult aStatus) { FinishWith(ci, aStatus); };
  auto resume = [&](nsresult aStatus) {
    ++resumed;
    status = aStatus;
  };
  EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, onEnd));
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving);
  EXPECT_EQ(resumed, 0) << "nothing is repeated before the lookup is over";
  // A second speculative connection of the same connection info waits for the same lookup.
  EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, onEnd));
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return resumed == 2; }));
  EXPECT_EQ(status, NS_OK);
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
  // The repeated connection finds its literal and goes on at once; its CONNECT names the address and the name stays the origin.
  EXPECT_FALSE(StealthConnectHoldSpeculation(ci, 0, resume, onEnd));
  EXPECT_EQ(resumed, 2);
  EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns));
  EXPECT_STREQ(ci->Origin(), "origin.test");
}

// A lookup that fails on a road with no name form answers the speculative connection with the error (the guard lets it drop) and settles
// nothing.
TEST(StealthConnectTarget, ASpeculativeTunnelWhoseLookupFailsIsAnsweredWithTheError)
{
  PrefGuard roads("network.trr.stealth.roads", "0=http,address,v4"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "hidden.onion");
  int resumed = 0;
  nsresult status = NS_OK;
  EXPECT_TRUE(StealthConnectHoldSpeculation(
      ci, 0,
      [&](nsresult aStatus) {
        ++resumed;
        status = aStatus;
      },
      [ci](nsresult aStatus) { FinishWith(ci, aStatus); }));
  if (resumed == 0) {
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return resumed == 1; }));
  }
  EXPECT_EQ(resumed, 1);
  EXPECT_TRUE(NS_FAILED(status));
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
}

// The controls: what needs no literal goes on at once, as before, and nothing is held or looked up.
TEST(StealthConnectTarget, ASpeculativeConnectionThatNeedsNoLiteralGoesOnAtOnce)
{
  // The road is a SOCKS5 proxy that accepts addresses, so the SOCKS case is a real control (a road that sends the name holds it, see
  // ASocks5ProxyOnARoadThatSendsTheNameIsHeldForTheLookup); the other three are no tunnel to a name on any road.
  PrefGuard roads("network.trr.stealth.roads", "0=socks5,name,address,v4"_ns);
  Kit k;
  auto never = [](nsresult) { FAIL() << "nothing is held"; };
  auto none = [](nsresult) {};
  for (nsHttpConnectionInfo* ci : {k.Conn(k.Proxy("http"), "origin.test", false), k.Conn(k.Proxy("socks"), "origin.test"),
                                    k.Conn(nullptr, "origin.test"), k.Conn(k.Proxy("http"), "198.51.100.4")}) {
    EXPECT_FALSE(StealthConnectHoldSpeculation(ci, 0, never, none));
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
  }
  nsHttpConnectionInfo* settled = k.Conn(k.Proxy("http"), "origin.test");
  StealthConnectSettle(settled, "203.0.113.7"_ns);
  EXPECT_FALSE(StealthConnectHoldSpeculation(settled, 0, never, none));
}

// The authority of the two CONNECT writers of a session (HTTP/1.1 and the HTTP/2 tunnel): RFC 3986 on the address we put (an IPv6 address
// between brackets) and in the HTTP/1.1 line, which is the real writer (it brackets the origin literal of the URL, https://[2001:db8::1]/);
// in the HTTP/2 tunnel the origin we do not replace is Mozilla's string, joined to ":" and the port. IPv4 and names as they are.
// (A connection info of an HTTP/2 tunnel cannot be made here without a session: both lines are rebuilt from the same function.)
nsCString H2Authority(nsHttpConnectionInfo* aCi) {
  nsCString authority = StealthConnectAuthorityOf(aCi, aCi->GetOrigin());
  authority.Append(':');
  authority.AppendInt(StealthConnectPortOf(aCi, aCi->OriginPort()));
  return authority;
}

TEST(StealthConnectTarget, TheAuthorityOfEveryTunnelIsRfc3986ExceptTheHttp2OneOfAnUnreplacedOrigin)
{
  Kit k;
  struct Case {
    const char* mOrigin;
    const char* mSettled;  // the literal the lookup gave, or null
    const char* mAuthority;    // the HTTP/2 authority
    const char* mLineAuthority;  // the one of the HTTP/1.1 line
  };
  const Case cases[] = {
      {"origin.test", "2001:db8::7", "[2001:db8::7]:443", "[2001:db8::7]:443"},  // a name resolved to IPv6
      {"2001:db8::1", nullptr, "2001:db8::1:443", "[2001:db8::1]:443"},          // https://[2001:db8::1]/: Mozilla's string in h2
      {"origin.test", "203.0.113.7", "203.0.113.7:443", "203.0.113.7:443"},      // a name resolved to IPv4
      {"198.51.100.4", nullptr, "198.51.100.4:443", "198.51.100.4:443"},         // an IPv4 origin
      {"origin.test", nullptr, "origin.test:443", "origin.test:443"},            // nothing settled: the name, as Mozilla writes it
  };
  for (const Case& c : cases) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), c.mOrigin);
    if (c.mSettled) {
      StealthConnectSettle(ci, nsDependentCString(c.mSettled));
    }
    EXPECT_STREQ(H2Authority(ci).get(), c.mAuthority) << c.mOrigin;
    nsCString line = ConnectOf(ci).mLine;
    nsCString expected = "CONNECT "_ns + nsDependentCString(c.mLineAuthority) + " HTTP/"_ns;
    EXPECT_TRUE(StringBeginsWith(line, expected)) << c.mOrigin << ": " << line.get();
    EXPECT_STREQ(ci->Origin(), c.mOrigin) << "the origin stays what it is";
  }
}

// The HTTP/2 authority of an origin we do not replace is Mozilla's string, even when a proxy refuses it (as the retail does): the brackets are only on the address we replace.
TEST(StealthConnectTarget, TheHttp2AuthorityOfAnOriginWeDoNotReplaceIsMozillasString)
{
  Kit k;
  // (a) an IPv6 origin, nothing replaced: Mozilla's expression, GetOrigin() + ":" + OriginPort(); the HTTP/1.1 line is Mozilla's, brackets included.
  nsHttpConnectionInfo* literal = k.Conn(k.Proxy("https"), "2001:db8::1");
  nsCString mozilla(literal->GetOrigin());
  mozilla.Append(':');
  mozilla.AppendInt(literal->OriginPort());
  EXPECT_STREQ(mozilla.get(), "2001:db8::1:443") << "Mozilla's expression";
  EXPECT_STREQ(H2Authority(literal).get(), mozilla.get());
  nsCString line = ConnectOf(literal).mLine;
  EXPECT_TRUE(StringBeginsWith(line, "CONNECT [2001:db8::1]:443 HTTP/"_ns)) << line.get();
  // (b) a name replaced by an IPv6 address: the address we put is written as an authority.
  nsHttpConnectionInfo* replaced = k.Conn(k.Proxy("https"), "origin.test");
  StealthConnectSettle(replaced, "2001:db8::7"_ns);
  EXPECT_STREQ(H2Authority(replaced).get(), "[2001:db8::7]:443");
  // (c) an IPv4 origin, nothing replaced.
  EXPECT_STREQ(H2Authority(k.Conn(k.Proxy("https"), "198.51.100.4")).get(), "198.51.100.4:443");
}

// The authority of the address we put is not written here: it is what NS_GenerateHostPort writes for the same text, the function
// Mozilla writes every host of a request with and the HTTP/1.1 CONNECT line calls on it (nsHttpConnection::MakeConnectString). So for
// any text, brackets, zone, a text that is already bracketed and the error of a zone that starts the host included, the HTTP/2
// authority is Mozilla's own, and where the function succeeds the HTTP/2 ":authority" and the HTTP/1.1 line name the same host and port.
// (An error leaves the function's output as it wrote it up to there, and the HTTP/1.1 line is written from it the same way.)
TEST(StealthConnectTarget, TheAuthorityOfTheAddressWePutIsWhatNSGenerateHostPortWritesForTheSameHost)
{
  struct Case {
    const char* mHost;
    const char* mAuthority;  // what NS_GenerateHostPort writes for it without a port, for the reader of this test
  };
  const Case cases[] = {
      {"203.0.113.7", "203.0.113.7"},         // IPv4
      {"origin.test", "origin.test"},         // a name
      {"2001:db8::7", "[2001:db8::7]"},       // IPv6, no zone
      {"fe80::1%eth0", "[fe80::1]"},          // IPv6 with a zone: the zone is dropped
      {"[2001:db8::7]", "[[2001:db8::7]]"},   // a text that starts with "[": it holds a ':' and is bracketed again
      {"%eth0::1", "["},                      // "%" at position 0: the function fails after writing "["
  };
  Kit k;
  for (const Case& c : cases) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
    StealthConnectSettle(ci, nsDependentCString(c.mHost));
    nsCString mozilla;
    const nsresult rv = NS_GenerateHostPort(nsDependentCString(c.mHost), -1, mozilla);
    EXPECT_STREQ(mozilla.get(), c.mAuthority) << c.mHost;
    EXPECT_STREQ(StealthConnectAuthorityOf(ci, ci->GetOrigin()).get(), mozilla.get()) << c.mHost;
    if (NS_FAILED(rv)) {
      continue;
    }
    nsCString withPort;
    EXPECT_EQ(NS_GenerateHostPort(nsDependentCString(c.mHost), ci->OriginPort(), withPort), NS_OK);
    EXPECT_STREQ(H2Authority(ci).get(), withPort.get()) << c.mHost;
    nsCString line = ConnectOf(ci).mLine;
    nsCString expected = "CONNECT "_ns + withPort + " HTTP/"_ns;
    EXPECT_TRUE(StringBeginsWith(line, expected)) << c.mHost << ": " << line.get();
  }
}

// Two transactions meet the same connection info while its lookup runs: the first starts it, the second only waits. Both are given
// the answer, each once. (The first code resumed the transaction that started the lookup and nothing else: the second waited for ever.)
TEST(StealthConnectTarget, EveryTransactionWaitingForTheLookupIsResumedOnce)
{
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  PrefGuard force("network.dns.forceResolve", "203.0.113.7"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");
  RefPtr<Waiter> first = new Waiter();
  RefPtr<Waiter> second = new Waiter();

  EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), first), 1u);
  bool done = false;
  nsresult status = NS_ERROR_FAILURE;
  ASSERT_EQ(StealthConnectResolve(ci, 0, [&](nsresult aStatus) {
              status = aStatus;
              FinishWith(ci, aStatus);
              done = true;
            }),
            NS_OK);
  // The second one arrives while the lookup is on its way.
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving);
  EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), second), 2u);
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; }));

  EXPECT_EQ(status, NS_OK);
  EXPECT_EQ(first->mResumed, 1);
  EXPECT_EQ(second->mResumed, 1);
  EXPECT_EQ(first->mClosed, 0);
  EXPECT_EQ(second->mClosed, 0);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
  // A second end of the same lookup answers nobody again.
  FinishWith(ci, NS_OK);
  EXPECT_EQ(first->mResumed, 1);
  EXPECT_EQ(second->mResumed, 1);
}

TEST(StealthConnectTarget, ALookupThatFailsClosesEveryWaitingTransactionOnceWithItsError)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "hidden.onion");
  RefPtr<Waiter> first = new Waiter();
  RefPtr<Waiter> second = new Waiter();
  StealthConnectHold(ci->StealthConnectLiteralOf(), first);
  StealthConnectHold(ci->StealthConnectLiteralOf(), second);

  bool done = false;
  nsresult started = StealthConnectResolve(ci, 0, [&](nsresult aStatus) {
    FinishWith(ci, aStatus);
    done = true;
  });
  if (NS_FAILED(started)) {
    // The service refused the name at once, as the guard sees it: the answer is the error of the call.
    FinishWith(ci, started);
  } else {
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; }));
  }

  for (Waiter* waiter : {first.get(), second.get()}) {
    EXPECT_EQ(waiter->mResumed, 0);
    EXPECT_EQ(waiter->mClosed, 1);
    EXPECT_TRUE(NS_FAILED(waiter->mCloseError));
  }
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
}

// The manager closes a transaction it cannot dispatch; the others are not touched by it.
TEST(StealthConnectTarget, ATransactionTheManagerRefusesIsClosedAndTheOthersAreNot)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");
  RefPtr<Waiter> good = new Waiter();
  RefPtr<Waiter> refused = new Waiter();
  refused->mResumeResult = NS_ERROR_NOT_AVAILABLE;
  StealthConnectHold(ci->StealthConnectLiteralOf(), refused);
  StealthConnectHold(ci->StealthConnectLiteralOf(), good);
  FinishWith(ci, NS_OK);
  EXPECT_EQ(good->mResumed, 1);
  EXPECT_EQ(good->mClosed, 0);
  EXPECT_EQ(refused->mResumed, 1);
  EXPECT_EQ(refused->mClosed, 1);
  EXPECT_EQ(refused->mCloseError, NS_ERROR_NOT_AVAILABLE);
}

// What waits for the lookup of one connection info is resumed in the order it reached the guard, the transactions and the speculative
// connections on one list. Red on the old code (9274e17df2): StealthConnectFinish took the transactions first and the speculative
// connections after, so S1, T, S2 came back as T, S1, S2, and the first assertion fails there with "T,S1,S2" where "S1,T,S2" is expected;
// the socket thread of Mozilla runs the events in the order they came, and a speculative connection that reached the guard first made its
// connection first. The state is set to "resolving" as the guard does when the lookup runs, with no lookup and no network. The controls: a
// failed lookup on a road with no name form answers all three, in the same order, with its error (the transaction is closed, the
// speculative connections are given it), and the list is empty after. Context 0 has an HTTP road in network.trr.stealth.roads: a connection with no road is the direct line,
// which holds nothing.
TEST(StealthConnectTarget, TheEndOfTheLookupResumesWhatWaitsInTheOrderItReachedTheGuard)
{
  Kit k;
  PrefGuard roads("network.trr.stealth.roads", "0=http,address,v4"_ns);
  for (nsresult lookup : {NS_OK, NS_ERROR_UNKNOWN_HOST}) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<Waiter> transaction = new Waiter();
    nsCString order;
    nsTArray<nsresult> errors;
    auto speculative = [&](const char* aName) {
      return [&order, &errors, aName](nsresult aStatus) {
        order.Append(aName);
        order.Append(',');
        errors.AppendElement(aStatus);
      };
    };
    auto never = [](nsresult) { FAIL() << "the lookup is on its way: nothing starts another"; };

    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, speculative("S1"), never));
    EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), transaction), 2u);
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, speculative("S2"), never));

    StealthConnectFinish(
        ci, lookup,
        [&](ARefBase* aWaiter) {
          EXPECT_EQ(aWaiter, transaction.get());
          order.Append("T,");
          return NS_OK;
        },
        [&](ARefBase* aWaiter, nsresult aError) {
          EXPECT_EQ(aWaiter, transaction.get());
          order.Append("T,");
          errors.AppendElement(aError);
        });
    EXPECT_STREQ(order.get(), "S1,T,S2,") << "the order they reached the guard, lookup " << static_cast<uint32_t>(lookup);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
    if (NS_SUCCEEDED(lookup)) {
      EXPECT_EQ(errors.Length(), 2u);
      for (nsresult status : errors) {
        EXPECT_EQ(status, NS_OK);
      }
    } else {
      EXPECT_EQ(errors.Length(), 3u) << "the two speculative connections and the closed transaction";
      for (nsresult status : errors) {
        EXPECT_EQ(status, lookup);
      }
    }
  }
}

// What waits for the lookup is kept in an nsTArray<StealthConnectHeld>, and a StealthConnectHeld holds a std::function. nsTArray moves
// its elements with memmove unless nsTArray_RelocationStrategy says otherwise, and the std::function of MSVC keeps a pointer to its own
// inline buffer: after a memmove the pointer is left on the buffer the array freed. Mozilla declares the std::function itself to be
// relocated by its move constructor, a struct that holds one does not inherit that, so it is declared for the struct
// (MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR in StealthConnectTarget.h). Red on the old code on Linux and on Windows: the first
// assertion fails by value, the strategy of StealthConnectHeld is nsTArray_RelocateUsingMemutils, the default; the test compiles there
// too, it uses nothing new. The controls: the strategy of std::function is the one Mozilla declared (the test reads the strategy as nsTArray
// does), and a type that can be moved with memmove, a RefPtr, stays on the default.
TEST(StealthConnectTarget, WhatWaitsForTheLookupIsRelocatedByItsMoveConstructor)
{
  EXPECT_TRUE((std::is_same_v<nsTArray_RelocationStrategy<StealthConnectHeld>::Type, nsTArray_RelocateUsingMoveConstructor<StealthConnectHeld>>));
  EXPECT_TRUE((std::is_same_v<nsTArray_RelocationStrategy<std::function<void(nsresult)>>::Type,
                              nsTArray_RelocateUsingMoveConstructor<std::function<void(nsresult)>>>));
  EXPECT_TRUE((std::is_same_v<nsTArray_RelocationStrategy<RefPtr<ARefBase>>::Type, nsTArray_RelocateUsingMemutils>));
}

// The effect of the same declaration: five speculative connections wait for one lookup, so the list grows more than once, and each
// function is called once, in the order it was held, with the answer of the lookup, after the list has grown. The state is set to
// "resolving" as the guard does when the lookup runs, with no lookup and no network. Each function captures an index and a pointer, small
// enough to sit in the buffer of the std::function, which is the case of the crash. On the old code on Windows the call of the first
// function after the growth is an access violation (SEH 0xc0000005): the pointer inside it points to the freed buffer. On Linux
// (libstdc++ keeps no such pointer) it is green on the old code too: the row of the registry of regressions is the test above, this one
// proves the effect. Context 0 has an HTTP road in network.trr.stealth.roads: a connection with no road is the direct line, which holds
// nothing.
TEST(StealthConnectTarget, FiveSpeculativeConnectionsHeldForOneLookupAreEachAnsweredOnceInOrderAfterTheListGrew)
{
  Kit k;
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
  nsTArray<std::pair<size_t, nsresult>> calls;
  auto never = [](nsresult) { FAIL() << "the lookup is on its way: nothing starts another"; };

  for (size_t i = 0; i < 5; ++i) {
    EXPECT_TRUE(StealthConnectHoldSpeculation(
        ci, 0, [i, record = &calls](nsresult aStatus) { record->AppendElement(std::make_pair(i, aStatus)); }, never));
  }

  StealthConnectFinish(
      ci, NS_OK,
      [](ARefBase*) {
        ADD_FAILURE() << "no transaction is on the list";
        return NS_OK;
      },
      [](ARefBase*, nsresult) { ADD_FAILURE() << "no transaction is on the list"; });
  ASSERT_EQ(calls.Length(), 5u);
  for (size_t n = 0; n < 5; ++n) {
    EXPECT_EQ(calls[n].first, n) << "answer " << n << " was for the connection held at " << calls[n].first;
    EXPECT_EQ(calls[n].second, NS_OK) << "answer " << n << " got " << static_cast<uint32_t>(calls[n].second);
  }
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
}

// A transaction that is told to leave HTTP/2 replaces its connection info by a clone (nsHttpTransaction::DisableSpdy), after the
// guard: the clone keeps the literal, so its CONNECT still names the address.
TEST(StealthConnectTarget, ACloneKeepsTheLiteralOfAFinishedLookupOnly)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");
  StealthConnectSettle(ci, "203.0.113.7"_ns);
  RefPtr<nsHttpConnectionInfo> clone = ci->Mutate().SetNoSpdy(true).Finalize();
  EXPECT_EQ(clone->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_STREQ(clone->StealthConnectLiteralOf().mHost.get(), "203.0.113.7");
  EXPECT_TRUE(StringBeginsWith(ConnectOf(clone).mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns));

  // Controls: nothing asked yet, and a lookup still running, are not carried (the waiters stay with the original).
  nsHttpConnectionInfo* fresh = k.Conn(k.Proxy("http"), "other.test");
  RefPtr<nsHttpConnectionInfo> freshClone = fresh->Mutate().SetNoSpdy(true).Finalize();
  EXPECT_EQ(freshClone->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
  fresh->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
  RefPtr<nsHttpConnectionInfo> runningClone = fresh->Mutate().SetNoSpdy(true).Finalize();
  EXPECT_EQ(runningClone->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The speculative connection of a user at the exit: a page's <link rel=preconnect> through an HTTP or HTTPS proxy.

namespace {

// A boolean pref set for the length of a test and given back to what it was.
class BoolPrefGuard {
 public:
  BoolPrefGuard(const char* aName, bool aValue)
      : mName(aName), mHadUserValue(Preferences::HasUserValue(aName)), mOld(Preferences::GetBool(aName, false)) {
    EXPECT_EQ(Preferences::SetBool(aName, aValue), NS_OK);
  }
  ~BoolPrefGuard() {
    if (mHadUserValue) {
      Preferences::SetBool(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  bool mHadUserValue;
  bool mOld;
};

const char kPartitionWithProxyPref[] = "privacy.partition.network_state.connection_with_proxy";

already_AddRefed<nsIURI> UriOf(const char* aSpec) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_EQ(NS_NewURI(getter_AddRefs(uri), nsDependentCString(aSpec)), NS_OK);
  return uri.forget();
}

// The channel the network service makes for a speculative connection (nsIOService::SpeculativeConnectInternal).
already_AddRefed<nsIChannel> SpeculativeChannelTo(const char* aSpec) {
  nsCOMPtr<nsIURI> uri = UriOf(aSpec);
  nsCOMPtr<nsIChannel> channel;
  EXPECT_EQ(NS_NewChannel(getter_AddRefs(channel), uri, nsContentUtils::GetSystemPrincipal(),
                          nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL, nsIContentPolicy::TYPE_SPECULATIVE),
            NS_OK);
  return channel.forget();
}

// The connection info nsHttpChannel makes for the request that follows the preconnect, written out from nsHttpChannel.cpp and not from the
// function under test: the constructor call of BeginConnect (:8246-8247, the proxy, the user name, the attributes, https) and the flags it
// finalizes before the connection (:1245-1263) for a request with nothing special: anonymous or not, private or not, TLS flags 0, the default
// TRR mode, both address families on, no client certificate on an anonymous channel, and HTTP/3 as the channel has it: Http3Allowed
// (HttpBaseChannel.cpp:6752-6761) is false behind an HTTP, an HTTPS or a SOCKS4 proxy, and the channel sets NS_HTTP_DISALLOW_HTTP3
// then (nsHttpChannel.cpp:8255-8258, the policy Disabled at :1258); it is true behind a SOCKS5 proxy and the channel leaves the policy
// Allowed. The caller says which (aHttp3Allowed), from the type of the proxy, not from the function under test.
RefPtr<nsHttpConnectionInfo> TheRequestsConnectionInfo(nsProxyInfo* aProxy, const char* aHost, int32_t aPort, const char* aUser,
                                                       const OriginAttributes& aAttributes, bool aAnonymous, bool aHttp3Allowed = false,
                                                       bool aHttps = true) {
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(nsDependentCString(aHost), aPort, ""_ns, nsDependentCString(aUser), aProxy,
                                                             aAttributes, aHttps);
  ci = ci->Mutate()
           .SetAnonymous(aAnonymous)
           .SetPrivate(aAttributes.IsPrivateBrowsing())
           .SetNoSpdy(false)
           .SetBeConservative(false)
           .SetTlsFlags(0)
           .SetIsTrrServiceChannel(false)
           .SetTRRMode(nsIRequest::TRR_DEFAULT_MODE)
           .SetIPv4Disabled(false)
           .SetIPv6Disabled(false)
           .SetHttp3Policy(aHttp3Allowed ? Http3Policy::Allowed : Http3Policy::Disabled)
           .SetAnonymousAllowClientCert(false)
           .Finalize();
  return ci;
}

// The connection info nsHttpChannel makes for the request that follows when the cache has an Alt-Svc mapping for the origin
// (nsHttpChannel.cpp:8311-8312, mapping->GetConnectionInfo with the proxy and the attributes) and the flags it finalizes (:1245-1263),
// written out from there as in TheRequestsConnectionInfo.
RefPtr<nsHttpConnectionInfo> TheRequestsConnectionInfoOfTheMapping(AltSvcMapping* aMapping, nsProxyInfo* aProxy,
                                                                   const OriginAttributes& aAttributes, bool aAnonymous,
                                                                   bool aHttp3Allowed) {
  RefPtr<nsHttpConnectionInfo> ci;
  aMapping->GetConnectionInfo(getter_AddRefs(ci), aProxy, aAttributes);
  return ci->Mutate()
      .SetAnonymous(aAnonymous)
      .SetPrivate(aAttributes.IsPrivateBrowsing())
      .SetNoSpdy(false)
      .SetBeConservative(false)
      .SetTlsFlags(0)
      .SetIsTrrServiceChannel(false)
      .SetTRRMode(nsIRequest::TRR_DEFAULT_MODE)
      .SetIPv4Disabled(false)
      .SetIPv6Disabled(false)
      .SetHttp3Policy(aHttp3Allowed ? Http3Policy::Allowed : Http3Policy::Disabled)
      .SetAnonymousAllowClientCert(false)
      .Finalize();
}

// The value of network.trr.stealth.roads (the roads of the contexts that must have a proxy) for the length of a test, put back as it was.
class ContextsWithProxyGuard {
 public:
  explicit ContextsWithProxyGuard(const nsACString& aValue) {
    mHad = NS_SUCCEEDED(Preferences::GetCString(kPref, mOld));
    EXPECT_EQ(Preferences::SetCString(kPref, aValue), NS_OK);
  }
  ~ContextsWithProxyGuard() {
    if (mHad) {
      Preferences::SetCString(kPref, mOld);
    } else {
      Preferences::ClearUser(kPref);
    }
  }

 private:
  static constexpr const char* kPref = "network.trr.stealth.roads";
  nsAutoCString mOld;
  bool mHad = false;
};

// An HTTP/3 alternate service of an origin, in the cache of the handler as the one a response of the origin leaves there (the same
// way MaybeAddAltSvcForTesting puts one: ProcessHeader with no validation, which needs no network), and out of it at the end.
//
// The cache has a storage only after its first lookup (AltSvcCache::EnsureStorageInited, called by GetAltServiceMapping only,
// AlternateServices.cpp:983); with none, UpdateAltServiceMappingWithoutValidation returns at once (:842) and the mapping ProcessHeader
// made is never kept. A response that leaves a mapping follows a request that asked the cache for one, so the cache has its storage then;
// the first lookup here is that request, for the same origin, and it is in the object so that no test depends on the tests that ran
// before it in the process (a filter, or a suite run apart, makes it the first). The storage of the cache is ready when ProcessHeader
// writes: DataStorage::Put waits for it (data_storage/src/lib.rs, wait_for_ready), and the later lookups find it ready.
class AltSvcOfTheOrigin {
 public:
  AltSvcOfTheOrigin(const char* aHost, int32_t aPort, int32_t aAlternatePort) : mHost(aHost), mPort(aPort) {
    RefPtr<AltSvcMapping> theRequestsLookup =
        gHttpHandler->GetAltServiceMapping("https"_ns, mHost, aPort, false, OriginAttributes(), true, true);
    EXPECT_TRUE(gHttpHandler->AltServiceCache()->GetStoragePtr()) << "the cache of the handler has no storage: the mapping of " << aHost
                                                                  << " would not be kept";
    nsAutoCString header;
    header.AppendPrintf("h3=\":%d\"; ma=3600", aAlternatePort);
    AltSvcMapping::ProcessHeader(header, "https"_ns, mHost, aPort, ""_ns, false, nullptr, nullptr, 0, OriginAttributes(), nullptr, true);
  }
  ~AltSvcOfTheOrigin() { gHttpHandler->AltServiceCache()->ClearHostMapping(mHost, mPort, OriginAttributes()); }

 private:
  nsCString mHost;
  int32_t mPort;
};

void EnsureTheHttpHandler() {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && http);
}

}  // namespace

// The proxies a speculative connection goes through as a user at the exit opens it, and whether the request that follows may use HTTP/3
// behind each (HttpBaseChannel::Http3Allowed: a SOCKS5 proxy only; the types are those NewProxyInfoWithAuth makes, "socks" is SOCKS5).
namespace {
struct ProxyKind {
  const char* mType;
  bool mHttp3Allowed;
  bool mHttpProxy;  // the proxy of an HTTP tunnel (UsingHttpProxy), not a transparent one
  // The road of context 0 the registry holds for a proxy of this type (what Juggler writes with the proxy): the connection is judged by the
  // road, not by the type of its proxy info. The roads accept addresses, so an HTTP or HTTPS proxy holds a name even there and a SOCKS proxy
  // does not hold it (a SOCKS road that sends the name is ASocks5ProxyOnARoadThatSendsTheNameIsHeldForTheLookup's).
  const char* mRoad;
  // The flags of the proxy info the session makes for the road: a SOCKS5 road whose UDP is whole carries CARRIES_COHERENT_UDP, and only
  // then is HTTP/3 allowed behind it (StealthRoadCarriesHttp3); the other kinds have no flag.
  uint32_t mFlags;
};
const ProxyKind kProxyKinds[] = {{"http", false, true, "0=http,name,address,v4", 0},
                                 {"https", false, true, "0=http,name,address,v4", 0},
                                 {"socks", true, false, "0=socks5,name,address,v4", nsIProxyInfo::CARRIES_COHERENT_UDP},
                                 {"socks4", false, false, "0=socks4,v4", 0}};

// StealthConnectNeedsTarget for a connection through a proxy of this kind, with the road the registry holds for it.
bool NeedsTargetOn(const ProxyKind& aKind, nsHttpConnectionInfo* aCi) {
  PrefGuard roads("network.trr.stealth.roads", nsDependentCString(aKind.mRoad));
  return StealthConnectNeedsTarget(aCi);
}

bool HasNoConnectionInfo(already_AddRefed<nsHttpConnectionInfo> aCi) {
  RefPtr<nsHttpConnectionInfo> ci = aCi;
  return !ci;
}

// The hash key of a connection info a function returns: already_AddRefed has no operator->, so a RefPtr holds it first.
nsCString KeyOf(already_AddRefed<nsHttpConnectionInfo> aCi) {
  RefPtr<nsHttpConnectionInfo> ci = aCi;
  return ci ? nsCString(ci->HashKey()) : nsCString("no connection info"_ns);
}
}  // namespace

TEST(StealthConnectTarget, OnlyAnHttpHttpsOrSocksProxyIsTheExitOfASpeculativeConnection)
{
  Kit k;
  for (const ProxyKind& kind : kProxyKinds) {
    EXPECT_TRUE(StealthSpeculativeProxyConnects(k.Proxy(kind.mType, "gw.test", kind.mFlags), NS_OK)) << kind.mType;
    // The same proxy after a failed answer of the proxy service is no proxy.
    EXPECT_FALSE(StealthSpeculativeProxyConnects(k.Proxy(kind.mType, "gw.test", kind.mFlags), NS_ERROR_FAILURE)) << kind.mType;
  }
  // The controls: no proxy, a "direct" one, and a MASQUE proxy (HTTP/3: its tunnel is another one) are connections Mozilla's code handles.
  EXPECT_FALSE(StealthSpeculativeProxyConnects(nullptr, NS_OK));
  EXPECT_FALSE(StealthSpeculativeProxyConnects(k.Proxy("direct"), NS_OK));
  nsProxyInfo* masque = k.Masque();
  ASSERT_TRUE(masque);
  EXPECT_TRUE(masque->IsHttp3Proxy());
  EXPECT_FALSE(StealthSpeculativeProxyConnects(masque, NS_OK));
}

TEST(StealthConnectTarget, ASpeculativeConnectionThroughAProxyHasTheProxyAndTheHashKeyOfTheRequestThatFollows)
{
  Kit k;
  nsCOMPtr<nsIURI> uri = UriOf("https://origin.test/");
  for (const ProxyKind& kind : kProxyKinds) {
    nsProxyInfo* proxy = k.Proxy(kind.mType, "gw.test", kind.mFlags);
    ASSERT_TRUE(proxy);
    for (bool anonymous : {false, true}) {
      RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(uri, proxy, OriginAttributes(), anonymous, nullptr);
      ASSERT_TRUE(ci.get());
      // Never a connection info with no proxy: it would be a connection from this host to the site.
      EXPECT_EQ(ci->ProxyInfo(), proxy) << kind.mType;
      EXPECT_EQ(ci->UsingHttpProxy(), kind.mHttpProxy) << kind.mType;
      EXPECT_EQ(ci->UsingConnect(), kind.mHttpProxy) << kind.mType;
      EXPECT_TRUE(ci->EndToEndSSL());
      EXPECT_STREQ(ci->Origin(), "origin.test");
      EXPECT_EQ(ci->OriginPort(), 443);
      EXPECT_EQ(ci->GetHttp3Disabled(), !kind.mHttp3Allowed) << kind.mType;
      RefPtr<nsHttpConnectionInfo> request =
          TheRequestsConnectionInfo(proxy, "origin.test", -1, "", OriginAttributes(), anonymous, kind.mHttp3Allowed);
      EXPECT_TRUE(ci->HashKey().Equals(request->HashKey())) << ci->HashKey().get() << " against " << request->HashKey().get();
      // A tunnel through an HTTP or HTTPS proxy is one the guard of the connection manager holds for the lookup; through a SOCKS proxy
      // the socket transport resolves, and nothing is held.
      EXPECT_EQ(NeedsTargetOn(kind, ci), kind.mHttpProxy) << kind.mType;
    }
  }

  // The key itself (nsHttpConnectionInfo::BuildHashKey): the proxy byte (P plain, T TLS, none for a transparent one), TLS to the origin, the
  // anonymous byte, the proxy and its (empty) credentials after the origin, and HTTP/3 off except behind SOCKS5.
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionInfo(uri, k.Proxy("http"), OriginAttributes(), false, nullptr)).get(),
               "PS.........[tlsflags0x00000000]origin.test:443 (http:gw.test:8080)[:][!h3]");
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionInfo(uri, k.Proxy("https"), OriginAttributes(), true, nullptr)).get(),
               "TSA........[tlsflags0x00000000]origin.test:443 (https:gw.test:8080)[:][!h3]");
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionInfo(uri, k.Proxy("socks", "gw.test", nsIProxyInfo::CARRIES_COHERENT_UDP), OriginAttributes(), false, nullptr)).get(),
               ".S.........[tlsflags0x00000000]origin.test:443 (socks:gw.test:8080)[:]");
  // The same SOCKS5 proxy of a road with no UDP: HTTP/3 is not allowed behind it.
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionInfo(uri, k.Proxy("socks"), OriginAttributes(), false, nullptr)).get(),
               ".S.........[tlsflags0x00000000]origin.test:443 (socks:gw.test:8080)[:][!h3]");
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionInfo(uri, k.Proxy("socks4"), OriginAttributes(), true, nullptr)).get(),
               ".SA........[tlsflags0x00000000]origin.test:443 (socks4:gw.test:8080)[:][!h3]");
}

TEST(StealthConnectTarget, TheHashKeyOfASpeculativeConnectionFollowsThePrivateWindowTheContainerAndTheUserOfTheRequest)
{
  Kit k;
  nsProxyInfo* proxy = k.Proxy("http");
  nsCOMPtr<nsIURI> uri = UriOf("https://user@origin.test:8443/");
  OriginAttributes attributes;
  attributes.mPrivateBrowsingId = 1;
  attributes.mUserContextId = 6;
  RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(uri, proxy, attributes, false, nullptr);
  ASSERT_TRUE(ci.get());
  EXPECT_TRUE(ci->GetPrivate());
  RefPtr<nsHttpConnectionInfo> request = TheRequestsConnectionInfo(proxy, "origin.test", 8443, "user", attributes, false);
  EXPECT_TRUE(ci->HashKey().Equals(request->HashKey())) << ci->HashKey().get() << " against " << request->HashKey().get();
  // The same through a SOCKS5 proxy, where HTTP/3 stays allowed.
  nsProxyInfo* socks = k.Proxy("socks", "gw.test", nsIProxyInfo::CARRIES_COHERENT_UDP);
  RefPtr<nsHttpConnectionInfo> viaSocks = StealthSpeculativeConnectionInfo(uri, socks, attributes, false, nullptr);
  ASSERT_TRUE(viaSocks.get());
  EXPECT_TRUE(viaSocks->HashKey().Equals(TheRequestsConnectionInfo(socks, "origin.test", 8443, "user", attributes, false, true)->HashKey()))
      << viaSocks->HashKey().get();
  // The controls: another container, another user and another port are other connections.
  OriginAttributes other = attributes;
  other.mUserContextId = 7;
  EXPECT_FALSE(ci->HashKey().Equals(TheRequestsConnectionInfo(proxy, "origin.test", 8443, "user", other, false)->HashKey()));
  EXPECT_FALSE(ci->HashKey().Equals(TheRequestsConnectionInfo(proxy, "origin.test", 8443, "", attributes, false)->HashKey()));
  EXPECT_FALSE(ci->HashKey().Equals(TheRequestsConnectionInfo(proxy, "origin.test", 443, "user", attributes, false)->HashKey()));
}

TEST(StealthConnectTarget, ASpeculativeConnectionToAnOriginWithNoHostHasNoConnectionInfo)
{
  Kit k;
  nsCOMPtr<nsIURI> uri = UriOf("about:blank");
  RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(uri, k.Proxy("http"), OriginAttributes(), false, nullptr);
  EXPECT_FALSE(ci.get());
}

TEST(StealthConnectTarget, TheConnectionOfAProxyIsNotUnderThePartitionKeyOfThePageUnlessThePrefAsksForIt)
{
  nsCOMPtr<nsIURI> uri = UriOf("https://origin.test/");
  OriginAttributes partitioned;
  partitioned.mUserContextId = 6;
  partitioned.SetPartitionKey(u"(https,site.test)"_ns);
  {
    // The default: nsHttpChannel gives the request the attributes of the regular principal when a proxy is set (nsHttpChannel.cpp:8188-8197).
    BoolPrefGuard off(kPartitionWithProxyPref, false);
    OriginAttributes attributes = StealthSpeculativeProxyAttributes(partitioned, true, uri);
    EXPECT_TRUE(attributes.mPartitionKey.IsEmpty());
    EXPECT_EQ(attributes.mUserContextId, 6u);
    // The same with attributes that came from a principal, not from the call.
    EXPECT_TRUE(StealthSpeculativeProxyAttributes(partitioned, false, uri).mPartitionKey.IsEmpty());
  }
  {
    // The control: with the pref true the request keeps the network-state attributes, and so does the connection.
    BoolPrefGuard on(kPartitionWithProxyPref, true);
    EXPECT_TRUE(StealthSpeculativeProxyAttributes(partitioned, true, uri).mPartitionKey.Equals(u"(https,site.test)"_ns));
    // Attributes that came with no key are given the one of the URI, as nsHttpHandler::SpeculativeConnectInternal gives them.
    OriginAttributes plain;
    EXPECT_FALSE(StealthSpeculativeProxyAttributes(plain, false, uri).mPartitionKey.IsEmpty());
    EXPECT_TRUE(StealthSpeculativeProxyAttributes(plain, true, uri).mPartitionKey.IsEmpty());
  }
}

TEST(StealthConnectTarget, TheChannelOfASpeculativeConnectionGivesTheConnectionInfoOfTheRequestThroughEveryKindOfProxy)
{
  EnsureTheHttpHandler();
  Kit k;
  Maybe<OriginAttributes> none;
  nsCOMPtr<nsIChannel> named = SpeculativeChannelTo("https://origin.test/");
  nsCOMPtr<nsIChannel> literal = SpeculativeChannelTo("https://198.51.100.4/");
  for (const ProxyKind& kind : kProxyKinds) {
    nsProxyInfo* proxy = k.Proxy(kind.mType, "gw.test", kind.mFlags);
    ASSERT_TRUE(proxy);
    // A name: through an HTTP or HTTPS proxy a tunnel the guard holds for the lookup, through a SOCKS proxy the connection the socket
    // transport resolves. The key is the one of the request, and the proxy is the proxy.
    RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionOfTheProxy(named, proxy, NS_OK, nullptr, none);
    ASSERT_TRUE(ci.get()) << kind.mType;
    EXPECT_EQ(ci->ProxyInfo(), proxy) << kind.mType;
    EXPECT_TRUE(ci->HashKey().Equals(TheRequestsConnectionInfo(proxy, "origin.test", -1, "", OriginAttributes(), false, kind.mHttp3Allowed)->HashKey()))
        << ci->HashKey().get();
    EXPECT_EQ(NeedsTargetOn(kind, ci), kind.mHttpProxy) << kind.mType;
    // An address: the tunnel of an HTTP or HTTPS proxy needs no lookup (the guard holds nothing) and the connection through a SOCKS proxy
    // is handed to the socket transport, as a request to the address is.
    RefPtr<nsHttpConnectionInfo> toAddress = StealthSpeculativeConnectionOfTheProxy(literal, proxy, NS_OK, nullptr, none);
    ASSERT_TRUE(toAddress.get()) << kind.mType;
    EXPECT_EQ(toAddress->ProxyInfo(), proxy) << kind.mType;
    EXPECT_STREQ(toAddress->Origin(), "198.51.100.4");
    EXPECT_FALSE(NeedsTargetOn(kind, toAddress)) << kind.mType;
    EXPECT_EQ(toAddress->UsingConnect(), kind.mHttpProxy) << kind.mType;
    EXPECT_TRUE(toAddress->HashKey().Equals(
        TheRequestsConnectionInfo(proxy, "198.51.100.4", -1, "", OriginAttributes(), false, kind.mHttp3Allowed)->HashKey()))
        << toAddress->HashKey().get();
  }
  // A plain-text origin through a SOCKS proxy: the TCP connection to the origin on its port, as the request opens it (no TLS to the
  // origin, no tunnel). Through an HTTP or HTTPS proxy it is not a connection ahead of the request, see the controls below.
  nsCOMPtr<nsIChannel> plainText = SpeculativeChannelTo("http://origin.test/");
  for (const ProxyKind& kind : kProxyKinds) {
    if (kind.mHttpProxy) {
      continue;
    }
    nsProxyInfo* proxy = k.Proxy(kind.mType, "gw.test", kind.mFlags);
    RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionOfTheProxy(plainText, proxy, NS_OK, nullptr, none);
    ASSERT_TRUE(ci.get()) << kind.mType;
    EXPECT_EQ(ci->ProxyInfo(), proxy) << kind.mType;
    EXPECT_FALSE(ci->EndToEndSSL()) << kind.mType;
    EXPECT_FALSE(ci->UsingHttpProxy()) << kind.mType;
    EXPECT_STREQ(ci->Origin(), "origin.test");
    EXPECT_EQ(ci->OriginPort(), 80);
    EXPECT_TRUE(ci->HashKey().Equals(
        TheRequestsConnectionInfo(proxy, "origin.test", 80, "", OriginAttributes(), false, kind.mHttp3Allowed, false)->HashKey()))
        << ci->HashKey().get();
  }
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionOfTheProxy(literal, k.Proxy("http"), NS_OK, nullptr, none)).get(),
               "PS.........[tlsflags0x00000000]198.51.100.4:443 (http:gw.test:8080)[:][!h3]");
  EXPECT_STREQ(KeyOf(StealthSpeculativeConnectionOfTheProxy(literal, k.Proxy("socks", "gw.test", nsIProxyInfo::CARRIES_COHERENT_UDP), NS_OK, nullptr, none)).get(),
               ".S.........[tlsflags0x00000000]198.51.100.4:443 (socks:gw.test:8080)[:]");
}

TEST(StealthConnectTarget, ASpeculativeConnectionBehindASocksProxyTakesTheAltSvcMappingOfTheOriginAsTheRequestDoes)
{
  EnsureTheHttpHandler();
  BoolPrefGuard http3("network.http.http3.enable", true);
  Kit k;
  // A host no other test asks for: the mapping is in the cache of the process for as long as this object lives.
  AltSvcOfTheOrigin altSvc("alt.test", 443, 8443);
  RefPtr<AltSvcMapping> mapping = gHttpHandler->GetAltServiceMapping("https"_ns, "alt.test"_ns, 443, false, OriginAttributes(), true, true);
  ASSERT_TRUE(mapping.get()) << "the cache of the handler holds no mapping for alt.test";
  nsCOMPtr<nsIURI> uri = UriOf("https://alt.test/");

  // SOCKS5 of a road whose UDP is whole: HttpBaseChannel::Http3Allowed is true, so the request takes the HTTP/3 mapping (the alternate
  // route and the token in the key), and so does the speculative connection, with the proxy.
  nsProxyInfo* socks5 = k.Proxy("socks", "gw.test", nsIProxyInfo::CARRIES_COHERENT_UDP);
  ASSERT_TRUE(socks5);
  for (bool anonymous : {false, true}) {
    RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(uri, socks5, OriginAttributes(), anonymous, gHttpHandler);
    ASSERT_TRUE(ci.get());
    EXPECT_EQ(ci->ProxyInfo(), socks5);
    EXPECT_TRUE(ci->IsHttp3());
    EXPECT_FALSE(ci->GetHttp3Disabled());
    RefPtr<nsHttpConnectionInfo> request = TheRequestsConnectionInfoOfTheMapping(mapping, socks5, OriginAttributes(), anonymous, true);
    EXPECT_TRUE(ci->HashKey().Equals(request->HashKey())) << ci->HashKey().get() << " against " << request->HashKey().get();
    EXPECT_NE(ci->HashKey().Find(" <ROUTE-via alt.test:8443>"_ns), kNotFound) << ci->HashKey().get();
    EXPECT_NE(ci->HashKey().Find(" {NPN-TOKEN h3}"_ns), kNotFound) << ci->HashKey().get();
    // The control: it is not the connection of an origin with no mapping.
    EXPECT_FALSE(ci->HashKey().Equals(
        TheRequestsConnectionInfo(socks5, "alt.test", -1, "", OriginAttributes(), anonymous, true)->HashKey()));
  }

  // SOCKS4: Http3Allowed is false, so the request asks the cache for no HTTP/3 mapping (the cache has only that one) and has the
  // connection info of an origin with no mapping, HTTP/3 off, and so has the speculative connection.
  nsProxyInfo* socks4 = k.Proxy("socks4");
  RefPtr<nsHttpConnectionInfo> viaSocks4 = StealthSpeculativeConnectionInfo(uri, socks4, OriginAttributes(), false, gHttpHandler);
  ASSERT_TRUE(viaSocks4.get());
  EXPECT_FALSE(viaSocks4->IsHttp3());
  EXPECT_TRUE(viaSocks4->GetHttp3Disabled());
  EXPECT_TRUE(viaSocks4->HashKey().Equals(
      TheRequestsConnectionInfo(socks4, "alt.test", -1, "", OriginAttributes(), false, false)->HashKey()))
      << viaSocks4->HashKey().get();

  // HTTP and HTTPS proxies: Alt-Svc does not accept them (AltSvcMapping::AcceptableProxy), so no mapping, as the request.
  for (const char* type : {"http", "https"}) {
    nsProxyInfo* proxy = k.Proxy(type);
    RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(uri, proxy, OriginAttributes(), false, gHttpHandler);
    ASSERT_TRUE(ci.get());
    EXPECT_FALSE(ci->IsHttp3()) << type;
    EXPECT_TRUE(ci->HashKey().Equals(TheRequestsConnectionInfo(proxy, "alt.test", -1, "", OriginAttributes(), false, false)->HashKey()))
        << ci->HashKey().get();
  }
}

namespace {
// TRRServiceBase is concrete but for four functions (the three of the DoH service and OnProxyConfigChanged of its callback); this one gives the helper that makes the connection info of the DoH server a
// public door, and nothing else.
class TheTRRServiceBase final : public TRRServiceBase {
 public:
  using TRRServiceBase::CreateConnInfoHelper;
  void GetURI(nsACString& aResult) override { aResult.Truncate(); }

 private:
  ~TheTRRServiceBase() = default;
  bool MaybeSetPrivateURI(const nsACString&) override { return false; }
  void ReadEtcHostsFile() override {}
  NS_IMETHOD OnProxyConfigChanged() override { return NS_OK; }
};
}  // namespace

// Red on the old code (5129f214ab): TRRServiceBase::CreateConnInfoHelper allowed HTTP/3 for the DoH server behind a direct proxy or none
// only (`proxyInfo ? proxyInfo->IsDirect() : true`, TRRServiceBase.cpp), so behind the SOCKS5 proxy of a road whose UDP is whole the
// mapping was asked for HTTP/3 not allowed and the connection info was not HTTP/3: the first assertion fails there. The DoH server goes
// the way the page goes (HttpBaseChannel::Http3Allowed). Behind a road with no UDP (no flag) HTTP/3 is not allowed for DoH either. The
// controls: no proxy, which is Mozilla's answer (allowed), and the HTTP, HTTPS and SOCKS4 proxies, which Alt-Svc does not accept.
TEST(StealthConnectTarget, TheDoHServerHasHttp3BehindASocks5RoadThatCarriesUdpOnly)
{
  EnsureTheHttpHandler();
  BoolPrefGuard http3("network.http.http3.enable", true);
  Kit k;
  AltSvcOfTheOrigin altSvc("trr-alt.test", 443, 8443);
  nsCOMPtr<nsIURI> uri = UriOf("https://trr-alt.test/");
  RefPtr<TheTRRServiceBase> base = new TheTRRServiceBase();

  RefPtr<nsHttpConnectionInfo> whole = base->CreateConnInfoHelper(uri, k.Proxy("socks", "gw.test", nsIProxyInfo::CARRIES_COHERENT_UDP));
  ASSERT_TRUE(whole.get());
  EXPECT_TRUE(whole->IsHttp3()) << whole->HashKey().get();

  RefPtr<nsHttpConnectionInfo> none = base->CreateConnInfoHelper(uri, k.Proxy("socks"));
  ASSERT_TRUE(none.get());
  EXPECT_FALSE(none->IsHttp3()) << none->HashKey().get();

  RefPtr<nsHttpConnectionInfo> direct = base->CreateConnInfoHelper(uri, nullptr);
  ASSERT_TRUE(direct.get());
  EXPECT_TRUE(direct->IsHttp3()) << direct->HashKey().get();

  for (const char* type : {"http", "https", "socks4"}) {
    RefPtr<nsHttpConnectionInfo> ci = base->CreateConnInfoHelper(uri, k.Proxy(type));
    ASSERT_TRUE(ci.get()) << type;
    EXPECT_FALSE(ci->IsHttp3()) << type;
  }
}

TEST(StealthConnectTarget, AFailedAnswerOfTheProxyServiceConnectsNothingForAContextWhoseProxyIsMandatory)
{
  EnsureTheHttpHandler();
  Kit k;
  Maybe<OriginAttributes> none;
  nsCOMPtr<nsIChannel> named = SpeculativeChannelTo("https://origin.test/");  // the default context, user context 0
  for (const char* type : {"http", "socks"}) {
    {
      // A context with a mandatory proxy ("*": every one, the default included): the request aborts, so no connection is opened and no
      // connection info is made, where Mozilla's code would open a direct one.
      ContextsWithProxyGuard mandatory("*=socks5,name,address,v4,v6:2001:db8::1"_ns);
      EXPECT_TRUE(StealthSpeculativeThroughProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)) << type;
      EXPECT_TRUE(StealthSpeculativeThroughProxy(named, nullptr, NS_ERROR_FAILURE, nullptr, none)) << type;
      EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)))
          << type;
    }
    {
      // The default context only, by its id: the same.
      ContextsWithProxyGuard byId("0=socks5,name,address,v4,v6:2001:db8::1"_ns);
      EXPECT_TRUE(StealthSpeculativeThroughProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)) << type;
    }
    {
      // The controls: no context has a proxy, or only another one, and a failed answer is Mozilla's to handle.
      ContextsWithProxyGuard empty(""_ns);
      EXPECT_FALSE(StealthSpeculativeThroughProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)) << type;
      ContextsWithProxyGuard other("7=socks5,name,address,v4,v6:2001:db8::1"_ns);
      EXPECT_FALSE(StealthSpeculativeThroughProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)) << type;
      EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, k.Proxy(type), NS_ERROR_FAILURE, nullptr, none)))
          << type;
    }
  }
}

TEST(StealthConnectTarget, ASpeculativeConnectionOfNoUserAtTheExitIsLeftToMozillasCode)
{
  EnsureTheHttpHandler();
  Kit k;
  Maybe<OriginAttributes> none;
  nsCOMPtr<nsIChannel> named = SpeculativeChannelTo("https://origin.test/");
  nsCOMPtr<nsIChannel> plain = SpeculativeChannelTo("http://origin.test/");
  nsProxyInfo* masque = k.Masque();
  ASSERT_TRUE(masque);
  // No connection info and no call to the connection manager: no proxy, a "direct" one, a MASQUE proxy, a failed answer of the proxy
  // service and no channel.
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, nullptr, NS_OK, nullptr, none)));
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, k.Proxy("direct"), NS_OK, nullptr, none)));
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, masque, NS_OK, nullptr, none)));
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(named, k.Proxy("http"), NS_ERROR_FAILURE, nullptr, none)));
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(nullptr, k.Proxy("http"), NS_OK, nullptr, none)));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(named, nullptr, NS_OK, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(named, k.Proxy("direct"), NS_OK, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(named, masque, NS_OK, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(named, k.Proxy("http"), NS_ERROR_FAILURE, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(named, k.Proxy("socks"), NS_ERROR_FAILURE, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(nullptr, k.Proxy("http"), NS_OK, nullptr, none));
  // A plain-text origin through an HTTP or HTTPS proxy is no tunnel: the request is the absolute URI on the connection to the proxy,
  // and Mozilla's code goes on with it.
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(plain, k.Proxy("http"), NS_OK, nullptr, none)));
  EXPECT_TRUE(HasNoConnectionInfo(StealthSpeculativeConnectionOfTheProxy(plain, k.Proxy("https"), NS_OK, nullptr, none)));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(plain, k.Proxy("http"), NS_OK, nullptr, none));
  EXPECT_FALSE(StealthSpeculativeThroughProxy(plain, k.Proxy("https"), NS_OK, nullptr, none));
}

// The RFC1918 ban of a speculative connection judges the site, never the proxy. Mozilla read the host of the proxy when there is one
// (HostIsLocalIPLiteral), and a proxy at a private address dropped every connection ahead, to any site.
const char* const kProxyTypes[] = {"http", "https", "socks", "socks4"};

TEST(StealthConnectTarget, ALocalProxyDoesNotMakeTheSiteALocalLiteral)
{
  Kit k;
  for (const char* type : kProxyTypes) {
    for (const char* site : {"198.51.100.4", "2001:db8::4", "origin.test"}) {
      EXPECT_FALSE(k.Conn(k.Proxy(type, "192.168.200.1"), site)->HostIsLocalIPLiteral()) << type << " " << site;
    }
  }
}

TEST(StealthConnectTarget, ALocalSiteIsALocalLiteralWhateverTheProxy)
{
  Kit k;
  for (const char* type : kProxyTypes) {
    for (const char* site : {"192.168.1.10", "fd00::1"}) {
      EXPECT_TRUE(k.Conn(k.Proxy(type, "198.51.100.65"), site)->HostIsLocalIPLiteral()) << type << " " << site;
    }
  }
}

// The controls: with no proxy the host is the origin, as before.
TEST(StealthConnectTarget, WithNoProxyTheLocalLiteralIsTheOrigin)
{
  Kit k;
  EXPECT_TRUE(k.Conn(nullptr, "192.168.1.10")->HostIsLocalIPLiteral());
  EXPECT_TRUE(k.Conn(nullptr, "fd00::1")->HostIsLocalIPLiteral());
  EXPECT_FALSE(k.Conn(nullptr, "198.51.100.4")->HostIsLocalIPLiteral());
  EXPECT_FALSE(k.Conn(nullptr, "origin.test")->HostIsLocalIPLiteral());
  EXPECT_STREQ(StealthConnectSiteHost(k.Conn(nullptr, "192.168.1.10"), "mozilla"), "mozilla");
}

// The socket of an HTTP or HTTPS proxy has the proxy for peer: it is not refused for the address of the proxy. A SOCKS socket has the
// site for peer, and a connection with no proxy the site: both keep the flag. The argument is Mozilla's (!Allow1918()); false: never.
TEST(StealthConnectTarget, TheSocketIsRefusedALocalPeerExceptWhenItsPeerIsAnHttpOrHttpsProxy)
{
  Kit k;
  EXPECT_TRUE(StealthConnectDisablesRfc1918(k.Conn(nullptr, "origin.test"), true));
  EXPECT_TRUE(StealthConnectDisablesRfc1918(k.Conn(k.Proxy("socks", "192.168.200.1"), "origin.test"), true));
  EXPECT_TRUE(StealthConnectDisablesRfc1918(k.Conn(k.Proxy("socks4", "192.168.200.1"), "origin.test"), true));
  EXPECT_FALSE(StealthConnectDisablesRfc1918(k.Conn(k.Proxy("http", "192.168.200.1"), "origin.test"), true));
  EXPECT_FALSE(StealthConnectDisablesRfc1918(k.Conn(k.Proxy("https", "192.168.200.1"), "origin.test"), true));
  for (nsHttpConnectionInfo* ci :
       {k.Conn(nullptr, "origin.test"), k.Conn(k.Proxy("socks"), "origin.test"), k.Conn(k.Proxy("socks4"), "origin.test"),
        k.Conn(k.Proxy("http"), "origin.test"), k.Conn(k.Proxy("https"), "origin.test")}) {
    EXPECT_FALSE(StealthConnectDisablesRfc1918(ci, false)) << ci->HashKey().get();
  }
}

// The flag DISABLE_RFC1918 judges an address. Behind a SOCKS proxy that is sent the name (TRANSPARENT_PROXY_RESOLVES_HOST, SOCKS4 too) the
// socket has none: Mozilla gives it the placeholder 0.0.0.0 (nsSocketTransport2.cpp:1015-1017), which counts as a local address
// (nsSocketTransport2.cpp:1399), so every speculative socket there, a preconnect and the fallback connection of HTTP/3 alike, was refused
// before it connected (the log of a session shows each ending in NS_ERROR_CONNECTION_REFUSED at its first write). The proxy resolves the
// name and no address of the user's network is in play, so no speculative socket is given the flag there. Where the socket has an address
// Mozilla's value stays: SOCKS that does not resolve the host, and no proxy. An HTTP or HTTPS proxy has none, as before.
// Red on the old code: StealthConnectDisablesRfc1918 answers true for any SOCKS proxy, so the first two EXPECT_FALSE fail.
TEST(StealthConnectTarget, ASpeculativeSocketBehindASocksProxyThatSendsTheNameIsNotGivenTheFlagThatJudgesAnAddress)
{
  Kit k;
  const uint32_t kName = nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST;
  for (const char* type : {"socks", "socks4"}) {
    nsHttpConnectionInfo* preconnect = k.Conn(k.Proxy(type, "gw.test", kName), "origin.test");
    RefPtr<nsHttpConnectionInfo> fallback = preconnect->Mutate().SetFallbackConnection(true).Finalize();
    ASSERT_TRUE(fallback->GetFallbackConnection());
    EXPECT_FALSE(StealthConnectDisablesRfc1918(preconnect, true)) << type << ": the preconnect of the user";
    EXPECT_FALSE(StealthConnectDisablesRfc1918(fallback, true)) << type << ": the fallback connection of HTTP/3";
    // The socket has an address where the transport resolves the host: Mozilla's value.
    nsHttpConnectionInfo* resolving = k.Conn(k.Proxy(type, "gw.test"), "origin.test");
    RefPtr<nsHttpConnectionInfo> resolvingFallback = resolving->Mutate().SetFallbackConnection(true).Finalize();
    EXPECT_TRUE(StealthConnectDisablesRfc1918(resolving, true)) << type;
    EXPECT_TRUE(StealthConnectDisablesRfc1918(resolvingFallback, true)) << type;
    EXPECT_FALSE(StealthConnectDisablesRfc1918(resolving, false)) << type;
  }
  nsHttpConnectionInfo* direct = k.Conn(nullptr, "origin.test");
  EXPECT_TRUE(StealthConnectDisablesRfc1918(direct, true)) << "no proxy: Mozilla's value";
  EXPECT_FALSE(StealthConnectDisablesRfc1918(direct, false));
  for (const char* type : {"http", "https"}) {
    for (uint32_t flags : {0u, kName}) {
      EXPECT_FALSE(StealthConnectDisablesRfc1918(k.Conn(k.Proxy(type, "gw.test", flags), "origin.test"), true)) << type;
    }
  }
}

// A tunnel whose resolved literal is a local address drops, unless the transaction allows it; no literal, a public one and a lookup
// not done pass.
TEST(StealthConnectTarget, ATunnelToALocalLiteralDropsUnlessTheTransactionAllowsRfc1918)
{
  Kit k;
  for (const char* type : {"http", "https"}) {
    for (const char* local : {"192.168.1.10", "10.0.0.7", "fd00::1"}) {
      nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type, "198.51.100.65"), "origin.test");
      StealthConnectSettle(ci, nsDependentCString(local));
      EXPECT_TRUE(StealthConnectLiteralIsRefused(ci, false)) << type << " " << local;
      EXPECT_FALSE(StealthConnectLiteralIsRefused(ci, true)) << type << " " << local;
    }
    for (const char* pub : {"203.0.113.7", "2001:db8::1"}) {
      nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type, "198.51.100.65"), "origin.test");
      StealthConnectSettle(ci, nsDependentCString(pub));
      EXPECT_FALSE(StealthConnectLiteralIsRefused(ci, false)) << type << " " << pub;
    }
    nsHttpConnectionInfo* none = k.Conn(k.Proxy(type, "198.51.100.65"), "origin.test");
    StealthConnectSettle(none, ""_ns);  // settled with no literal: the CONNECT names the origin
    EXPECT_FALSE(StealthConnectLiteralIsRefused(none, false)) << type;
    nsHttpConnectionInfo* notYet = k.Conn(k.Proxy(type, "198.51.100.65"), "origin.test");
    EXPECT_EQ(notYet->StealthConnectLiteralOf().mState, StealthConnectState::kNone);
    EXPECT_FALSE(StealthConnectLiteralIsRefused(notYet, false)) << type;
  }
}

// The guard itself, with no manager (a connection info with its literal settled or none needed never reaches it), and a speculative
// transaction made with no network: the absent allow1918 is false, as in DoSpeculativeConnectionInternal.
TEST(StealthConnectTarget, TheGuardDropsASpeculativeTunnelToALocalLiteralAndGivesTheRestToMozillasCode)
{
  Kit k;
  auto pending = [](nsHttpConnectionInfo* aCi, Maybe<bool> aAllow) {
    RefPtr<SpeculativeTransaction> trans = new SpeculativeTransaction(aCi, nullptr, 0, nullptr, false);
    if (aAllow) {
      trans->SetAllow1918(*aAllow);
    }
    return StealthConnectSpeculationPending(nullptr, nullptr, trans.get(), false);
  };
  nsHttpConnectionInfo* local = k.Conn(k.Proxy("https", "198.51.100.65"), "origin.test");
  StealthConnectSettle(local, "192.168.1.10"_ns);
  EXPECT_TRUE(pending(local, Nothing()));
  EXPECT_TRUE(pending(local, Some(false)));
  // allow1918 true: the ban does not drop it, and the tunnel is given to the transaction that drives it (the guard hands it to the manager,
  // which this test has none of: TestStealthTunnelSpeculation.cpp runs that with the real one).
  RefPtr<SpeculativeTransaction> allowed = new SpeculativeTransaction(local, nullptr, 0, nullptr, false);
  allowed->SetAllow1918(true);
  EXPECT_FALSE(StealthConnectLiteralIsRefused(local, true));
  RefPtr<SpeculativeTransaction> tunnelOfAllowed = StealthTunnelSpeculationFor(allowed.get());
  EXPECT_TRUE(tunnelOfAllowed);
  nsHttpConnectionInfo* pub = k.Conn(k.Proxy("https", "192.168.200.1"), "origin.test");
  StealthConnectSettle(pub, "203.0.113.7"_ns);
  // A public literal is not dropped by the ban. The tunnel to it is given to the transaction that drives it (StealthTunnelSpeculationFor),
  // which the guard hands to the manager: that call needs a manager, and TestStealthTunnelSpeculation.cpp runs it with the real one.
  RefPtr<SpeculativeTransaction> pubTrans = new SpeculativeTransaction(pub, nullptr, 0, nullptr, false);
  RefPtr<SpeculativeTransaction> tunnelOfPub = StealthTunnelSpeculationFor(pubTrans.get());
  EXPECT_TRUE(tunnelOfPub);
  // No literal and nothing to look up (a SOCKS proxy): Mozilla's code goes on.
  EXPECT_FALSE(pending(k.Conn(k.Proxy("socks", "192.168.200.1"), "origin.test"), Nothing()));
}

// doh: the preconnect through a proxy asks for the HTTPS record as Mozilla's speculative connect does. The speculative connection of
// a proxy goes through nsHttpHandler::MaybeSpeculativeConnectWithHTTPSRR with the value of StealthSpeculativeAsksForHTTPSRR: ECH on
// (EchConfigEnabled, the value of SpeculativeConnectInternal) and no tunnel, because the channel that follows keeps the record off inside a
// CONNECT. A SOCKS proxy has none (SOCKS5 and SOCKS4), and the tunnel of an HTTP or HTTPS proxy is the case that does not ask. The old call
// (gHttpHandler->SpeculativeConnect with no record) is held by the node test in juggler/tests; the value is run here.
// The proxies and the connection infos here are of context 0, which is outside the roads of the session (network.trr.stealth.roads has no
// value by default: StealthPrefList.yaml), so the tunnels keep the record off here; the tunnels of the session are the next test's.
TEST(StealthConnectTarget, ThePreconnectThroughAProxyAsksForTheHttpsRecordAsMozillasSpeculativeConnectDoes)
{
  Kit k;
  nsHttpConnectionInfo* socks5 = k.Conn(k.Proxy("socks"), "origin.test");
  nsHttpConnectionInfo* socks4 = k.Conn(k.Proxy("socks4"), "origin.test");
  nsHttpConnectionInfo* http = k.Conn(k.Proxy("http"), "origin.test");
  nsHttpConnectionInfo* https = k.Conn(k.Proxy("https"), "origin.test");
  // The premise: only the tunnels are CONNECT.
  ASSERT_FALSE(socks5->UsingConnect());
  ASSERT_FALSE(socks4->UsingConnect());
  ASSERT_TRUE(http->UsingConnect());
  ASSERT_TRUE(https->UsingConnect());

  {
    BoolPrefGuard echOn("network.dns.echconfig.enabled", true);
    EXPECT_TRUE(nsHttpHandler::EchConfigEnabled());
    EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(socks5)) << "SOCKS5 asks for the record";
    EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(socks4)) << "SOCKS4 asks for the record";
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(http)) << "a tunnel through an HTTP proxy keeps the record off, as the channel does";
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(https)) << "a tunnel through an HTTPS proxy keeps the record off, as the channel does";
  }
  {
    // The control: with ECH off no connection asks, as in Mozilla.
    BoolPrefGuard echOff("network.dns.echconfig.enabled", false);
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(socks5));
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(socks4));
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(http));
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(https));
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The transactions held for the lookup of their origin, real ones, as the connection manager gives them to the guard. The timings of a
// transaction are Mozilla's (the prefetch of the channel gives the DNS of the page, TRRServiceChannel and nsHttpChannel); nothing here
// reads or sets them. The manager's two answers are the only stand-ins.

namespace {

// The head of a real transaction of these tests, and whether the transaction has closed. A transaction holds its head by a weak pointer (in the
// product it is the head of the channel, which outlives it) and the manager and its connection can hold the transaction after the test that made
// it, so a head lives as long as the process.
struct ClosableHead : nsHttpRequestHead {
  Atomic<bool> mClosed{false};
};

ClosableHead* NewHead() {
  static std::deque<ClosableHead>* sHeads = new std::deque<ClosableHead>();
  return &sHeads->emplace_back();
}

// The observer of the close of a transaction, which the socket thread calls: it marks the head and wakes the main thread.
auto MarkClosed(ClosableHead* aHead) {
  return [aHead](auto&&) {
    aHead->mClosed = true;
    NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthConnectTarget::Closed", [] {}));
  };
}

// The transactions a test gave to the manager. The test ends when each of them has closed: whatever is still open is cancelled, and the main
// thread spins until the socket thread has closed it.
class ClosedBeforeTheTestEnds final {
 public:
  void Add(nsHttpTransaction* aTransaction) { mGiven.AppendElement(aTransaction); }

  ~ClosedBeforeTheTestEnds() {
    for (const RefPtr<nsHttpTransaction>& trans : mGiven) {
      if (!Closed(trans)) {
        EXPECT_NS_SUCCEEDED(gHttpHandler->ConnMgr()->CancelTransaction(trans, NS_BINDING_ABORTED));
      }
    }
    SpinEventLoopUntil("TestStealthConnectTarget: every transaction given to the manager closes"_ns, [&]() -> bool {
      return std::all_of(mGiven.begin(), mGiven.end(), [](const RefPtr<nsHttpTransaction>& aTrans) { return Closed(aTrans); });
    });
  }

 private:
  static bool Closed(nsHttpTransaction* aTransaction) { return static_cast<const ClosableHead*>(aTransaction->RequestHead())->mClosed; }

  nsTArray<RefPtr<nsHttpTransaction>> mGiven;
};

// A real transaction, as TestHappyEyeballsConnectionAttempt makes one.
already_AddRefed<nsHttpTransaction> MakeTransaction(nsHttpConnectionInfo* aCi) {
  ClosableHead* aHead = NewHead();
  aHead->SetMethod("GET"_ns);
  aHead->SetVersion(HttpVersion::v1_1);
  aHead->SetRequestURI("/"_ns);
  RefPtr<nsHttpTransaction> trans = new nsHttpTransaction();
  nsCOMPtr<nsITransportEventSink> sink = MakeTransportEventSink();
  nsresult rv = trans->Init(0, aCi, aHead, /*reqBody*/ nullptr, /*reqContentLength*/ 0, /*target*/ gSocketTransportService,
                            /*callbacks*/ nullptr, /*eventsink*/ sink.get(), /*browserId*/ 0, HttpTrafficCategory::eInvalid,
                            /*requestContext*/ nullptr, ClassOfService(), /*initialRwin*/ 0, /*responseTimeoutEnabled*/ false,
                            /*channelId*/ 0, /*transactionObserver*/ MarkClosed(aHead), nsILoadInfo::IPAddressSpace::Unknown, LNAPerms{});
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  return trans.forget();
}

// Runs aFn on the socket thread, where the connection manager works with the transactions, and waits for it.
void RunOnSts(std::function<void()>&& aFn) {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  ASSERT_TRUE(NS_SUCCEEDED(rv) && http);
  nsCOMPtr<nsIEventTarget> sts = gSocketTransportService;
  ASSERT_TRUE(sts);
  NS_DispatchAndSpinEventLoopUntilComplete("TestStealthConnectTarget"_ns, sts,
                                           NS_NewRunnableFunction("TestStealthConnectTarget", std::move(aFn)));
}

// The end of a lookup for real transactions: the manager's answers are recorded.
struct Outcome {
  int mProcessed = 0;
  int mClosed = 0;
  nsresult mCloseError = NS_OK;
};

void Finish(nsHttpConnectionInfo* aCi, nsresult aStatus, Outcome& aOutcome) {
  StealthConnectFinishTransactions(
      aCi, aStatus,
      [&aOutcome](nsHttpTransaction*) {
        ++aOutcome.mProcessed;
        return NS_OK;
      },
      [&aOutcome](nsHttpTransaction*, nsresult aError) {
        ++aOutcome.mClosed;
        aOutcome.mCloseError = aError;
      });
}

}  // namespace

// The end of the lookup, answered: every transaction held while it ran goes back to the manager once, and none is closed.
TEST(StealthConnectTarget, TheEndOfTheLookupGivesEveryHeldTransactionBackToTheManagerOnce)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> first = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> second = MakeTransaction(ci);
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, first));
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, second));
    EXPECT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 2u);

    Outcome outcome;
    Finish(ci, NS_OK, outcome);
    EXPECT_EQ(outcome.mProcessed, 2);
    EXPECT_EQ(outcome.mClosed, 0);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
    Finish(ci, NS_OK, outcome);
    EXPECT_EQ(outcome.mProcessed, 2) << "a second end of the lookup answers nobody";
  });
}

// The end of the lookup, failed: the transaction held is closed with the error of the lookup, and the manager does not get it.
TEST(StealthConnectTarget, ALookupThatFailsClosesTheHeldTransactionWithItsError)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "hidden.onion");
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, trans));

    Outcome outcome;
    Finish(ci, NS_ERROR_UNKNOWN_HOST, outcome);
    EXPECT_EQ(outcome.mProcessed, 0);
    EXPECT_EQ(outcome.mClosed, 1);
    EXPECT_EQ(outcome.mCloseError, NS_ERROR_UNKNOWN_HOST);
  });
}

// A transaction to a name whose literal is settled is not held: the guard lets the manager go on with it.
TEST(StealthConnectTarget, ATransactionToAnAlreadyResolvedNameIsNotHeld)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    StealthConnectSettle(ci, "203.0.113.7"_ns);
    RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
    EXPECT_FALSE(StealthConnectTargetPending(nullptr, trans));
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
  });
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The DNS timings of a transaction held for the lookup of its origin. A page reads them as domainLookupStart and domainLookupEnd of the
// resource timing, and behind an HTTP or an HTTPS proxy they are Mozilla's: the transaction gets the ones the connection to the proxy
// hands over (nsHttpTransaction::BootstrapTimings, from HttpConnectionBase::HandOffConnectPhase), and the prefetch of the channel gives
// the DNS of the page. Holding a transaction for the lookup, and the end of that lookup, write no DNS time on it. Each test below runs the
// same real transaction beside a control that is never held, and what Mozilla gives the control is what the held one must have.

namespace {

// The timings a new connection to the proxy hands to the transaction it is activated with: the lookup of the proxy, then the connect
// phase. They are offsets from now, so that none equals a time taken by the lookup of the origin.
TimingStruct ProxyTimings() {
  const TimeStamp base = TimeStamp::Now();
  TimingStruct times;
  times.domainLookupStart = base + TimeDuration::FromMilliseconds(5);
  times.domainLookupEnd = base + TimeDuration::FromMilliseconds(6);
  times.connectStart = base + TimeDuration::FromMilliseconds(7);
  times.tcpConnectEnd = base + TimeDuration::FromMilliseconds(8);
  times.secureConnectionStart = base + TimeDuration::FromMilliseconds(9);
  times.connectEnd = base + TimeDuration::FromMilliseconds(10);
  return times;
}

// The DNS and connect timings of aGot are the ones of aWant, field by field.
void ExpectSameConnectionTimings(const TimingStruct& aGot, const TimingStruct& aWant, const char* aWhat) {
  EXPECT_TRUE(aGot.domainLookupStart == aWant.domainLookupStart) << aWhat << ": domainLookupStart";
  EXPECT_TRUE(aGot.domainLookupEnd == aWant.domainLookupEnd) << aWhat << ": domainLookupEnd";
  EXPECT_TRUE(aGot.connectStart == aWant.connectStart) << aWhat << ": connectStart";
  EXPECT_TRUE(aGot.tcpConnectEnd == aWant.tcpConnectEnd) << aWhat << ": tcpConnectEnd";
  EXPECT_TRUE(aGot.secureConnectionStart == aWant.secureConnectionStart) << aWhat << ": secureConnectionStart";
  EXPECT_TRUE(aGot.connectEnd == aWant.connectEnd) << aWhat << ": connectEnd";
}

}  // namespace

// A page reads domainLookupStart and domainLookupEnd of a request behind an HTTPS proxy, and the connection to the proxy hands them to
// the transaction when it is activated (nsHttpTransaction::BootstrapTimings): they are the lookup of the proxy, the connect phase is the
// connection's. A transaction that waited for the lookup of its origin has the same times as one that did not wait: the hold and the end
// of the lookup write no DNS time on it, so nothing of ours is left for BootstrapTimings to replace or to keep.
// What holds today: StealthConnectTarget.cpp has no code that times the hold, the end of the lookup or the hand-over of the connection's
// times (juggler/tests/the_connect_of_a_proxied_tunnel_names_the_address_the_browser_resolved.test.mjs reads the source for it), so the
// first EXPECT_TRUE (domainLookupStart is null after the hold) is true and what BootstrapTimings gives is Mozilla's own: the times of the
// connection to the proxy. A guard that wrote a start or an end on the transaction, or kept it over the connection's, turns these red.
TEST(StealthConnectTarget, TheHoldForTheLookupAndItsEndWriteNoDnsTimeAndBootstrapTimingsGivesTheTimesOfTheConnectionToTheProxy)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> control = MakeTransaction(ci);

    EXPECT_TRUE(StealthConnectTargetPending(nullptr, trans));
    EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << "the hold writes no start";
    EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull());
    // As in production, the held transaction goes back to the manager once the lookup is over, and is activated after that.
    Outcome outcome;
    Finish(ci, NS_OK, outcome);
    ASSERT_EQ(outcome.mProcessed, 1);
    EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << "the end of the lookup writes no start";
    EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull()) << "the end of the lookup writes no end";

    const TimingStruct proxy = ProxyTimings();
    trans->BootstrapTimings(proxy);
    control->BootstrapTimings(proxy);
    ExpectSameConnectionTimings(control->Timings(), proxy, "the control, as Mozilla gives it");
    ExpectSameConnectionTimings(trans->Timings(), control->Timings(), "the held transaction");
    EXPECT_TRUE(trans->GetDomainLookupStart() == proxy.domainLookupStart) << "the lookup of the proxy, not one of ours";
    EXPECT_TRUE(trans->GetDomainLookupEnd() == proxy.domainLookupEnd);
    EXPECT_TRUE(trans->GetConnectStart() == proxy.connectStart);
  });
}

// The connectStart of every connection opened for one who waited for the lookup is the end of that lookup, the moment the connection was
// decided: at a user at home Happy Eyeballs takes it there (HappyEyeballsConnectionAttempt.cpp:591-592), ours reaches its socket later. One
// that did not wait keeps the start of its socket, and one who waited is served once. Read as a page reads it, on the request the connection
// hands its connect phase to.
TEST(StealthConnectTarget, AConnectionOpenedForOneWhoWaitedForTheLookupStartsWhereTheLookupEnds)
{
  Kit k;
  // A speculative connection is held on a road only.
  PrefGuard roads("network.trr.stealth.roads", "0=http,address,v4"_ns);
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    StealthConnectLiteral& target = ci->StealthConnectLiteralOf();
    target.mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> held = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> heldToo = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> other = MakeTransaction(ci);
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, held));
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, heldToo));
    // Two speculative connections wait for the same lookup.
    const auto nothing = [](nsresult) {};
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, nothing, nothing));
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, nothing, nothing));
    Outcome outcome;
    Finish(ci, NS_OK, outcome);
    ASSERT_EQ(outcome.mProcessed, 2);
    const TimeStamp now = TimeStamp::Now();
    const TimeStamp decided = now - TimeDuration::FromMilliseconds(5);
    target.mLookupStart = now - TimeDuration::FromMilliseconds(10);
    target.mLookupEnd = decided;
    TimingStruct socket;
    socket.connectStart = decided + TimeDuration::FromMilliseconds(2);
    socket.tcpConnectEnd = now - TimeDuration::FromMilliseconds(1);
    socket.connectEnd = now;

    // What SetupConn does for a connection opened for aTrans, then what its activation does for the request aRequest.
    const auto read = [&](nsAHttpTransaction* aTrans, NullHttpTransaction* aNullTrans, nsHttpTransaction* aRequest) {
      RefPtr<nsHttpConnection> conn = new nsHttpConnection();
      // Its destructor reads its connection info: the one of the test, given the way Firefox gives it, with a connection that failed, so no
      // socket is asked for. Close at the end lets the connection go: its TLS handshaker holds it until then.
      EXPECT_NS_SUCCEEDED(conn->Init(ci, 0, nullptr, nullptr, nullptr, false, NS_ERROR_NOT_CONNECTED, nullptr, 0, false));
      conn->BootstrapTimings(aNullTrans ? aNullTrans->Timings() : socket);
      StealthConnectDnsPhase(conn, aTrans, aNullTrans, socket);
      conn->HandOffConnectPhase(aRequest);
      conn->Close(NS_ERROR_ABORT);
    };
    read(held, nullptr, held);
    EXPECT_TRUE(held->GetConnectStart() == decided);
    EXPECT_TRUE(held->GetDomainLookupEnd() == decided);
    EXPECT_TRUE(held->Timings().connectEnd == socket.connectEnd) << "only the start is the decision";
    read(heldToo, nullptr, heldToo);
    EXPECT_TRUE(heldToo->GetConnectStart() == decided) << "every one who waited, not the first alone";
    read(other, nullptr, other);
    EXPECT_TRUE(other->GetConnectStart() == socket.connectStart) << "it did not wait";
    read(held, nullptr, held);
    EXPECT_TRUE(held->GetConnectStart() == socket.connectStart) << "served once";

    // Each of the next two connections made ahead starts at the decision, the third where its socket does.
    for (int made = 0; made < 3; ++made) {
      RefPtr<NullHttpTransaction> ahead = new NullHttpTransaction(ci, nullptr, 0);
      ahead->OnTransportStatus(nullptr, NS_NET_STATUS_CONNECTING_TO, 0);
      RefPtr<nsHttpTransaction> page = MakeTransaction(ci);
      read(ahead, ahead, page);
      EXPECT_TRUE(page->GetConnectStart() == (made < 2 ? decided : ahead->Timings().connectStart)) << made;
    }
    EXPECT_TRUE(target.mLookupEnd == decided) << "nothing writes the end of the lookup again";
  });
}

// A second transaction to the same name arrives while the lookup runs, and waits for it with the first. A page reads its DNS times as
// those of any request: none, until the connection to the proxy hands them over. The arrival writes no time on it, neither the start nor
// the end, and the same holds for the first one and for what the end of the lookup does to both.
// What holds today: the arrival of a transaction and the end of the lookup write no DNS time (the guard has no code that does), so the
// EXPECT_TRUE that the start of the second is null and the one on the end after Finish are true; a guard that timed the arrival or the end
// turns them red.
TEST(StealthConnectTarget, ATransactionArrivingWhileTheLookupRunsIsHeldWithNoDnsTimeOfItsOwn)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> first = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> second = MakeTransaction(ci);
    RefPtr<nsHttpTransaction> control = MakeTransaction(ci);

    EXPECT_TRUE(StealthConnectTargetPending(nullptr, first));
    EXPECT_TRUE(StealthConnectTargetPending(nullptr, second));
    EXPECT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 2u) << "both wait for the one lookup";
    for (nsHttpTransaction* trans : {first.get(), second.get()}) {
      ExpectSameConnectionTimings(trans->Timings(), control->Timings(), "held while the lookup runs");
      EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << "the arrival writes no start";
      EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull()) << "nothing writes an end while the lookup runs";
    }

    Outcome outcome;
    Finish(ci, NS_OK, outcome);
    ASSERT_EQ(outcome.mProcessed, 2);
    for (nsHttpTransaction* trans : {first.get(), second.get()}) {
      ExpectSameConnectionTimings(trans->Timings(), control->Timings(), "after the end of the lookup");
      EXPECT_TRUE(trans->GetDomainLookupStart().IsNull());
      EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull()) << "the end of the lookup writes no end";
    }
  });
}

// A transaction on a connection already used is handed an empty TimingStruct (HttpConnectionBase::HandOffConnectPhase,
// HttpConnectionBase.cpp:76-79), so a page reads no lookup and no connect phase for it, as for any request on a reused connection. That
// holds behind an HTTP and an HTTPS proxy for a transaction that waited for the lookup of its origin, because the wait wrote no DNS time on
// it: before the connection hands anything over it has none, and BootstrapTimings gives it what it gives the control, which is nothing.
// Behind a SOCKS proxy the transaction is never held, and the control of the case is a transaction with a lookup of its own socket.
// What holds today: the wait writes neither a start nor an end (the guard has no code that does), so the EXPECT_TRUE that the start is
// null before the connection hands over its timings is true, for "https" and for "http"; a guard that timed the wait turns it red.
TEST(StealthConnectTarget, ATransactionHeldForTheLookupHasNoDnsTimeBeforeAndNoneFromAConnectionAlreadyUsed)
{
  Kit k;
  for (const char* type : {"https", "http"}) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type), "origin.test", /* aTls */ true);
    RunOnSts([&] {
      ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
      RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
      RefPtr<nsHttpTransaction> control = MakeTransaction(ci);
      EXPECT_TRUE(StealthConnectTargetPending(nullptr, trans)) << type;
      Outcome outcome;
      Finish(ci, NS_OK, outcome);
      ASSERT_EQ(outcome.mProcessed, 1) << type;
      EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << type << ": the wait writes no start";
      EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull()) << type << ": the wait writes no end";

      trans->BootstrapTimings(TimingStruct());
      control->BootstrapTimings(TimingStruct());
      EXPECT_TRUE(control->GetDomainLookupStart().IsNull()) << type << ": Mozilla reports no lookup on a reused connection";
      EXPECT_TRUE(control->GetConnectStart().IsNull()) << type;
      ExpectSameConnectionTimings(trans->Timings(), control->Timings(), type);
      EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << type;
      EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull()) << type;
      EXPECT_TRUE(trans->GetConnectStart().IsNull()) << type;
    });
  }

  // Control: the same behind a SOCKS proxy, with a transaction that was not held and has a lookup of its own socket
  // (nsHttpTransaction::OnTransportStatus writes it): the empty timings of the connection replace it, as Mozilla does.
  nsHttpConnectionInfo* socks = k.Conn(k.Proxy("socks"), "origin.test");
  RunOnSts([&] {
    RefPtr<nsHttpTransaction> trans = MakeTransaction(socks);
    const TimeStamp now = TimeStamp::Now();
    trans->SetDomainLookupStart(now - TimeDuration::FromMilliseconds(120), false);
    trans->SetDomainLookupEnd(now - TimeDuration::FromMilliseconds(1), false);
    trans->BootstrapTimings(TimingStruct());
    EXPECT_TRUE(trans->GetDomainLookupStart().IsNull());
    EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull());
    EXPECT_TRUE(trans->GetConnectStart().IsNull());
  });
}

// Whatever DNS times a transaction has of its own when the connection hands over its timings (none, as after nsHttpTransaction::Restart,
// which clears mTimings; a start and no end; a start after the end; or a whole lookup), BootstrapTimings gives it the ones of the
// connection, as it gives them to every transaction: the times a page reads are Mozilla's, never a choice of ours. The transaction that
// waited for the lookup of its origin and a transaction behind a SOCKS proxy get the same as a control that was never held.
// What holds today: the hold writes no start (the first EXPECT_TRUE, domainLookupStart is null after the hold) and BootstrapTimings has no
// hook of ours, so even a whole own lookup is replaced by the connection's times and the comparison with the control holds for all four
// cases. A hook that kept the own start and end over the connection's turns the whole-lookup case red.
TEST(StealthConnectTarget, OwnLookupTimesWhateverTheyAreAreReplacedByTheTimesOfTheConnectionAsMozillaDoes)
{
  Kit k;
  nsHttpConnectionInfo* https = k.Conn(k.Proxy("https"), "origin.test");
  nsHttpConnectionInfo* socks = k.Conn(k.Proxy("socks"), "origin.test");
  for (nsHttpConnectionInfo* ci : {https, socks}) {
    RunOnSts([&] {
      RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
      RefPtr<nsHttpTransaction> control = MakeTransaction(ci);
      if (ci == https) {
        // The real hold, then the end of the lookup.
        ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
        ASSERT_TRUE(StealthConnectTargetPending(nullptr, trans));
        Outcome outcome;
        Finish(ci, NS_OK, outcome);
        ASSERT_EQ(outcome.mProcessed, 1);
        EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << "the hold and the end of the lookup write no DNS time";
        EXPECT_TRUE(trans->GetDomainLookupEnd().IsNull());
      }
      const TimeStamp now = TimeStamp::Now();
      const TimeStamp earlier = now - TimeDuration::FromMilliseconds(120);
      const TimeStamp later = now - TimeDuration::FromMilliseconds(1);
      struct Lookup {
        const char* mCase;
        TimeStamp mStart;
        TimeStamp mEnd;
      };
      for (const Lookup& own : {Lookup{"i: none", TimeStamp(), TimeStamp()}, Lookup{"ii: not over", earlier, TimeStamp()},
                                Lookup{"iii: reversed", later, earlier}, Lookup{"iv: whole", earlier, later}}) {
        const TimingStruct proxy = ProxyTimings();
        trans->SetDomainLookupStart(own.mStart, false);
        trans->SetDomainLookupEnd(own.mEnd, false);
        trans->BootstrapTimings(proxy);
        control->BootstrapTimings(proxy);

        ExpectSameConnectionTimings(control->Timings(), proxy, own.mCase);
        ExpectSameConnectionTimings(trans->Timings(), control->Timings(), own.mCase);
        EXPECT_TRUE(trans->GetDomainLookupStart() == proxy.domainLookupStart) << own.mCase;
        EXPECT_TRUE(trans->GetDomainLookupEnd() == proxy.domainLookupEnd) << own.mCase;
        EXPECT_TRUE(trans->GetConnectStart() == proxy.connectStart) << own.mCase;
      }
    });
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// doh: the DNS strategy of a request is the origin's where its lookup goes to the session's DoH. Mozilla gives the browser the DNS of the
// origin (PROXY_DNS_STRATEGY_ORIGIN) only behind a "socks" proxy (GetProxyDNSStrategyHelper); behind socks4, http and https it leaves the name
// to the proxy and the prefetch of the channel does not start. The session resolves every name by DoH through the proxy of the context, so the
// strategy is ORIGIN wherever StealthLookupGoesToSessionDoH says the lookup of the origin goes there, and Mozilla's value everywhere else.
// The real course: a channel the http protocol handler makes for a proxy (NewProxiedChannel), whose strategy nsHttpChannel gives to its
// prefetch, to the HTTPS-only upgrade and to the speculative connection.

namespace {

// The channel the network service makes after the proxy answer: the http protocol handler's NewProxiedChannel with the proxy (flags 0,
// as the proxy of a session has them) and the load info of a document of the container aUserContextId. aProxy null: no proxy. The request
// is https:// (aTls) or http://; aWithConnectionInfo: the connection info nsHttpChannel::BeginConnect gives the channel before it reads the
// strategy (the host, the port of the scheme, the attributes, the proxy, the end-to-end TLS of an https:// request); false: the channel
// as it is before BeginConnect has chosen. aConnectionInfo, when given, gets the connection info the channel was given (null without one).
// aHost is the host of the request (a test that resolves the name takes one of its own, so that no record of another test answers it).
already_AddRefed<nsIChannel> ChannelThrough(nsProxyInfo* aProxy, uint32_t aUserContextId, bool aTls = true, bool aWithConnectionInfo = true,
                                            RefPtr<nsHttpConnectionInfo>* aConnectionInfo = nullptr, const char* aHost = "origin.test") {
  nsCOMPtr<nsIURI> uri = UriOf(nsPrintfCString("%s://%s/", aTls ? "https" : "http", aHost).get());
  OriginAttributes attributes;
  attributes.mUserContextId = aUserContextId;
  RefPtr<BasePrincipal> principal = BasePrincipal::CreateContentPrincipal(uri, attributes);
  nsCOMPtr<nsIChannel> seed;
  EXPECT_EQ(NS_NewChannel(getter_AddRefs(seed), uri, principal.get(), nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL,
                          nsIContentPolicy::TYPE_OTHER),
            NS_OK);
  nsCOMPtr<nsILoadInfo> loadInfo = seed ? seed->LoadInfo() : nullptr;
  nsresult rv;
  nsCOMPtr<nsIProxiedProtocolHandler> handler = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && handler);
  nsCOMPtr<nsIChannel> channel;
  if (handler && loadInfo) {
    EXPECT_EQ(handler->NewProxiedChannel(uri, aProxy, 0, nullptr, loadInfo, getter_AddRefs(channel)), NS_OK);
  }
  nsCOMPtr<nsIHttpChannelInternal> internal = do_QueryInterface(channel);
  if (aWithConnectionInfo && internal) {
    RefPtr<nsHttpConnectionInfo> ci =
        new nsHttpConnectionInfo(nsDependentCString(aHost), aTls ? 443 : 80, ""_ns, ""_ns, aProxy, attributes, aTls);
    internal->SetConnectionInfo(ci);
    if (aConnectionInfo) {
      *aConnectionInfo = ci;
    }
  }
  return channel.forget();
}

nsIHttpChannelInternal::ProxyDNSStrategy StrategyOf(nsIChannel* aChannel) {
  nsCOMPtr<nsIHttpChannelInternal> internal = do_QueryInterface(aChannel);
  EXPECT_TRUE(internal);
  nsIHttpChannelInternal::ProxyDNSStrategy strategy = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY;
  if (internal) {
    EXPECT_EQ(internal->GetProxyDNSStrategy(&strategy), NS_OK);
  }
  return strategy;
}

// The DNS service creates the TRR service when it starts, and the decision of the session reads that service: a test that asserts a
// strategy asserts first that the service exists, so that it does not pass because the decision had nothing to read.
void StartTheDNSServiceWithItsTRRService() {
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns) << "no DNS service";
  ASSERT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
}

// The name of the DoH server of the TRR service for the length of a test, put back as it was.
class DohServerGuard {
 public:
  DohServerGuard(nsIDNSService* aDns, const nsACString& aUri) : mDns(aDns) {
    mDns->GetCurrentTrrURI(mOld);
    EXPECT_EQ(mDns->SetDetectedTrrURI(aUri), NS_OK);
    // The service ignores the call when network.trr.uri has a value: the name of the server must be the one asked for, or the tests
    // that read it would pass without a server to compare with.
    nsAutoCString current;
    EXPECT_EQ(mDns->GetCurrentTrrURI(current), NS_OK);
    EXPECT_TRUE(current.Equals(aUri)) << "the DoH server was not set: " << current.get();
  }
  ~DohServerGuard() { mDns->SetDetectedTrrURI(mOld); }

 private:
  nsCOMPtr<nsIDNSService> mDns;
  nsAutoCString mOld;
};

}  // namespace

// Red on the old code: a channel through a socks4, an HTTP or an HTTPS proxy of a context the session proxies has the strategy PROXY
// (GetProxyDNSStrategyHelper, nsHttp.cpp:1181), so its origin is not prefetched and not asked for the HTTPS record; with the decision of
// the session it is ORIGIN, as it is through "socks". Context 6 and 7 have an entry in network.trr.stealth.roads.
TEST(StealthConnectTarget, TheDnsStrategyOfAProxyTheBrowserResolvesForIsTheOrigins)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  Kit k;
  for (uint32_t context : {6u, 7u}) {
    for (const char* type : {"socks4", "http", "https"}) {
      nsCOMPtr<nsIChannel> channel = ChannelThrough(k.Proxy(type), context);
      ASSERT_TRUE(channel) << type;
      nsCOMPtr<nsIProxiedChannel> proxied = do_QueryInterface(channel);
      nsCOMPtr<nsIProxyInfo> proxyInfo;
      ASSERT_TRUE(proxied && NS_SUCCEEDED(proxied->GetProxyInfo(getter_AddRefs(proxyInfo))) && proxyInfo) << type << ": the premise, a proxy";
      EXPECT_EQ(StrategyOf(channel), nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN) << type << " in context " << context;
    }
  }
}

// The control of the decision and the rule of D3: a context outside the list does not resolve by the session's DoH, so its strategy stays
// Mozilla's: PROXY behind socks4, an HTTP and an HTTPS proxy, ORIGIN behind "socks" (which Mozilla gives it) and with no proxy at all. "socks"
// is ORIGIN in a context of the list as well.
TEST(StealthConnectTarget, TheDnsStrategyOfAContextOutsideTheListStaysTheProxys)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  Kit k;
  for (const char* type : {"socks4", "http", "https"}) {
    nsCOMPtr<nsIChannel> channel = ChannelThrough(k.Proxy(type), 9);
    ASSERT_TRUE(channel) << type;
    EXPECT_EQ(StrategyOf(channel), nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY) << type << " in a context outside the list";
    // The default context (0) is on the list only through "*" or "0".
    nsCOMPtr<nsIChannel> byDefault = ChannelThrough(k.Proxy(type), 0);
    ASSERT_TRUE(byDefault) << type;
    EXPECT_EQ(StrategyOf(byDefault), nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY) << type << " in the default context";
  }
  for (uint32_t context : {6u, 9u}) {
    nsCOMPtr<nsIChannel> socks = ChannelThrough(k.Proxy("socks"), context);
    ASSERT_TRUE(socks);
    EXPECT_EQ(StrategyOf(socks), nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN) << "socks in context " << context << ", Mozilla's value";
    nsCOMPtr<nsIChannel> direct = ChannelThrough(nullptr, context);
    ASSERT_TRUE(direct);
    EXPECT_EQ(StrategyOf(direct), nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN) << "no proxy in context " << context;
  }
}

// The speculative connection takes the same decision for its connection info: the origin, the attributes and the TRR mode of the connection.
TEST(StealthConnectTarget, TheStrategyOfASpeculativeConnectionIsTheOriginsWhereTheLookupGoesToTheSessionsDoH)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  DohServerGuard server(dns, "https://doh.strategy.test/dns-query"_ns);

  const auto kProxy = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY;
  const auto kOrigin = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;
  Kit k;
  // A context of the list: ORIGIN, whatever the proxy and whatever Mozilla gave.
  for (const char* type : {"socks4", "http", "https", "socks"}) {
    nsHttpConnectionInfo* ci = k.ConnInContext(k.Proxy(type), "origin.test", 6);
    EXPECT_EQ(StealthSpeculationDNSStrategy(ci, kProxy), kOrigin) << type;
    EXPECT_EQ(StealthSpeculationDNSStrategy(ci, kOrigin), kOrigin) << type;
  }
  // A context outside the list, and none: the value Mozilla gave, unchanged.
  for (const char* type : {"socks4", "http", "https", "socks"}) {
    nsHttpConnectionInfo* outside = k.ConnInContext(k.Proxy(type), "origin.test", 9);
    EXPECT_EQ(StealthSpeculationDNSStrategy(outside, kProxy), kProxy) << type;
    EXPECT_EQ(StealthSpeculationDNSStrategy(outside, kOrigin), kOrigin) << type;
  }
  EXPECT_EQ(StealthSpeculationDNSStrategy(nullptr, kProxy), kProxy);
  // The name of the DoH server asked for with "TRR disabled" is not the session's, even in a context of the list (the request of the
  // server must not wait for itself): the value given. The same name in the default mode is the session's (the control).
  nsHttpConnectionInfo* serverCi = k.ConnInContext(k.Proxy("https"), "doh.strategy.test", 6);
  RefPtr<nsHttpConnectionInfo> disabled = serverCi->Mutate().SetTRRMode(nsIRequest::TRR_DISABLED_MODE).Finalize();
  EXPECT_EQ(StealthSpeculationDNSStrategy(disabled, kProxy), kProxy);
  EXPECT_EQ(StealthSpeculationDNSStrategy(serverCi, kProxy), kOrigin);
}

// Red on the old code (d52d471e6a): the decision of the session reads neither the scheme of the request nor the connection info of the
// channel (StealthChannelResolvesTheOrigin(nsIChannel*), StealthConnectTarget.cpp:350-367; StealthSpeculationDNSStrategy, :369-376), so a
// plain-text http:// request through an HTTP or an HTTPS proxy, which sends the absolute URI to the proxy that resolves the name (no CONNECT),
// gets ORIGIN, and the browser resolves a name the retail browser leaves to the proxy; the assertions of the plain-text request and of the
// channel with no connection info fail there. With the rule read from the connection info (UsingConnect) the strategy is Mozilla's PROXY for
// it, and ORIGIN stays where the request is a tunnel: https://, an HTTP proxy asked to tunnel every scheme (RESOLVE_ALWAYS_TUNNEL; the scheme is
// http:// there, so the connection info decides, not the scheme), an HTTP/3 (MASQUE) proxy, and a socks4 proxy, which has no CONNECT.
TEST(StealthConnectTarget, APlainTextRequestThroughAnHttpProxyLeavesTheNameToTheProxy)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  DohServerGuard server(dns, "https://doh.strategy.test/dns-query"_ns);

  const auto kProxy = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY;
  const auto kOrigin = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;
  Kit k;
  // The strategy of a channel of context 6 with its connection info, and the premise: whether that connection info is a tunnel.
  auto channelStrategy = [&](nsProxyInfo* aProxy, bool aTls, bool aWantsTunnel, const char* aWhat) {
    RefPtr<nsHttpConnectionInfo> ci;
    nsCOMPtr<nsIChannel> channel = ChannelThrough(aProxy, 6, aTls, true, &ci);
    EXPECT_TRUE(channel && ci) << aWhat;
    if (!channel || !ci) {
      return kOrigin;  // not the value the plain-text cases expect, so a missing channel is a failure there
    }
    EXPECT_EQ(ci->UsingConnect(), aWantsTunnel) << aWhat << ": the premise, the connection info of the channel";
    return StrategyOf(channel);
  };
  // The speculative connection of context 6 for a request: the connection info, with the same premise, and the decision for it.
  auto speculativeStrategy = [&](nsProxyInfo* aProxy, bool aTls, bool aWantsTunnel, const char* aWhat) {
    nsHttpConnectionInfo* ci = k.ConnInContext(aProxy, "origin.test", 6, aTls);
    EXPECT_EQ(ci->UsingConnect(), aWantsTunnel) << aWhat << ": the premise, the connection info of the speculative connection";
    EXPECT_EQ(StealthSpeculationDNSStrategy(ci, kOrigin), kOrigin) << aWhat << ": the value Mozilla gave is kept";
    return StealthSpeculationDNSStrategy(ci, kProxy);
  };

  for (const char* type : {"http", "https"}) {
    // The plain-text request, the absolute URI to the proxy: no tunnel, the proxy resolves, Mozilla's value.
    EXPECT_EQ(channelStrategy(k.Proxy(type), false, false, type), kProxy) << type << " http:// request";
    EXPECT_EQ(speculativeStrategy(k.Proxy(type), false, false, type), kProxy) << type << " http:// speculative connection";
    // The channel that has not chosen yet (no connection info) behind an HTTP or an HTTPS proxy: Mozilla's value, whatever the scheme.
    for (bool tls : {false, true}) {
      nsCOMPtr<nsIChannel> before = ChannelThrough(k.Proxy(type), 6, tls, false);
      ASSERT_TRUE(before) << type;
      EXPECT_EQ(StrategyOf(before), kProxy) << type << (tls ? " https://" : " http://") << " channel with no connection info";
    }
    // Controls: the tunnels keep ORIGIN. https:// is one; so is an http:// request through a proxy asked to tunnel every scheme, which is
    // the connection info's decision and not the scheme's.
    EXPECT_EQ(channelStrategy(k.Proxy(type), true, true, type), kOrigin) << type << " https:// request";
    EXPECT_EQ(speculativeStrategy(k.Proxy(type), true, true, type), kOrigin) << type << " https:// speculative connection";
    EXPECT_EQ(channelStrategy(k.TunnelProxy(k.Proxy(type)), false, true, type), kOrigin) << type << " http:// request asked to tunnel";
    // The speculative connection of an http:// request asked to tunnel does not ask for the HTTPS record, as the retail browser at the exit
    // asks for none for an http:// origin (HTTPSRecordResolver.cpp:60-63, FirstHopSSL() == EndToEndSSL() there), and the one thing the
    // connection manager does with the strategy is that condition (nsHttpConnectionMgr.cpp:3805): Mozilla's value stays.
    EXPECT_EQ(speculativeStrategy(k.TunnelProxy(k.Proxy(type)), false, true, type), kProxy) << type << " http:// speculative connection asked to tunnel";
  }
  // A SOCKS proxy has no CONNECT: the origin is resolved here for any scheme, as before.
  for (const char* type : {"socks4", "socks"}) {
    EXPECT_EQ(channelStrategy(k.Proxy(type), false, false, type), kOrigin) << type << " http:// request";
    // An http:// origin asks for no record (HTTPSRecordResolver.cpp:60-63, FirstHopSSL() == EndToEndSSL() with no proxy): Mozilla's value.
    EXPECT_EQ(speculativeStrategy(k.Proxy(type), false, false, type), kProxy) << type << " http:// speculative connection";
    nsCOMPtr<nsIChannel> before = ChannelThrough(k.Proxy(type), 6, false, false);
    ASSERT_TRUE(before) << type;
    EXPECT_EQ(StrategyOf(before), kOrigin) << type << " http:// channel with no connection info";
  }
  // An HTTP/3 (MASQUE) proxy always tunnels, with or without the connection info.
  EXPECT_EQ(channelStrategy(k.Masque(), false, true, "masque"), kOrigin) << "masque http:// request";
  EXPECT_EQ(speculativeStrategy(k.Masque(), false, true, "masque"), kProxy) << "masque http:// speculative connection: no record for an http:// origin";
  nsCOMPtr<nsIChannel> masque = ChannelThrough(k.Masque(), 6, false, false);
  ASSERT_TRUE(masque);
  EXPECT_EQ(StrategyOf(masque), kOrigin) << "masque channel with no connection info";
}

// Red on the old code (a93c14d3a5): StealthSpeculativeAsksForHTTPSRR was `EchConfigEnabled() && !aCi->UsingConnect()`, so it gave false for
// every tunnel through an HTTP or an HTTPS proxy, in a context of the list too. There the browser resolves the origin with the DoH of the
// session (StealthSpeculationDNSStrategy says ORIGIN, the rule SessionDoHResolvesTheOriginOf), and the channel that follows asks for the
// record (StealthChannelAsksForTheRecordInATunnel), so the preconnect asks for it as well and both sit under the same key. A tunnel outside
// the list keeps the record off, as Mozilla's httpsRRAllowed does; a SOCKS proxy has no CONNECT and asks in every context.
TEST(StealthConnectTarget, ThePreconnectInATunnelOfTheSessionAsksForTheHttpsRecordAndAnyOtherTunnelDoesNot)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  DohServerGuard server(dns, "https://doh.strategy.test/dns-query"_ns);
  Kit k;
  {
    BoolPrefGuard echOn("network.dns.echconfig.enabled", true);
    ASSERT_TRUE(nsHttpHandler::EchConfigEnabled());
    for (const char* type : {"http", "https"}) {
      nsHttpConnectionInfo* inList = k.ConnInContext(k.Proxy(type), "origin.test", 6);
      ASSERT_TRUE(inList->UsingConnect()) << type << ": the premise, a tunnel";
      EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(inList)) << type << " in a context of the list";
      nsHttpConnectionInfo* alwaysTunnel = k.ConnInContext(k.TunnelProxy(k.Proxy(type)), "origin.test", 6, false);
      ASSERT_TRUE(alwaysTunnel->UsingConnect()) << type << ": the premise, an http:// request asked to tunnel";
      // An http:// origin asks for no record where the retail browser at the exit asks for none (HTTPSRecordResolver.cpp:60-63 with
      // FirstHopSSL() == EndToEndSSL()), which is the tunnel of the session too: the control is the https:// request asked to tunnel.
      EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(alwaysTunnel)) << type << " http:// request asked to tunnel, in a context of the list";
      EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(k.ConnInContext(k.TunnelProxy(k.Proxy(type)), "origin.test", 6)))
          << type << " https:// request asked to tunnel, in a context of the list";
      // The control: a tunnel of a context outside the list keeps the record off.
      nsHttpConnectionInfo* outside = k.ConnInContext(k.Proxy(type), "origin.test", 9);
      ASSERT_TRUE(outside->UsingConnect()) << type << ": the premise, a tunnel";
      EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(outside)) << type << " in a context outside the list";
    }
    // A SOCKS proxy has no CONNECT: the record is asked in every context.
    for (const char* type : {"socks", "socks4"}) {
      for (uint32_t context : {6u, 9u}) {
        nsHttpConnectionInfo* ci = k.ConnInContext(k.Proxy(type), "origin.test", context);
        ASSERT_FALSE(ci->UsingConnect()) << type << ": the premise, no tunnel";
        EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(ci)) << type << " in context " << context;
      }
    }
    // The control: the DoH server asked for with "TRR disabled" is not the session's, even in a context of the list, so a tunnel to it
    // keeps the record off; the same name in the default mode is the session's.
    nsHttpConnectionInfo* serverCi = k.ConnInContext(k.Proxy("https"), "doh.strategy.test", 6);
    RefPtr<nsHttpConnectionInfo> disabled = serverCi->Mutate().SetTRRMode(nsIRequest::TRR_DISABLED_MODE).Finalize();
    ASSERT_TRUE(disabled->UsingConnect());
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(disabled)) << "the DoH server of the session, asked for with TRR disabled";
    EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(serverCi)) << "the same name in the default mode";
  }
  {
    // With ECH off no connection asks, as in Mozilla.
    BoolPrefGuard echOff("network.dns.echconfig.enabled", false);
    for (const char* type : {"http", "https", "socks", "socks4"}) {
      for (uint32_t context : {6u, 9u}) {
        EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(k.ConnInContext(k.Proxy(type), "origin.test", context))) << type << " in context " << context;
      }
    }
  }
}

// Red on the old code (9274e17df2): in a tunnel of the session the speculative connection asked for the HTTPS record whatever the scheme of
// the origin (StealthSpeculationDNSStrategy gave ORIGIN, the rule SessionDoHResolvesTheOriginOf, and StealthSpeculativeAsksForHTTPSRR was
// `... (!UsingConnect() || SessionDoHResolvesTheOriginOf)`). Behind the HTTPS proxy of the session FirstHopSSL() is the TLS to the proxy, so
// HTTPSRecordResolver.cpp:60-63 let the record of an http:// origin be asked, and the wait for it put the check of the idle connections
// after the transaction of the request and made a second tunnel; the retail browser at the exit asks for no record for an http:// origin
// (FirstHopSSL() == EndToEndSSL() with no proxy). Now the record is asked in a tunnel of the session for an https:// origin only. On the old
// code the first two assertions of the http:// origin fail for each proxy: the strategy is ORIGIN where PROXY is expected (Mozilla's value
// given), and StealthSpeculativeAsksForHTTPSRR is true where false is expected. The controls are the https:// origin through the same
// proxy (ORIGIN, true), a context outside the list (Mozilla's value, false), and an http:// origin through the HTTP proxy of the session,
// where FirstHopSSL() is false and nothing was asked either way: Mozilla's value as well.
TEST(StealthConnectTarget, ThePreconnectBehindAProxyOfTheSessionAsksForTheHttpsRecordOnlyWhereTheRetailExitAsksForIt)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  BoolPrefGuard echOn("network.dns.echconfig.enabled", true);
  ASSERT_TRUE(nsHttpHandler::EchConfigEnabled());
  const auto kProxy = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY;
  const auto kOrigin = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;
  Kit k;
  for (const char* type : {"http", "https"}) {
    const bool httpsProxy = nsDependentCString(type).EqualsLiteral("https");
    // The proxy as the browser gives it to the session: it tunnels every scheme (ALWAYS_TUNNEL_VIA_PROXY).
    nsProxyInfo* proxy = k.Proxy(type, "gw.test", nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY);
    ASSERT_TRUE(proxy) << type;

    nsHttpConnectionInfo* plain = k.ConnInContext(proxy, "origin.test", 6, false);
    ASSERT_TRUE(plain->UsingConnect()) << type << ": the premise, a tunnel to an http:// origin";
    ASSERT_FALSE(plain->EndToEndSSL()) << type << ": the premise, no TLS to the origin";
    ASSERT_EQ(plain->FirstHopSSL(), httpsProxy) << type << ": the premise, the TLS to an HTTPS proxy is what HTTPSRecordResolver reads";
    EXPECT_EQ(StealthSpeculationDNSStrategy(plain, kProxy), kProxy) << type << " http:// origin: Mozilla's value";
    EXPECT_EQ(StealthSpeculationDNSStrategy(plain, kOrigin), kOrigin) << type << " http:// origin: Mozilla's value is kept";
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(plain)) << type << " http:// origin: the retail exit asks for no record";

    // The control: an https:// origin through the same proxy is asked for, as before.
    nsHttpConnectionInfo* tls = k.ConnInContext(proxy, "origin.test", 6, true);
    ASSERT_TRUE(tls->UsingConnect()) << type;
    ASSERT_TRUE(tls->EndToEndSSL()) << type;
    EXPECT_EQ(StealthSpeculationDNSStrategy(tls, kProxy), kOrigin) << type << " https:// origin";
    EXPECT_TRUE(StealthSpeculativeAsksForHTTPSRR(tls)) << type << " https:// origin";

    // The control: outside the list the browser does not resolve the origin, whatever the scheme.
    nsHttpConnectionInfo* outside = k.ConnInContext(proxy, "origin.test", 9, true);
    EXPECT_EQ(StealthSpeculationDNSStrategy(outside, kProxy), kProxy) << type << " https:// origin, context outside the list";
    EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(outside)) << type << " https:// origin, context outside the list";
  }
}

// Red on the old code (a93c14d3a5): nsHttpChannel::BeginConnect asked `!mConnectionInfo->UsingConnect()` alone, so a channel in a tunnel
// of a proxy of the session never asked for the HTTPS record, though the browser resolves its origin with the DoH of the session. The
// decision takes Mozilla's value (aMozillaAsks, `!UsingConnect()`) and adds the tunnels where StealthChannelResolvesTheOrigin is true; it
// is never false where Mozilla's value is true. The old code had no such function: the node test in juggler/tests holds the line that calls it.
TEST(StealthConnectTarget, AChannelInATunnelOfTheSessionAsksForTheHttpsRecordAndMozillasValueIsNeverTakenAway)
{
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  StartTheDNSServiceWithItsTRRService();
  Kit k;
  // A tunnel of an HTTP or an HTTPS proxy in a context of the list: the record is asked, with the value Mozilla has for it (false) and
  // with the connection info as BeginConnect passes it. https:// is a tunnel, and so is an http:// request asked to tunnel.
  for (const char* type : {"http", "https"}) {
    for (bool alwaysTunnel : {false, true}) {
      RefPtr<nsHttpConnectionInfo> ci;
      nsCOMPtr<nsIChannel> channel = alwaysTunnel ? ChannelThrough(k.TunnelProxy(k.Proxy(type)), 6, false, true, &ci)
                                                  : ChannelThrough(k.Proxy(type), 6, true, true, &ci);
      ASSERT_TRUE(channel && ci) << type;
      ASSERT_TRUE(ci->UsingConnect()) << type << ": the premise, a tunnel";
      EXPECT_TRUE(StealthChannelAsksForTheRecordInATunnel(channel, ci, !ci->UsingConnect()))
          << type << (alwaysTunnel ? " http:// request asked to tunnel" : " https:// request") << " in a context of the list";
    }
    // The control: the same tunnel in a context outside the list gives Mozilla's value, false.
    RefPtr<nsHttpConnectionInfo> outsideCi;
    nsCOMPtr<nsIChannel> outside = ChannelThrough(k.Proxy(type), 9, true, true, &outsideCi);
    ASSERT_TRUE(outside && outsideCi) << type;
    ASSERT_TRUE(outsideCi->UsingConnect()) << type << ": the premise, a tunnel";
    EXPECT_FALSE(StealthChannelAsksForTheRecordInATunnel(outside, outsideCi, !outsideCi->UsingConnect())) << type << " in a context outside the list";
    // The channel that has not chosen yet (no connection info) is not a tunnel the decision knows: Mozilla's value stands.
    nsCOMPtr<nsIChannel> before = ChannelThrough(k.Proxy(type), 6, true, false);
    ASSERT_TRUE(before) << type;
    EXPECT_FALSE(StealthChannelAsksForTheRecordInATunnel(before, nullptr, false)) << type << " channel with no connection info";
    // Mozilla's value is kept where it is true, in a tunnel of a context outside the list too.
    EXPECT_TRUE(StealthChannelAsksForTheRecordInATunnel(before, nullptr, true)) << type << " channel with no connection info, Mozilla asks";
    EXPECT_TRUE(StealthChannelAsksForTheRecordInATunnel(outside, outsideCi, true)) << type << " in a context outside the list, Mozilla asks";
  }
  // Where the request is no tunnel Mozilla's value is true, and it stays true in every context: a SOCKS proxy, a plain-text request through
  // an HTTP or an HTTPS proxy that is not the session's, and no proxy at all.
  struct NoTunnel {
    const char* mWhat;
    const char* mProxyType;  // null: no proxy
    bool mTls;
  };
  for (uint32_t context : {6u, 9u}) {
    for (const NoTunnel& c : {NoTunnel{"socks", "socks", true}, NoTunnel{"socks4", "socks4", true}, NoTunnel{"http, plain text", "http", false},
                              NoTunnel{"https, plain text", "https", false}, NoTunnel{"no proxy", nullptr, true}}) {
      RefPtr<nsHttpConnectionInfo> ci;
      nsCOMPtr<nsIChannel> channel = ChannelThrough(c.mProxyType ? k.Proxy(c.mProxyType) : nullptr, context, c.mTls, true, &ci);
      ASSERT_TRUE(channel && ci) << c.mWhat;
      ASSERT_FALSE(ci->UsingConnect()) << c.mWhat << " in context " << context << ": the premise, no tunnel";
      EXPECT_TRUE(StealthChannelAsksForTheRecordInATunnel(channel, ci, !ci->UsingConnect())) << c.mWhat << " in context " << context;
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Happy Eyeballs behind the SOCKS5 proxy of the session. Mozilla gives Happy Eyeballs only to a request with no proxy (nsHttpChannel.cpp:8365,
// AlternateServices.cpp:463, :939 and :1188). The SOCKS5 proxy of a context the session proxies, which leaves the name to the browser, has it
// as well (StealthHappyEyeballsThroughTheSessionProxy): the browser resolves the origin with the DoH of the session and the connection goes
// through the proxy to the address of the answer. Every other proxy keeps Mozilla's value. The pref is always set by a guard: its default is
// the one of the build (@IS_NIGHTLY_BUILD@).

namespace {

const char kHappyEyeballsPref[] = "network.http.happy_eyeballs_enabled";
// A context with an entry in network.trr.stealth.roads (6 and 7 in these tests) and one outside it.
const uint32_t kContextOfTheList = 6;
const uint32_t kContextOutsideTheList = 9;

// A proxy as a request can have it, and whether it is the SOCKS5 proxy of the session in a context of the list.
struct HappyEyeballsProxy {
  const char* mWhat;
  const char* mType;
  uint32_t mFlags;
  bool mSocks5OfTheSession;
  bool mHttp3Allowed;  // HttpBaseChannel::Http3Allowed behind this proxy (a SOCKS5 proxy only)
};
const HappyEyeballsProxy kHappyEyeballsProxies[] = {
    {"socks", "socks", nsIProxyInfo::CARRIES_COHERENT_UDP, true, true},
    {"socks4", "socks4", 0, false, false},
    {"http", "http", 0, false, false},
    {"https", "https", 0, false, false},
    {"socks that resolves the host", "socks", nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST | nsIProxyInfo::CARRIES_COHERENT_UDP, false, true},
};

}  // namespace

// Red on the old code (7e64d363c8): AltSvcMapping::GetConnectionInfo and Http3FirstAltSvcMapping::GetConnectionInfo gave Happy Eyeballs
// to a connection info with no proxy only (`pref && !pi`, AlternateServices.cpp:463 and :1188), so the connection info of a mapping behind
// the SOCKS5 proxy of a context of the list had none, and the first assertion of the SOCKS5 case fails there. The controls are the proxies
// that are not the SOCKS5 proxy of the session (HTTP, HTTPS, SOCKS4, a SOCKS proxy that resolves the host), a context outside the list, the
// pref off, and no proxy with the pref on, which has it as before.
TEST(StealthConnectTarget, TheConnectionInfoOfAnAltSvcMappingHasHappyEyeballsBehindTheSocks5ProxyOfTheSessionOnly)
{
  EnsureTheHttpHandler();
  StartTheDNSServiceWithItsTRRService();
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  BoolPrefGuard http3("network.http.http3.enable", true);
  AltSvcOfTheOrigin altSvc("he-alt.test", 443, 8443);
  RefPtr<AltSvcMapping> cached =
      gHttpHandler->GetAltServiceMapping("https"_ns, "he-alt.test"_ns, 443, false, OriginAttributes(), true, true);
  ASSERT_TRUE(cached.get()) << "the cache of the handler holds no mapping for he-alt.test";
  RefPtr<AltSvcMapping> http3First = new Http3FirstAltSvcMapping("https"_ns, "he-alt.test"_ns, 443, ""_ns, false, "he-alt.test"_ns, 443,
                                                                "h3"_ns, OriginAttributes(), true, SupportedAlpnRank::HTTP_3_VER_1);
  AltSvcMapping* mappings[] = {cached.get(), http3First.get()};
  Kit k;
  for (bool pref : {true, false}) {
    BoolPrefGuard happyEyeballs(kHappyEyeballsPref, pref);
    for (AltSvcMapping* mapping : mappings) {
      for (uint32_t context : {kContextOfTheList, kContextOutsideTheList}) {
        OriginAttributes attributes;
        attributes.mUserContextId = context;
        for (const HappyEyeballsProxy& proxy : kHappyEyeballsProxies) {
          RefPtr<nsHttpConnectionInfo> ci;
          mapping->GetConnectionInfo(getter_AddRefs(ci), k.Proxy(proxy.mType, "gw.test", proxy.mFlags), attributes);
          ASSERT_TRUE(ci.get());
          EXPECT_EQ(ci->GetHappyEyeballsEnabled(), pref && proxy.mSocks5OfTheSession && context == kContextOfTheList)
              << proxy.mWhat << " in context " << context << ", pref " << pref << ", mapping " << (mapping == cached.get() ? "cached" : "h3-first");
        }
        // No proxy: Mozilla's value, the pref, in every context.
        RefPtr<nsHttpConnectionInfo> direct;
        mapping->GetConnectionInfo(getter_AddRefs(direct), nullptr, attributes);
        ASSERT_TRUE(direct.get());
        EXPECT_EQ(direct->GetHappyEyeballsEnabled(), pref) << "no proxy in context " << context << ", pref " << pref;
      }
    }
  }
}

// Red on the old code (7e64d363c8): StealthSpeculativeConnectionOfTheProxy made a connection info with no Happy Eyeballs for every proxy,
// and StealthSpeculativeAsksForHTTPSRR was `EchConfigEnabled() && (!UsingConnect() || SessionDoHResolvesTheOriginOf)`, so the preconnect
// behind the SOCKS5 proxy of a context of the list had no Happy Eyeballs and asked for the HTTPS record: the first assertion of the SOCKS5
// case fails there. With the new code it has Happy Eyeballs, as the request that follows, and the attempt of Happy Eyeballs asks for the
// record, so the connection manager is not asked. The controls are the same as above.
TEST(StealthConnectTarget, ThePreconnectBehindTheSocks5ProxyOfTheSessionHasHappyEyeballsAndLeavesTheHttpsRecordToIt)
{
  EnsureTheHttpHandler();
  StartTheDNSServiceWithItsTRRService();
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  BoolPrefGuard echOn("network.dns.echconfig.enabled", true);
  ASSERT_TRUE(nsHttpHandler::EchConfigEnabled());
  nsCOMPtr<nsIChannel> channel = SpeculativeChannelTo("https://origin.test/");
  ASSERT_TRUE(channel);
  Kit k;
  for (bool pref : {true, false}) {
    BoolPrefGuard happyEyeballs(kHappyEyeballsPref, pref);
    for (uint32_t context : {kContextOfTheList, kContextOutsideTheList}) {
      Maybe<OriginAttributes> attributes;
      attributes.emplace();
      attributes->mUserContextId = context;
      for (const HappyEyeballsProxy& proxy : kHappyEyeballsProxies) {
        RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionOfTheProxy(
            channel, k.Proxy(proxy.mType, "gw.test", proxy.mFlags), NS_OK, nullptr, attributes);
        ASSERT_TRUE(ci.get()) << proxy.mWhat;
        const bool happyEyeballs = pref && proxy.mSocks5OfTheSession && context == kContextOfTheList;
        EXPECT_EQ(ci->GetHappyEyeballsEnabled(), happyEyeballs) << proxy.mWhat << " in context " << context << ", pref " << pref;
        if (happyEyeballs) {
          EXPECT_FALSE(StealthSpeculativeAsksForHTTPSRR(ci)) << proxy.mWhat << " in context " << context << ": the attempt asks for the record";
        } else {
          // The controls keep the rule they had: no tunnel, or a tunnel of a context of the list.
          EXPECT_EQ(StealthSpeculativeAsksForHTTPSRR(ci), !ci->UsingConnect() || context == kContextOfTheList)
              << proxy.mWhat << " in context " << context << ", pref " << pref;
        }
      }
    }
  }
}

// The cost of the tunnel (StealthTunnelCost.h) reaches the delay of Happy Eyeballs only for a connection info that has Happy Eyeballs through
// the SOCKS5 proxy of the session, and only for the time of the scope. Red on the old code: stealth_tunnel_cost_ms did not exist.
TEST(StealthConnectTarget, TheCostOfTheTunnelIsReadInTheScopeOfARoadThroughTheSocks5ProxyOfTheSessionOnly)
{
  StartTheDNSServiceWithItsTRRService();
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  DohServerGuard server(dns, "https://doh.strategy.test/dns-query"_ns);
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4"_ns);
  Kit k;

  nsHttpConnectionInfo* socks = k.ConnInContext(k.Proxy("socks", "cost.gw.test"), "origin.test", 6);
  nsProxyInfo* proxy = socks->ProxyInfo();
  StealthTunnelCostRecord(proxy->Host(), proxy->Port(), proxy->Username(), 70);
  {
    const StealthTunnelCostScope scope(socks);
    EXPECT_EQ(stealth_tunnel_cost_ms(), 70u);
  }
  EXPECT_EQ(stealth_tunnel_cost_ms(), 0u) << "after the scope";
  // A connection is recorded from its own connect times, behind a SOCKS5 proxy only.
  const TimeStamp start = TimeStamp::Now();
  const TimeStamp end = start + TimeDuration::FromMilliseconds(120);
  StealthTunnelCostRecordConnect(socks, start, end);
  EXPECT_EQ(StealthTunnelCostOf(proxy->Host(), proxy->Port(), proxy->Username()), 120u);
  nsHttpConnectionInfo* web = k.ConnInContext(k.Proxy("http", "web.cost.gw.test"), "origin.test", 6);
  StealthTunnelCostRecordConnect(web, start, end);
  EXPECT_EQ(StealthTunnelCostOf(web->ProxyInfo()->Host(), web->ProxyInfo()->Port(), web->ProxyInfo()->Username()), 0u);
  // The same proxy, host, port and user, on the roads where the delay stays Mozilla's: a context outside the list, the name left to the proxy, and
  // the direct line.
  for (nsHttpConnectionInfo* other :
       {k.ConnInContext(k.Proxy("socks", "cost.gw.test"), "origin.test", 9),
        k.ConnInContext(k.Proxy("socks", "cost.gw.test", nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST), "origin.test", 6),
        k.ConnInContext(nullptr, "origin.test", 6)}) {
    const StealthTunnelCostScope scope(other);
    EXPECT_EQ(stealth_tunnel_cost_ms(), 0u);
  }
}

// The truth table of the one decision, and of the three functions that the hooks of Mozilla's files call with it.
TEST(StealthConnectTarget, HappyEyeballsThroughAProxyIsOneDecisionTheSocks5ProxyOfTheSession)
{
  StartTheDNSServiceWithItsTRRService();
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  DohServerGuard server(dns, "https://doh.strategy.test/dns-query"_ns);
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  Kit k;

  // True: "socks" in a context of the list, for an https:// and for an http:// origin; the default context when the list is "*".
  nsHttpConnectionInfo* socks = k.ConnInContext(k.Proxy("socks"), "origin.test", 6);
  EXPECT_TRUE(StealthHappyEyeballsThroughTheSessionProxy(socks));
  EXPECT_TRUE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("socks"), "origin.test", 6, false)));
  {
    PrefGuard everyContext("network.trr.stealth.roads", "*=socks5,name,address,v4,v6:2001:db8::1"_ns);
    EXPECT_TRUE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("socks"), "origin.test", 0)));
  }
  // False: every other proxy of a context of the list, the SOCKS5 proxy that leaves the name to the proxy, a context outside the list
  // (the default one included, with this list), no proxy, no connection info, and the name of the DoH server asked for with TRR disabled.
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("http"), "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("https"), "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("socks4"), "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Masque(), "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(
      k.ConnInContext(k.Proxy("socks", "gw.test", nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST), "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("socks"), "origin.test", 9)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(k.Proxy("socks"), "origin.test", 0)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(k.ConnInContext(nullptr, "origin.test", 6)));
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(nullptr));
  nsHttpConnectionInfo* serverCi = k.ConnInContext(k.Proxy("socks"), "doh.strategy.test", 6);
  RefPtr<nsHttpConnectionInfo> disabled = serverCi->Mutate().SetTRRMode(nsIRequest::TRR_DISABLED_MODE).Finalize();
  EXPECT_FALSE(StealthHappyEyeballsThroughTheSessionProxy(disabled)) << "the DoH server of the session, asked for with TRR disabled";
  EXPECT_TRUE(StealthHappyEyeballsThroughTheSessionProxy(serverCi)) << "the same name in the default mode";

  // The form of the Alt-Svc hooks (StealthHappyEyeballsWithProxy) passes an empty name and TRR_DEFAULT_MODE, because the connection info of a
  // mapping has that mode and the rule of a lookup does not read the name in it: here the name of the DoH server and any other name give one
  // decision, and the form with the parameters gives the one the form with the connection info gives. It turns red if the name is read in this mode.
  {
    BoolPrefGuard defaultModePref(kHappyEyeballsPref, true);
    for (uint32_t context : {6u, 9u}) {
      nsHttpConnectionInfo* dohNameCi = k.ConnInContext(k.Proxy("socks"), "doh.strategy.test", context);
      nsHttpConnectionInfo* anyNameCi = k.ConnInContext(k.Proxy("socks"), "origin.test", context);
      ASSERT_EQ(dohNameCi->GetTRRMode(), nsIRequest::TRR_DEFAULT_MODE) << "the premise: the default mode, context " << context;
      ASSERT_EQ(anyNameCi->GetTRRMode(), nsIRequest::TRR_DEFAULT_MODE) << "the premise: the default mode, context " << context;
      EXPECT_EQ(StealthHappyEyeballsThroughTheSessionProxy(dohNameCi), StealthHappyEyeballsThroughTheSessionProxy(anyNameCi))
          << "the name of the DoH server and another name, in the default mode, context " << context;
      EXPECT_EQ(StealthHappyEyeballsWithProxy(dohNameCi->ProxyInfo(), dohNameCi->GetOriginAttributes(), false),
                StealthHappyEyeballsThroughTheSessionProxy(dohNameCi))
          << "the form with the parameters and the form with the connection info, the name of the DoH server, context " << context;
    }
  }

  nsHttpConnectionInfo* http = k.ConnInContext(k.Proxy("http"), "origin.test", 6);
  nsHttpConnectionInfo* outside = k.ConnInContext(k.Proxy("socks"), "origin.test", 9);

  // AlternateServices.cpp:463, :939, :1188: Mozilla's value is kept where it is true, and the session's SOCKS5 proxy adds the pref.
  {
    BoolPrefGuard on(kHappyEyeballsPref, true);
    EXPECT_TRUE(StealthHappyEyeballsWithProxy(socks->ProxyInfo(), socks->GetOriginAttributes(), false));
    EXPECT_TRUE(StealthHappyEyeballsWithProxy(socks->ProxyInfo(), socks->GetOriginAttributes(), true));
    EXPECT_TRUE(StealthHappyEyeballsWithProxy(http->ProxyInfo(), http->GetOriginAttributes(), true));
    EXPECT_TRUE(StealthHappyEyeballsWithProxy(nullptr, OriginAttributes(), true));
    EXPECT_FALSE(StealthHappyEyeballsWithProxy(http->ProxyInfo(), http->GetOriginAttributes(), false));
    EXPECT_FALSE(StealthHappyEyeballsWithProxy(outside->ProxyInfo(), outside->GetOriginAttributes(), false));
    EXPECT_FALSE(StealthHappyEyeballsWithProxy(nullptr, OriginAttributes(), false));
  }
  {
    BoolPrefGuard off(kHappyEyeballsPref, false);
    EXPECT_FALSE(StealthHappyEyeballsWithProxy(socks->ProxyInfo(), socks->GetOriginAttributes(), false)) << "the pref is off";
    EXPECT_TRUE(StealthHappyEyeballsWithProxy(socks->ProxyInfo(), socks->GetOriginAttributes(), true)) << "Mozilla's value is returned as it is";
  }

  // The three hooks of Alt-Svc pass the proxy and the attributes the connection info of the mapping is built from, and the form with those
  // parameters gives what the form with that connection info gives: for every proxy, in a context of the list and outside it, and with no proxy.
  for (bool pref : {true, false}) {
    BoolPrefGuard happyEyeballs(kHappyEyeballsPref, pref);
    for (uint32_t context : {6u, 7u, 9u, 0u}) {
      OriginAttributes attributes;
      attributes.mUserContextId = context;
      nsProxyInfo* proxies[] = {nullptr, k.Masque()};
      for (nsProxyInfo* pi : proxies) {
        RefPtr<nsHttpConnectionInfo> mapped =
            new nsHttpConnectionInfo("origin.test"_ns, 443, ""_ns, ""_ns, pi, attributes, "origin.test"_ns, 443, false, false);
        EXPECT_EQ(StealthHappyEyeballsWithProxy(pi, attributes, false), pref && StealthHappyEyeballsThroughTheSessionProxy(mapped))
            << (pi ? "a MASQUE proxy" : "no proxy") << " in context " << context << ", pref " << pref;
      }
      for (const HappyEyeballsProxy& proxy : kHappyEyeballsProxies) {
        nsProxyInfo* pi = k.Proxy(proxy.mType, "gw.test", proxy.mFlags);
        RefPtr<nsHttpConnectionInfo> mapped =
            new nsHttpConnectionInfo("origin.test"_ns, 443, ""_ns, ""_ns, pi, attributes, "origin.test"_ns, 443, false, false);
        EXPECT_EQ(StealthHappyEyeballsWithProxy(pi, attributes, false), pref && StealthHappyEyeballsThroughTheSessionProxy(mapped))
            << proxy.mWhat << " in context " << context << ", pref " << pref;
      }
    }
  }

  // nsHttpChannel.cpp:8365: no proxy never turns it off; a proxy does, except the SOCKS5 proxy of the session.
  EXPECT_FALSE(StealthProxyTurnsHappyEyeballsOff(socks, nullptr));
  EXPECT_FALSE(StealthProxyTurnsHappyEyeballsOff(nullptr, nullptr));
  EXPECT_TRUE(StealthProxyTurnsHappyEyeballsOff(http, http->ProxyInfo()));
  EXPECT_FALSE(StealthProxyTurnsHappyEyeballsOff(socks, socks->ProxyInfo()));
  EXPECT_TRUE(StealthProxyTurnsHappyEyeballsOff(outside, outside->ProxyInfo())) << "a context outside the list";
  EXPECT_TRUE(StealthProxyTurnsHappyEyeballsOff(nullptr, socks->ProxyInfo())) << "no connection info";

  // HappyEyeballsConnectionAttempt.cpp:190: through the SOCKS5 proxy of the session the exit decides (context 6 has no IPv6, context 7 has
  // it), whatever Mozilla's reading of this host says; any other connection keeps Mozilla's value.
  ASSERT_FALSE(StealthContextHasIPv6(6));
  ASSERT_TRUE(StealthContextHasIPv6(7));
  nsHttpConnectionInfo* socksWithIPv6 = k.ConnInContext(k.Proxy("socks"), "origin.test", 7);
  nsHttpConnectionInfo* httpWithoutIPv6 = k.ConnInContext(k.Proxy("http"), "origin.test", 6);
  for (bool mozilla : {true, false}) {
    EXPECT_TRUE(StealthPreferIPv4ForTheExit(socks, mozilla)) << "an exit without IPv6, Mozilla " << mozilla;
    EXPECT_FALSE(StealthPreferIPv4ForTheExit(socksWithIPv6, mozilla)) << "an exit with IPv6, Mozilla " << mozilla;
    EXPECT_EQ(StealthPreferIPv4ForTheExit(httpWithoutIPv6, mozilla), mozilla) << "not the SOCKS5 proxy of the session";
    EXPECT_EQ(StealthPreferIPv4ForTheExit(outside, mozilla), mozilla) << "a context outside the list";
    EXPECT_EQ(StealthPreferIPv4ForTheExit(nullptr, mozilla), mozilla) << "no connection info";
  }
}

// The preconnect is the request that follows: with the pref on and off, for every proxy and in a context of the list and outside it, its
// connection info has the hash key the request has after nsHttpChannel::BeginConnect has applied the decision of the hook of canUseHappyEyeballs.
TEST(StealthConnectTarget, ThePreconnectHasTheHashKeyOfTheRequestWithAndWithoutHappyEyeballs)
{
  EnsureTheHttpHandler();
  StartTheDNSServiceWithItsTRRService();
  PrefGuard contexts("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns);
  nsCOMPtr<nsIChannel> channel = SpeculativeChannelTo("https://origin.test/");
  ASSERT_TRUE(channel);
  Kit k;
  for (bool pref : {true, false}) {
    BoolPrefGuard happyEyeballs(kHappyEyeballsPref, pref);
    for (const char* type : {"socks", "socks4", "http", "https"}) {
      for (uint32_t context : {kContextOfTheList, kContextOutsideTheList}) {
        Maybe<OriginAttributes> attributes;
        attributes.emplace();
        attributes->mUserContextId = context;
        const bool isSocks5 = nsDependentCString(type).EqualsLiteral("socks");
        // The SOCKS5 proxy of a road whose UDP is whole carries the flag of it.
        nsProxyInfo* proxy = k.Proxy(type, "gw.test", isSocks5 ? nsIProxyInfo::CARRIES_COHERENT_UDP : 0);
        ASSERT_TRUE(proxy);
        RefPtr<nsHttpConnectionInfo> preconnect = StealthSpeculativeConnectionOfTheProxy(channel, proxy, NS_OK, nullptr, attributes);
        ASSERT_TRUE(preconnect.get()) << type;
        const bool http3Allowed = isSocks5;  // HttpBaseChannel::Http3Allowed: a SOCKS5 proxy that carries UDP only
        RefPtr<nsHttpConnectionInfo> request = TheRequestsConnectionInfo(proxy, "origin.test", -1, "", *attributes, false, http3Allowed);
        // nsHttpChannel::BeginConnect: the pref, and no proxy that turns it off.
        if (pref && !StealthProxyTurnsHappyEyeballsOff(request, proxy)) {
          request = request->Mutate().SetHappyEyeballsEnabled(true).Finalize();
        }
        EXPECT_TRUE(preconnect->HashKey().Equals(request->HashKey()))
            << type << " in context " << context << ", pref " << pref << ": " << preconnect->HashKey().get() << " against "
            << request->HashKey().get();
        const bool expectHappyEyeballs = pref && isSocks5 && context == kContextOfTheList;
        EXPECT_EQ(preconnect->GetHappyEyeballsEnabled(), expectHappyEyeballs) << type << " in context " << context << ", pref " << pref;
        // The byte of Happy Eyeballs in the key (nsHttpConnectionInfo::BuildHashKey, byte 10).
        EXPECT_EQ(preconnect->HashKey().CharAt(10), expectHappyEyeballs ? 'H' : '.') << preconnect->HashKey().get();
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The hold and the rule by name. The road of a connection is the registry's (network.trr.stealth.roads), never the type of its proxy info:
// StealthRouteOfConnection asks StealthRouteFor for the destination of the connection (the DoH server by the flag of the TRR service channel,
// an address by its literal, a name otherwise) and everything that holds, names or looks up does what that answers. The retail sends the NAME
// to the proxy (StaticPrefList.yaml:16020 network.proxy.socks5_remote_dns true; nsHttpConnection.cpp:2055-2067, the CONNECT names the
// origin), and the IPv4 address through SOCKS4 (StaticPrefList.yaml:16027-16030 network.proxy.socks_remote_dns false).

namespace {

// The native resolver of the tests with a registry of the roads: network.trr.mode off turns every lookup native (also the one of a context the
// session proxies), and the override of the resolver gives the names the addresses added. The DNS service is started first and the TRR service
// asserted, as the tests above do, so that the registry is read by a service that exists.
class NativeLookupLab {
 public:
  explicit NativeLookupLab(const char* aRoads)
      : mDns(do_GetService(NS_DNSSERVICE_CONTRACTID)),
        mRoads("network.trr.stealth.roads", nsDependentCString(aRoads)),
        mTrrMode("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRROFF)),
        mOverride(do_GetService("@mozilla.org/network/native-dns-override;1")) {
    EXPECT_TRUE(mDns);
    EXPECT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
    EXPECT_TRUE(mOverride);
  }
  ~NativeLookupLab() {
    for (const nsCString& host : mHosts) {
      mOverride->ClearHostOverride(host);
    }
  }
  void Add(const char* aHost, const char* aAddress) {
    EXPECT_NS_SUCCEEDED(mOverride->AddIPOverride(nsDependentCString(aHost), nsDependentCString(aAddress)));
    mHosts.AppendElement(nsDependentCString(aHost));
  }
  // The HTTPS record the native resolver answers for aHost (the raw bytes of a DNS answer). ClearHostOverride does not clear it: the host of
  // a test that adds one is its own.
  void AddHttps(const char* aHost, const nsCString& aPacket) {
    EXPECT_NS_SUCCEEDED(mOverride->AddHTTPSRecordOverride(nsDependentCString(aHost), reinterpret_cast<const uint8_t*>(aPacket.BeginReading()),
                                                          aPacket.Length()));
  }
  nsIDNSService* Dns() const { return mDns; }

 private:
  nsCOMPtr<nsIDNSService> mDns;
  PrefGuard mRoads;
  UintPrefGuard mTrrMode;
  nsCOMPtr<nsINativeDNSResolverOverride> mOverride;
  nsTArray<nsCString> mHosts;
};

// The DoH server of the TRR service as the tests of its connection have it: TRR-only (MaybeBootstrap wants any mode but off, and the
// confirmation of the server, which TRR-first would start on the change of the URI, is disabled, so no request goes to the address of the
// bootstrap), network.trr.bootstrapAddr 203.0.113.9, and the server doh.stealth-connect.example. Put back as it was.
class BootstrapLab {
 public:
  BootstrapLab()
      : mDns(do_GetService(NS_DNSSERVICE_CONTRACTID)),
        mBootstrap("network.trr.bootstrapAddr", "203.0.113.9"_ns),
        mTrrMode("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY)),
        mServer(mDns, "https://doh.stealth-connect.example/dns-query"_ns) {
    EXPECT_TRUE(mDns);
    EXPECT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
  }

 private:
  nsCOMPtr<nsIDNSService> mDns;
  PrefGuard mBootstrap;
  UintPrefGuard mTrrMode;
  DohServerGuard mServer;
};

constexpr const char kTheDohServer[] = "doh.stealth-connect.example";

}  // namespace

// G2. The rule is the road's, so a SOCKS5 proxy whose road sends the name (names only, or unmeasured: the retail sends the name through
// SOCKS5) holds its transactions for our lookup like a tunnel of an HTTP proxy, and resumes them only when the lookup is over. A SOCKS
// connection info has no CONNECT, which the old rule (an HTTP or HTTPS proxy only) asked for, so it held none. A speculative connection on
// that road is not held: the answer of the lookup is not used there, so it goes on at once and the proxy is told the name.
// Red on the old code: StealthConnectNeedsTarget is false for any SOCKS proxy (StealthConnectTarget.cpp:60-63), so the first EXPECT_TRUE
// fails. The controls are the road with the address (SOCKS5: the transport resolves and the proxy is sent the address) and SOCKS4, which
// never receives a name on any road: nothing is held, nothing is looked up. The guard of a real transaction is run for the controls (it
// answers false before it needs a connection manager); for the held case the stand-ins of the transactions are given to the lookup the guard
// starts (StealthConnectHold and StealthConnectResolve), as the connection manager that would take a transaction back is not here.
TEST(StealthConnectTarget, ASocks5ProxyOnARoadThatSendsTheNameIsHeldForTheLookup)
{
  struct Road {
    const char* mWhat;
    const char* mRoads;
    const char* mHost;
  };
  for (const Road& road : {Road{"names only", "0=socks5,name,v4", "socks5-names-only.hold.test"},
                           Road{"unmeasured", "0=socks5,v4", "socks5-unmeasured.hold.test"}}) {
    NativeLookupLab lab(road.mRoads);
    lab.Add(road.mHost, "203.0.113.7");
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("socks"), road.mHost);
    EXPECT_TRUE(StealthConnectNeedsTarget(ci)) << road.mWhat;

    RefPtr<Waiter> first = new Waiter();
    RefPtr<Waiter> second = new Waiter();
    EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), first), 1u) << road.mWhat;
    bool done = false;
    nsresult status = NS_ERROR_FAILURE;
    ASSERT_EQ(StealthConnectResolve(ci, 0,
                                    [&](nsresult aStatus) {
                                      status = aStatus;
                                      FinishWith(ci, aStatus);
                                      done = true;
                                    }),
              NS_OK)
        << road.mWhat;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving) << road.mWhat;
    EXPECT_EQ(first->mResumed, 0) << road.mWhat << ": nothing is resumed before the lookup is over";
    // A second one of the same connection info waits for the same lookup.
    EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), second), 2u) << road.mWhat;
    // A speculative connection beside them waits for the same lookup, as a transaction does.
    int speculative = 0;
    auto resume = [&speculative](nsresult aStatus) {
      EXPECT_EQ(aStatus, NS_OK);
      ++speculative;
    };
    auto never = [](nsresult) { FAIL() << "the literal is settled: nothing is held"; };
    auto none = [](nsresult) {};
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, none)) << road.mWhat;
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return done; })) << road.mWhat;
    EXPECT_EQ(status, NS_OK) << road.mWhat;
    EXPECT_EQ(speculative, 1) << road.mWhat;
    for (Waiter* waiter : {first.get(), second.get()}) {
      EXPECT_EQ(waiter->mResumed, 1) << road.mWhat;
      EXPECT_EQ(waiter->mClosed, 0) << road.mWhat;
    }
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << road.mWhat;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << road.mWhat << ": the proxy is told the name, not the address";
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << road.mWhat;
    // The lookup was made once: a connection that finds the literal settled goes on at once.
    EXPECT_FALSE(StealthConnectHoldSpeculation(ci, 0, never, none)) << road.mWhat;
  }

  // The controls. SOCKS5 on a road that accepts the address: the transport resolves, nothing is held and nothing is looked up. SOCKS4 on any
  // road: never held, never given a name.
  struct NotHeld {
    const char* mWhat;
    const char* mType;
    const char* mRoads;
  };
  const NotHeld notHeld[] = {
      {"socks5, address", "socks", "0=socks5,name,address,v4"},
      {"socks5, address, both families", "socks", "0=socks5,name,address,v4,v6:2001:db8::1"},
      {"socks4, names only", "socks4", "0=socks4,name,v4"},
      {"socks4, unmeasured", "socks4", "0=socks4,v4"},
      {"socks4, address", "socks4", "0=socks4,name,address,v4"},
      {"socks4, IPv6 only", "socks4", "0=socks4,name,address,v6:2001:db8::1"},
  };
  for (const NotHeld& c : notHeld) {
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(c.mRoads));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(c.mType), "not-held.hold.test");
    EXPECT_FALSE(StealthConnectNeedsTarget(ci)) << c.mWhat;
    auto never = [](nsresult) { FAIL() << "nothing is held"; };
    auto none = [](nsresult) {};
    EXPECT_FALSE(StealthConnectHoldSpeculation(ci, 0, never, none)) << c.mWhat;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone) << c.mWhat;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << c.mWhat;
    // The guard of the transaction says the same: a real transaction on the socket thread is not held, and no lookup is started (a lookup
    // would end by giving the transaction to the connection manager, which there is none of here).
    RunOnSts([&] {
      RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
      EXPECT_FALSE(StealthConnectTargetPending(nullptr, trans)) << c.mWhat;
      EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone) << c.mWhat;
      EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << c.mWhat;
    });
  }
}

// G3. A tunnel through an HTTP or HTTPS proxy on a road that sends the name (names only, or unmeasured): after our lookup the literal is empty
// (kDone) and the CONNECT names the origin, in the HTTP/1.1 line and in the HTTP/2 authority; the lookup was made (the record serves the DNS
// phase of the page) and the proxy is told the name, as the retail tells it (nsHttpConnection.cpp:2055-2067). The control is the same name
// on a road that accepts addresses: the CONNECT names the address of the record, as before.
// Red on the old code: OnLookupComplete settles the address of the record whatever the road (StealthConnectTarget.cpp:183-185), so the
// literal is 203.0.113.7 and the first EXPECT_TRUE on the empty literal fails.
TEST(StealthConnectTarget, ATunnelOnARoadThatSendsTheNameNamesTheOriginAndOnARoadWithTheAddressNamesTheAddress)
{
  struct Road {
    const char* mWhat;
    const char* mRoads;
    bool mNamesTheOrigin;
  };
  for (const char* type : {"http", "https"}) {
    for (const Road& road : {Road{"names only", "0=http,name,v4", true}, Road{"unmeasured", "0=http,v4", true},
                             Road{"accepts addresses", "0=http,name,address,v4", false}}) {
      NativeLookupLab lab(road.mRoads);
      lab.Add("origin.test", "203.0.113.7");
      Kit k;
      nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type), "origin.test");
      ASSERT_TRUE(StealthConnectNeedsTarget(ci)) << type << ", " << road.mWhat << ": a name through a tunnel is held on every road";
      ASSERT_NS_SUCCEEDED(RunTheLookupOf(ci)) << type << ", " << road.mWhat;
      EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << type << ", " << road.mWhat;
      ConnectRequest request = ConnectOf(ci);
      if (road.mNamesTheOrigin) {
        EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << type << ", " << road.mWhat;
        EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT origin.test:443 HTTP/"_ns)) << type << ", " << road.mWhat << ": " << request.mLine.get();
        EXPECT_STREQ(request.mHost.get(), "origin.test:443");
        EXPECT_EQ(StealthConnectHostOf(ci, ci->Origin()), ci->Origin()) << "HTTP/1.1: the host a CONNECT names is the origin";
        EXPECT_STREQ(StealthConnectAuthorityOf(ci, ci->GetOrigin()).get(), "origin.test") << "HTTP/2: the authority is the origin's";
        EXPECT_STREQ(H2Authority(ci).get(), "origin.test:443");
      } else {
        EXPECT_STREQ(ci->StealthConnectLiteralOf().mHost.get(), "203.0.113.7") << type << ", " << road.mWhat;
        EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT 203.0.113.7:443 HTTP/"_ns)) << type << ", " << road.mWhat << ": " << request.mLine.get();
        EXPECT_STREQ(H2Authority(ci).get(), "203.0.113.7:443");
      }
      EXPECT_STREQ(ci->Origin(), "origin.test") << "the name stays the origin everywhere else";
    }
  }
}

// doh: the tunnel of the session goes where the record of the origin sends the browser. A page of an http:// origin that has an HTTPS record
// (1 . alpn=http/1.1 port=P) is upgraded to https and a user at home connects to port P of the record's host. The connection info that adopted the
// record has the routed host and port (nsHttpConnectionInfo::CloneAndAdoptHTTPSSVCRecord), and the CONNECT wrote the port of the origin: the TLS
// fell on the plain port of the origin. The connection infos are built as the adoption builds them (the constructor with a routed host and port),
// the lookup is the real one of the tunnel and the CONNECT is the real writer of HTTP/1.1 (the HTTP/2 tunnel is the next test's).
// Red on the old code: the CONNECT is "CONNECT origin.test:443" where the record says "svc.test:8443" (the lookup was of origin.test, whose address is
// 203.0.113.7, where the host of the record has 203.0.113.8).
static nsHttpConnectionInfo* AdoptedRecordOf(Kit& aKit, nsProxyInfo* aProxy, const char* aOrigin, const char* aRoutedHost, int32_t aRoutedPort) {
  aKit.mConnections.AppendElement(new nsHttpConnectionInfo(nsDependentCString(aOrigin), 443, "http/1.1"_ns, ""_ns, aProxy, OriginAttributes(),
                                                           nsDependentCString(aRoutedHost), aRoutedPort, false));
  return aKit.mConnections.LastElement();
}

TEST(StealthConnectTarget, TheConnectOfATunnelOfTheSessionNamesTheHostAndThePortOfTheRecordTheConnectionInfoAdopted)
{
  struct Road {
    const char* mWhat;
    const char* mRoads;
    bool mAddress;
  };
  struct Record {
    const char* mWhat;
    const char* mHost;     // the routed host of the record: the origin itself for a record whose target is "."
    int32_t mPort;
    const char* mAddress;  // the address of that host
  };
  for (const char* type : {"http", "https"}) {
    for (const Road& road : {Road{"names only", "0=http,name,v4", false}, Road{"accepts addresses", "0=http,name,address,v4", true}}) {
      for (const Record& record : {Record{"a record with a port and a target of another name", "svc.test", 8443, "203.0.113.8"},
                                   Record{"a record with a port and the target '.'", "origin.test", 8443, "203.0.113.7"}}) {
        NativeLookupLab lab(road.mRoads);
        lab.Add("origin.test", "203.0.113.7");
        lab.Add("svc.test", "203.0.113.8");
        Kit k;
        nsHttpConnectionInfo* ci = AdoptedRecordOf(k, k.Proxy(type), "origin.test", record.mHost, record.mPort);
        const nsPrintfCString what("%s, %s, %s", type, road.mWhat, record.mWhat);
        ASSERT_TRUE(StealthConnectNeedsTarget(ci)) << what.get();
        ASSERT_NS_SUCCEEDED(RunTheLookupOf(ci)) << what.get();
        // The road that accepts addresses is sent the address of the host of the record; the road that sends the name is sent that name.
        const nsPrintfCString authority("%s:%d", road.mAddress ? record.mAddress : record.mHost, static_cast<int>(record.mPort));
        ConnectRequest request = ConnectOf(ci);
        EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT "_ns + authority + " HTTP/"_ns)) << what.get() << ": " << request.mLine.get();
        EXPECT_STREQ(request.mHost.get(), authority.get()) << what.get();
        EXPECT_STREQ(ci->Origin(), "origin.test") << "the SNI, the certificate check and the Host of the request stay the origin's";
        EXPECT_EQ(ci->OriginPort(), 443);
      }
    }
  }
}

// The HTTP/2 tunnel and the predicate of the case above: the authority is rebuilt from the same functions (H2Authority), and the CONNECT follows the
// record only where the tunnel is the session's and the connection info has the record's host or port. The controls: no record, a record that says
// the origin, a context outside the list of the session, a SOCKS proxy (its socket takes the routed host and port), the connection of the DoH server.
TEST(StealthConnectTarget, TheHttp2AuthorityOfATunnelOfTheSessionIsTheRecordsAndEveryOtherTunnelKeepsTheOrigin)
{
  {
    NativeLookupLab lab("0=http,name,address,v4");
    lab.Add("origin.test", "203.0.113.7");
    lab.Add("svc.test", "203.0.113.8");
    for (const char* type : {"http", "https"}) {
      Kit k;
      nsHttpConnectionInfo* ci = AdoptedRecordOf(k, k.Proxy(type), "origin.test", "svc.test", 8443);
      ASSERT_TRUE(StealthConnectFollowsTheRecord(ci)) << type << ": the premise, a tunnel of the session that adopted a record";
      EXPECT_STREQ(StealthConnectNameOf(ci).get(), "svc.test") << type << ": the browser resolves the host of the record";
      EXPECT_EQ(StealthConnectPortOf(ci, ci->OriginPort()), 8443);
      EXPECT_STREQ(StealthConnectHostOf(ci, ci->Origin()), "svc.test") << type << ": nothing resolved yet, the CONNECT names the host of the record";
      EXPECT_STREQ(H2Authority(ci).get(), "svc.test:8443") << type;
      ASSERT_NS_SUCCEEDED(RunTheLookupOf(ci)) << type;
      EXPECT_STREQ(H2Authority(ci).get(), "203.0.113.8:8443") << type << ": the address of the host of the record";
      // The connection info that follows no record is the origin's, in the same tunnel.
      nsHttpConnectionInfo* plain = k.Conn(k.Proxy(type), "origin.test");
      EXPECT_FALSE(StealthConnectFollowsTheRecord(plain)) << type;
      EXPECT_STREQ(StealthConnectNameOf(plain).get(), "origin.test");
      EXPECT_EQ(StealthConnectPortOf(plain, 443), 443);
      EXPECT_STREQ(H2Authority(plain).get(), "origin.test:443");
    }
  }
  {
    PrefGuard roads("network.trr.stealth.roads", "0=http,name,v4"_ns);
    Kit k;
    // The record names the origin and its own port: the constructor keeps no routed host, and the CONNECT is Mozilla's.
    nsHttpConnectionInfo* same = AdoptedRecordOf(k, k.Proxy("http"), "origin.test", "origin.test", 443);
    EXPECT_TRUE(same->GetRoutedHost().IsEmpty());
    EXPECT_FALSE(StealthConnectFollowsTheRecord(same));
    EXPECT_TRUE(StringBeginsWith(ConnectOf(same).mLine, "CONNECT origin.test:443 HTTP/"_ns));
    // The connection of the DoH server has no record to follow.
    nsHttpConnectionInfo* adopted = AdoptedRecordOf(k, k.Proxy("http"), "origin.test", "svc.test", 8443);
    RefPtr<nsHttpConnectionInfo> trr = adopted->Mutate().SetIsTrrServiceChannel(true).Finalize();
    EXPECT_FALSE(StealthConnectFollowsTheRecord(trr));
    // A SOCKS proxy takes the routed host and the port in its socket, Mozilla's code: no CONNECT of ours.
    nsHttpConnectionInfo* socks = AdoptedRecordOf(k, k.Proxy("socks"), "origin.test", "svc.test", 8443);
    EXPECT_FALSE(StealthConnectFollowsTheRecord(socks));
  }
  {
    // A context that is not in the list of the session: its proxy is the user's, the record is not asked, and a connection info that has one
    // (made here by hand) is not followed.
    PrefGuard roads("network.trr.stealth.roads", "5=http,name,v4"_ns);
    Kit k;
    nsHttpConnectionInfo* adopted = AdoptedRecordOf(k, k.Proxy("http"), "origin.test", "svc.test", 8443);
    EXPECT_FALSE(StealthConnectFollowsTheRecord(adopted));
    EXPECT_TRUE(StringBeginsWith(ConnectOf(adopted).mLine, "CONNECT origin.test:443 HTTP/"_ns)) << ConnectOf(adopted).mLine.get();
    EXPECT_STREQ(H2Authority(adopted).get(), "origin.test:443");
  }
}

// G3b. A lookup that ends with no answer on a road that sends the name. The answer of the lookup is not used there (the CONNECT names the origin
// and the proxy resolves it), so a transaction that waited for it goes on and the proxy is told the name, as the retail tells it with no lookup;
// a road that sends an address has nothing to send and closes what waits (the control). The speculative connections are given the error and drop.
// Red on the old code: StealthConnectFinish closes every transaction with the error of the lookup and leaves the connection info at kNone, so
// the first EXPECT_EQ on the resumed count fails (0 where 1 is expected), and the state is kNone where kDone is expected.
TEST(StealthConnectTarget, ALookupThatFailsOnARoadThatSendsTheNameResumesEveryWaitingTransactionAndTheConnectNamesTheOrigin)
{
  struct Case {
    const char* mWhat;
    const char* mType;
    const char* mRoads;
  };
  const Case cases[] = {
      {"http, names only", "http", "0=http,name,v4"},
      {"https, names only", "https", "0=http,name,v4"},
      {"http, unmeasured", "http", "0=http,v4"},
      {"https, unmeasured", "https", "0=http,v4"},
      {"socks5, names only", "socks", "0=socks5,name,v4"},
      {"socks5, unmeasured", "socks", "0=socks5,v4"},
  };
  for (const Case& c : cases) {
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(c.mRoads));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(c.mType), "origin.test");
    RefPtr<Waiter> first = new Waiter();
    RefPtr<Waiter> second = new Waiter();
    StealthConnectHold(ci->StealthConnectLiteralOf(), first);
    StealthConnectHold(ci->StealthConnectLiteralOf(), second);

    FinishWith(ci, NS_ERROR_UNKNOWN_HOST);

    for (Waiter* waiter : {first.get(), second.get()}) {
      EXPECT_EQ(waiter->mResumed, 1) << c.mWhat;
      EXPECT_EQ(waiter->mClosed, 0) << c.mWhat;
    }
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << c.mWhat;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << c.mWhat << ": the proxy is told the name, never an address";
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << c.mWhat;
    if (nsDependentCString(c.mType).EqualsLiteral("socks")) {
      continue;
    }
    ConnectRequest request = ConnectOf(ci);
    EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT origin.test:443 HTTP/"_ns)) << c.mWhat << ": " << request.mLine.get();
    EXPECT_STREQ(H2Authority(ci).get(), "origin.test:443") << c.mWhat;
    EXPECT_STREQ(ci->Origin(), "origin.test") << c.mWhat;
  }
}

// What the manager does with the transaction it is given again: the guard finds the state settled (kDone) and lets it through, so it is not
// held a second time and no second lookup starts; a second end of the lookup answers nobody and changes nothing.
// Red on the old code: the lookup that failed settles nothing (the state stays kResolving, as the test set it), so the first ASSERT_EQ on kDone
// fails. (With the state not settled the guard would hold the transaction again and start another lookup: that is the loop the settled state prevents; the test stops before it.)
TEST(StealthConnectTarget, AResumedTransactionOfAFailedLookupIsNotHeldAgainAndNoSecondLookupStarts)
{
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,v4"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
    ASSERT_TRUE(StealthConnectTargetPending(nullptr, trans));

    Outcome outcome;
    Finish(ci, NS_ERROR_UNKNOWN_HOST, outcome);
    EXPECT_EQ(outcome.mProcessed, 1);
    EXPECT_EQ(outcome.mClosed, 0);
    ASSERT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);

    // The manager gives the transaction to the guard again.
    EXPECT_FALSE(StealthConnectTargetPending(nullptr, trans)) << "settled: not held again";
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << "no second lookup";
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());

    Finish(ci, NS_ERROR_UNKNOWN_HOST, outcome);
    EXPECT_EQ(outcome.mProcessed, 1) << "a second end of the lookup answers nobody";
    EXPECT_EQ(outcome.mClosed, 0);
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty());
  });
}

// The control: a road that sends only an address has nothing to send when the lookup has no answer, so it closes what waits, with the error
// of the lookup, and settles nothing. An HTTP road that also sends the name goes on by name instead (StealthConnectFinish): what waits is
// resumed and the connection info is settled with no literal.
TEST(StealthConnectTarget, ALookupThatFailsOnARoadThatSendsAnAddressStillClosesWhatWaits)
{
  for (const char* roads : {"0=http,address,v4", "0=http,address,v4,v6:2001:db8::1"}) {
    PrefGuard guard("network.trr.stealth.roads", nsDependentCString(roads));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
    RefPtr<Waiter> first = new Waiter();
    RefPtr<Waiter> second = new Waiter();
    StealthConnectHold(ci->StealthConnectLiteralOf(), first);
    StealthConnectHold(ci->StealthConnectLiteralOf(), second);

    FinishWith(ci, NS_ERROR_UNKNOWN_HOST);

    for (Waiter* waiter : {first.get(), second.get()}) {
      EXPECT_EQ(waiter->mResumed, 0) << roads;
      EXPECT_EQ(waiter->mClosed, 1) << roads;
      EXPECT_EQ(waiter->mCloseError, NS_ERROR_UNKNOWN_HOST) << roads;
    }
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone) << roads;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << roads;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << roads;
  }
  PrefGuard guard("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RefPtr<Waiter> waiter = new Waiter();
  StealthConnectHold(ci->StealthConnectLiteralOf(), waiter);

  FinishWith(ci, NS_ERROR_UNKNOWN_HOST);

  EXPECT_EQ(waiter->mResumed, 1);
  EXPECT_EQ(waiter->mClosed, 0);
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty());
  EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
}

// A speculative connection on a road that sends the name is held for the lookup as a transaction is: behind such a proxy every connection,
// also one made ahead, has the lookup inside its attempt, as for a user at home. A lookup with no answer closes nothing on this road: the
// transaction is resumed and the speculative connections go on, and the CONNECT names the origin.
// Red on the old code: the speculative connection is not held (StealthConnectHoldSpeculation answers false), so the first EXPECT_TRUE fails.
TEST(StealthConnectTarget, ASpeculativeConnectionOnARoadThatSendsTheNameIsHeldBesideATransactionAndBothGoOnWhenTheLookupFails)
{
  struct Road {
    const char* mType;
    const char* mRoads;
  };
  for (const Road& road : {Road{"https", "0=http,name,v4"}, Road{"socks", "0=socks5,name,v4"}}) {
    const char* type = road.mType;
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(road.mRoads));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type), "origin.test");
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    RefPtr<Waiter> transaction = new Waiter();
    int speculative = 0;
    auto resume = [&speculative](nsresult aStatus) {
      EXPECT_EQ(aStatus, NS_OK) << "the lookup with no answer closes nothing on this road";
      ++speculative;
    };
    auto none = [](nsresult) {};

    EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), transaction), 1u) << type;
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, none)) << type;
    EXPECT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, none)) << type;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 3u) << type;
    EXPECT_EQ(speculative, 0) << type;

    FinishWith(ci, NS_ERROR_UNKNOWN_HOST);

    EXPECT_EQ(transaction->mResumed, 1) << type;
    EXPECT_EQ(transaction->mClosed, 0) << type;
    EXPECT_EQ(speculative, 2) << type;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << type;
  }
}

// A preconnect on a road that sends the name starts the lookup of its origin and waits for it; the answer is not used, and its CONNECT names
// the origin.
// Red on the old code: the preconnect goes on at once with no lookup (the guard answers false), so the first EXPECT_TRUE fails.
TEST(StealthConnectTarget, ASpeculativeConnectionOnARoadThatSendsTheNameIsHeldForTheLookupItStarts)
{
  struct Case {
    const char* mWhat;
    const char* mType;
    const char* mRoads;
  };
  const Case cases[] = {
      {"http, names only", "http", "0=http,name,v4"},
      {"https, unmeasured", "https", "0=http,v4"},
      {"socks5, names only", "socks", "0=socks5,name,v4"},
      {"socks5, unmeasured", "socks", "0=socks5,v4"},
  };
  for (const Case& c : cases) {
    NativeLookupLab lab(c.mRoads);
    lab.Add("preconnect.hold.test", "203.0.113.7");
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(c.mType), "preconnect.hold.test");
    ASSERT_TRUE(StealthConnectNeedsTarget(ci)) << c.mWhat << ": a transaction here is held";
    int resumed = 0;
    nsresult status = NS_ERROR_FAILURE;
    auto resume = [&](nsresult aStatus) {
      ++resumed;
      status = aStatus;
    };
    auto onEnd = [ci](nsresult aStatus) { FinishWith(ci, aStatus); };
    ASSERT_TRUE(StealthConnectHoldSpeculation(ci, 0, resume, onEnd)) << c.mWhat;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving) << c.mWhat;
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return resumed == 1; })) << c.mWhat;
    EXPECT_EQ(status, NS_OK) << c.mWhat;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << c.mWhat;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << c.mWhat << ": the proxy is told the name, not the address";
    if (!nsDependentCString(c.mType).EqualsLiteral("socks")) {
      ConnectRequest request = ConnectOf(ci);
      EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT preconnect.hold.test:443 HTTP/"_ns)) << c.mWhat << ": " << request.mLine.get();
    }
  }
}

// The fallback connection of HTTP/3 is a speculative connection that a real transaction waits on (FallbackTransaction, its callback moves
// the transaction off HTTP/3). On a road that sends the name the guard holds it for the lookup of a transaction on the same connection info,
// as it holds any speculative connection, and answers nobody before the lookup is over.
// Red on the old code: the fallback connection is not held (the guard answers false), so the first EXPECT_TRUE fails.
TEST(StealthConnectTarget, AFallbackConnectionOnARoadThatSendsTheNameIsHeldBesideTheLookupOfATransaction)
{
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,v4"_ns);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
  RefPtr<Waiter> transaction = new Waiter();
  EXPECT_EQ(StealthConnectHold(ci->StealthConnectLiteralOf(), transaction), 1u);
  int called = 0;
  RefPtr<SpeculativeTransaction> fallback = new FallbackTransaction(ci, nullptr, 0, [&called](nsresult) { ++called; });

  EXPECT_TRUE(StealthConnectSpeculationPending(nullptr, nullptr, fallback.get(), false));
  EXPECT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 2u);
  EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving);
  EXPECT_EQ(called, 0);
  // The function the guard registered holds the connection info, and needs a manager this test has none of: it is dropped unrun.
  ci->StealthConnectLiteralOf().mHeld.Clear();
}

// B. A speculative connection that is held for a lookup and whose lookup fails: an ordinary one drops (as one that fails does), and a fallback
// connection is given its callback, as Mozilla's own code gives it when the connection cannot be made (nsHttpConnectionMgr.cpp,
// DoSpeculativeConnectionInternal: InvokeCallback), because a real transaction waits on it to move off HTTP/3 and would stall until the
// timeout of HTTP/3. A failed lookup answers with its error where StealthConnectFinish does not give the proxy the name
// (StealthConnectTarget.cpp): on a road with no name form, and, on an HTTP road that also sends the name, for a name the server answered for as
// not existing (NS_ERROR_DEFINITIVE_UNKNOWN_HOST). A lookup with no answer (NS_ERROR_UNKNOWN_HOST) on that second road goes on by name instead.
// Red on the old code: the function the guard registers does nothing when the lookup fails, so the callback of the fallback connection is
// never run and the first EXPECT_EQ on its count fails (0 where 1 is expected).
TEST(StealthConnectTarget, AFallbackConnectionWhoseLookupFailsIsGivenItsCallbackAndAnOrdinaryOneDrops)
{
  const struct {
    const char* mWhat;
    const char* mRoads;
    nsresult mError;
  } cases[] = {
      {"no such name, on a road that also sends the name", "0=http,name,address,v4", NS_ERROR_DEFINITIVE_UNKNOWN_HOST},
      {"no answer, on a road with no name form", "0=http,address,v4", NS_ERROR_UNKNOWN_HOST},
  };
  for (const auto& c : cases) {
    SCOPED_TRACE(c.mWhat);
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(c.mRoads));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
    RunOnSts([&] {
      ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
      int fallbackCalls = 0;
      int plainCalls = 0;
      nsresult fallbackStatus = NS_ERROR_FAILURE;
      RefPtr<SpeculativeTransaction> fallback = new FallbackTransaction(ci, nullptr, 0, [&](nsresult aStatus) {
        ++fallbackCalls;
        fallbackStatus = aStatus;
      });
      RefPtr<SpeculativeTransaction> plain = new SpeculativeTransaction(ci, nullptr, 0, [&](nsresult) { ++plainCalls; }, false);

      ASSERT_TRUE(StealthConnectSpeculationPending(nullptr, nullptr, fallback.get(), false)) << "held for the lookup that is on its way";
      ASSERT_TRUE(StealthConnectSpeculationPending(nullptr, nullptr, plain.get(), false));
      EXPECT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 2u);
      EXPECT_EQ(fallbackCalls, 0) << "nothing is answered before the lookup is over";

      FinishWith(ci, c.mError);

      EXPECT_EQ(fallbackCalls, 1) << "the transaction that waits on the fallback connection is let go";
      EXPECT_EQ(fallbackStatus, NS_OK) << "the form Mozilla's InvokeCallback gives, the one the transaction acts on";
      EXPECT_EQ(plainCalls, 0) << "an ordinary speculative connection drops, as in Mozilla's code";
      EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
    });
  }
}

// G4. The CONNECT to the DoH server is settled without a lookup (StealthConnectSettleTrrServer), and the road decides what it names. The
// server of the DoH is told by one IPv4 literal, the bootstrap address, where the road accepts addresses and the exit has IPv4; otherwise it
// is reached by name (an exit with no IPv4 cannot reach the literal; a road that accepts no address cannot be sent it; the unmeasured road
// goes by name, as the retail), but through SOCKS4, which never receives a name, it is told the literal. The destination is read from the flag
// of the TRR service channel of the connection info (GetIsTrrServiceChannel), not from the name of the origin. The cases of the test of the
// rule this one replaces (the DoH server named only on an exit with no IPv4) are rows here: the server of an exit with no IPv4 is named (context
// 7), the exit with IPv4 takes the address (context 1 and 6, the controls), a name that is not flagged as the server is not named (the last
// assertion), and the direct line (context 10, an entry with no kind and no IPv4) names nothing, where the old rule answered from the fact of
// the launch. That the name of the server is compared without case is the TRR service's (TestStealthSessionResolver.cpp, "compared without
// case" in the test of the lookup of the session).
// Red on the old code: the old rule named the server only for an exit with no IPv4, so the names-only and
// the unmeasured roads with IPv4 (contexts 2, 3, 5) take the bootstrap address where the name is expected.
TEST(StealthConnectTarget, TheDohServerIsNamedInTheConnectWhereTheRoadSendsTheNameAndTakesTheBootstrapAddressWhereItAcceptsOne)
{
  PrefGuard roads("network.trr.stealth.roads",
                  nsDependentCString("1=http,name,address,v4;"
                                     "2=http,name,v4;"
                                     "3=http,v4;"
                                     "4=http,name,address,v6:2001:db8::1;"
                                     "5=socks5,name,v4;"
                                     "6=socks5,name,address,v4,v6:2001:db8::1;"
                                     "7=socks5,name,address,v6:2001:db8::1;"
                                     "8=socks4,v4;"
                                     "9=socks4,name,address,v6:2001:db8::1;"
                                     "10=v6:2001:db8::1"));
  BootstrapLab lab;
  ASSERT_TRUE(StealthContextHasIPv4(1)) << "the premise: the exit of context 1 has IPv4";
  ASSERT_FALSE(StealthContextHasIPv4(7)) << "the premise: the exit of context 7 has none";

  struct Case {
    uint32_t mContext;
    bool mNamed;
    const char* mWhat;
  };
  const Case cases[] = {
      {1, false, "http, accepts addresses, IPv4: the bootstrap address (the control)"},
      {2, true, "http, names only, IPv4"},
      {3, true, "http, unmeasured, IPv4"},
      {4, true, "http, accepts addresses, IPv6 only: the exit cannot reach an IPv4 literal"},
      {5, true, "socks5, names only, IPv4"},
      {6, false, "socks5, accepts addresses, both families: the bootstrap address (the control)"},
      {7, true, "socks5, accepts addresses, IPv6 only: the case of the removed test"},
      {8, false, "socks4, IPv4: never a name"},
      {9, false, "socks4, IPv6 only: never a name, whatever the exit"},
      {10, false, "no kind of proxy: the direct line names nothing to anyone"},
  };
  Kit k;
  for (const Case& c : cases) {
    nsHttpConnectionInfo* ci = k.TrrServerInContext(k.Proxy("https"), kTheDohServer, c.mContext);
    ASSERT_TRUE(ci->GetIsTrrServiceChannel());
    const bool found = StealthConnectSettleTrrServer(ci);
    const StealthConnectLiteral& target = ci->StealthConnectLiteralOf();
    EXPECT_EQ(target.mState, StealthConnectState::kDone) << c.mWhat << ": nothing is left to look up";
    EXPECT_EQ(found, !c.mNamed) << c.mWhat;
    if (c.mNamed) {
      EXPECT_TRUE(target.mHost.IsEmpty()) << c.mWhat;
      EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, nsPrintfCString("CONNECT %s:443 HTTP/", kTheDohServer))) << c.mWhat;
    } else {
      EXPECT_STREQ(target.mHost.get(), "203.0.113.9") << c.mWhat;
      EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, "CONNECT 203.0.113.9:443 HTTP/"_ns)) << c.mWhat;
    }
  }
  // The destination is the flag, not the name: the same name on the connection info of a page (not the TRR service channel) of context 7 is a
  // name like any other on a road that accepts addresses, so the proxy is not told it by name: the bootstrap path, as for any server.
  nsHttpConnectionInfo* page = k.ConnInContext(k.Proxy("https"), kTheDohServer, 7);
  ASSERT_FALSE(page->GetIsTrrServiceChannel());
  EXPECT_TRUE(StealthConnectSettleTrrServer(page)) << "not flagged as the server: not named";
  EXPECT_STREQ(page->StealthConnectLiteralOf().mHost.get(), "203.0.113.9");
}

// A malformed registry (the writer's fault) is never the direct line: the road of the connection is the unmeasured road of the kind of its
// proxy (no form token), with the families of the launch (StealthContextHasIPv4 and IPv6, which read a malformed value as no entry). So the
// session resolves, a name through HTTP or SOCKS5 is held and the proxy is told it, and SOCKS4 never receives a name.
// Red on the old code: the rule is the type of the proxy and the registry is not read, so SOCKS5 is not held (the first EXPECT_TRUE on SOCKS5
// fails). The controls are a registry with no road for the context (empty, or an entry of another context only): the direct line, nothing is
// held; and one with a road for every context ("*"): the same connections are held, as a road says.
TEST(StealthConnectTarget, AMalformedRegistryIsNeverTheDirectLineANameIsHeldAndGoesToTheProxy)
{
  Kit k;
  {
    PrefGuard roads("network.trr.stealth.roads", "0=garbage"_ns);
    EXPECT_TRUE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "origin.test")));
    EXPECT_TRUE(StealthConnectNeedsTarget(k.Conn(k.Proxy("https"), "origin.test")));
    EXPECT_TRUE(StealthConnectNeedsTarget(k.Conn(k.Proxy("socks"), "origin.test")));
    EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("socks4"), "origin.test"))) << "SOCKS4 never receives a name";
    EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "198.51.100.4"))) << "an address is no name";
    EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("socks"), "198.51.100.4")));
    EXPECT_FALSE(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "origin.test", false))) << "an http:// request is the absolute URI";
  }
  struct Registry {
    const char* mValue;
    bool mHeld;
  };
  for (const Registry& registry : {Registry{"", false}, Registry{"5=http,name,v4", false}, Registry{"*=http,name,v4", true}}) {
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(registry.mValue));
    EXPECT_EQ(StealthConnectNeedsTarget(k.Conn(k.Proxy("http"), "origin.test")), registry.mHeld) << "[" << registry.mValue << "]";
  }

  // The lookup of a name through HTTP and through SOCKS5 ends by telling the proxy the name (the empty literal): the road of a malformed
  // registry sends the name.
  NativeLookupLab lab("0=garbage");
  lab.Add("malformed.origin.test", "203.0.113.7");
  for (const char* type : {"http", "socks"}) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type), "malformed.origin.test");
    ASSERT_NS_SUCCEEDED(RunTheLookupOf(ci)) << type;
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << type;
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty()) << type;
  }
}

// The DoH server through an HTTP proxy on a malformed registry is named (the empty literal): the unmeasured road of the kind of the proxy
// sends it by name. Through SOCKS4 it is never named. The control is the same connection on a well-formed road that accepts addresses: the
// bootstrap address.
// Red on the old code: the DoH server is named only for an exit with no IPv4, and a malformed registry
// reads as the launch's families, so it takes the bootstrap address through HTTP too.
TEST(StealthConnectTarget, TheDohServerOnAMalformedRegistryIsNamedInTheConnect)
{
  BootstrapLab lab;
  Kit k;
  {
    PrefGuard roads("network.trr.stealth.roads", "0=garbage"_ns);
    nsHttpConnectionInfo* ci = k.TrrServerInContext(k.Proxy("https"), kTheDohServer, 0);
    EXPECT_FALSE(StealthConnectSettleTrrServer(ci));
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHost.IsEmpty());
    EXPECT_TRUE(StringBeginsWith(ConnectOf(ci).mLine, nsPrintfCString("CONNECT %s:443 HTTP/", kTheDohServer)));
    // Through SOCKS4 on the same malformed registry the server is never named: the kind of the proxy of the connection info is SOCKS4.
    nsHttpConnectionInfo* socks4 = k.TrrServerInContext(k.Proxy("socks4"), kTheDohServer, 0);
    EXPECT_TRUE(StealthConnectSettleTrrServer(socks4)) << "SOCKS4 is told the bootstrap address, never a name";
  }
  {
    PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
    nsHttpConnectionInfo* ci = k.TrrServerInContext(k.Proxy("https"), kTheDohServer, 0);
    EXPECT_TRUE(StealthConnectSettleTrrServer(ci));
    EXPECT_STREQ(ci->StealthConnectLiteralOf().mHost.get(), "203.0.113.9");
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The premise the product counts on: where the proxy is told the name, our lookup of the name serves the DNS phase of the page, so it must be
// the same record as the channel's own prefetch of that name (one DoH query for the name). The core declares both prefs below. The record
// is one only while privacy.partition.network_state.connection_with_proxy is true: the connection info of a request through a proxy then has
// the network-state attributes the prefetch has (nsHttpChannel.cpp:8191-8199 against :8562-8567); with it false the keys differ (the
// connection info has no partition key) and the name is looked up twice.

namespace {

const char kPrefetchViaProxyPref[] = "network.dns.prefetch_via_proxy";

// The listener of the test for the prefetch: nsDNSPrefetch keeps a weak reference to it. Main thread.
class PrefetchListener final : public nsIDNSListener, public nsSupportsWeakReference {
 public:
  NS_DECL_ISUPPORTS
  NS_IMETHOD OnLookupComplete(nsICancelable*, nsIDNSRecord*, nsresult) override {
    mDone = true;
    return NS_OK;
  }
  bool mDone = false;

 private:
  ~PrefetchListener() = default;
};
NS_IMPL_ISUPPORTS(PrefetchListener, nsIDNSListener, nsISupportsWeakReference)

// The valid entries of the DNS cache for aHost with the address type (the records of the lookups of the page, not those of other types).
nsTArray<DNSCacheEntries> DnsCacheEntriesOf(nsIDNSService* aDns, const char* aHost) {
  nsTArray<DNSCacheEntries> all;
  EXPECT_NS_SUCCEEDED(aDns->GetDNSCacheEntries(&all));
  nsTArray<DNSCacheEntries> ofTheHost;
  for (DNSCacheEntries& entry : all) {
    if (entry.hostname.Equals(aHost) && entry.resolveType == nsIDNSService::RESOLVE_TYPE_DEFAULT) {
      ofTheHost.AppendElement(std::move(entry));
    }
  }
  return ofTheHost;
}

// The prefetch of the channel for aHost (the network-state attributes of the channel, storeTiming true, PrefetchHigh) and, once its listener
// ran, our lookup of the same name on a connection info through an HTTP proxy whose attributes follow the pref as a request through a proxy
// has them (nsHttpChannel::BeginConnect, :8191-8199: the channel's network-state attributes with the pref true, no partition key with it
// false), read by StealthSpeculativeProxyAttributes, the function that gives a connection through a proxy its attributes by that pref.
// Returns the entries of the cache for the name when both are done.
void PrefetchAndLookUp(const char* aHost, nsTArray<DNSCacheEntries>& aEntries) {
  NativeLookupLab lab("8=http,name,v4");
  lab.Add(aHost, "203.0.113.7");
  nsAutoCString spec("https://"_ns);
  spec.Append(aHost);
  spec.Append('/');
  nsCOMPtr<nsIURI> uri = UriOf(spec.get());
  ASSERT_TRUE(uri);

  OriginAttributes partitioned;
  partitioned.mUserContextId = 8;
  partitioned.SetPartitionKey(u"(https,top.premise.test)"_ns);
  const OriginAttributes ciAttributes = StealthSpeculativeProxyAttributes(partitioned, true, uri);

  RefPtr<PrefetchListener> listener = new PrefetchListener();
  RefPtr<nsDNSPrefetch> prefetch = new nsDNSPrefetch(uri, partitioned, nsIRequest::TRR_DEFAULT_MODE, listener, true);
  ASSERT_NS_SUCCEEDED(prefetch->PrefetchHigh());
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget"_ns, [&] { return listener->mDone; }));

  Kit k;
  RefPtr<nsHttpConnectionInfo> ci =
      new nsHttpConnectionInfo(nsDependentCString(aHost), 443, ""_ns, ""_ns, k.Proxy("http"), ciAttributes, true, false);
  ASSERT_TRUE(StealthConnectNeedsTarget(ci)) << "a name through an HTTP proxy that is told the name is held for our lookup";
  ASSERT_NS_SUCCEEDED(RunTheLookupOf(ci));
  aEntries = DnsCacheEntriesOf(lab.Dns(), aHost);
}

}  // namespace

TEST(StealthConnectTarget, TheDnsCacheHasOneRecordOfANameForThePrefetchAndOurLookupOnlyWhenTheConnectionsThroughAProxyArePartitioned)
{
  BoolPrefGuard viaProxy(kPrefetchViaProxyPref, true);
  {
    BoolPrefGuard partition(kPartitionWithProxyPref, true);
    nsTArray<DNSCacheEntries> entries;
    PrefetchAndLookUp("premise-partitioned.test", entries);
    ASSERT_EQ(entries.Length(), 1u) << "pref true: the prefetch and our lookup are one record";
    OriginAttributes partitioned;
    partitioned.mUserContextId = 8;
    partitioned.SetPartitionKey(u"(https,top.premise.test)"_ns);
    nsAutoCString suffix;
    partitioned.CreateSuffix(suffix);
    EXPECT_TRUE(entries[0].originAttributesSuffix.Equals(suffix)) << entries[0].originAttributesSuffix.get() << " against " << suffix.get();
  }
  {
    BoolPrefGuard partition(kPartitionWithProxyPref, false);
    nsTArray<DNSCacheEntries> entries;
    PrefetchAndLookUp("premise-unpartitioned.test", entries);
    EXPECT_EQ(entries.Length(), 2u) << "pref false: the keys differ, the name is looked up twice";
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The questions a name costs behind the proxy of the session with the pref of Happy Eyeballs on: no more than the retail asks with no proxy.
// That bound is measured, never written here: the wrapper's cell test_the_doh_questions_of_a_visit_behind_a_proxy_are_the_ones_retail_asks_direct_per_host_and_type
// (tests/test_the_doh_questions_of_a_visit_behind_a_proxy_are_the_ones_retail_asks_direct_per_host_and_type_e2e.py) compares the DoH questions of a
// visit with those of the retail of the same run, per host and per type. What is held here is what our code asks. The prefetch of the channel
// asks for the HTTPS record and, per family, for A and AAAA (nsHttpChannel.cpp:8583-8591, PrefetchHighPerFamily). Behind a proxy of the session
// the channel has no Happy Eyeballs of its own (nsHttpChannel.cpp:8365) and what asked for the name after it asked with af 0: the check of the
// CNAME of HTTPSRecordResolver (HTTPSRecordResolver.cpp:94-101) and the lookup of the CONNECT (StealthConnectLookup). The key of the host resolver
// holds the family and not the canonical name (nsHostRecord.cpp:46-52, network.dns.always_ai_canonname is true), so those lookups found nothing
// of the per-family prefetch and asked again. Now they ask no record of af 0 of their own: the cache holds the two records of the prefetch.
// What is read is the DNS cache, which tells the family of a record and, in its flags, whether the lookup that made it was a prefetch
// (RESOLVE_SPECULATE, which only a prefetch sets; a record keeps the flags of the lookup that made it, and one that joins it changes nothing).
// The channel is opened and cancelled at once (the prefetch is made while it opens, before it connects); the consumers are the real ones, the
// speculative transaction that asks for the HTTPS record (SpeculativeTransaction::FetchHTTPSRR, which makes the HTTPSRecordResolver of Mozilla)
// and the lookup of the CONNECT (StealthConnectResolve). The names resolve with no network: the override of the native resolver, with an HTTPS
// record for each name, so that the lookup of the record has an answer and the resolver waits for the address as it does at home.

namespace {

// The listener of the channel of these tests: the channel is cancelled at once, so it only says when it has ended.
class EndedListener final : public nsIStreamListener {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER
  bool mEnded = false;

 private:
  ~EndedListener() = default;
};
NS_IMPL_ISUPPORTS(EndedListener, nsIStreamListener, nsIRequestObserver)
NS_IMETHODIMP EndedListener::OnStartRequest(nsIRequest*) { return NS_OK; }
NS_IMETHODIMP EndedListener::OnStopRequest(nsIRequest*, nsresult) {
  mEnded = true;
  return NS_OK;
}
NS_IMETHODIMP EndedListener::OnDataAvailable(nsIRequest*, nsIInputStream*, uint64_t, uint32_t) { return NS_OK; }

// The listener of one lookup of the test.
class ProbeListener final : public nsIDNSListener {
 public:
  NS_DECL_ISUPPORTS
  NS_IMETHOD OnLookupComplete(nsICancelable*, nsIDNSRecord*, nsresult aStatus) override {
    mDone = true;
    mStatus = aStatus;
    return NS_OK;
  }
  bool mDone = false;
  nsresult mStatus = NS_OK;

 private:
  ~ProbeListener() = default;
};
NS_IMPL_ISUPPORTS(ProbeListener, nsIDNSListener)

void AppendU16ToTheAnswer(nsCString& aBuf, uint16_t aValue) {
  aBuf += static_cast<char>((aValue >> 8) & 0xff);
  aBuf += static_cast<char>(aValue & 0xff);
}

// The raw bytes of a DNS answer with one HTTPS ServiceMode record (SvcPriority 1, TargetName ".") for aHost, as the override of the native
// resolver takes them (TestDNS.cpp builds the same packet).
nsCString HttpsAnswerFor(const nsACString& aHost) {
  nsCString answer;
  AppendU16ToTheAnswer(answer, 0);       // id
  AppendU16ToTheAnswer(answer, 0x8000);  // flags: a response
  AppendU16ToTheAnswer(answer, 0);       // questions
  AppendU16ToTheAnswer(answer, 1);       // answers
  AppendU16ToTheAnswer(answer, 0);       // authority
  AppendU16ToTheAnswer(answer, 0);       // additional
  MOZ_ALWAYS_SUCCEEDS(DNSPacket::EncodeHost(answer, aHost));
  AppendU16ToTheAnswer(answer, 65);  // type HTTPS
  AppendU16ToTheAnswer(answer, 1);   // class IN
  AppendU16ToTheAnswer(answer, 0);   // ttl, high
  AppendU16ToTheAnswer(answer, 55);  // ttl, low
  nsCString rdata;
  AppendU16ToTheAnswer(rdata, 1);  // SvcPriority 1: ServiceMode
  rdata += '\0';                   // TargetName "."
  AppendU16ToTheAnswer(answer, rdata.Length());
  answer.Append(rdata);
  return answer;
}

// A speculative transaction that asks for the HTTPS record as the preconnect does (SpeculativeTransaction::FetchHTTPSRR, on the socket thread:
// the HTTPSRecordResolver of Mozilla) and, in place of the connection that follows, keeps what it was told: whether the record came.
class HttpsRecordProbe final : public SpeculativeTransaction {
 public:
  explicit HttpsRecordProbe(nsHttpConnectionInfo* aCi) : SpeculativeTransaction(aCi, nullptr, 0, nullptr, false) {}

  nsresult OnHTTPSRRAvailable(nsIDNSHTTPSSVCRecord* aHTTPSSVCRecord, nsISVCBRecord*, const nsACString&) override {
    mGotRecord = !!aHTTPSSVCRecord;
    // The main thread spins its event loop for the end: an event wakes it.
    NS_DispatchToMainThread(NS_NewRunnableFunction("HttpsRecordProbe", [self = RefPtr<HttpsRecordProbe>(this)] { self->mDone = true; }));
    return NS_OK;
  }

  bool mGotRecord = false;  // written on the socket thread before the event that sets mDone
  bool mDone = false;       // main thread
};

// The HTTPS record of aHost asked for by a speculative transaction on a connection info through aProxy (null: none) with aAttributes, run to
// the end of the resolver: when it ends, the answers of the lookups it made are in the DNS cache. Null if the resolver did not start.
already_AddRefed<HttpsRecordProbe> AskForTheHttpsRecord(nsProxyInfo* aProxy, const OriginAttributes& aAttributes, const char* aHost) {
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(nsDependentCString(aHost), 443, ""_ns, ""_ns, aProxy, aAttributes, true, false);
  RefPtr<HttpsRecordProbe> probe = new HttpsRecordProbe(ci);
  nsresult started = NS_ERROR_FAILURE;
  RunOnSts([&] { started = probe->FetchHTTPSRR(); });
  EXPECT_NS_SUCCEEDED(started) << aHost;
  if (NS_FAILED(started)) {
    return nullptr;
  }
  EXPECT_TRUE(SpinEventLoopUntil("StealthConnectTarget: the HTTPS record is answered"_ns, [&] { return probe->mDone; })) << aHost;
  RunOnSts([&] { probe->Close(NS_BINDING_ABORTED); });
  return probe.forget();
}

// Opens the https:// channel for aHost through aProxy (null: none) in the user context aContext, cancels it, makes one lookup of the name
// for each of aProbes (RESOLVE_DISABLE_IPV6: A only; RESOLVE_DISABLE_IPV4: AAAA only; RESOLVE_DEFAULT_FLAGS: af 0), which join the records of
// the prefetch of the channel and wait for them, waits for the end of the channel, runs aAfterTheChannel (the consumers of the name, which are
// given the attributes the prefetch has: those of the network state of the channel) and gives the valid entries of the cache for aHost.
// aBypassProxy: the channel does not ask the proxy service (a channel with no proxy has its prefetch at once instead of after the answer of
// that service).
void OpenAChannelAndLookUp(nsProxyInfo* aProxy, uint32_t aContext, const char* aHost, bool aBypassProxy, nsIDNSService* aDns,
                           std::initializer_list<nsIDNSService::DNSFlags> aProbes,
                           const std::function<void(const OriginAttributes&)>& aAfterTheChannel, nsTArray<DNSCacheEntries>& aEntries) {
  nsCOMPtr<nsIChannel> channel = ChannelThrough(aProxy, aContext, true, false, nullptr, aHost);
  ASSERT_TRUE(channel);
  // The classification of the URL may hold the connection of a channel (nsHttpChannel::AsyncOpenFinal, BeginConnect) before the prefetch.
  ASSERT_NS_SUCCEEDED(channel->SetLoadFlags(nsIChannel::LOAD_BYPASS_URL_CLASSIFIER));
  if (aBypassProxy) {
    nsCOMPtr<nsIHttpChannelInternal> internal = do_QueryInterface(channel);
    ASSERT_TRUE(internal);
    ASSERT_NS_SUCCEEDED(internal->SetBypassProxy(true));
  }
  RefPtr<EndedListener> ended = new EndedListener();
  ASSERT_NS_SUCCEEDED(channel->AsyncOpen(ended));
  ASSERT_NS_SUCCEEDED(channel->Cancel(NS_BINDING_ABORTED));

  OriginAttributes attributes;
  ASSERT_TRUE(StoragePrincipalHelper::GetOriginAttributesForNetworkState(channel, attributes));
  nsTArray<RefPtr<ProbeListener>> listeners;
  nsTArray<nsCOMPtr<nsICancelable>> requests;
  for (const nsIDNSService::DNSFlags probe : aProbes) {
    RefPtr<ProbeListener> listener = new ProbeListener();
    nsCOMPtr<nsICancelable> request;
    ASSERT_NS_SUCCEEDED(aDns->AsyncResolveNative(
        nsDependentCString(aHost), nsIDNSService::RESOLVE_TYPE_DEFAULT,
        probe | nsIDNSService::GetFlagsFromTRRMode(channel->GetTRRMode()) | nsIDNSService::RESOLVE_CANONICAL_NAME, nullptr, listener,
        GetCurrentSerialEventTarget(), attributes, getter_AddRefs(request)));
    listeners.AppendElement(listener);
    requests.AppendElement(request);
  }
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget: the lookups of the test end"_ns, [&] {
    for (const RefPtr<ProbeListener>& listener : listeners) {
      if (!listener->mDone) {
        return false;
      }
    }
    return true;
  }));
  for (const RefPtr<ProbeListener>& listener : listeners) {
    EXPECT_NS_SUCCEEDED(listener->mStatus) << aHost;
  }
  ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget: the channel ends"_ns, [&] { return ended->mEnded; }));
  if (aAfterTheChannel) {
    aAfterTheChannel(attributes);
  }
  aEntries = DnsCacheEntriesOf(aDns, aHost);
}

const DNSCacheEntries* EntryOfFamily(const nsTArray<DNSCacheEntries>& aEntries, uint16_t aFamily) {
  for (const DNSCacheEntries& entry : aEntries) {
    if (entry.family == aFamily) {
      return &entry;
    }
  }
  return nullptr;
}

// Whether the lookup that made the record was a prefetch: the second field of DNSCacheEntries::flags ("type|flags|af|pb|server", the flags in
// hex) holds RESOLVE_SPECULATE.
bool RecordWasMadeByAPrefetch(const DNSCacheEntries& aEntry) {
  const char* flags = strchr(aEntry.flags.get(), '|');
  return flags && (strtoul(flags + 1, nullptr, 16) & static_cast<uint32_t>(nsIDNSService::RESOLVE_SPECULATE));
}

// Native lookups of HTTPS records are on at once on Linux and on Windows 11; the pref turns them on for Windows 10 too (and does nothing elsewhere),
// so that the test is the same on the runners of GitHub.
const char kNativeHttpsPref[] = "network.dns.native_https_query_win10";

}  // namespace

// Red on the old code: behind an HTTP proxy of the session (a tunnel) with the pref of Happy Eyeballs on, the prefetch of the channel is per
// family (the records of af INET and af INET6, made by the prefetch) and the check of the CNAME of the HTTPS record resolver (the flag
// network.dns.https_rr.check_record_with_cname is true) asks for the address with af 0: a third record, which the prefetch does not make, so the
// name is asked again (entries.Length() is 3, ASSERT_EQ below). With the check left out the resolver has only the HTTPS record to wait for, and the cache
// holds the two records of the prefetch.
TEST(StealthConnectTarget, TheCheckOfTheCnameAsksNoAddressOfItsOwnBehindATunnelOfTheSessionWhenHappyEyeballsIsOn)
{
  NativeLookupLab lab("6=http,name,v4,v6:2001:db8::1");
  BoolPrefGuard nativeHttps(kNativeHttpsPref, true);
  BoolPrefGuard pref(kHappyEyeballsPref, true);
  ASSERT_TRUE(Preferences::GetBool(kHappyEyeballsPref, false)) << "the premise, the pref of Happy Eyeballs";
  ASSERT_TRUE(Preferences::GetBool("network.dns.https_rr.check_record_with_cname", false)) << "the premise, Mozilla's check of the CNAME";
  const char* host = "tunnel-cname.on.family.test";
  lab.Add(host, "203.0.113.7");
  lab.Add(host, "2001:db8::7");
  lab.AddHttps(host, HttpsAnswerFor(nsDependentCString(host)));
  Kit k;
  nsProxyInfo* proxy = k.Proxy("http", "127.0.0.1");
  RefPtr<HttpsRecordProbe> probe;
  nsTArray<DNSCacheEntries> entries;
  OpenAChannelAndLookUp(
      proxy, kContextOfTheList, host, false, lab.Dns(), {nsIDNSService::RESOLVE_DISABLE_IPV6, nsIDNSService::RESOLVE_DISABLE_IPV4},
      [&](const OriginAttributes& aAttributes) { probe = AskForTheHttpsRecord(proxy, aAttributes, host); }, entries);
  ASSERT_FALSE(HasFatalFailure());
  ASSERT_TRUE(probe);
  EXPECT_TRUE(probe->mGotRecord) << "the premise: the HTTPS record of the override was found, so the resolver ended with a record";
  ASSERT_EQ(entries.Length(), 2u) << "the records of the prefetch, one per family, and none of af 0 (the lookup of the check of the CNAME)";
  const DNSCacheEntries* inet = EntryOfFamily(entries, PR_AF_INET);
  const DNSCacheEntries* inet6 = EntryOfFamily(entries, PR_AF_INET6);
  ASSERT_TRUE(inet && inet6);
  EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet)) << "the A record is the prefetch's";
  EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet6)) << "the AAAA record is the prefetch's";
}

// The controls of the check of the CNAME, each with the resolver alone (no channel before it): it makes the lookup of af 0 where Mozilla's code
// makes it (the pref of Happy Eyeballs off, a context the session does not proxy, no proxy at all) and makes none where the browser resolves
// the origin with the DoH of the session with the pref on. The record of af 0 is then the resolver's own (no prefetch made it).
// Red on the old code at the case of the pref on in a tunnel of the session: the record of af 0 is there.
TEST(StealthConnectTarget, TheCheckOfTheCnameIsMozillasWhereTheBrowserDoesNotResolveTheOriginWithHappyEyeballsOn)
{
  NativeLookupLab lab("6=http,name,v4,v6:2001:db8::1");
  BoolPrefGuard nativeHttps(kNativeHttpsPref, true);
  struct Case {
    const char* mWhat;
    bool mHappyEyeballs;
    bool mProxy;
    uint32_t mContext;
    bool mAsksForTheAddress;
  };
  const Case cases[] = {
      {"the pref off, a tunnel of the session", false, true, kContextOfTheList, true},
      {"the pref on, a tunnel of the session", true, true, kContextOfTheList, false},
      {"the pref on, a tunnel in a context the session does not proxy", true, true, kContextOutsideTheList, true},
      {"the pref on, no proxy", true, false, kContextOutsideTheList, true},
  };
  Kit k;
  uint32_t index = 0;
  for (const Case& c : cases) {
    BoolPrefGuard pref(kHappyEyeballsPref, c.mHappyEyeballs);
    ASSERT_EQ(Preferences::GetBool(kHappyEyeballsPref, !c.mHappyEyeballs), c.mHappyEyeballs) << "the premise, the pref of Happy Eyeballs";
    const nsPrintfCString host("cname-alone-%u.family.test", index++);
    lab.Add(host.get(), "203.0.113.7");
    lab.Add(host.get(), "2001:db8::7");
    lab.AddHttps(host.get(), HttpsAnswerFor(host));
    OriginAttributes attributes;
    attributes.mUserContextId = c.mContext;
    RefPtr<HttpsRecordProbe> probe = AskForTheHttpsRecord(c.mProxy ? k.Proxy("http", "127.0.0.1") : nullptr, attributes, host.get());
    ASSERT_TRUE(probe) << c.mWhat;
    EXPECT_TRUE(probe->mGotRecord) << c.mWhat << ": the premise, the HTTPS record of the override was found";
    nsTArray<DNSCacheEntries> entries = DnsCacheEntriesOf(lab.Dns(), host.get());
    if (c.mAsksForTheAddress) {
      ASSERT_EQ(entries.Length(), 1u) << c.mWhat << ": the lookup of the check of the CNAME";
      EXPECT_EQ(entries[0].family, PR_AF_UNSPEC) << c.mWhat;
      EXPECT_FALSE(RecordWasMadeByAPrefetch(entries[0])) << c.mWhat << ": nothing but the resolver asked";
    } else {
      EXPECT_EQ(entries.Length(), 0u) << c.mWhat << ": no address was asked for";
    }
  }
}

// Red on the old code: through an HTTP proxy of the session on a road that accepts the address (the transaction is held for the lookup of the
// CONNECT, StealthConnectNeedsTarget) with the pref of Happy Eyeballs on, the prefetch of the channel is per family and the lookup of the CONNECT asks with
// af 0: a record of its own (entries.Length() is 3). Per family it joins the two records of the prefetch. The address of the CONNECT is the
// one of today: the first of the record of the name (the lookup of both families gives the AAAA addresses first) of a family the exit has, so the
// exit with IPv6 is sent the AAAA address and the exit with IPv4 only the A one. The controls are the same with the pref off, where the prefetch is
// one lookup of af 0 and the lookup of the CONNECT joins it (the same on the old code).
TEST(StealthConnectTarget, TheLookupOfTheConnectJoinsTheRecordsOfThePrefetchOfTheChannelAndNamesTheAddressItNamedBefore)
{
  NativeLookupLab lab("6=http,name,address,v4,v6:2001:db8::1;7=http,name,address,v4");
  struct Case {
    const char* mWhat;
    bool mHappyEyeballs;
    uint32_t mContext;
    const char* mHost;
    const char* mAddress;
  };
  const Case cases[] = {
      {"pref on, an exit with IPv6", true, 6, "connect-six.on.family.test", "2001:db8::7"},
      {"pref on, an exit with IPv4 only", true, 7, "connect-four.on.family.test", "203.0.113.7"},
      {"pref off, an exit with IPv6", false, 6, "connect-six.off.family.test", "2001:db8::7"},
      {"pref off, an exit with IPv4 only", false, 7, "connect-four.off.family.test", "203.0.113.7"},
  };
  Kit k;
  for (const Case& c : cases) {
    BoolPrefGuard pref(kHappyEyeballsPref, c.mHappyEyeballs);
    ASSERT_EQ(Preferences::GetBool(kHappyEyeballsPref, !c.mHappyEyeballs), c.mHappyEyeballs) << "the premise, the pref of Happy Eyeballs";
    ASSERT_EQ(StealthContextHasIPv6(c.mContext), c.mContext == 6) << c.mWhat << ": the premise, the families of the exit";
    lab.Add(c.mHost, "2001:db8::7");
    lab.Add(c.mHost, "203.0.113.7");
    nsProxyInfo* proxy = k.Proxy("http", "127.0.0.1");
    nsTArray<DNSCacheEntries> entries;
    nsresult lookup = NS_ERROR_FAILURE;
    nsCString literal;
    OpenAChannelAndLookUp(
        proxy, c.mContext, c.mHost, false, lab.Dns(),
        c.mHappyEyeballs ? std::initializer_list<nsIDNSService::DNSFlags>{nsIDNSService::RESOLVE_DISABLE_IPV6, nsIDNSService::RESOLVE_DISABLE_IPV4}
                         : std::initializer_list<nsIDNSService::DNSFlags>{nsIDNSService::RESOLVE_DEFAULT_FLAGS},
        [&](const OriginAttributes& aAttributes) {
          RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(nsDependentCString(c.mHost), 443, ""_ns, ""_ns, proxy, aAttributes, true, false);
          k.mConnections.AppendElement(ci);  // the Kit holds it for the length of the test, as it does for the others
          ASSERT_TRUE(StealthConnectNeedsTarget(ci.get())) << c.mWhat << ": the transaction is held for the lookup, on a road with the address";
          lookup = RunTheLookupOf(ci.get());
          literal = ci->StealthConnectLiteralOf().mHost;
        },
        entries);
    ASSERT_FALSE(HasFatalFailure()) << c.mWhat;
    EXPECT_NS_SUCCEEDED(lookup) << c.mWhat;
    EXPECT_STREQ(literal.get(), c.mAddress) << c.mWhat << ": the address of the CONNECT";
    if (c.mHappyEyeballs) {
      ASSERT_EQ(entries.Length(), 2u) << c.mWhat << ": the two records of the prefetch, none of af 0 made by the lookup of the CONNECT";
      const DNSCacheEntries* inet = EntryOfFamily(entries, PR_AF_INET);
      const DNSCacheEntries* inet6 = EntryOfFamily(entries, PR_AF_INET6);
      ASSERT_TRUE(inet && inet6) << c.mWhat;
      EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet)) << c.mWhat;
      EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet6)) << c.mWhat;
    } else {
      ASSERT_EQ(entries.Length(), 1u) << c.mWhat << ": the record of the prefetch, which the lookup of the CONNECT joined";
      EXPECT_EQ(entries[0].family, PR_AF_UNSPEC) << c.mWhat;
      EXPECT_TRUE(RecordWasMadeByAPrefetch(entries[0])) << c.mWhat;
    }
  }
}

// The guard of the prefetch of the channel, which is as it is on the old code and after: behind a tunnel of the session with the pref of Happy Eyeballs
// on the prefetch is per family (nsHttpChannel.cpp:8583-8591), so the DNS phase of the page ends at the first answer of the two
// (nsDNSPrefetch::OnLookupComplete forwards the first, nsHttpChannel.cpp:10430-10438), as at home. The two records are the prefetch's. (What a
// page reads, domainLookupEnd, is the end of the first answer; no lookup of ours is on the way to that record.)
// Green on the old code and on the new one: it does not read the lookups of the consumers, which the tests above do.
TEST(StealthConnectTarget, ThePrefetchOfAChannelBehindATunnelOfTheSessionStaysPerFamilyWhenHappyEyeballsIsOn)
{
  NativeLookupLab lab("6=http,name,v4,v6:2001:db8::1");
  BoolPrefGuard pref(kHappyEyeballsPref, true);
  ASSERT_TRUE(Preferences::GetBool(kHappyEyeballsPref, false)) << "the premise, the pref of Happy Eyeballs";
  const char* host = "tunnel-prefetch.on.family.test";
  lab.Add(host, "203.0.113.7");
  lab.Add(host, "2001:db8::7");
  Kit k;
  nsTArray<DNSCacheEntries> entries;
  OpenAChannelAndLookUp(k.Proxy("http", "127.0.0.1"), kContextOfTheList, host, false, lab.Dns(),
                        {nsIDNSService::RESOLVE_DISABLE_IPV6, nsIDNSService::RESOLVE_DISABLE_IPV4}, nullptr, entries);
  ASSERT_FALSE(HasFatalFailure());
  const DNSCacheEntries* inet = EntryOfFamily(entries, PR_AF_INET);
  const DNSCacheEntries* inet6 = EntryOfFamily(entries, PR_AF_INET6);
  ASSERT_TRUE(inet && inet6) << "a record of each family";
  EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet)) << "the A record is the prefetch's";
  EXPECT_TRUE(RecordWasMadeByAPrefetch(*inet6)) << "the AAAA record is the prefetch's";
}

// The consumer of a real transaction: nsHttpTransaction::Init makes the HTTPSRecordResolver of Mozilla where the caps of the transaction have no
// Happy Eyeballs (nsHttpTransaction.cpp:393-405), and the resolver asks for the HTTPS record and, with the check of the CNAME, for the address with af 0.
// The lookup of af 0 is the one of the resolver or the test's: the test asks for the same name with the flags of the resolver and RESOLVE_SPECULATE
// after Init, and joins the record the resolver made (the record keeps the flags of the lookup that made it, so it has no RESOLVE_SPECULATE),
// or makes it (and it has). That tells whether the resolver asked, with no wait for a record that may never come.
// Behind a tunnel of the session with the pref of Happy Eyeballs on:
//  - a plain request has no resolver lookup of af 0 (at home it has no resolver, it has Happy Eyeballs): red on the old code, where the resolver asks;
//  - a WebSocket upgrade has no Happy Eyeballs at home while the pref of the upgrade is off, which is the default of the release, so it has the resolver
//    and the check of the CNAME there, and here: green on the old code and on the new one.
TEST(StealthConnectTarget, ARealTransactionOfAnUpgradeBehindATunnelOfTheSessionStillChecksTheCnameAndAPlainOneDoesNot)
{
  NativeLookupLab lab("6=http,name,v4,v6:2001:db8::1");
  BoolPrefGuard nativeHttps(kNativeHttpsPref, true);
  BoolPrefGuard pref(kHappyEyeballsPref, true);
  ASSERT_TRUE(Preferences::GetBool(kHappyEyeballsPref, false)) << "the premise, the pref of Happy Eyeballs";
  ASSERT_FALSE(Preferences::GetBool("network.http.happy_eyeballs_upgrade_enabled", true)) << "the premise, the pref of the upgrade is off";
  struct Case {
    const char* mWhat;
    const char* mHost;
    bool mUpgrade;
    bool mResolverAsks;
  };
  const Case cases[] = {
      {"a WebSocket upgrade", "transaction-upgrade.family.test", true, true},
      {"a plain request", "transaction-plain.family.test", false, false},
  };
  Kit k;
  for (const Case& c : cases) {
    lab.Add(c.mHost, "203.0.113.7");
    lab.Add(c.mHost, "2001:db8::7");
    nsHttpConnectionInfo* ci = k.ConnInContext(k.Proxy("http", "127.0.0.1"), c.mHost, kContextOfTheList);
    ClosableHead& head = *NewHead();
    head.SetMethod("GET"_ns);
    head.SetVersion(HttpVersion::v1_1);
    head.SetRequestURI("/"_ns);
    if (c.mUpgrade) {
      ASSERT_NS_SUCCEEDED(head.SetHeader(nsHttp::Upgrade, "websocket"_ns, false));
    }
    RefPtr<nsHttpTransaction> trans = new nsHttpTransaction();
    nsCOMPtr<nsITransportEventSink> sink = MakeTransportEventSink();
    ASSERT_NS_SUCCEEDED(trans->Init(0, ci, &head, /*reqBody*/ nullptr, /*reqContentLength*/ 0, /*target*/ gSocketTransportService,
                                    /*callbacks*/ nullptr, /*eventsink*/ sink.get(), /*browserId*/ 0, HttpTrafficCategory::eInvalid,
                                    /*requestContext*/ nullptr, ClassOfService(), /*initialRwin*/ 0, /*responseTimeoutEnabled*/ false,
                                    /*channelId*/ 0, /*transactionObserver*/ MarkClosed(&head), nsILoadInfo::IPAddressSpace::Unknown, LNAPerms{}))
        << c.mWhat;

    RefPtr<ProbeListener> listener = new ProbeListener();
    nsCOMPtr<nsICancelable> request;
    ASSERT_NS_SUCCEEDED(lab.Dns()->AsyncResolveNative(
        nsDependentCString(c.mHost), nsIDNSService::RESOLVE_TYPE_DEFAULT,
        nsIDNSService::RESOLVE_SPECULATE | nsIDNSService::GetFlagsFromTRRMode(ci->GetTRRMode()) | nsIDNSService::RESOLVE_CANONICAL_NAME, nullptr,
        listener, GetCurrentSerialEventTarget(), ci->GetOriginAttributes(), getter_AddRefs(request)))
        << c.mWhat;
    ASSERT_TRUE(SpinEventLoopUntil("StealthConnectTarget: the lookup of af 0 ends"_ns, [&] { return listener->mDone; })) << c.mWhat;
    EXPECT_NS_SUCCEEDED(listener->mStatus) << c.mWhat;
    nsTArray<DNSCacheEntries> entries = DnsCacheEntriesOf(lab.Dns(), c.mHost);
    const DNSCacheEntries* unspec = EntryOfFamily(entries, PR_AF_UNSPEC);
    ASSERT_TRUE(unspec) << c.mWhat;
    EXPECT_EQ(!RecordWasMadeByAPrefetch(*unspec), c.mResolverAsks)
        << c.mWhat << ": the record of af 0 is the resolver's (no RESOLVE_SPECULATE) when it asks for the address of the check of the CNAME";
    RunOnSts([&] { trans->Close(NS_BINDING_ABORTED); });
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The functions of the two hooks. These tests call StealthConnectAsks and StealthHttpsRecordChecksTheCname, which the old code does not have: they
// have no old code to be red on (the tests above are the red ones) and go in with the correction.

// The families the lookup of the CONNECT asks for are those the prefetch of the channel asks for (nsHttpChannel.cpp:8588-8591): with the pref of
// Happy Eyeballs on one lookup for A (RESOLVE_DISABLE_IPV6, first) and one for AAAA (RESOLVE_DISABLE_IPV4), a family left out when the
// transaction disables it, and AAAA left out with network.dns.disableIPv6. The pref off, or no family left, is the one lookup of before.
TEST(StealthConnectTarget, TheLookupsOfTheConnectAskForTheFamiliesThePrefetchOfTheChannelAsksFor)
{
  const auto kIgnoreSocks = nsIDNSService::RESOLVE_IGNORE_SOCKS_DNS;
  const auto kDisableIPv4 = nsIDNSService::RESOLVE_DISABLE_IPV4;
  const auto kDisableIPv6 = nsIDNSService::RESOLVE_DISABLE_IPV6;
  struct Expected {
    nsIDNSService::DNSFlags mFlags;
    StealthConnectFamily mFamily;
  };
  auto check = [](const char* aWhat, const nsTArray<StealthConnectAsk>& aAsks, std::initializer_list<Expected> aExpected) {
    ASSERT_EQ(aAsks.Length(), aExpected.size()) << aWhat;
    size_t i = 0;
    for (const Expected& expected : aExpected) {
      EXPECT_EQ(aAsks[i].mFlags, expected.mFlags) << aWhat << ", lookup " << i;
      EXPECT_EQ(aAsks[i].mFamily, expected.mFamily) << aWhat << ", lookup " << i;
      ++i;
    }
  };
  const auto both = Flags({kIgnoreSocks});
  // The pref off: the lookup of before, whatever the rest says.
  check("pref off", StealthConnectAsks(0, false, false, false, false), {{both, StealthConnectFamily::kBoth}});
  check("pref off, IPv6 off", StealthConnectAsks(0, false, false, false, true),
        {{StealthConnectDnsFlags(0, false, false), StealthConnectFamily::kBoth}});
  check("pref off, IPv4 disabled", StealthConnectAsks(NS_HTTP_DISABLE_IPV4, true, false, false, false),
        {{Flags({kDisableIPv4, kIgnoreSocks}), StealthConnectFamily::kBoth}});
  // The pref on: A, then AAAA.
  check("pref on", StealthConnectAsks(0, false, false, true, false),
        {{Flags({kDisableIPv6, kIgnoreSocks}), StealthConnectFamily::kIPv4}, {Flags({kDisableIPv4, kIgnoreSocks}), StealthConnectFamily::kIPv6}});
  check("pref on, IPv4 disabled", StealthConnectAsks(NS_HTTP_DISABLE_IPV4, true, false, true, false),
        {{Flags({kDisableIPv4, kIgnoreSocks}), StealthConnectFamily::kIPv6}});
  check("pref on, IPv6 disabled", StealthConnectAsks(NS_HTTP_DISABLE_IPV6, false, true, true, false),
        {{Flags({kDisableIPv6, kIgnoreSocks}), StealthConnectFamily::kIPv4}});
  check("pref on, IPv6 off", StealthConnectAsks(0, false, false, true, true),
        {{Flags({kDisableIPv6, kIgnoreSocks}), StealthConnectFamily::kIPv4}});
  // No family left (IPv4 disabled and IPv6 off): the lookup of before.
  check("pref on, IPv4 disabled and IPv6 off", StealthConnectAsks(NS_HTTP_DISABLE_IPV4, true, false, true, true),
        {{Flags({kDisableIPv4, kIgnoreSocks}), StealthConnectFamily::kBoth}});
  // The refresh and the TRR mode of the transaction are the flags of each lookup.
  const uint32_t caps = NS_HTTP_REFRESH_DNS | NS_HTTP_TRR_FLAGS_FROM_MODE(nsIRequest::TRR_ONLY_MODE);
  const auto common = Flags({nsIDNSService::RESOLVE_BYPASS_CACHE, nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE), kIgnoreSocks});
  check("pref on, refresh and TRR only", StealthConnectAsks(caps, false, false, true, false),
        {{Flags({common, kDisableIPv6}), StealthConnectFamily::kIPv4}, {Flags({common, kDisableIPv4}), StealthConnectFamily::kIPv6}});
}

// The hold of a CONNECT ends as Happy Eyeballs of Mozilla moves on from the DNS phase (third_party/rust/happy-eyeballs/src/lib.rs). The
// decision is pure (StealthConnectHoldDecide: the lookups, now, the delay), so the table is the rule, case by case, with the line of the crate
// each one comes from. The delay is 25 ms (network.http.happy_eyeballs_resolution_delay, StaticPrefList.yaml:17354). The preferred lookup is
// AAAA unless the exit has no IPv6; mUsable is "ended with an address the road can use".
TEST(StealthConnectTarget, TheHoldEndsAsHappyEyeballsMovesOnFromTheDnsPhase)
{
  constexpr uint32_t kDelay = 25;
  const TimeStamp t0 = TimeStamp::Now();
  auto at = [&](double aMs) { return t0 + TimeDuration::FromMilliseconds(aMs); };
  using Verdict = StealthConnectHoldVerdict;
  auto running = [](bool aPreferred) {
    StealthConnectHoldLookup lookup;
    lookup.mPreferred = aPreferred;
    return lookup;
  };
  auto ended = [&](bool aPreferred, bool aUsable, double aMs) {
    StealthConnectHoldLookup lookup;
    lookup.mEnded = true;
    lookup.mUsable = aUsable;
    lookup.mPreferred = aPreferred;
    lookup.mEndedAt = at(aMs);
    return lookup;
  };
  auto decide = [&](const char* aWhat, std::initializer_list<StealthConnectHoldLookup> aLookups, double aNowMs, Verdict aVerdict,
                    uint32_t aTimerMs = 0) {
    nsTArray<StealthConnectHoldLookup> lookups;
    for (const StealthConnectHoldLookup& lookup : aLookups) {
      lookups.AppendElement(lookup);
    }
    const StealthConnectHoldDecision decision = StealthConnectHoldDecide(lookups.Elements(), lookups.Length(), at(aNowMs), kDelay);
    EXPECT_EQ(decision.mVerdict, aVerdict) << aWhat;
    EXPECT_EQ(decision.mTimerMs, aTimerMs) << aWhat;
  };
  // [A, AAAA] in the order of the lookups of the hold (StealthConnectAsks); AAAA is the preferred one.
  // A has addresses, AAAA is still running (a name with only an A record: the AAAA lookup ends after a second question, TRRQuery.cpp:293-300):
  // before the delay a timer with what remains (the timer of lib.rs:1232-1250 runs from the earliest completion), at the delay and after it
  // the hold goes on (move_on_with_timeout, lib.rs:2003-2028: "completed" at least resolution_delay ago).
  decide("A with addresses, AAAA running, at the first completion", {ended(false, true, 0), running(true)}, 0, Verdict::kTimer, kDelay);
  decide("A with addresses, AAAA running, 10 ms later", {ended(false, true, 0), running(true)}, 10, Verdict::kTimer, 15);
  decide("A with addresses, AAAA running, a fraction of a millisecond over: the milliseconds that remain are rounded up",
         {ended(false, true, 0), running(true)}, 24.5, Verdict::kTimer, 1);
  decide("A with addresses, AAAA running, at the delay", {ended(false, true, 0), running(true)}, kDelay, Verdict::kGo);
  decide("A with addresses, AAAA running, past the delay", {ended(false, true, 0), running(true)}, 40, Verdict::kGo);
  // A has addresses, AAAA ended with none: the preferred family answered (move_on_without_timeout, lib.rs:1976-1986: positive or negative).
  decide("A with addresses, AAAA ended empty", {ended(false, true, 0), ended(true, false, 3)}, 3, Verdict::kGo);
  // AAAA has addresses, A is running: the preferred family answered with addresses (lib.rs:1962-1986).
  decide("AAAA with addresses, A running", {running(false), ended(true, true, 0)}, 0, Verdict::kGo);
  // An exit with no IPv6 prefers A (lib.rs:793-796, preferred_dns_record_type of DualStackPreferV4): the A answer decides, the AAAA lookup is not waited for.
  decide("the exit has no IPv6: A with addresses, AAAA running", {ended(true, true, 0), running(false)}, 0, Verdict::kGo);
  decide("the exit has no IPv6: AAAA with addresses, A running (the preferred family has not answered)", {running(true), ended(false, true, 0)}, 5,
         Verdict::kTimer, 20);
  // No address to use yet (lib.rs:1946-1957 and :2012-2018: "some positive answers" first): nothing to decide while one lookup runs, a failure
  // when all ended.
  decide("A failed, AAAA running", {ended(false, false, 0), running(true)}, 100, Verdict::kWait);
  decide("A and AAAA failed", {ended(false, false, 0), ended(true, false, 4)}, 4, Verdict::kFailed);
  decide("nothing ended", {running(false), running(true)}, 100, Verdict::kWait);
  // The road that sends an address and gives only IPv6: the A answer has addresses but none the road can use, so it counts as no address.
  decide("an address road with IPv6 only: A with addresses (none usable), AAAA running", {ended(false, false, 0), running(true)}, 100, Verdict::kWait);
  decide("an address road with IPv6 only: A with addresses (none usable), AAAA failed", {ended(false, false, 0), ended(true, false, 6)}, 6,
         Verdict::kFailed);
  // One lookup only (the pref of Happy Eyeballs off, or one family left, StealthConnectAsks): its end decides, as it did.
  decide("one lookup ended with addresses", {ended(false, true, 0)}, 0, Verdict::kGo);
  decide("one lookup failed", {ended(false, false, 0)}, 0, Verdict::kFailed);
  decide("one lookup running", {running(false)}, 100, Verdict::kWait);
}

// The delay is the one of Happy Eyeballs of Mozilla read from its pref with the same max(10, ...) as the glue (happy_eyeballs_glue/src/lib.rs:98-101).
TEST(StealthConnectTarget, TheResolutionDelayOfTheHoldIsTheOneOfHappyEyeballs)
{
  const char kDelayPref[] = "network.http.happy_eyeballs_resolution_delay";
  const int32_t before = Preferences::GetInt(kDelayPref, 25);
  EXPECT_EQ(StealthConnectResolutionDelayMs(), static_cast<uint32_t>(std::max<int32_t>(10, before))) << "the pref as it is";
  ASSERT_NS_SUCCEEDED(Preferences::SetInt(kDelayPref, 3));
  EXPECT_EQ(StealthConnectResolutionDelayMs(), 10u) << "below 10 ms the glue takes 10";
  ASSERT_NS_SUCCEEDED(Preferences::SetInt(kDelayPref, 40));
  EXPECT_EQ(StealthConnectResolutionDelayMs(), 40u);
  ASSERT_NS_SUCCEEDED(Preferences::SetInt(kDelayPref, before));
}

namespace {

// A real transaction made with the caps of Happy Eyeballs, so that it makes no resolver of its own (nsHttpTransaction.cpp:393-405) and no lookup:
// what is read of it is its request head (aUpgrade: the Upgrade header of a WebSocket request) and its WebTransport flag.
already_AddRefed<nsHttpTransaction> MakeTransactionWithNoResolver(nsHttpConnectionInfo* aCi, bool aUpgrade, bool aWebTransport) {
  ClosableHead* aHead = NewHead();
  aHead->SetMethod("GET"_ns);
  aHead->SetVersion(HttpVersion::v1_1);
  aHead->SetRequestURI("/"_ns);
  if (aUpgrade) {
    EXPECT_NS_SUCCEEDED(aHead->SetHeader(nsHttp::Upgrade, "websocket"_ns, false));
  }
  RefPtr<nsHttpTransaction> trans = new nsHttpTransaction();
  trans->SetIsForWebTransport(aWebTransport);
  nsCOMPtr<nsITransportEventSink> sink = MakeTransportEventSink();
  nsresult rv = trans->Init(NS_HTTP_USE_HAPPY_EYEBALLS, aCi, aHead, /*reqBody*/ nullptr, /*reqContentLength*/ 0,
                            /*target*/ gSocketTransportService, /*callbacks*/ nullptr, /*eventsink*/ sink.get(), /*browserId*/ 0,
                            HttpTrafficCategory::eInvalid, /*requestContext*/ nullptr, ClassOfService(), /*initialRwin*/ 0,
                            /*responseTimeoutEnabled*/ false, /*channelId*/ 0, /*transactionObserver*/ MarkClosed(aHead),
                            nsILoadInfo::IPAddressSpace::Unknown, LNAPerms{});
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  return trans.forget();
}

const char kHappyEyeballsUpgradePref[] = "network.http.happy_eyeballs_upgrade_enabled";

}  // namespace

// The check of the CNAME is left out where the browser resolves the origin with the DoH of the session and the pref of Happy Eyeballs is on, and is
// Mozilla's value everywhere else: a tunnel (a connection info that is not the plain-text request through an HTTP proxy, which leaves the name to
// the proxy), in a context of the list. The request that has no Happy Eyeballs at home with the pref on (a WebSocket upgrade, a WebTransport
// session, while the pref of the upgrade is off, as it is in the release) has the resolver there, and keeps the check here.
TEST(StealthConnectTarget, TheCheckOfTheCnameIsLeftOutOnlyWhereTheBrowserResolvesTheOriginWithHappyEyeballsOn)
{
  NativeLookupLab lab("6=http,name,v4,v6:2001:db8::1");
  Kit k;
  for (const bool pref : {false, true}) {
    BoolPrefGuard happyEyeballs(kHappyEyeballsPref, pref);
    ASSERT_EQ(Preferences::GetBool(kHappyEyeballsPref, !pref), pref) << "the premise, the pref of Happy Eyeballs";
    for (const char* type : {"http", "https", "socks"}) {
      nsHttpConnectionInfo* ci = k.ConnInContext(k.Proxy(type), "origin.test", kContextOfTheList);
      EXPECT_EQ(StealthHttpsRecordChecksTheCname(ci, nullptr, true), !pref) << type << " in a context of the list, pref " << pref;
      EXPECT_FALSE(StealthHttpsRecordChecksTheCname(ci, nullptr, false)) << type << ": Mozilla's pref off stays off";
      nsHttpConnectionInfo* outside = k.ConnInContext(k.Proxy(type), "origin.test", kContextOutsideTheList);
      EXPECT_TRUE(StealthHttpsRecordChecksTheCname(outside, nullptr, true)) << type << " in a context outside the list, pref " << pref;
      EXPECT_FALSE(StealthHttpsRecordChecksTheCname(outside, nullptr, false)) << type << " in a context outside the list, Mozilla's pref off";
    }
    EXPECT_TRUE(StealthHttpsRecordChecksTheCname(k.ConnInContext(nullptr, "origin.test", kContextOutsideTheList), nullptr, true))
        << "no proxy, pref " << pref;
    // The plain-text request through an HTTP proxy that is not the session's leaves the name to the proxy: Mozilla's value.
    EXPECT_TRUE(StealthHttpsRecordChecksTheCname(k.ConnInContext(k.Proxy("http"), "origin.test", kContextOfTheList, false), nullptr, true))
        << "an http:// request, pref " << pref;
    EXPECT_TRUE(StealthHttpsRecordChecksTheCname(nullptr, nullptr, true)) << "no connection info, pref " << pref;

    // The transactions of a tunnel of the session. A speculative one is no upgrade (and at home with the pref on it asks for no record).
    nsHttpConnectionInfo* tunnel = k.ConnInContext(k.Proxy("http"), "origin.test", kContextOfTheList);
    RefPtr<nsHttpTransaction> plain = MakeTransactionWithNoResolver(tunnel, false, false);
    RefPtr<nsHttpTransaction> upgrade = MakeTransactionWithNoResolver(tunnel, true, false);
    RefPtr<nsHttpTransaction> webTransport = MakeTransactionWithNoResolver(tunnel, false, true);
    RefPtr<SpeculativeTransaction> speculative = new SpeculativeTransaction(tunnel, nullptr, 0, nullptr, false);
    for (const bool upgradePref : {false, true}) {
      BoolPrefGuard upgradeEnabled(kHappyEyeballsUpgradePref, upgradePref);
      ASSERT_EQ(Preferences::GetBool(kHappyEyeballsUpgradePref, !upgradePref), upgradePref) << "the premise, the pref of the upgrade";
      const char* what = upgradePref ? "the pref of the upgrade on" : "the pref of the upgrade off";
      EXPECT_EQ(StealthHttpsRecordChecksTheCname(tunnel, plain, true), !pref) << "a plain request, pref " << pref << ", " << what;
      EXPECT_EQ(StealthHttpsRecordChecksTheCname(tunnel, speculative, true), !pref) << "a speculative one, pref " << pref << ", " << what;
      EXPECT_EQ(StealthHttpsRecordChecksTheCname(tunnel, upgrade, true), !pref || !upgradePref)
          << "a WebSocket upgrade: no Happy Eyeballs at home with the pref of the upgrade off, pref " << pref << ", " << what;
      EXPECT_EQ(StealthHttpsRecordChecksTheCname(tunnel, webTransport, true), !pref || !upgradePref)
          << "a WebTransport session, pref " << pref << ", " << what;
      EXPECT_FALSE(StealthHttpsRecordChecksTheCname(tunnel, upgrade, false)) << "Mozilla's pref off stays off, " << what;
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// doh-none: a road whose DoH did not answer when the road was born (the confirmation of the DoH of the session, StealthTRRWarm.h) and that
// sends the name. The retail browser behind such a proxy sends the name and waits for no lookup of its own, so on that road nothing waits and
// the browser does not resolve the origin. The tests read the token through the registry of the roads (network.trr.stealth.roads) and the
// functions that exist without it, so they compile on the engine as it was; there `doh-none` is no word of the grammar, the whole registry is
// malformed, and a malformed registry is never the direct line: a name is held for our lookup and the strategy is the origin's.

// A transaction on a road whose DoH did not answer is not held for a lookup, and the CONNECT (or the name of the SOCKS5 request) is the
// origin's. The control is the same road with no token, where the same transaction is held for the lookup.
// Red on the old code: the token is unknown, the registry is malformed and a name is held on a malformed registry (RouteOfContext), so the
// first EXPECT_FALSE (StealthConnectNeedsTarget) fails.
TEST(StealthConnectTarget, ATransactionOnARoadWhoseDoHDidNotAnswerIsNotHeldAndItsConnectNamesTheOrigin)
{
  struct Road {
    const char* mWhat;
    const char* mType;
    const char* mWithToken;
    const char* mWithout;
  };
  for (const Road& road : {Road{"http", "http", "0=http,name,v4,doh-none", "0=http,name,v4"},
                           Road{"https", "https", "0=http,name,v4,doh-none", "0=http,name,v4"},
                           Road{"socks5", "socks", "0=socks5,name,v4,doh-none", "0=socks5,name,v4"}}) {
    {
      // The control: with no token the name is held for the lookup of ours.
      PrefGuard roads("network.trr.stealth.roads", nsDependentCString(road.mWithout));
      Kit k;
      nsHttpConnectionInfo* control = k.Conn(k.Proxy(road.mType), "doh-none.hold.test");
      EXPECT_TRUE(StealthConnectNeedsTarget(control)) << road.mWhat << ": the control, with no token, is held";
      EXPECT_TRUE(StealthRouteOfConnection(control).mHoldForLookup) << road.mWhat;
    }
    PrefGuard roads("network.trr.stealth.roads", nsDependentCString(road.mWithToken));
    Kit k;
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(road.mType), "doh-none.hold.test");
    EXPECT_FALSE(StealthConnectNeedsTarget(ci)) << road.mWhat << ": nothing waits for a lookup of ours";
    const StealthRoute route = StealthRouteOfConnection(ci);
    EXPECT_FALSE(route.mHoldForLookup) << road.mWhat;
    EXPECT_TRUE(route.mNameToProxy) << road.mWhat << ": the proxy is still told the name";
    // A speculative connection and a real transaction both go on at once, and nothing is looked up.
    auto never = [](nsresult) { FAIL() << "nothing is held on a road whose DoH did not answer"; };
    auto none = [](nsresult) {};
    EXPECT_FALSE(StealthConnectHoldSpeculation(ci, 0, never, none)) << road.mWhat;
    RunOnSts([&] {
      RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
      EXPECT_FALSE(StealthConnectTargetPending(nullptr, trans)) << road.mWhat << ": the transaction is not held";
      EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kNone) << road.mWhat << ": no lookup was started";
      EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty()) << road.mWhat;
    });
    // The host the proxy is told is the origin's name.
    EXPECT_STREQ(StealthConnectHostOf(ci, ci->Origin()), "doh-none.hold.test") << road.mWhat;
    if (!strcmp(road.mType, "http") || !strcmp(road.mType, "https")) {
      ConnectRequest request = ConnectOf(ci);
      EXPECT_TRUE(StringBeginsWith(request.mLine, "CONNECT doh-none.hold.test:443 HTTP/"_ns)) << road.mWhat << ": " << request.mLine.get();
      EXPECT_STREQ(request.mHost.get(), "doh-none.hold.test:443") << road.mWhat;
    }
  }
}

// The roads that take the address alone have no name to fall back to: the token changes nothing there, so a name stays held on an HTTP road
// and not held on a SOCKS5 road, exactly as with no token. A road that takes both forms is told the name when the token is there, and nothing
// waits for a lookup of ours: the retail browser behind the same proxy sends the name and loads (the wrapper's
// test_a_page_opens_behind_a_proxy_when_the_doh_does_not_answer_e2e.py). With no token that road sends the address, as before.
// Red on the old code: the token was ignored on a road that takes both forms, so with it an HTTP road held the name for a lookup that never
// answers and no proxy was told the name.
TEST(StealthConnectTarget, TheTokenOfADoHThatDidNotAnswerChangesNothingOnARoadThatSendsTheAddress)
{
  struct Road {
    const char* mType;
    const char* mWithToken;
    const char* mWithout;
    bool mHeld;
    bool mName;
  };
  for (const Road& road : {Road{"http", "0=http,address,v4,doh-none", "0=http,address,v4", true, false},
                           Road{"socks", "0=socks5,address,v4,doh-none", "0=socks5,address,v4", false, false},
                           Road{"http", "0=http,name,address,v4,doh-none", "0=http,name,address,v4", true, true},
                           Road{"socks", "0=socks5,name,address,v4,doh-none", "0=socks5,name,address,v4", false, true}}) {
    for (const bool token : {true, false}) {
      const char* roads = token ? road.mWithToken : road.mWithout;
      const bool name = token && road.mName;
      PrefGuard guard("network.trr.stealth.roads", nsDependentCString(roads));
      Kit k;
      nsHttpConnectionInfo* ci = k.Conn(k.Proxy(road.mType), "address-road.hold.test");
      EXPECT_EQ(StealthConnectNeedsTarget(ci), name ? false : road.mHeld) << roads;
      EXPECT_EQ(StealthRouteOfConnection(ci).mNameToProxy, name) << roads;
    }
  }
}

// The strategy of the DNS of a request on a road whose DoH did not answer is Mozilla's: the proxy resolves the name (PROXY), the channel makes
// no prefetch of the origin and no HTTPS record is asked or waited for; the speculative connection of the same road asks for no HTTPS record
// either. The control is the same road with no token: the browser resolves the origin (ORIGIN) and asks for the record, as before. The
// proxies are those Juggler builds for a road that sends the name: an HTTP tunnel, and a SOCKS5 proxy whose flags leave the name to it.
// Red on the old code: the registry is malformed, which is the road of the proxy of the connection that sends the name, so the strategy is ORIGIN
// and the record is asked: the first EXPECT_EQ fails.
TEST(StealthConnectTarget, TheDnsStrategyOfARoadWhoseDoHDidNotAnswerIsTheProxysAndNoTransactionWaitsForTheHttpsRecord)
{
  const auto kProxy = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_PROXY;
  const auto kOrigin = nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;
  // Context 6: an HTTP road and context 7: a SOCKS5 road, both with the token; contexts 8 and 9: the same roads with no token.
  PrefGuard contexts("network.trr.stealth.roads",
                     "6=http,name,v4,doh-none;7=socks5,name,v4,doh-none;8=http,name,v4;9=socks5,name,v4"_ns);
  StartTheDNSServiceWithItsTRRService();
  Kit k;
  struct Case {
    const char* mWhat;
    const char* mType;
    uint32_t mWithToken;
    uint32_t mWithout;
    uint32_t mFlags;
  };
  for (const Case& c : {Case{"http", "http", 6, 8, 0}, Case{"https", "https", 6, 8, 0},
                        Case{"socks5", "socks", 7, 9, nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST}}) {
    RefPtr<nsHttpConnectionInfo> ci;
    nsCOMPtr<nsIChannel> channel = ChannelThrough(k.Proxy(c.mType, "gw.test", c.mFlags), c.mWithToken, true, true, &ci);
    ASSERT_TRUE(channel && ci) << c.mWhat;
    EXPECT_EQ(StrategyOf(channel), kProxy) << c.mWhat << ": the proxy resolves the name";
    // The record is asked where BeginConnect lets it (nsHttpChannel.cpp: the strategy is the origin's AND this decision): the decision alone is
    // true for a SOCKS5 proxy, where Mozilla's own value is true, and the strategy above is what says no record is asked there.
    EXPECT_FALSE(StrategyOf(channel) == kOrigin && StealthChannelAsksForTheRecordInATunnel(channel, ci, !ci->UsingConnect()))
        << c.mWhat << ": no HTTPS record is asked";
    EXPECT_EQ(StealthSpeculationDNSStrategy(ci, kProxy), kProxy) << c.mWhat << ": the preconnect asks for no HTTPS record";
    EXPECT_EQ(StealthSpeculationDNSStrategy(ci, kOrigin), kOrigin) << c.mWhat << ": Mozilla's value is never taken away";
    // The channel that has not made its connection info yet takes the same decision from its context (a SOCKS5 proxy is the one Mozilla
    // leaves to the browser; an HTTP proxy is Mozilla's PROXY until the channel knows it tunnels).
    nsCOMPtr<nsIChannel> before = ChannelThrough(k.Proxy(c.mType, "gw.test", c.mFlags), c.mWithToken, true, false);
    ASSERT_TRUE(before) << c.mWhat;
    EXPECT_EQ(StrategyOf(before), kProxy) << c.mWhat << ": no connection info yet";

    // The control: the same road with no token, ORIGIN and the record, as before.
    RefPtr<nsHttpConnectionInfo> controlCi;
    nsCOMPtr<nsIChannel> control = ChannelThrough(k.Proxy(c.mType, "gw.test", c.mFlags), c.mWithout, true, true, &controlCi);
    ASSERT_TRUE(control && controlCi) << c.mWhat;
    EXPECT_EQ(StrategyOf(control), kOrigin) << c.mWhat << ": the control, with no token, the browser resolves the origin";
    EXPECT_TRUE(StealthChannelAsksForTheRecordInATunnel(control, controlCi, !controlCi->UsingConnect())) << c.mWhat << ": the control asks for the record";
    EXPECT_EQ(StealthSpeculationDNSStrategy(controlCi, kProxy), kOrigin) << c.mWhat << ": the control's preconnect asks for it too";
    nsCOMPtr<nsIChannel> controlBefore = ChannelThrough(k.Proxy(c.mType, "gw.test", c.mFlags), c.mWithout, true, false);
    ASSERT_TRUE(controlBefore) << c.mWhat;
    if (!strcmp(c.mType, "socks")) {
      EXPECT_EQ(StrategyOf(controlBefore), kOrigin) << c.mWhat << ": the control with no connection info yet";
    }
  }
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The lookup of an origin is the DNS phase of the connection it makes: a transaction with a connection already open to its origin, or
// with one that gets free, takes it and waits for nothing.

namespace {

// A CONNECT proxy of one connection on its own thread: it answers the CONNECT, then every request inside the tunnel with an empty 200 that
// keeps the connection alive. It keeps the CONNECT it was sent, counts the requests it was sent and wakes the main thread at each. With
// aHoldFirst the answer to the first request waits for LetGo(). Its receives and its wait are bounded by kBound, so a request that never
// comes ends it.
const PRIntervalTime kBound = PR_SecondsToInterval(30);

class KeptAliveTunnelProxy final : public Runnable {
 public:
  explicit KeptAliveTunnelProxy(bool aHoldFirst = false)
      : Runnable("TestStealthConnectTarget::KeptAliveTunnelProxy"), mHeld(aHoldFirst) {}

  bool Listen() {
    mListen = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (!mListen || PR_InitializeNetAddr(PR_IpAddrLoopback, 0, &addr) != PR_SUCCESS || PR_Bind(mListen, &addr) != PR_SUCCESS ||
        PR_Listen(mListen, 4) != PR_SUCCESS || PR_GetSockName(mListen, &addr) != PR_SUCCESS) {
      return false;
    }
    mPort = PR_ntohs(addr.inet.port);
    return true;
  }
  int32_t Port() const { return mPort; }
  uint32_t Requests() const { return mRequests; }
  uint32_t Received() const { return mReceived; }
  bool Over() const { return mOver; }
  // Read it once a request was counted: the CONNECT was answered before it.
  const nsCString& Connect() const { return mConnect; }
  void LetGo() {
    MonitorAutoLock lock(mMonitor);
    mHeld = false;
    lock.Notify();
  }

  NS_IMETHOD Run() override {
    PRNetAddr peer;
    PRFileDesc* client = PR_Accept(mListen, &peer, kBound);
    if (client) {
      if (ReadHead(client, &mConnect) && Send(client, "HTTP/1.1 200 Connection Established\r\n\r\n")) {
        while (ReadHead(client)) {
          ++mReceived;
          Wake();
          WaitForRelease();
          if (!Send(client, "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n")) {
            break;
          }
          ++mRequests;
          Wake();
          if (mRequests == 2) {
            break;
          }
        }
      }
      PR_Close(client);
    }
    mOver = true;
    Wake();
    PR_Close(mListen);
    mListen = nullptr;
    return NS_OK;
  }

 private:
  ~KeptAliveTunnelProxy() override {
    if (mListen) {
      PR_Close(mListen);
    }
  }
  static void Wake() { NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthConnectTarget::ProxyWoke", [] {})); }
  // Reads until the end of a request head; nothing sends a body here.
  static bool ReadHead(PRFileDesc* aClient, nsCString* aOut = nullptr) {
    nsAutoCString head;
    char buffer[1024];
    while (head.Find("\r\n\r\n"_ns) == kNotFound) {
      int32_t count = PR_Recv(aClient, buffer, sizeof(buffer), 0, kBound);
      if (count <= 0) {
        return false;
      }
      head.Append(buffer, count);
    }
    if (aOut) {
      aOut->Assign(head);
    }
    return true;
  }
  static bool Send(PRFileDesc* aClient, const char* aText) {
    const int32_t length = static_cast<int32_t>(strlen(aText));
    return PR_Send(aClient, aText, length, 0, kBound) == length;
  }

  // The held answer waits here, on the proxy's own thread, until LetGo(); a wait that runs out of time ends it.
  void WaitForRelease() {
    MOZ_RELEASE_ASSERT(!NS_IsMainThread());
    MonitorAutoLock lock(mMonitor);
    while (mHeld && lock.Wait(TimeDuration::FromSeconds(30)) != CVStatus::Timeout) {
    }
    mHeld = false;
  }

  PRFileDesc* mListen = nullptr;
  int32_t mPort = 0;
  Monitor mMonitor{"KeptAliveTunnelProxy"};
  bool mHeld;
  nsCString mConnect;
  Atomic<uint32_t> mReceived{0};
  Atomic<uint32_t> mRequests{0};
  Atomic<bool> mOver{false};
};

// A transaction that keeps its connection alive, given to the manager as the channel gives it.
already_AddRefed<nsHttpTransaction> MakeKeptAliveTransaction(nsHttpConnectionInfo* aCi) {
  ClosableHead* aHead = NewHead();
  aHead->SetMethod("GET"_ns);
  aHead->SetVersion(HttpVersion::v1_1);
  aHead->SetRequestURI("/"_ns);
  RefPtr<nsHttpTransaction> trans = new nsHttpTransaction();
  nsCOMPtr<nsITransportEventSink> sink = MakeTransportEventSink();
  nsresult rv = trans->Init(NS_HTTP_ALLOW_KEEPALIVE, aCi, aHead, /*reqBody*/ nullptr, /*reqContentLength*/ 0,
                            /*target*/ gSocketTransportService, /*callbacks*/ nullptr, /*eventsink*/ sink.get(), /*browserId*/ 0,
                            HttpTrafficCategory::eInvalid, /*requestContext*/ nullptr, ClassOfService(), /*initialRwin*/ 0,
                            /*responseTimeoutEnabled*/ false, /*channelId*/ 0, /*transactionObserver*/ MarkClosed(aHead),
                            nsILoadInfo::IPAddressSpace::Unknown, LNAPerms{});
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(rv));
  return trans.forget();
}

}  // namespace

// A second request to an origin whose connection is open goes on it while the lookup of the origin runs: the proxy is sent both requests on
// the one connection. The second carries a connection info of its own, as a channel makes it, whose lookup is on its way and never ends.
TEST(StealthConnectTarget, ATransactionGoesOnAnOpenConnectionWhileTheLookupOfItsOriginRuns)
{
  RefPtr<KeptAliveTunnelProxy> proxy = new KeptAliveTunnelProxy();
  ASSERT_TRUE(proxy->Listen());
  nsCOMPtr<nsIThread> thread;
  ASSERT_NS_SUCCEEDED(NS_NewNamedThread("KeptAlive", getter_AddRefs(thread), proxy));

  nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  ASSERT_TRUE(ps);
  nsCOMPtr<nsIProxyInfo> info;
  ASSERT_NS_SUCCEEDED(ps->NewProxyInfoWithAuth("http"_ns, "127.0.0.1"_ns, proxy->Port(), ""_ns, ""_ns, ""_ns, ""_ns,
                                               nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY, UINT32_MAX, nullptr, getter_AddRefs(info)));
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo("origin.test"_ns, 80, ""_ns, ""_ns, static_cast<nsProxyInfo*>(info.get()),
                                                             OriginAttributes(), false, false);

  RefPtr<nsHttpTransaction> first;
  RefPtr<nsHttpTransaction> second;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    StealthConnectSettle(ci, ""_ns);
    first = MakeKeptAliveTransaction(ci);
    closes.Add(first);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the first request is answered"_ns,
                     [&]() { return proxy->Requests() >= 1 || proxy->Over(); });
  ASSERT_EQ(proxy->Requests(), 1u) << "the first request reached the proxy";

  RefPtr<nsHttpConnectionInfo> later = ci->Mutate().Finalize();
  RunOnSts([&] {
    later->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    second = MakeKeptAliveTransaction(later);
    closes.Add(second);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(second), NS_OK);
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the second request is answered or the proxy gives up"_ns,
                     [&]() { return proxy->Requests() >= 2 || proxy->Over(); });
  // Red on the old code: the guard holds the transaction for a lookup that never ends, with the connection idle beside it.
  EXPECT_EQ(proxy->Requests(), 2u) << "the second request waited for the lookup with a connection open to the origin";
  thread->Shutdown();
}

namespace {

// A road that tells the proxy the name: the lookup of an origin that does not resolve ends with no answer and the request goes on, so the
// tests below need no DoH server and no address.
constexpr auto kNameRoad = "0=http,name,v4"_ns;

already_AddRefed<nsHttpConnectionInfo> TunnelThroughTheProxy(const KeptAliveTunnelProxy& aProxy, const nsACString& aOrigin) {
  nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  MOZ_RELEASE_ASSERT(ps);
  nsCOMPtr<nsIProxyInfo> info;
  MOZ_RELEASE_ASSERT(NS_SUCCEEDED(ps->NewProxyInfoWithAuth("http"_ns, "127.0.0.1"_ns, aProxy.Port(), ""_ns, ""_ns, ""_ns, ""_ns,
                                                           nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY, UINT32_MAX, nullptr,
                                                           getter_AddRefs(info))));
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(aOrigin, 80, ""_ns, ""_ns, static_cast<nsProxyInfo*>(info.get()),
                                                             OriginAttributes(), false, false);
  return ci.forget();
}

// Socket thread. Sets aDone and wakes the main thread once the lookup that runs on aCi has ended and every event its end posted has run.
void WhenTheLookupEnds(nsHttpConnectionInfo* aCi, Atomic<bool>& aDone) {
  Atomic<bool>* done = &aDone;
  aCi->StealthConnectLiteralOf().mHeld.AppendElement(StealthConnectHeld{nullptr, [done](nsresult) {
    (void)GetCurrentSerialEventTarget()->Dispatch(NS_NewRunnableFunction("TestStealthConnectTarget::AfterTheEnd", [done] {
      (void)GetCurrentSerialEventTarget()->Dispatch(NS_NewRunnableFunction("TestStealthConnectTarget::LookupOver", [done] {
        *done = true;
        NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthConnectTarget::LookupWoke", [] {}));
      }));
    }));
  }});
}

void SpinUntilTheLookupEnds(Atomic<bool>& aDone) {
  SpinEventLoopUntil("TestStealthConnectTarget: the lookup ends"_ns, [&]() -> bool { return aDone; });
}

}  // namespace

// The connection a transaction opens has the lookup of its origin as its DNS phase, with connectStart not before its end, and a road that
// tells the proxy the name sends the CONNECT with the name when the lookup has no answer. A transaction that takes the open connection has no
// DNS phase.
TEST(StealthConnectTarget, ANewConnectionHasTheLookupAsItsDnsPhaseAndAReusedOneNone)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  RefPtr<KeptAliveTunnelProxy> proxy = new KeptAliveTunnelProxy();
  ASSERT_TRUE(proxy->Listen());
  nsCOMPtr<nsIThread> thread;
  ASSERT_NS_SUCCEEDED(NS_NewNamedThread("KeptAlive", getter_AddRefs(thread), proxy));
  RefPtr<nsHttpConnectionInfo> ci = TunnelThroughTheProxy(*proxy, "origin.invalid"_ns);
  RefPtr<nsHttpConnectionInfo> later = ci->Mutate().Finalize();

  RefPtr<nsHttpTransaction> first;
  RefPtr<nsHttpTransaction> second;
  // Taken on the socket thread once the manager has the first request: the lookup of the origin is on its way, and the name of the proxy,
  // which the socket resolves on its way to the proxy, is not.
  TimeStamp given;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    first = MakeKeptAliveTransaction(ci);
    closes.Add(first);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);
    given = TimeStamp::Now();
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the first request is answered"_ns,
                     [&]() { return proxy->Requests() >= 1 || proxy->Over(); });
  ASSERT_EQ(proxy->Requests(), 1u) << "the request went once, after one lookup";
  EXPECT_TRUE(StringBeginsWith(proxy->Connect(), "CONNECT origin.invalid:80 "_ns)) << proxy->Connect().get();

  RunOnSts([&] {
    second = MakeKeptAliveTransaction(later);
    closes.Add(second);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(second), NS_OK);
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the second request is answered"_ns,
                     [&]() { return proxy->Requests() >= 2 || proxy->Over(); });
  ASSERT_EQ(proxy->Requests(), 2u);

  // Red on the old code: the lookup held the transaction, and the DNS phase of its connection is the one of the name of the proxy.
  EXPECT_FALSE(first->GetDomainLookupStart().IsNull()) << "the new connection has the DNS phase of its lookup";
  EXPECT_FALSE(first->GetDomainLookupEnd().IsNull());
  EXPECT_TRUE(first->GetDomainLookupStart() <= given) << "the DNS phase is the lookup of the origin";
  EXPECT_FALSE(first->GetConnectStart().IsNull());
  EXPECT_TRUE(first->GetDomainLookupStart() <= first->GetDomainLookupEnd());
  // At a user at home Happy Eyeballs takes connectStart when it decides to connect (HappyEyeballsConnectionAttempt.cpp:591-592): the end of
  // the lookup, and not the start of the socket one turn of the queue later.
  EXPECT_TRUE(first->GetDomainLookupEnd() == first->GetConnectStart()) << "the lookup ends where the connection starts";
  EXPECT_TRUE(second->GetDomainLookupStart().IsNull()) << "a connection already used has no DNS phase";
  EXPECT_TRUE(second->GetDomainLookupEnd().IsNull());
  thread->Shutdown();
}

namespace {

// The channel makes its speculative connection and then gives the manager its transaction, on one connection info, on a road that tells the
// proxy the name. The speculative connection waits for the lookup, is made when it ends and is the one the transaction takes: the page reads
// the lookup of its origin as the DNS phase of its connection.
void ThePageTakesTheConnectionMadeAheadAndReadsItsLookup(const nsACString& aOrigin) {
  RefPtr<KeptAliveTunnelProxy> proxy = new KeptAliveTunnelProxy();
  ASSERT_TRUE(proxy->Listen());
  nsCOMPtr<nsIThread> thread;
  ASSERT_NS_SUCCEEDED(NS_NewNamedThread("KeptAlive", getter_AddRefs(thread), proxy));
  RefPtr<nsHttpConnectionInfo> ci = TunnelThroughTheProxy(*proxy, aOrigin);

  RefPtr<nsHttpTransaction> page;
  RefPtr<SpeculativeTransaction> ahead;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    ahead = new SpeculativeTransaction(ci, nullptr, NS_HTTP_ALLOW_KEEPALIVE);
    gHttpHandler->ConnMgr()->DoSpeculativeConnection(ahead, true);
    page = MakeKeptAliveTransaction(ci);
    closes.Add(page);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(page), NS_OK);
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the request is answered"_ns,
                     [&]() { return proxy->Requests() >= 1 || proxy->Over(); });
  ASSERT_EQ(proxy->Requests(), 1u) << "the request went on the one connection the proxy takes";
  nsAutoCString connect("CONNECT ");
  connect.Append(aOrigin);
  connect.AppendLiteral(":80 ");
  EXPECT_TRUE(StringBeginsWith(proxy->Connect(), connect)) << proxy->Connect().get();

  TimeStamp lookupStart;
  TimeStamp lookupEnd;
  RunOnSts([&] {
    lookupStart = ci->StealthConnectLiteralOf().mLookupStart;
    lookupEnd = ci->StealthConnectLiteralOf().mLookupEnd;
  });
  // Red on the old code: the connection made ahead starts before the lookup of the origin, so the page reads no DNS phase of that lookup, or
  // one that ends after its connectStart.
  ASSERT_FALSE(lookupStart.IsNull());
  EXPECT_TRUE(page->GetDomainLookupStart() == lookupStart) << "the DNS phase is the lookup of the origin";
  EXPECT_TRUE(page->GetDomainLookupEnd() == lookupEnd);
  EXPECT_FALSE(page->GetConnectStart().IsNull());
  // Also after the 200 of a tunnel made ahead to an http origin (StealthTunnelAnswered): connectStart is the decision
  // (HappyEyeballsConnectionAttempt.cpp:591-592).
  EXPECT_TRUE(page->GetConnectStart() == lookupEnd) << "the connection starts where the lookup ends";
  thread->Shutdown();
}

}  // namespace

TEST(StealthConnectTarget, ThePageOnAConnectionMadeAheadOnARoadThatSendsTheNameHasTheLookupAsItsDnsPhase)
{
  NativeLookupLab lab("0=http,name,v4");
  lab.Add("ahead.test", "203.0.113.7");
  ThePageTakesTheConnectionMadeAheadAndReadsItsLookup("ahead.test"_ns);
}

// The lookup has no answer: the connection made ahead goes on by name.
TEST(StealthConnectTarget, AConnectionMadeAheadWhoseLookupFailsGoesOnByNameAndThePageHasTheLookupAsItsDnsPhase)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  ThePageTakesTheConnectionMadeAheadAndReadsItsLookup("ahead.invalid"_ns);
}

// A request that waits in the pending queue while the lookup of its origin runs takes the connection that gets free.
TEST(StealthConnectTarget, AQueuedTransactionTakesTheConnectionThatGetsFreeWhileTheLookupOfItsOriginRuns)
{
  RefPtr<KeptAliveTunnelProxy> proxy = new KeptAliveTunnelProxy(/* aHoldFirst */ true);
  ASSERT_TRUE(proxy->Listen());
  nsCOMPtr<nsIThread> thread;
  ASSERT_NS_SUCCEEDED(NS_NewNamedThread("KeptAlive", getter_AddRefs(thread), proxy));
  RefPtr<nsHttpConnectionInfo> ci = TunnelThroughTheProxy(*proxy, "queued.test"_ns);
  RefPtr<nsHttpConnectionInfo> later = ci->Mutate().Finalize();

  RefPtr<nsHttpTransaction> first;
  RefPtr<nsHttpTransaction> second;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    StealthConnectSettle(ci, ""_ns);
    first = MakeKeptAliveTransaction(ci);
    closes.Add(first);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(first), NS_OK);
  });
  SpinEventLoopUntil("TestStealthConnectTarget: the proxy has the first request"_ns,
                     [&]() { return proxy->Received() >= 1 || proxy->Over(); });
  ASSERT_EQ(proxy->Received(), 1u);

  RunOnSts([&] {
    later->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    second = MakeKeptAliveTransaction(later);
    closes.Add(second);
    EXPECT_EQ(gHttpHandler->ConnMgr()->ProcessNewTransaction(second), NS_OK);
  });
  proxy->LetGo();
  SpinEventLoopUntil("TestStealthConnectTarget: the second request is answered or the proxy gives up"_ns,
                     [&]() { return proxy->Requests() >= 2 || proxy->Over(); });
  // Red on the old code: the guard holds the transaction outside the queue, and the free connection is not given to it.
  EXPECT_EQ(proxy->Requests(), 2u) << "the queued request waited for the lookup with a connection that got free";
  RunOnSts([&] { later->StealthConnectLiteralOf().mHeld.Clear(); });
  thread->Shutdown();
}

// A lookup serves one attempt. A request still queued after the queue was processed for the end of its lookup (the limit of connections, a
// blocking request) looks the origin up again when it opens its connection, so the DNS phase of that connection starts then.
TEST(StealthConnectTarget, ARequestStillQueuedAfterTheEndOfTheLookupLooksTheOriginUpAgain)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.invalid");
  Atomic<bool> ended{false};
  RefPtr<nsHttpTransaction> trans;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    trans = MakeTransaction(ci);
    closes.Add(trans);
    ASSERT_TRUE(StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans));
    WhenTheLookupEnds(ci, ended);
  });
  SpinUntilTheLookupEnds(ended);

  const TimeStamp placeFreed = TimeStamp::Now();
  Atomic<bool> endedAgain{false};
  RunOnSts([&] {
    // Red with the literal kept for every later attempt: the guard lets the transaction go with the times of the first lookup.
    EXPECT_TRUE(StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans));
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kResolving);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mLookupStart >= placeFreed);
    WhenTheLookupEnds(ci, endedAgain);
  });
  SpinUntilTheLookupEnds(endedAgain);
}

// The attempt the end of a lookup unblocks passes once, with no second lookup: a road that tells the proxy the name, with no answer, would
// otherwise go round for ever.
TEST(StealthConnectTarget, TheAttemptAFailedLookupUnblocksPassesOnceAndTheNextOneLooksTheOriginUp)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.invalid");
  Atomic<bool> ended{false};
  RefPtr<nsHttpTransaction> trans;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    trans = MakeTransaction(ci);
    closes.Add(trans);
    ASSERT_TRUE(StealthConnectTargetPending(nullptr, trans));
    Outcome outcome;
    Finish(ci, NS_ERROR_UNKNOWN_HOST, outcome);
    EXPECT_EQ(outcome.mProcessed, 1) << "the name goes to the proxy: the transaction goes back to the manager";
    EXPECT_EQ(outcome.mClosed, 0) << "and is not closed";
    EXPECT_FALSE(StealthConnectTargetPending(nullptr, trans)) << "the unblocked attempt passes";
    EXPECT_EQ(ci->StealthConnectLiteralOf().mState, StealthConnectState::kDone) << "with no second lookup";
    // Red with no mark: the next attempt passes too.
    EXPECT_TRUE(StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans)) << "the next attempt looks the origin up";
    WhenTheLookupEnds(ci, ended);
  });
  SpinUntilTheLookupEnds(ended);
}

// The literal of a clone (a connection info made from another, a connection info of an entry) is not the lookup of an attempt of its own.
TEST(StealthConnectTarget, AnAttemptOnAClonedConnectionInfoMakesItsOwnLookup)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  Kit k;
  nsHttpConnectionInfo* source = k.Conn(k.Proxy("https"), "origin.invalid");
  Atomic<bool> ended{false};
  RefPtr<nsHttpTransaction> trans;
  RefPtr<nsHttpConnectionInfo> clone;
  ClosedBeforeTheTestEnds closes;
  RunOnSts([&] {
    StealthConnectSettle(source, ""_ns);
    clone = source->Mutate().Finalize();
    EXPECT_EQ(clone->StealthConnectLiteralOf().mState, StealthConnectState::kDone);
    trans = MakeTransaction(clone);
    closes.Add(trans);
    // Red with the literal kept: the clone passes and its connection has no DNS phase.
    ASSERT_TRUE(StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans));
    EXPECT_FALSE(clone->StealthConnectLiteralOf().mLookupStart.IsNull());
    WhenTheLookupEnds(clone, ended);
  });
  SpinUntilTheLookupEnds(ended);
}

// While a later attempt looks a connection info up again, a connection already opened from it still names the address it was opened for.
TEST(StealthConnectTarget, AConnectionNamesItsAddressWhileALaterAttemptLooksItsConnectionInfoUp)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    StealthConnectSettle(ci, "203.0.113.7"_ns);
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    EXPECT_STREQ(StealthConnectHostOf(ci, "origin.test"), "203.0.113.7");
  });
}

// The new tunnel of an HTTP/2 proxy waits for the lookup outside any queue, and the request takes the times of the lookup itself, since a
// tunnel hands it no connect phase.
TEST(StealthConnectTarget, ATunnelInsideHttp2WaitsForTheLookupAndItsRequestHasTheDnsPhase)
{
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RunOnSts([&] {
    RefPtr<nsHttpTransaction> trans = MakeTransaction(ci);
    ci->StealthConnectLiteralOf().mState = StealthConnectState::kResolving;
    ASSERT_TRUE(StealthConnectTargetPending(nullptr, trans, ci, /* aOutOfQueue */ true));
    ASSERT_EQ(ci->StealthConnectLiteralOf().mHeld.Length(), 1u);
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld[0].mOutOfQueue);
    EXPECT_TRUE(trans->GetDomainLookupStart().IsNull()) << "nothing is written while it waits";

    ci->StealthConnectLiteralOf().mHeld.Clear();
    const TimeStamp start = TimeStamp::Now();
    const TimeStamp end = start + TimeDuration::FromMilliseconds(3);
    ci->StealthConnectLiteralOf().mLookupStart = start;
    ci->StealthConnectLiteralOf().mLookupEnd = end;
    StealthConnectSettle(ci, "203.0.113.7"_ns);
    ASSERT_FALSE(StealthConnectTargetPending(nullptr, trans, ci, /* aOutOfQueue */ true));
    EXPECT_EQ(trans->GetDomainLookupStart(), start);
    EXPECT_EQ(trans->GetDomainLookupEnd(), end);
    EXPECT_TRUE(trans->GetConnectStart().IsNull());

    // A request that is in a queue gets its times from the connection, not here.
    RefPtr<nsHttpTransaction> queued = MakeTransaction(ci);
    StealthConnectSettle(ci, "203.0.113.7"_ns);
    ASSERT_FALSE(StealthConnectTargetPending(nullptr, queued, ci));
    EXPECT_TRUE(queued->GetDomainLookupStart().IsNull());
  });
}

// A request cancelled while it waits outside any queue is not given to the manager again, and the lookup lets go of it.
TEST(StealthConnectTarget, ATransactionCancelledWhileItWaitsOutOfQueueIsNotResumedAndIsReleased)
{
  PrefGuard roads("network.trr.stealth.roads", kNameRoad);
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.invalid");
  Atomic<bool> ended{false};
  RefPtr<nsHttpTransaction> trans;
  RunOnSts([&] {
    trans = MakeTransaction(ci);
    ASSERT_TRUE(StealthConnectTargetPending(gHttpHandler->ConnMgr(), trans, ci, /* aOutOfQueue */ true));
    trans->Close(NS_BINDING_ABORTED);
    WhenTheLookupEnds(ci, ended);
  });
  SpinUntilTheLookupEnds(ended);
  RunOnSts([&] {
    EXPECT_EQ(trans->Status(), NS_BINDING_ABORTED);
    EXPECT_EQ(trans->Connection(), nullptr) << "not dispatched again";
    EXPECT_TRUE(ci->StealthConnectLiteralOf().mHeld.IsEmpty());
    trans->AddRef();
    EXPECT_EQ(trans->Release(), 1u) << "the lookup holds no reference";
  });
}
