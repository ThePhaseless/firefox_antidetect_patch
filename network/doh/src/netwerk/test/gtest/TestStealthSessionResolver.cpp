/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A lookup is answered by DoH or by the host's resolver according to the user
// context it belongs to, with the global mode left at 0. The tables are those
// of the two pure functions: which contexts a value of
// network.trr.stealth.roads marks as proxied, and which flags a lookup enters
// the host resolver with. The suite is TestStealthSessionResolver, which the
// candidate's gtest filter runs.

#include "../../base/StealthExitFamily.h"
#include <initializer_list>

#include "StealthSessionResolver.h"
#include "TRRLoadInfo.h"
#include "TRRQuery.h"
#include "TRRService.h"
#include "gtest/gtest.h"
#include "mozilla/DataMutex.h"
#include "mozilla/Monitor.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/gtest/MozAssertions.h"
#include "mozilla/net/DNS.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsCOMPtr.h"
#include "nsHostRecord.h"
#include "nsHostResolver.h"
#include "nsIContentPolicy.h"
#include "nsIDNSService.h"
#include "nsILoadInfo.h"
#include "nsINativeDNSResolverOverride.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsNetCID.h"
#include "nsQueryObject.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "prnetdb.h"

using namespace mozilla::net;
using mozilla::MonitorAutoLock;
using mozilla::OriginAttributes;
using mozilla::Preferences;

namespace {

nsIDNSService::DNSFlags WithMode(nsIRequest::TRRMode aMode,
                                 nsIDNSService::DNSFlags aOther =
                                     nsIDNSService::RESOLVE_DEFAULT_FLAGS) {
  return static_cast<nsIDNSService::DNSFlags>(
      nsIDNSService::GetFlagsFromTRRMode(aMode) | aOther);
}

// The ids the roads mark as proxied, among the ones the test asks about.
const uint32_t kIds[] = {0, 1, 6, 7, 60, 4294967295u};

struct ListCase {
  const char* mList;
  // Which of kIds are proxied, in the order of kIds.
  bool mProxied[sizeof(kIds) / sizeof(kIds[0])];
};

}  // namespace

TEST(TestStealthSessionResolver, ListParsing)
{
  const ListCase cases[] = {
      // Every entry here has a kind of proxy (socks5), the three forms and both families, which
      // these rows do not distinguish; the kinds are told apart by the rows at the end.
      // Nothing declared yet (the empty value, not malformed): no proxy anywhere. A malformed value
      // is a fault of the writer, so every context has a proxy: the rows that follow marked
      // malformed are true for all six ids.
      {"", {false, false, false, false, false, false}},
      {" ", {true, true, true, true, true, true}},
      // The browser-wide proxy: every context without a proxy of its own.
      {"*=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      // Spaces around the key or the tokens make the value malformed: every context has a proxy
      // (TestStealthRoute.cpp, AMalformedListGivesNoRoadToAnyContext, "A space, anywhere").
      {" *=socks5,name,address,v4,v6:2001:db8::1 ", {true, true, true, true, true, true}},
      {"*=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"6=socks5,name,address,v4,v6:2001:db8::1;*=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      // Contexts with their own proxy: exactly those ids.
      {"6=socks5,name,address,v4,v6:2001:db8::1", {false, false, true, false, false, false}},
      {"0=socks5,name,address,v4,v6:2001:db8::1", {true, false, false, false, false, false}},
      {"6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", {false, false, true, true, false, false}},
      {"4294967295=socks5,name,address,v4,v6:2001:db8::1", {false, false, false, false, false, true}},
      // Whitespace around an entry or a separator, the tab and the newline too: malformed, so a
      // proxy for every id, the well-formed entries beside it included ("A space, anywhere").
      {" 6=socks5,name,address,v4,v6:2001:db8::1 ; 7=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"\t6=socks5,name,address,v4,v6:2001:db8::1;\n7=socks5,name,address,v4,v6:2001:db8::1 ", {true, true, true, true, true, true}},
      // Spurious separators are malformed: an empty entry (";" leading, doubled or trailing:
      // "An empty entry") and an empty token ("," doubled or trailing: "An empty token").
      {";;6=socks5,name,address,v4,v6:2001:db8::1;", {true, true, true, true, true, true}},
      {"6=socks5,,name,address,v4,v6:2001:db8::1,", {true, true, true, true, true, true}},
      // Garbage is not ignored: it makes the whole value malformed, and every context has a proxy,
      // the ids around it included ("A key that is not an id", "A token that is not a known word").
      {"x=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"6=socks5,name,address,v4,v6:2001:db8::1;x=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"6=socks5,name,address,v4,v6:2001:db8::1,x", {true, true, true, true, true, true}},
      {"x=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"**=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"*6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"6 7=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"+6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"-6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"6.0=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"0x6=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      // Leading zeros are not an id: "06" is neither 6 nor 0, the value is malformed.
      {"06=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"00=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"007=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      // An id must fit 32 bits; one that does not makes the value malformed.
      {"4294967296=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      {"99999999999=socks5,name,address,v4,v6:2001:db8::1", {true, true, true, true, true, true}},
      // The kind of proxy: http, socks4 and socks5 each make a proxy (the entry of 6 here).
      {"6=http,name,v4", {false, false, true, false, false, false}},
      {"6=socks4,address,v6:2001:db8::1", {false, false, true, false, false, false}},
      // An entry with no kind of proxy is the direct line: no proxy, and as the entry of its own id
      // it hides the browser-wide proxy (the control is the row of "*" alone above: 6 is proxied there).
      {"*=v4,v6:2001:db8::1", {false, false, false, false, false, false}},
      {"*=socks5,name,address,v4,v6:2001:db8::1;6=v4", {true, true, false, true, true, true}},
      // A road with a kind of proxy and no form token is the road nothing was measured on, not a
      // malformed value (TestStealthRoute.cpp, AProxyThatWasNotMeasuredGoesByName): the contexts
      // 6 and 7 have their proxy, and only they (a malformed value would give a proxy to all six).
      {"6=socks5,v4;7=socks5,name,address,v4,v6:2001:db8::1", {false, false, true, true, false, false}},
  };
  for (const ListCase& c : cases) {
    for (size_t i = 0; i < sizeof(kIds) / sizeof(kIds[0]); i++) {
      EXPECT_EQ(StealthContextHasProxy(kIds[i], nsDependentCString(c.mList)),
                c.mProxied[i])
          << "list [" << c.mList << "] context " << kIds[i];
    }
  }
}

TEST(TestStealthSessionResolver, ContextAgainstList)
{
  // The default context has the id 0 and is proxied by "*" or by "0" only.
  EXPECT_TRUE(StealthContextHasProxy(0, "*=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_TRUE(StealthContextHasProxy(0, "0=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthContextHasProxy(0, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthContextHasProxy(0, ""_ns));
  // A context without a proxy of its own, next to one that has: the roads have
  // an entry for the second only.
  EXPECT_TRUE(StealthContextHasProxy(6, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthContextHasProxy(7, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthContextHasProxy(0, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  // With the browser-wide proxy every context is proxied, one with its own
  // proxy included.
  EXPECT_TRUE(StealthContextHasProxy(7, "*=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_TRUE(StealthContextHasProxy(6, "*=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1"_ns));
}

TEST(TestStealthSessionResolver, ProxiedLookupIsDoHOnly)
{
  // Whatever mode the caller asked for, a proxied lookup is TRR_ONLY: the mask
  // value, both mode bits set.
  EXPECT_EQ(nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE),
            nsIDNSService::RESOLVE_TRR_MODE_MASK);
  for (auto request :
       {nsIRequest::TRR_DEFAULT_MODE, nsIRequest::TRR_DISABLED_MODE,
        nsIRequest::TRR_FIRST_MODE, nsIRequest::TRR_ONLY_MODE}) {
    EXPECT_EQ(StealthResolverFlags(WithMode(request), true, false),
              WithMode(nsIRequest::TRR_ONLY_MODE))
        << "request " << request;
  }
}

TEST(TestStealthSessionResolver, UnproxiedLookupIsNative)
{
  // The services upstream keeps on the host's resolver ask for "TRR disabled"
  // and keep it; a lookup without a mode and one that asks for DoH or for
  // TRR-first become native too, so a context without a proxy never reaches
  // DoH, whatever the other contexts do.
  for (auto request :
       {nsIRequest::TRR_DEFAULT_MODE, nsIRequest::TRR_DISABLED_MODE,
        nsIRequest::TRR_FIRST_MODE, nsIRequest::TRR_ONLY_MODE}) {
    EXPECT_EQ(StealthResolverFlags(WithMode(request), false, false),
              WithMode(nsIRequest::TRR_DISABLED_MODE))
        << "request " << request;
  }
  EXPECT_EQ(WithMode(nsIRequest::TRR_DISABLED_MODE),
            nsIDNSService::RESOLVE_TRR_DISABLED_MODE);
}

TEST(TestStealthSessionResolver, OtherFlagsStay)
{
  // RESOLVE_DISABLE_TRR is another bit: the main-thread synchronous resolve and
  // the retries that skip a TRR-only attempt keep their meaning. So do the
  // cache, priority and address-family bits.
  const nsIDNSService::DNSFlags other = static_cast<nsIDNSService::DNSFlags>(
      nsIDNSService::RESOLVE_DISABLE_TRR | nsIDNSService::RESOLVE_DISABLE_IPV6 |
      nsIDNSService::RESOLVE_BYPASS_CACHE |
      nsIDNSService::RESOLVE_PRIORITY_LOW |
      nsIDNSService::RESOLVE_REFRESH_NEGATIVE_CACHE);
  for (bool proxied : {true, false}) {
    const nsIRequest::TRRMode expected =
        proxied ? nsIRequest::TRR_ONLY_MODE : nsIRequest::TRR_DISABLED_MODE;
    for (auto request :
         {nsIRequest::TRR_DEFAULT_MODE, nsIRequest::TRR_DISABLED_MODE,
          nsIRequest::TRR_FIRST_MODE, nsIRequest::TRR_ONLY_MODE}) {
      EXPECT_EQ(StealthResolverFlags(WithMode(request, other), proxied, false),
                WithMode(expected, other))
          << "proxied " << proxied << " request " << request;
    }
  }
}

TEST(TestStealthSessionResolver, TheResultIsStableUnderASecondCall)
{
  // A lookup and its cancellation both go through the function with the flags
  // the caller gave; applying it to its own result changes nothing.
  const nsIDNSService::DNSFlags other = static_cast<nsIDNSService::DNSFlags>(
      nsIDNSService::RESOLVE_BYPASS_CACHE | nsIDNSService::RESOLVE_SPECULATE);
  for (bool proxied : {true, false}) {
    const nsIDNSService::DNSFlags once =
        StealthResolverFlags(WithMode(nsIRequest::TRR_FIRST_MODE, other),
                             proxied, false);
    EXPECT_EQ(StealthResolverFlags(once, proxied, false), once);
  }
}

TEST(TestStealthSessionResolver, TheDoHServerKeepsItsRequest)
{
  // The DoH request is a request for "TRR disabled" on purpose: resolving the
  // server's own name through DoH would wait for itself. Proxied or not.
  const nsIDNSService::DNSFlags flags =
      WithMode(nsIRequest::TRR_DISABLED_MODE,
               nsIDNSService::RESOLVE_REFRESH_NEGATIVE_CACHE);
  EXPECT_EQ(StealthResolverFlags(flags, true, true), flags);
  EXPECT_EQ(StealthResolverFlags(flags, false, true), flags);
}

// A channel of a context that has a proxy never goes out DIRECT because the lookup of its proxy failed: nsHttpChannel asks
// StealthProxyIsMandatory whether a failed lookup must end the channel. A DoH request always; any other channel when its
// user context has a proxy in the declared roads; a channel of a context without a proxy keeps upstream's failover.
TEST(TestStealthSessionResolver, ADoHChannelIsAlwaysMandatory)
{
  EXPECT_TRUE(StealthProxyIsMandatory(true, 0, ""_ns));
  EXPECT_TRUE(StealthProxyIsMandatory(true, 6, "7=socks5,name,address,v4,v6:2001:db8::1"_ns));
}

TEST(TestStealthSessionResolver, AChannelOfAContextWithAProxyIsMandatory)
{
  EXPECT_TRUE(StealthProxyIsMandatory(false, 6, "6=socks5,name,address,v4,v6:2001:db8::1"_ns)) << "a page of a proxied context failed over to DIRECT";
  EXPECT_TRUE(StealthProxyIsMandatory(false, 7, "*=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_TRUE(StealthProxyIsMandatory(false, 0, "*=socks5,name,address,v4,v6:2001:db8::1"_ns)) << "the browser-wide proxy covers the default context";
  EXPECT_TRUE(StealthProxyIsMandatory(false, 0, "0=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1"_ns));
}

TEST(TestStealthSessionResolver, AChannelOfAContextWithoutAProxyKeepsUpstream)
{
  EXPECT_FALSE(StealthProxyIsMandatory(false, 7, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthProxyIsMandatory(false, 0, "6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_FALSE(StealthProxyIsMandatory(false, 0, ""_ns));
}

TEST(TestStealthSessionResolver, TheContextAndTheListAreReadFromTheLoadInfoAndThePref)
{
  nsAutoCString old;
  const bool hadValue = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", old));
  RefPtr<TRRLoadInfo> loadInfo = new TRRLoadInfo(nullptr, nsIContentPolicy::TYPE_OTHER);
  OriginAttributes attrs;
  attrs.mUserContextId = 7;
  nsCOMPtr<nsILoadInfo> asLoadInfo = loadInfo.get();
  ASSERT_EQ(asLoadInfo->SetOriginAttributes(attrs), NS_OK);

  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(StealthProxyIsMandatory(false, asLoadInfo));
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_FALSE(StealthProxyIsMandatory(false, asLoadInfo));
  EXPECT_TRUE(StealthProxyIsMandatory(true, asLoadInfo)) << "a DoH request does not depend on the roads";
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "0=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(StealthProxyIsMandatory(false, nullptr)) << "no load info is the default context";
  EXPECT_FALSE(StealthProxyIsMandatory(false, asLoadInfo));

  if (hadValue) {
    Preferences::SetCString("network.trr.stealth.roads", old);
  } else {
    Preferences::ClearUser("network.trr.stealth.roads");
  }
}

// A DoH request exists only because a context has a proxy: an answer of the proxy lookup that leaves it DIRECT (no
// proxy info, or a "direct" one) ends the request instead of connecting it.
static already_AddRefed<nsIProxyInfo> ProxyInfoOfType(const nsACString& aType) {
  nsCOMPtr<nsIProtocolProxyService> pps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  nsCOMPtr<nsIProxyInfo> info;
  if (!pps || NS_FAILED(pps->NewProxyInfoWithAuth(aType, "192.0.2.7"_ns, 1080, ""_ns, ""_ns, ""_ns, ""_ns, 0, UINT32_MAX,
                                                  nullptr, getter_AddRefs(info)))) {
    return nullptr;
  }
  return info.forget();
}

TEST(TestStealthSessionResolver, AnAnswerWithNoProxyInfoIsRefusedForADoHRequest)
{
  EXPECT_TRUE(StealthTRRProxyAnswerRefused(nullptr));
  EXPECT_EQ(StealthTRRProxyAnswer(NS_OK, nullptr, true), NS_ERROR_PROXY_CONNECTION_REFUSED);
}

TEST(TestStealthSessionResolver, ADirectProxyInfoIsRefusedForADoHRequest)
{
  nsCOMPtr<nsIProxyInfo> direct = ProxyInfoOfType("direct"_ns);
  ASSERT_TRUE(direct);
  EXPECT_TRUE(StealthTRRProxyAnswerRefused(direct));
  EXPECT_EQ(StealthTRRProxyAnswer(NS_OK, direct, true), NS_ERROR_PROXY_CONNECTION_REFUSED);
}

TEST(TestStealthSessionResolver, AProxyAnswerThatIsAProxyIsLeftAlone)
{
  nsCOMPtr<nsIProxyInfo> socks = ProxyInfoOfType("socks"_ns);
  ASSERT_TRUE(socks);
  EXPECT_FALSE(StealthTRRProxyAnswerRefused(socks));
  EXPECT_EQ(StealthTRRProxyAnswer(NS_OK, socks, true), NS_OK);
  nsCOMPtr<nsIProxyInfo> http = ProxyInfoOfType("http"_ns);
  ASSERT_TRUE(http);
  EXPECT_FALSE(StealthTRRProxyAnswerRefused(http));
}

TEST(TestStealthSessionResolver, OnlyADoHRequestIsRefusedAndAFailureKeepsItsStatus)
{
  // A page channel answered DIRECT (a bypass list matched its host) goes DIRECT: the rule is for the DoH request.
  EXPECT_EQ(StealthTRRProxyAnswer(NS_OK, nullptr, false), NS_OK);
  // The status of a failed lookup is the one the fail-closed rule already reads, whatever the answer.
  EXPECT_EQ(StealthTRRProxyAnswer(NS_ERROR_FAILURE, nullptr, true), NS_ERROR_FAILURE);
  EXPECT_EQ(StealthTRRProxyAnswer(NS_BINDING_ABORTED, nullptr, true), NS_BINDING_ABORTED);
  EXPECT_EQ(StealthTRRProxyAnswer(NS_ERROR_ABORT, nullptr, true), NS_ERROR_ABORT);
}

// The hook of nsHostResolver::ResolveHost and DetachCallback, with the registry read from the pref: a context with a proxy is DoH
// only, a context without one is native. Where the TRR service does not exist in the test process the flags stay as they are.
TEST(TestStealthSessionResolver, TheHookReadsTheRoadsFromThePref)
{
  nsAutoCString old;
  const bool hadValue = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", old));
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);

  const nsIDNSService::DNSFlags given = WithMode(nsIRequest::TRR_DEFAULT_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);
  OriginAttributes proxied;
  proxied.mUserContextId = 7;
  OriginAttributes plain;
  plain.mUserContextId = 3;

  const nsIDNSService::DNSFlags flags = StealthFlagsFollowSession("a.test"_ns, proxied, given);
  const nsIDNSService::DNSFlags other = StealthFlagsFollowSession("a.test"_ns, plain, given);
  if (TRRService::Get()) {
    EXPECT_EQ(flags, WithMode(nsIRequest::TRR_ONLY_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE))
        << "a lookup of a context with a proxy is DoH only";
    EXPECT_EQ(other, WithMode(nsIRequest::TRR_DISABLED_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE))
        << "a lookup of a context without a proxy is native";
  } else {
    EXPECT_EQ(flags, given);
    EXPECT_EQ(other, given);
  }

  if (hadValue) {
    Preferences::SetCString("network.trr.stealth.roads", old);
  } else {
    Preferences::ClearUser("network.trr.stealth.roads");
  }
}

namespace {

// A listener of a lookup that keeps every answer it gets. One that holds the thread (aHoldsTheThread) does not return from its
// first answer on a resolver thread until the test lets it: the resolver of the test has one thread, so a lookup queued behind it
// stays queued, whatever the machine does meanwhile (a state the test makes, no wait for a time).
class RecordingResolveCallback final : public nsResolveHostCallback {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS

  explicit RecordingResolveCallback(bool aHoldsTheThread)
      : mMonitor("TestStealthSessionResolver.RecordingResolveCallback"), mHoldsTheThread(aHoldsTheThread) {}

  void OnResolveHostComplete(nsHostResolver* aResolver, nsHostRecord* aRecord, nsresult aStatus, bool aFromStaleCache) override {
    MonitorAutoLock lock(mMonitor);
    mRecord = aRecord;
    mStatuses.AppendElement(aStatus);
    mMonitor.NotifyAll();
    // The main thread of the test spins in WaitForTheFirstAnswer and re-reads the statuses only after an event of its own: this wakes
    // it, after the status is recorded and before this thread may hold itself below. An answer given on the main thread needs none.
    if (!NS_IsMainThread()) {
      NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthSessionResolver first answer", [] {}));
    }
    // Never on the main thread: an answer given there (a cache hit) must not block the test that would let it go.
    if (mHoldsTheThread && !NS_IsMainThread()) {
      while (!mReleased) {
        lock.Wait();
      }
    }
  }

  bool EqualsAsyncListener(nsIDNSListener* aListener) override { return false; }

  size_t SizeOfIncludingThis(mozilla::MallocSizeOf aMallocSizeOf) const override { return aMallocSizeOf(this); }

  // Spins the main thread's event loop until the first answer has come (the resolver answers every lookup, with an address or an
  // error; OnResolveHostComplete wakes this thread after recording it): the resolver's thread is then inside this callback. False if
  // the loop ended before an answer came.
  bool WaitForTheFirstAnswer() {
    return mozilla::SpinEventLoopUntil("TestStealthSessionResolver::WaitForTheFirstAnswer"_ns, [&]() { return !Statuses().IsEmpty(); });
  }

  void LetTheThreadGo() {
    MonitorAutoLock lock(mMonitor);
    mReleased = true;
    mMonitor.NotifyAll();
  }

  // The record of the last answer.
  RefPtr<nsHostRecord> Record() {
    MonitorAutoLock lock(mMonitor);
    return mRecord;
  }

  nsTArray<nsresult> Statuses() {
    MonitorAutoLock lock(mMonitor);
    return mStatuses.Clone();
  }

 private:
  ~RecordingResolveCallback() = default;

  mozilla::Monitor mMonitor;
  const bool mHoldsTheThread;
  nsTArray<nsresult> mStatuses MOZ_GUARDED_BY(mMonitor);
  bool mReleased MOZ_GUARDED_BY(mMonitor) = false;
  RefPtr<nsHostRecord> mRecord MOZ_GUARDED_BY(mMonitor);
};

NS_IMPL_ISUPPORTS0(RecordingResolveCallback)

// An unsigned pref put back as it was.
class PrefRestorer {
 public:
  explicit PrefRestorer(const char* aName)
      : mName(aName), mHadUserValue(Preferences::HasUserValue(aName)), mOld(Preferences::GetUint(aName)) {}
  ~PrefRestorer() {
    if (mHadUserValue) {
      Preferences::SetUint(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  const bool mHadUserValue;
  const uint32_t mOld;
};

// A boolean pref put back as it was.
class BoolPrefRestorer {
 public:
  explicit BoolPrefRestorer(const char* aName)
      : mName(aName), mHadUserValue(Preferences::HasUserValue(aName)), mOld(Preferences::GetBool(aName)) {}
  ~BoolPrefRestorer() {
    if (mHadUserValue) {
      Preferences::SetBool(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  const bool mHadUserValue;
  const bool mOld;
};

// A string pref put back as it was.
class CStringPrefRestorer {
 public:
  explicit CStringPrefRestorer(const char* aName) : mName(aName), mHadValue(NS_SUCCEEDED(Preferences::GetCString(aName, mOld))) {}
  ~CStringPrefRestorer() {
    if (mHadValue) {
      Preferences::SetCString(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  nsAutoCString mOld;
  const bool mHadValue;
};

// The resolver of the test and the listener that holds its only thread. However the test ends, the thread is let go and the resolver
// shut down before the resolver is released: an assertion that fails must not leave a thread inside a callback.
struct ResolverWithItsThreadHeld {
  RefPtr<nsHostResolver> mResolver;
  RefPtr<RecordingResolveCallback> mHeld = new RecordingResolveCallback(true);
  bool mShutDown = false;

  ~ResolverWithItsThreadHeld() { Finish(); }

  void Finish() {
    if (mResolver && !mShutDown) {
      mShutDown = true;
      mHeld->LetTheThreadGo();
      mResolver->Shutdown();
    }
  }
};

bool IsTheCancellationOnly(const nsTArray<nsresult>& aStatuses) { return aStatuses.Length() == 1 && aStatuses[0] == NS_ERROR_ABORT; }

}  // namespace

// The DNS service creates the TRR service when it starts, and the hook of the resolver reads that service: a test that asserts a
// mode asserts first that the service it reads exists, so that it does not pass because the hook had nothing to read.
static nsCOMPtr<nsIDNSService> StartTheDNSServiceWithItsTRRService() {
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  EXPECT_TRUE(dns) << "no DNS service";
  EXPECT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
  return dns;
}

// A lookup of a context whose exit has no IPv6 is DoH only like any other: the session sets the request mode, whatever the exit
// reaches, and the hook returns flags only, so the family a caller asks for cannot change (the retail asks for A and AAAA). The
// fact that the exit has no IPv6 is met at the connection. The control is a context whose exit has IPv6.
TEST(TestStealthSessionResolver, ALookupOfAContextWithoutIPv6IsDoHOnlyLikeAnyOther)
{
  CStringPrefRestorer roads("network.trr.stealth.roads");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  // The premise: the exit of context 6 has no IPv6 and the exit of context 7 has it.
  ASSERT_FALSE(StealthContextHasIPv6(6));
  ASSERT_TRUE(StealthContextHasIPv6(7));

  const nsIDNSService::DNSFlags given = WithMode(nsIRequest::TRR_DEFAULT_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);
  for (uint32_t context : {6u, 7u}) {
    OriginAttributes attrs;
    attrs.mUserContextId = context;
    EXPECT_EQ(StealthFlagsFollowSession("a.test"_ns, attrs, given),
              WithMode(nsIRequest::TRR_ONLY_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE))
        << "the flags of a lookup of a context with a proxy are the session's, context " << context;
  }
}

namespace {

// The name of the DoH server of the TRR service for the length of a test, put back as it was.
class TRRServerURIRestorer {
 public:
  explicit TRRServerURIRestorer(nsIDNSService* aDns) : mDns(aDns) { mDns->GetCurrentTrrURI(mOld); }
  ~TRRServerURIRestorer() { mDns->SetDetectedTrrURI(mOld); }

 private:
  nsCOMPtr<nsIDNSService> mDns;
  nsAutoCString mOld;
};

}  // namespace

// One decision says whether a lookup goes to the DoH of the session, and the hook of the resolver follows it: a lookup of a context in
// the list is the session's; a lookup of a context outside the list is not (it is native); the name of the DoH server asked for with
// "TRR disabled" is not, even in a context of the list (the DoH request must not wait for itself), and the same name asked for in
// the default mode is (the control of that rule). On every case the answer is true exactly when the flags the hook gives are
// TRR_ONLY.
TEST(TestStealthSessionResolver, OneDecisionSaysWhetherALookupGoesToTheSessionsDoH)
{
  CStringPrefRestorer roads("network.trr.stealth.roads");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  TRRServerURIRestorer serverURI(dns);
  ASSERT_NS_SUCCEEDED(dns->SetDetectedTrrURI("https://doh.stealth-session.example/dns-query"_ns));
  nsAutoCString current;
  ASSERT_NS_SUCCEEDED(dns->GetCurrentTrrURI(current));
  ASSERT_TRUE(current.Equals("https://doh.stealth-session.example/dns-query"_ns)) << "the DoH server was not set: " << current.get();

  OriginAttributes listed;
  listed.mUserContextId = 7;
  OriginAttributes unlisted;
  unlisted.mUserContextId = 3;
  const nsIDNSService::DNSFlags byDefault = WithMode(nsIRequest::TRR_DEFAULT_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);
  const nsIDNSService::DNSFlags disabled = WithMode(nsIRequest::TRR_DISABLED_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);
  const nsIDNSService::DNSFlags onlyTRR = nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE);

  // The answer, and its equivalence with the flags the hook gives the same lookup.
  auto goesToDoH = [&](const nsACString& aHost, const OriginAttributes& aAttrs, nsIDNSService::DNSFlags aFlags) {
    const bool answer = StealthLookupGoesToSessionDoH(aHost, aAttrs, aFlags);
    const nsIDNSService::DNSFlags given = StealthFlagsFollowSession(aHost, aAttrs, aFlags);
    EXPECT_EQ(answer, (given & nsIDNSService::RESOLVE_TRR_MODE_MASK) == onlyTRR)
        << aHost.BeginReading() << " context " << aAttrs.mUserContextId << " flags " << aFlags;
    return answer;
  };

  EXPECT_TRUE(goesToDoH("a.test"_ns, listed, byDefault)) << "a lookup of a context in the list is the session's";
  EXPECT_TRUE(goesToDoH("a.test"_ns, listed, disabled)) << "a lookup for \"TRR disabled\" of a context in the list is the session's";
  EXPECT_FALSE(goesToDoH("a.test"_ns, unlisted, byDefault)) << "a lookup of a context outside the list is native";
  EXPECT_FALSE(goesToDoH("a.test"_ns, unlisted, disabled)) << "a lookup of a context outside the list is native";
  EXPECT_FALSE(goesToDoH("doh.stealth-session.example"_ns, listed, disabled))
      << "the name of the DoH server asked for with \"TRR disabled\" is not the session's";
  EXPECT_FALSE(goesToDoH("DOH.stealth-session.example"_ns, listed, disabled)) << "the name of the server is compared without case";
  EXPECT_TRUE(goesToDoH("doh.stealth-session.example"_ns, listed, byDefault))
      << "the same name asked for in the default mode is the session's";
  EXPECT_FALSE(goesToDoH("doh.stealth-session.example"_ns, unlisted, disabled));
}

// A malformed registry is a fault of the writer, never "no proxy": every context is taken as one with a proxy, so no lookup
// goes to the system resolver and no channel goes out DIRECT. The empty value is not malformed: nothing is declared yet, and
// no context has a proxy. The exit families read a malformed value as no entry, the families of the launch.
TEST(TestStealthSessionResolver, AMalformedRegistrySendsNoLookupToTheSystemResolverAndLeavesNoContextWithoutItsProxy)
{
  const nsIDNSService::DNSFlags onlyTRR = nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE);
  const nsIDNSService::DNSFlags byDefault = WithMode(nsIRequest::TRR_DEFAULT_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);
  const nsIDNSService::DNSFlags disabled = WithMode(nsIRequest::TRR_DISABLED_MODE, nsIDNSService::RESOLVE_BYPASS_CACHE);

  // The pure functions: a malformed value, for every id.
  const char* const malformed[] = {
      " ",
      "x",
      "06=socks5,name,address,v4,v6:2001:db8::1",
      "6=socks5,name,address,v4,v6:2001:db8::1,x",
      ";;6=socks5,name,address,v4,v6:2001:db8::1;",
      "6=socks5;7=socks5,name,address,v4,v6:2001:db8::1",
      "6=socks5,name,address,v4,v6:2001:db8::1;6=socks5,name,address,v4,v6:2001:db8::1",
      "garbage;06=socks5,name,address,v4,v6:2001:db8::1",
      "0=socks5,name,address,v4,v6:2001:db8::1; 6=socks5,name,address,v4,v6:2001:db8::1",
  };
  for (const char* value : malformed) {
    for (uint32_t id : kIds) {
      EXPECT_TRUE(StealthContextHasProxy(id, nsDependentCString(value))) << "[" << value << "] context " << id;
      EXPECT_TRUE(StealthProxyIsMandatory(false, id, nsDependentCString(value))) << "[" << value << "] context " << id;
      const nsIDNSService::DNSFlags flags = StealthResolverFlags(byDefault, StealthContextHasProxy(id, nsDependentCString(value)), false);
      EXPECT_EQ(flags & nsIDNSService::RESOLVE_TRR_MODE_MASK, onlyTRR) << "[" << value << "] context " << id;
    }
  }
  // The two channels that were not mandatory when the value was read as "no proxy".
  EXPECT_TRUE(StealthProxyIsMandatory(false, 6, "garbage;06=socks5,name,address,v4,v6:2001:db8::1"_ns));
  EXPECT_TRUE(StealthProxyIsMandatory(false, 0, "0=socks5,name,address,v4,v6:2001:db8::1; 6=socks5,name,address,v4,v6:2001:db8::1"_ns));
  // The control: the empty value is no road yet, and no context has a proxy.
  for (uint32_t id : kIds) {
    EXPECT_FALSE(StealthContextHasProxy(id, ""_ns)) << "context " << id;
    EXPECT_FALSE(StealthProxyIsMandatory(false, id, ""_ns)) << "context " << id;
    const nsIDNSService::DNSFlags flags = StealthResolverFlags(byDefault, StealthContextHasProxy(id, ""_ns), false);
    EXPECT_NE(flags & nsIDNSService::RESOLVE_TRR_MODE_MASK, onlyTRR) << "context " << id;
  }

  // Through the pref and the hook: a value with a fault and a well-formed entry for context 6.
  CStringPrefRestorer roads("network.trr.stealth.roads");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;x=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
  ASSERT_TRUE(dns);
  ASSERT_TRUE(TRRService::Get());
  TRRServerURIRestorer serverURI(dns);
  ASSERT_NS_SUCCEEDED(dns->SetDetectedTrrURI("https://doh.stealth-session.example/dns-query"_ns));

  auto goesToDoH = [&](const nsACString& aHost, const OriginAttributes& aAttrs, nsIDNSService::DNSFlags aFlags) {
    const bool answer = StealthLookupGoesToSessionDoH(aHost, aAttrs, aFlags);
    const nsIDNSService::DNSFlags given = StealthFlagsFollowSession(aHost, aAttrs, aFlags);
    EXPECT_EQ(answer, (given & nsIDNSService::RESOLVE_TRR_MODE_MASK) == onlyTRR)
        << aHost.BeginReading() << " context " << aAttrs.mUserContextId << " flags " << aFlags;
    return answer;
  };
  auto loadInfoOf = [](uint32_t aContext) {
    RefPtr<TRRLoadInfo> loadInfo = new TRRLoadInfo(nullptr, nsIContentPolicy::TYPE_OTHER);
    OriginAttributes attrs;
    attrs.mUserContextId = aContext;
    nsCOMPtr<nsILoadInfo> asLoadInfo = loadInfo.get();
    EXPECT_EQ(asLoadInfo->SetOriginAttributes(attrs), NS_OK);
    return asLoadInfo;
  };

  for (uint32_t context : {0u, 3u, 6u}) {
    OriginAttributes attrs;
    attrs.mUserContextId = context;
    EXPECT_TRUE(goesToDoH("a.test"_ns, attrs, byDefault)) << "a lookup of context " << context << " goes to the session's DoH";
    EXPECT_TRUE(goesToDoH("a.test"_ns, attrs, disabled)) << "a lookup for \"TRR disabled\" of context " << context << " goes to the session's DoH";
  }
  nsCOMPtr<nsILoadInfo> ofThree = loadInfoOf(3);
  EXPECT_TRUE(StealthProxyIsMandatory(false, ofThree)) << "a channel of context 3 never goes out DIRECT";
  // The exit families read no entry: the families of the launch.
  EXPECT_EQ(StealthContextHasIPv4(3), StealthLaunchExitHasIPv4());
  EXPECT_EQ(StealthContextHasIPv6(3), StealthLaunchExitHasIPv6());

  // The negative control: the empty value is no road yet, so the lookups of context 3 are native and its channel is not mandatory.
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", ""_ns), NS_OK);
  OriginAttributes third;
  third.mUserContextId = 3;
  EXPECT_FALSE(goesToDoH("a.test"_ns, third, byDefault));
  EXPECT_FALSE(goesToDoH("a.test"_ns, third, disabled));
  EXPECT_FALSE(StealthProxyIsMandatory(false, ofThree));
}

namespace {

// An AddrInfo of the TRR type with the addresses given, as TRR.cpp builds the one of an answer of the DoH.
already_AddRefed<AddrInfo> AddrInfoOf(std::initializer_list<const char*> aTexts) {
  nsTArray<NetAddr> addresses;
  for (const char* text : aTexts) {
    NetAddr addr;
    EXPECT_TRUE(NS_SUCCEEDED(addr.InitFromString(nsDependentCString(text), 0))) << text;
    addresses.AppendElement(addr);
  }
  return do_AddRef(new AddrInfo("order.test"_ns, DNSResolverType::TRR, TRRTYPE_A, std::move(addresses), 60));
}

// The family of each address of a record, in its order: 4 for IPv4 and 6 for IPv6.
nsCString FamiliesOf(AddrInfo* aInfo) {
  nsCString families;
  for (const NetAddr& addr : aInfo->Addresses()) {
    families.Append(addr.raw.family == AF_INET6 ? '6' : '4');
  }
  return families;
}

}  // namespace

// The record a lookup of the session finishes with is ordered by the two facts of the exit of its context: an exit with no IPv6 puts the
// IPv4 addresses first, and an exit with no IPv4 puts the IPv6 addresses first, as the resolver of the OS of a host with a single family
// gives the addresses it can reach first. Context 6 has a proxy of its own and has an entry without the token v4, context 7 has a
// proxy of its own and both families. The record of 6, [IPv4, IPv6], ends as [IPv6, IPv4] (red on the code that does not know the roads,
// which leaves it as it came); the record of 7 is the same AddrInfo, untouched (the negative control, green on the old code too).
TEST(TestStealthSessionResolver, AnExitWithoutIPv4FinishesALookupWithTheIPv6AddressesFirst)
{
  CStringPrefRestorer roads("network.trr.stealth.roads");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);

  RefPtr<AddrInfo> before = AddrInfoOf({"192.0.2.4", "2606:4700:4700::1111"});
  RefPtr<AddrInfo> without =
      StealthSessionOrderOfTheExit(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=6"_ns, before);
  ASSERT_TRUE(without);
  EXPECT_STREQ(FamiliesOf(without).get(), "64") << "the IPv6 address of the record of an exit with no IPv4 comes first";
  // The record that was replaced is as it was.
  EXPECT_STREQ(FamiliesOf(before).get(), "46");

  // The negative control: an exit with both families keeps the record as it came.
  RefPtr<AddrInfo> with = StealthSessionOrderOfTheExit(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=7"_ns, before);
  EXPECT_EQ(with.get(), before.get());
  EXPECT_STREQ(FamiliesOf(with).get(), "46");
  // A record already in the order of the exit with no IPv4 is left as it is.
  RefPtr<AddrInfo> ordered = AddrInfoOf({"2606:4700:4700::1111", "192.0.2.4"});
  RefPtr<AddrInfo> orderedAfter =
      StealthSessionOrderOfTheExit(nsIRequest::TRR_ONLY_MODE, ""_ns, "^userContextId=6"_ns, ordered);
  EXPECT_EQ(orderedAfter.get(), ordered.get());
}

// The hook of nsHostResolver::DetachCallback (STEALTH-HOOK(network/doh)): a lookup of a context whose exit has no IPv6 is made with
// the family its caller gave, the same family as the lookup of a context that has IPv6, and the cancellation, which
// nsDNSAsyncRequest::Cancel makes with the flags and the family the lookup was asked with (before the hook), must find the record of
// that lookup, so it computes the same key. The lookup is made pending by the state of the resolver, not by a time: the resolver has
// one thread, and that thread is inside the callback of a first lookup, so the second one is queued and cannot be answered until the
// test lets the first go; the names are answered by the DNS override, so nothing leaves the machine. Then the cancellation of the
// lookup of the context without IPv6 gives its listener exactly one answer, the cancellation's own (NS_ERROR_ABORT), before
// DetachCallback returns, and the record has no callback left that could answer later. If the key of the cancellation were not the
// key of the lookup, no record would have it, the listener would have no answer from the cancellation, and the answer of the lookup
// would come later: the first assertion on the statuses of the context without IPv6 fails (none where the cancellation's was due).
// The control, a context whose exit has IPv6, is found the same way.
TEST(TestStealthSessionResolver, ACancelledLookupOfAContextWithoutIPv6IsFoundByItsKeyAndAnsweredOnce)
{
  constexpr auto kHeldHost = "held.stealth-detach.example"_ns;
  constexpr auto kHost = "cancelled.stealth-detach.example"_ns;
  constexpr uint32_t kContextWithoutIPv6 = 6;
  constexpr uint32_t kContextWithIPv6 = 7;

  // Two proxied contexts, one of them with an exit that has no IPv6 (the roads the hook of ResolveHost and DetachCallback reads).
  CStringPrefRestorer roads("network.trr.stealth.roads");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  // One resolver thread (read when the resolver is made), and the lookups native: with the DoH service in the process a proxied
  // context asks for DoH only, and the mode "off" turns every lookup native in the resolver.
  PrefRestorer anyPriorityThreads("network.dns.max_any_priority_threads");
  PrefRestorer highPriorityThreads("network.dns.max_high_priority_threads");
  PrefRestorer trrMode("network.trr.mode");
  ASSERT_EQ(Preferences::SetUint("network.dns.max_any_priority_threads", 1), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.dns.max_high_priority_threads", 0), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRROFF)), NS_OK);

  nsCOMPtr<nsINativeDNSResolverOverride> dnsOverride = do_GetService("@mozilla.org/network/native-dns-override;1");
  ASSERT_TRUE(dnsOverride);
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride(kHeldHost, "127.0.0.1"_ns));
  ASSERT_NS_SUCCEEDED(dnsOverride->AddIPOverride(kHost, "127.0.0.1"_ns));

  ResolverWithItsThreadHeld fixture;
  ASSERT_NS_SUCCEEDED(nsHostResolver::Create(getter_AddRefs(fixture.mResolver)));
  nsHostResolver* resolver = fixture.mResolver;
  RecordingResolveCallback* held = fixture.mHeld;
  RefPtr<RecordingResolveCallback> withoutIPv6 = new RecordingResolveCallback(false);
  RefPtr<RecordingResolveCallback> withIPv6 = new RecordingResolveCallback(false);

  // The arguments of the lookups and of their cancellations: those nsDNSAsyncRequest keeps from the call of its caller.
  const nsIDNSService::DNSFlags flags = nsIDNSService::RESOLVE_TRR_DISABLED_MODE;
  const uint16_t type = nsIDNSService::RESOLVE_TYPE_DEFAULT;
  OriginAttributes firstContext;
  OriginAttributes noIPv6;
  noIPv6.mUserContextId = kContextWithoutIPv6;
  OriginAttributes hasIPv6;
  hasIPv6.mUserContextId = kContextWithIPv6;

  // The first lookup holds the only thread of the resolver inside its callback; the next two are queued behind it.
  ASSERT_NS_SUCCEEDED(resolver->ResolveHost(kHeldHost, ""_ns, -1, type, firstContext, flags, PR_AF_UNSPEC, held));
  ASSERT_TRUE(held->WaitForTheFirstAnswer()) << "the event loop ended before the first lookup was answered (answers seen: "
                                             << held->Statuses().Length() << ")";
  EXPECT_NS_SUCCEEDED(resolver->ResolveHost(kHost, ""_ns, -1, type, noIPv6, flags, PR_AF_UNSPEC, withoutIPv6))
      << "the lookup of the context without IPv6 was not left pending";
  EXPECT_NS_SUCCEEDED(resolver->ResolveHost(kHost, ""_ns, -1, type, hasIPv6, flags, PR_AF_UNSPEC, withIPv6))
      << "the lookup of the context with IPv6 was not left pending";
  EXPECT_TRUE(withoutIPv6->Statuses().IsEmpty()) << "answered before it was cancelled";
  EXPECT_TRUE(withIPv6->Statuses().IsEmpty()) << "answered before it was cancelled";

  // The cancellations, with the arguments of the lookups: each answers its listener before DetachCallback returns.
  resolver->DetachCallback(kHost, ""_ns, type, noIPv6, flags, PR_AF_UNSPEC, withoutIPv6, NS_ERROR_ABORT);
  resolver->DetachCallback(kHost, ""_ns, type, hasIPv6, flags, PR_AF_UNSPEC, withIPv6, NS_ERROR_ABORT);
  EXPECT_TRUE(IsTheCancellationOnly(withoutIPv6->Statuses()))
      << "the cancellation of the lookup of a context without IPv6 did not find its record: its key is not the key of the lookup";
  EXPECT_TRUE(IsTheCancellationOnly(withIPv6->Statuses())) << "the cancellation of the lookup of a context with IPv6 did not find its record";

  // The thread goes and the resolver ends what it had queued: a record whose callback was detached answers nobody, so each listener
  // has the one answer of its cancellation and no other.
  fixture.Finish();
  EXPECT_TRUE(IsTheCancellationOnly(withoutIPv6->Statuses())) << "a cancelled lookup answered again";
  EXPECT_TRUE(IsTheCancellationOnly(withIPv6->Statuses())) << "a cancelled lookup answered again";

  dnsOverride->ClearHostOverride(kHeldHost);
  dnsOverride->ClearHostOverride(kHost);
}

// A lookup of a context with a proxy whose DoH request failed to connect is tried once more, and a lookup the server
// answered, or that ran out of time, is not. The lookup decides by the reason TRRQuery keeps for each type it asked for
// (the A request and the AAAA request), by the family of the lookup, never by the channel of the last request that
// completed: after a failed A request TRRQuery sends an AAAA request that closes last with a channel in order.
namespace {

// The lookup of the session on its first attempt, the way the hook passes it: the answer of the pure function for one
// family, one pair of reasons, one status of the lookup and the channel of the last request.
bool Retries(uint16_t aAf, TRRSkippedReason aAReason, TRRSkippedReason aAAAAReason,
             nsresult aStatus = NS_ERROR_UNKNOWN_HOST, nsresult aChannelStatus = NS_OK) {
  return StealthSessionShouldRetryTRR(nsIRequest::TRR_ONLY_MODE, true, true, 1, aStatus, aChannelStatus, aAf,
                                      aAReason, aAAAAReason);
}

// A lookup for IPv4 whose A request has this reason and whose AAAA request answered with no answers.
bool RetriesForA(TRRSkippedReason aAReason, nsresult aStatus = NS_ERROR_UNKNOWN_HOST,
                 nsresult aChannelStatus = NS_OK) {
  return Retries(PR_AF_INET, aAReason, TRRSkippedReason::TRR_NO_ANSWERS, aStatus, aChannelStatus);
}

struct FailureCase {
  const char* mName;
  nsresult mChannelStatus;
  TRRSkippedReason mSkipReason;
};

// The hook function with the TRRQuery of the record: a DataMutex holding a TRRQuery whose two reasons are set.
void WithQuery(TRRSkippedReason aAReason, TRRSkippedReason aAAAAReason,
               mozilla::DataMutex<RefPtr<TRRQuery>>& aOut) {
  RefPtr<TRRQuery> query = new TRRQuery(nullptr, nullptr);
  query->mTRRAFailReason = aAReason;
  query->mTRRAAAAFailReason = aAAAAReason;
  auto lock = aOut.Lock();
  lock.ref() = query;
}

}  // namespace

// The case that was lost: an IPv4 lookup whose A request failed on the proxy's CONNECT (502), then the AAAA check that
// TRRQuery sends closed last with the channel in order. The channel of the last request is NS_OK and says nothing;
// the A request's reason says the connection failed.
TEST(TestStealthSessionResolver, AnIPv4LookupWhoseARequestFailedToConnectIsRetriedAlthoughTheAAAACheckClosedLastWithAChannelInOrder)
{
  EXPECT_TRUE(Retries(PR_AF_INET, TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, TRRSkippedReason::TRR_NO_ANSWERS,
                      NS_ERROR_UNKNOWN_HOST, NS_OK));
}

// The deciding reason is the one of the family of the lookup, as TRRQuery decides it.
TEST(TestStealthSessionResolver, TheReasonThatDecidesIsTheOneOfTheFamilyOfTheLookup)
{
  const TRRSkippedReason refused = TRRSkippedReason::TRR_NET_REFUSED;
  const TRRSkippedReason none = TRRSkippedReason::TRR_NO_ANSWERS;
  // Either of the two decides an unspecified family.
  EXPECT_TRUE(Retries(PR_AF_UNSPEC, refused, none)) << "A refused, AAAA no answers";
  EXPECT_TRUE(Retries(PR_AF_UNSPEC, none, refused)) << "A no answers, AAAA refused";
  EXPECT_FALSE(Retries(PR_AF_UNSPEC, none, none));
  // IPv4: the A request.
  EXPECT_TRUE(Retries(PR_AF_INET, refused, none));
  EXPECT_FALSE(Retries(PR_AF_INET, none, refused)) << "the AAAA request is not the one that decides IPv4";
  // IPv6: the AAAA request.
  EXPECT_TRUE(Retries(PR_AF_INET6, none, refused));
  EXPECT_FALSE(Retries(PR_AF_INET6, refused, none)) << "the A request is not the one that decides IPv6";
  // Any other family decides nothing.
  EXPECT_FALSE(Retries(0xffff, refused, refused));
}

// The SOCKS refusal of the proxy is a connection failure.
TEST(TestStealthSessionResolver, ARefusalOfTheSocksProxyIsRetried)
{
  EXPECT_TRUE(RetriesForA(TRRSkippedReason::TRR_NET_REFUSED));
}

// The time ran out, or the server answered: not asked again.
TEST(TestStealthSessionResolver, ATimeoutAndAnAnswerOfTheServerAreNotRetried)
{
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_TIMEOUT));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_NET_TIMEOUT));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_SERVER_RESPONSE_ERR));
  // The same in a failed channel: the reason decides, not the channel.
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_TIMEOUT, NS_ERROR_UNKNOWN_HOST, NS_ERROR_NET_TIMEOUT_EXTERNAL));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_SERVER_RESPONSE_ERR, NS_ERROR_UNKNOWN_HOST, NS_ERROR_NET_RESET));
  // The control: the same call with a connection failure is retried.
  EXPECT_TRUE(RetriesForA(TRRSkippedReason::TRR_NET_RESET, NS_ERROR_UNKNOWN_HOST, NS_ERROR_NET_RESET));
}

// A name the server answered for (TRRQuery gives it NS_ERROR_DEFINITIVE_UNKNOWN_HOST) is not asked again, whatever the
// reason of the A request.
TEST(TestStealthSessionResolver, ADefinitiveUnknownHostIsNotRetried)
{
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, NS_ERROR_DEFINITIVE_UNKNOWN_HOST));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_NET_REFUSED, NS_ERROR_DEFINITIVE_UNKNOWN_HOST));
  EXPECT_TRUE(RetriesForA(TRRSkippedReason::TRR_NET_REFUSED, NS_ERROR_UNKNOWN_HOST)) << "the control";
}

// The authentication errors of the proxy are the retry of Mozilla's, which follows the hook.
TEST(TestStealthSessionResolver, TheAuthenticationOfTheProxyIsLeftToMozilla)
{
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, NS_ERROR_UNKNOWN_HOST, NS_ERROR_PROXY_UNAUTHORIZED));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, NS_ERROR_UNKNOWN_HOST, NS_ERROR_PROXY_AUTHENTICATION_FAILED));
  EXPECT_TRUE(RetriesForA(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, NS_ERROR_UNKNOWN_HOST, NS_ERROR_PROXY_BAD_GATEWAY))
      << "the control: another channel error with the same reason";
}

// A name that resolved is not retried, whatever the reasons.
TEST(TestStealthSessionResolver, ANameThatResolvedIsNotRetriedWhateverTheReasons)
{
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_NET_RESET, NS_OK));
  EXPECT_FALSE(Retries(PR_AF_UNSPEC, TRRSkippedReason::TRR_NET_REFUSED, TRRSkippedReason::TRR_NET_REFUSED, NS_OK, NS_ERROR_NET_RESET));
  EXPECT_FALSE(Retries(PR_AF_INET6, TRRSkippedReason::TRR_UNSET, TRRSkippedReason::TRR_FAILED, NS_OK));
}

// A cancellation is TRR_REQ_CANCELLED, recorded by TRR::Cancel before the channel reports anything: it is no connection
// failure, whatever the channel.
TEST(TestStealthSessionResolver, ACancellationIsNotRetried)
{
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_REQ_CANCELLED));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_REQ_CANCELLED, NS_ERROR_UNKNOWN_HOST, NS_ERROR_ABORT));
  EXPECT_FALSE(RetriesForA(TRRSkippedReason::TRR_REQ_CANCELLED, NS_ERROR_UNKNOWN_HOST, NS_BINDING_ABORTED));
}

// A request that was not made, or that has no reason, is not a connection failure.
TEST(TestStealthSessionResolver, ALookupWithNoReasonIsNotRetried)
{
  EXPECT_FALSE(Retries(PR_AF_INET, TRRSkippedReason::TRR_UNSET, TRRSkippedReason::TRR_UNSET));
  EXPECT_FALSE(Retries(PR_AF_UNSPEC, TRRSkippedReason::TRR_UNSET, TRRSkippedReason::TRR_UNSET));
}

// The A request's reason decides an IPv4 lookup for every value of the enum: exactly the connection failures that are
// not a timeout and not an answer of the server.
TEST(TestStealthSessionResolver, OnlyTheEightConnectionFailuresOfTheARequestAreRetried)
{
  const TRRSkippedReason retried[] = {
      TRRSkippedReason::TRR_FAILED,
      TRRSkippedReason::TRR_CHANNEL_DNS_FAIL,
      TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE,
      TRRSkippedReason::TRR_SEND_FAILED,
      TRRSkippedReason::TRR_NET_RESET,
      TRRSkippedReason::TRR_NET_REFUSED,
      TRRSkippedReason::TRR_NET_INTERRUPT,
      TRRSkippedReason::TRR_NET_INADEQ_SEQURITY,
  };
  for (uint32_t value = 0; value <= static_cast<uint32_t>(TRRSkippedReason::eLAST_VALUE); value++) {
    const TRRSkippedReason reason = static_cast<TRRSkippedReason>(value);
    bool expected = false;
    for (TRRSkippedReason r : retried) {
      if (r == reason) {
        expected = true;
      }
    }
    EXPECT_EQ(RetriesForA(reason), expected) << "reason " << value;
  }
}

// The cases of the map of the failures of the channel: what the proxy or the connection did, the status the channel
// reports and the reason TRR::OnStartRequest or TRR::OnStopRequest gave it. Each is retried when the failed request is
// the last (its channel is the last channel) and when the AAAA check closed after it (the last channel is in order).
TEST(TestStealthSessionResolver, AFailureOfTheChannelIsRetriedWhicheverRequestClosedLast)
{
  const FailureCase cases[] = {
      {"CONNECT answered 502", NS_ERROR_PROXY_BAD_GATEWAY,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
      {"CONNECT answered 503", NS_ERROR_CONNECTION_REFUSED,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
      {"CONNECT answered 504", NS_ERROR_PROXY_GATEWAY_TIMEOUT,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
      {"CONNECT answered 403", NS_ERROR_PROXY_FORBIDDEN,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
      {"CONNECT answered 400, 404 or 500", NS_ERROR_UNKNOWN_HOST,
       TRRSkippedReason::TRR_CHANNEL_DNS_FAIL},
      {"TCP refused by the proxy", NS_ERROR_PROXY_CONNECTION_REFUSED,
       TRRSkippedReason::TRR_NET_REFUSED},
      {"SOCKS rejected the request", NS_ERROR_CONNECTION_REFUSED,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
      {"connection reset before a response", NS_ERROR_NET_RESET,
       TRRSkippedReason::TRR_NET_RESET},
      {"connection dropped inside the tunnel", NS_ERROR_NET_UNCLEAN_SHUTDOWN,
       TRRSkippedReason::TRR_FAILED},
      {"connection closed in the middle of the response",
       NS_ERROR_NET_PARTIAL_TRANSFER, TRRSkippedReason::TRR_FAILED},
      {"a failure the channel does not name", NS_ERROR_FAILURE,
       TRRSkippedReason::TRR_FAILED},
      {"interrupted", NS_ERROR_NET_INTERRUPT,
       TRRSkippedReason::TRR_NET_INTERRUPT},
      {"the name of the proxy does not resolve", NS_ERROR_UNKNOWN_PROXY_HOST,
       TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE},
  };
  for (const FailureCase& c : cases) {
    EXPECT_TRUE(RetriesForA(c.mSkipReason, NS_ERROR_UNKNOWN_HOST, NS_OK)) << c.mName << ": the AAAA check closed last";
    EXPECT_TRUE(RetriesForA(c.mSkipReason, NS_ERROR_UNKNOWN_HOST, c.mChannelStatus)) << c.mName << ": the failure closed last";
  }
}

// One retry, on the first attempt only.
TEST(TestStealthSessionResolver, OnlyTheFirstAttemptIsRetried)
{
  const TRRSkippedReason reason = TRRSkippedReason::TRR_NET_RESET;
  auto attempt = [&](int32_t aAttempts) {
    return StealthSessionShouldRetryTRR(nsIRequest::TRR_ONLY_MODE, true, true, aAttempts, NS_ERROR_UNKNOWN_HOST, NS_OK,
                                        PR_AF_INET, reason, TRRSkippedReason::TRR_NO_ANSWERS);
  };
  EXPECT_TRUE(attempt(1));
  EXPECT_FALSE(attempt(2)) << "the retry is not retried";
  EXPECT_FALSE(attempt(3));
  EXPECT_FALSE(attempt(0)) << "no attempt was made";
}

// The lookups that are not the session's are left to Mozilla: the function says no for each of them, with the reasons of
// the case that is retried.
TEST(TestStealthSessionResolver, ALookupThatIsNotTheSessionsIsNotTouched)
{
  const TRRSkippedReason reason = TRRSkippedReason::TRR_NET_RESET;
  const TRRSkippedReason other = TRRSkippedReason::TRR_NO_ANSWERS;
  auto lookup = [&](nsIRequest::TRRMode aMode, bool aServerEmpty, bool aHasProxy) {
    return StealthSessionShouldRetryTRR(aMode, aServerEmpty, aHasProxy, 1, NS_ERROR_UNKNOWN_HOST, NS_OK, PR_AF_INET,
                                        reason, other);
  };
  ASSERT_TRUE(lookup(nsIRequest::TRR_ONLY_MODE, true, true)) << "the control: this one is retried";
  EXPECT_FALSE(lookup(nsIRequest::TRR_ONLY_MODE, true, false)) << "a context without a proxy";
  EXPECT_FALSE(lookup(nsIRequest::TRR_ONLY_MODE, false, true)) << "a TRR server of its own";
  EXPECT_FALSE(lookup(nsIRequest::TRR_FIRST_MODE, true, true));
  EXPECT_FALSE(lookup(nsIRequest::TRR_DEFAULT_MODE, true, true));
  EXPECT_FALSE(lookup(nsIRequest::TRR_DISABLED_MODE, true, true));
}

// The reader gives back the two reasons of a TRRQuery, and TRR_UNSET twice when the record has none.
TEST(TestStealthSessionResolver, TheReaderGivesBackTheTwoReasonsOfTheTRRQueryAndUnsetWhenThereIsNone)
{
  mozilla::DataMutex<RefPtr<TRRQuery>> held("TestStealthSessionResolver.held");
  WithQuery(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, TRRSkippedReason::TRR_NO_ANSWERS, held);
  TRRSkippedReason a = TRRSkippedReason::TRR_OK;
  TRRSkippedReason aaaa = TRRSkippedReason::TRR_OK;
  StealthTRRQueryReasons(held, &a, &aaaa);
  EXPECT_EQ(a, TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE);
  EXPECT_EQ(aaaa, TRRSkippedReason::TRR_NO_ANSWERS);

  // The lock is released: a second read, and the swap of the query as DoRetryTRR does it, go through.
  StealthTRRQueryReasons(held, &a, &aaaa);
  EXPECT_EQ(a, TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE);
  {
    auto lock = held.Lock();
    lock.ref() = nullptr;
  }
  StealthTRRQueryReasons(held, &a, &aaaa);
  EXPECT_EQ(a, TRRSkippedReason::TRR_UNSET);
  EXPECT_EQ(aaaa, TRRSkippedReason::TRR_UNSET);

  mozilla::DataMutex<RefPtr<TRRQuery>> empty("TestStealthSessionResolver.empty");
  a = aaaa = TRRSkippedReason::TRR_OK;
  StealthTRRQueryReasons(empty, &a, &aaaa);
  EXPECT_EQ(a, TRRSkippedReason::TRR_UNSET);
  EXPECT_EQ(aaaa, TRRSkippedReason::TRR_UNSET);
}

// The function the hook calls reads the context from the origin suffix, the roads from the pref and the reasons from the
// TRRQuery of the record: the same lookup, with the case that was lost, is retried for a context with a proxy and not
// for one without.
TEST(TestStealthSessionResolver, TheHookReadsTheContextOfTheLookupFromItsSuffixAndThePrefAndTheReasonsFromItsTRRQuery)
{
  nsAutoCString old;
  const bool hadValue = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", old));
  const nsCString noServer;
  mozilla::DataMutex<RefPtr<TRRQuery>> query("TestStealthSessionResolver.query");
  WithQuery(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE, TRRSkippedReason::TRR_NO_ANSWERS, query);

  auto retried = [&](const nsACString& aSuffix, int32_t aAttempts = 1) {
    return StealthSessionRetryTRR(nsIRequest::TRR_ONLY_MODE, noServer, aSuffix, aAttempts, PR_AF_INET, query,
                                  NS_ERROR_UNKNOWN_HOST, NS_OK);
  };

  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "6=socks5,name,address,v4,v6:2001:db8::1;7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(retried("^userContextId=6"_ns));
  EXPECT_TRUE(retried("^userContextId=7"_ns));
  EXPECT_FALSE(retried("^userContextId=8"_ns)) << "a context that has no proxy";
  EXPECT_FALSE(retried(""_ns)) << "the default context has no proxy when only 6 and 7 are listed";
  EXPECT_FALSE(retried("^userContextId=6"_ns, 2)) << "the second attempt";

  // The browser-wide proxy: every context, the default one too.
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "*=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(retried(""_ns));
  EXPECT_TRUE(retried("^userContextId=8"_ns));

  // Nothing declared: no proxy anywhere.
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", ""_ns), NS_OK);
  EXPECT_FALSE(retried(""_ns));
  EXPECT_FALSE(retried("^userContextId=6"_ns));

  // The roads are read at each call, not once.
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "8=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
  EXPECT_TRUE(retried("^userContextId=8"_ns));
  EXPECT_FALSE(retried("^userContextId=6"_ns));

  // A TRR server of its own is not the session's, in whatever context.
  EXPECT_FALSE(StealthSessionRetryTRR(nsIRequest::TRR_ONLY_MODE, "https://doh.example/dns-query"_ns, "^userContextId=8"_ns, 1,
                                      PR_AF_INET, query, NS_ERROR_UNKNOWN_HOST, NS_OK));
  // A lookup that resolved is not retried, whatever the reasons.
  EXPECT_FALSE(StealthSessionRetryTRR(nsIRequest::TRR_ONLY_MODE, noServer, "^userContextId=8"_ns, 1, PR_AF_INET, query,
                                      NS_OK, NS_OK));
  // The family decides which reason counts: the AAAA reason of this query is no connection failure.
  EXPECT_FALSE(StealthSessionRetryTRR(nsIRequest::TRR_ONLY_MODE, noServer, "^userContextId=8"_ns, 1, PR_AF_INET6, query,
                                      NS_ERROR_UNKNOWN_HOST, NS_OK));
  // The same call with no TRRQuery on the record has no reason and is not retried.
  mozilla::DataMutex<RefPtr<TRRQuery>> empty("TestStealthSessionResolver.emptyquery");
  EXPECT_FALSE(StealthSessionRetryTRR(nsIRequest::TRR_ONLY_MODE, noServer, "^userContextId=8"_ns, 1, PR_AF_INET, empty,
                                      NS_ERROR_UNKNOWN_HOST, NS_OK));

  if (hadValue) {
    Preferences::SetCString("network.trr.stealth.roads", old);
  } else {
    Preferences::ClearUser("network.trr.stealth.roads");
  }
}

// The calls the resolver of Mozilla makes of the session's functions: each test below enters a method of nsHostResolver itself and
// fails when the call inside that method is gone, whatever the calls of the other methods do (network/doh).
namespace {

// An explicit instantiation may name a private or protected member: the friend it defines hands the pointer to the test, and
// nothing is added to Mozilla's classes for it.
template <class Tag, typename Tag::Type aMember>
struct StealthMemberOfMozilla {
  friend typename Tag::Type MemberPointer(Tag) { return aMember; }
};

struct RetryOfMozilla {
  using Type = bool (nsHostResolver::*)(AddrHostRecord*, nsresult, TRRSkippedReason, nsresult);
  friend Type MemberPointer(RetryOfMozilla);
};
struct EffectiveModeOfARecord {
  using Type = mozilla::Atomic<nsIRequest::TRRMode> nsHostRecord::*;
  friend Type MemberPointer(EffectiveModeOfARecord);
};
struct QueryOfARecord {
  using Type = mozilla::DataMutex<RefPtr<TRRQuery>> nsHostRecord::*;
  friend Type MemberPointer(QueryOfARecord);
};
struct AttemptsOfARecord {
  using Type = mozilla::Atomic<int32_t> nsHostRecord::*;
  friend Type MemberPointer(AttemptsOfARecord);
};
template struct StealthMemberOfMozilla<RetryOfMozilla, &nsHostResolver::MaybeRetryTRRLookup>;
template struct StealthMemberOfMozilla<EffectiveModeOfARecord, &nsHostRecord::mEffectiveTRRMode>;
template struct StealthMemberOfMozilla<QueryOfARecord, &nsHostRecord::mTRRQuery>;
template struct StealthMemberOfMozilla<AttemptsOfARecord, &nsHostRecord::mTrrAttempts>;

// The context 7 behind a proxy, the lookups native (trr.mode off: no DoH request leaves), one resolver thread and names that
// the override answers.
struct ResolverOfAProxiedContext {
  CStringPrefRestorer mRoads{"network.trr.stealth.roads"};
  PrefRestorer mAnyPriorityThreads{"network.dns.max_any_priority_threads"};
  PrefRestorer mHighPriorityThreads{"network.dns.max_high_priority_threads"};
  PrefRestorer mTrrMode{"network.trr.mode"};
  BoolPrefRestorer mGetTtl{"network.dns.get-ttl"};
  nsCOMPtr<nsINativeDNSResolverOverride> mOverride = do_GetService("@mozilla.org/network/native-dns-override;1");
  OriginAttributes mContext;
  ResolverWithItsThreadHeld mFixture;

  void Start(const nsACString& aHost) {
    mContext.mUserContextId = 7;
    ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "7=socks5,name,address,v4,v6:2001:db8::1"_ns), NS_OK);
    ASSERT_EQ(Preferences::SetUint("network.dns.max_any_priority_threads", 1), NS_OK);
    ASSERT_EQ(Preferences::SetUint("network.dns.max_high_priority_threads", 0), NS_OK);
    ASSERT_EQ(Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRROFF)), NS_OK);
    // On Windows a native answer is followed by a second lookup, for its TTL, on the resolver's thread (nsHostResolver::CompleteLookupLocked): its end
    // drops the DoH query of the record (OnResolveComplete) while a test holds it.
    ASSERT_EQ(Preferences::SetBool("network.dns.get-ttl", false), NS_OK);
    nsCOMPtr<nsIDNSService> dns = StartTheDNSServiceWithItsTRRService();
    ASSERT_TRUE(dns);
    ASSERT_TRUE(mOverride);
    ASSERT_NS_SUCCEEDED(mOverride->AddIPOverride(aHost, "127.0.0.1"_ns));
    ASSERT_NS_SUCCEEDED(nsHostResolver::Create(getter_AddRefs(mFixture.mResolver)));
  }
};

}  // namespace

// The call in nsHostResolver::ResolveHost: the record of a lookup of a proxied context that names no mode carries the session's,
// DoH only.
TEST(TestStealthSessionResolver, ResolveHostGivesTheRecordOfAProxiedContextTheModeOfTheSession)
{
  constexpr auto kHost = "resolved.stealth-resolve.example"_ns;
  ResolverOfAProxiedContext proxied;
  proxied.Start(kHost);
  ASSERT_FALSE(::testing::Test::HasFailure());

  RefPtr<RecordingResolveCallback> answered = new RecordingResolveCallback(false);
  ASSERT_NS_SUCCEEDED(proxied.mFixture.mResolver->ResolveHost(kHost, ""_ns, -1, nsIDNSService::RESOLVE_TYPE_DEFAULT,
                                                              proxied.mContext, nsIDNSService::RESOLVE_DEFAULT_FLAGS,
                                                              PR_AF_INET, answered));
  ASSERT_TRUE(answered->WaitForTheFirstAnswer());
  RefPtr<nsHostRecord> record = answered->Record();
  ASSERT_TRUE(record);
  EXPECT_EQ(static_cast<uint32_t>(record->flags) & static_cast<uint32_t>(nsIDNSService::RESOLVE_TRR_MODE_MASK),
            static_cast<uint32_t>(nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE)))
      << "ResolveHost did not give the lookup the mode of the session";
  proxied.mOverride->ClearHostOverride(kHost);
}

// The call in nsHostResolver::DetachCallback: a cancellation that names another mode than the session's still finds its record.
// The lookup names DoH only, the session's own mode, so its key does not depend on the call in ResolveHost.
TEST(TestStealthSessionResolver, DetachCallbackFindsTheRecordByTheModeOfTheSession)
{
  constexpr auto kHeldHost = "held.stealth-cancel.example"_ns;
  constexpr auto kHost = "cancelled.stealth-cancel.example"_ns;
  ResolverOfAProxiedContext proxied;
  proxied.Start(kHeldHost);
  ASSERT_FALSE(::testing::Test::HasFailure());
  ASSERT_NS_SUCCEEDED(proxied.mOverride->AddIPOverride(kHost, "127.0.0.1"_ns));
  nsHostResolver* resolver = proxied.mFixture.mResolver;
  RecordingResolveCallback* held = proxied.mFixture.mHeld;
  RefPtr<RecordingResolveCallback> cancelled = new RecordingResolveCallback(false);
  const uint16_t type = nsIDNSService::RESOLVE_TYPE_DEFAULT;
  const nsIDNSService::DNSFlags only = WithMode(nsIRequest::TRR_ONLY_MODE);

  ASSERT_NS_SUCCEEDED(resolver->ResolveHost(kHeldHost, ""_ns, -1, type, proxied.mContext, only, PR_AF_INET, held));
  ASSERT_TRUE(held->WaitForTheFirstAnswer());
  ASSERT_NS_SUCCEEDED(resolver->ResolveHost(kHost, ""_ns, -1, type, proxied.mContext, only, PR_AF_INET, cancelled));
  ASSERT_TRUE(cancelled->Statuses().IsEmpty()) << "answered before it was cancelled";

  resolver->DetachCallback(kHost, ""_ns, type, proxied.mContext, nsIDNSService::RESOLVE_DEFAULT_FLAGS, PR_AF_INET, cancelled,
                           NS_ERROR_ABORT);
  EXPECT_TRUE(IsTheCancellationOnly(cancelled->Statuses()))
      << "DetachCallback did not give the key of the cancellation the mode of the session";
  proxied.mFixture.Finish();
  proxied.mOverride->ClearHostOverride(kHeldHost);
  proxied.mOverride->ClearHostOverride(kHost);
}

// The call in nsHostResolver::MaybeRetryTRRLookup: a lookup of the session whose DoH request failed to connect is tried again,
// which first drops the query of the failed attempt (DoRetryTRR); with the DoH off the new attempt ends there. Mozilla's own
// code leaves a DoH only lookup with a channel in order as it is. The control is a query that was answered with no address.
TEST(TestStealthSessionResolver, MaybeRetryTRRLookupTriesAgainALookupOfTheSessionThatFailedToConnect)
{
  constexpr auto kHost = "retried.stealth-retry.example"_ns;
  ResolverOfAProxiedContext proxied;
  proxied.Start(kHost);
  ASSERT_FALSE(::testing::Test::HasFailure());
  nsHostResolver* resolver = proxied.mFixture.mResolver;

  RefPtr<RecordingResolveCallback> answered = new RecordingResolveCallback(false);
  ASSERT_NS_SUCCEEDED(resolver->ResolveHost(kHost, ""_ns, -1, nsIDNSService::RESOLVE_TYPE_DEFAULT, proxied.mContext,
                                            nsIDNSService::RESOLVE_DEFAULT_FLAGS, PR_AF_INET, answered));
  ASSERT_TRUE(answered->WaitForTheFirstAnswer());
  RefPtr<nsHostRecord> record = answered->Record();
  RefPtr<AddrHostRecord> address = do_QueryObject(record);
  ASSERT_TRUE(address);
  nsHostRecord* base = address;
  mozilla::DataMutex<RefPtr<TRRQuery>>& query = base->*MemberPointer(QueryOfARecord());
  base->*MemberPointer(EffectiveModeOfARecord()) = nsIRequest::TRR_ONLY_MODE;

  const auto queryIsKeptAfterTheRetryRule = [&](TRRSkippedReason aReason) {
    base->*MemberPointer(AttemptsOfARecord()) = 1;
    WithQuery(aReason, TRRSkippedReason::TRR_NO_ANSWERS, query);
    (resolver->*MemberPointer(RetryOfMozilla()))(address, NS_ERROR_UNKNOWN_HOST, aReason, NS_OK);
    auto lock = query.Lock();
    return !!lock.ref();
  };
  EXPECT_TRUE(queryIsKeptAfterTheRetryRule(TRRSkippedReason::TRR_NO_ANSWERS)) << "an answered lookup was tried again";
  EXPECT_FALSE(queryIsKeptAfterTheRetryRule(TRRSkippedReason::TRR_UNKNOWN_CHANNEL_FAILURE))
      << "MaybeRetryTRRLookup did not try again a lookup of the session whose DoH request failed to connect";
  {
    auto lock = query.Lock();
    lock.ref() = nullptr;
  }
  proxied.mOverride->ClearHostOverride(kHost);
}
