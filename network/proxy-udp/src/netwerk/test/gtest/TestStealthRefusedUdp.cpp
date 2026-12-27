/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A UDP peer that the exit of the context refuses (StealthUdpPeerRefused, or the SOCKS5 road that carries no HTTP/3) fails the
// Happy Eyeballs attempt the way any later failure does: after the connection is created, never inside Start(). A refusal inside
// Start() leaves the establisher holding its own completion callback, which holds the attempt, the request and the window for ever
// (network/ipv6-literal). The suite is StealthDeclaredNetwork, which the candidate's gtest filter runs.

#include <functional>

#include "ConnectionEntry.h"
#include "ConnectionEstablisher.h"
#include "HappyEyeballsConnMgrDelegate.h"
#include "HappyEyeballsConnectionAttempt.h"
#include "HappyEyeballsTransaction.h"
#include "PendingTransactionInfo.h"
#include "StealthConnectTestKit.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpTransaction.h"
#include "nsIHttpProtocolHandler.h"
#include "nsIIOService.h"
#include "nsINativeDNSResolverOverride.h"
#include "nsIProtocolProxyService.h"
#include "nsITimer.h"
#include "nsIWeakReferenceUtils.h"
#include "nsIDNSService.h"
#include "nsNetCID.h"
#include "nsProxyInfo.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsThreadUtils.h"

using namespace mozilla;
using namespace mozilla::net;

namespace {

constexpr auto kRoads = "network.trr.stealth.roads";
constexpr auto kDelay = "network.http.happy_eyeballs_connection_attempt_delay";
// The context 7 has a SOCKS5 road of its own with IPv4 only.
constexpr uint32_t kContext = 7;

struct RoadsWithNoIPv6 {
  nsAutoCString mRoads;
  uint32_t mDelay = Preferences::GetUint(kDelay);
  uint32_t mTrrMode = Preferences::GetUint("network.trr.mode");
  RoadsWithNoIPv6() {
    // A name of a context with a road is resolved through that road, which no test has: off makes the lookup native.
    Preferences::SetUint("network.trr.mode", nsIDNSService::MODE_TRROFF);
    Preferences::GetCString(kRoads, mRoads);
    Preferences::SetCString(kRoads, "7=socks5,name,address,v4"_ns);
    // Only a failed connection may start the next address: the timer of Happy Eyeballs cannot fire within a test.
    Preferences::SetUint(kDelay, 60000);
  }
  ~RoadsWithNoIPv6() {
    Preferences::SetCString(kRoads, mRoads);
    Preferences::SetUint(kDelay, mDelay);
    Preferences::SetUint("network.trr.mode", mTrrMode);
  }
};

void EnsureHttpHandler() {
  nsCOMPtr<nsIHttpProtocolHandler> http = do_GetService("@mozilla.org/network/protocol;1?name=http");
  ASSERT_TRUE(http);
}

void OnSts(std::function<void()>&& aFn) {
  nsCOMPtr<nsIEventTarget> sts = gSocketTransportService;
  ASSERT_TRUE(sts);
  NS_DispatchAndSpinEventLoopUntilComplete("TestStealthRefusedUdp"_ns, sts,
                                           NS_NewRunnableFunction("TestStealthRefusedUdp", std::move(aFn)));
}

// Runs the queues of the socket thread until aDone. The ticks of a repeating timer keep the loop of the main thread
// turning, and bound the wait: a failure of the test, never a hang.
bool SettleUntil(const std::function<bool()>& aDone) {
  int ticks = 0;
  auto tick = NS_NewTimerWithCallback([&](nsITimer*) { ++ticks; }, 10, nsITimer::TYPE_REPEATING_SLACK,
                                      "TestStealthRefusedUdp"_ns);
  if (tick.isErr()) {
    return false;
  }
  nsCOMPtr<nsITimer> timer = tick.unwrap();
  bool done = false;
  SpinEventLoopUntil("TestStealthRefusedUdp"_ns, [&] {
    OnSts([&] { done = aDone(); });
    return done || ticks >= 500;
  });
  timer->Cancel();
  if (done) {
    // A few more turns for what the last step dispatched.
    for (int j = 0; j < 5; ++j) {
      OnSts([] {});
    }
  }
  return done;
}

already_AddRefed<nsHttpConnectionInfo> Http3Info(const nsACString& aHost, nsProxyInfo* aProxy, bool aHappyEyeballs) {
  OriginAttributes attrs;
  attrs.mUserContextId = kContext;
  RefPtr<nsHttpConnectionInfo> info =
      new nsHttpConnectionInfo(aHost, 443, "h3"_ns, ""_ns, aProxy, attrs, /*endToEndSSL*/ true, /*isHttp3*/ true);
  if (aHappyEyeballs) {
    info = info->Mutate().SetHappyEyeballsEnabled(true).SetHttp3Policy(Http3Policy::Only).Finalize();
  }
  return info.forget();
}

// A request as the channel makes one: a failed attempt closes it, and Close() reads its connection info.
already_AddRefed<nsHttpTransaction> Request(nsHttpConnectionInfo* aInfo) {
  // The request holds its head by pointer, and a test that fails leaves it alive.
  static nsHttpRequestHead sHead;
  return stealth_connect_test::MakeRequestAsTheChannelDoes(aInfo, &sHead);
}

// UDP to an IPv6 peer, or through a proxy, is the real establisher, the one that is refused. Anything else is a connection that
// stays pending.
class PendingEstablisher final : public ConnectionEstablisher {
 public:
  NS_INLINE_DECL_REFCOUNTING_INHERITED(PendingEstablisher, ConnectionEstablisher)
  PendingEstablisher(nsHttpConnectionInfo* aInfo, const NetAddr& aAddr, uint32_t aCaps, bool aAllow1918)
      : ConnectionEstablisher(aInfo, aAddr, aCaps, aAllow1918) {}
  bool Start(DoneCallback&& aCallback) override {
    mCallback = std::move(aCallback);
    return true;
  }
  void Close(nsresult) override { mCallback = nullptr; }
  void ResetSpeculativeFlags() override {}
  bool IsUDP() const override { return true; }

 private:
  ~PendingEstablisher() = default;
  void Finish(nsresult) override {}
};

class Factory final : public ConnectionEstablisherFactory {
 public:
  already_AddRefed<ConnectionEstablisher> Create(ConnectionEstablisherType aType, nsHttpConnectionInfo* aInfo,
                                                 const NetAddr& aAddr, uint32_t aCaps, bool aSpeculative,
                                                 bool aAllow1918) override {
    mFamilies.AppendElement(aAddr.raw.family);
    RefPtr<ConnectionEstablisher> establisher;
    if (aType == ConnectionEstablisherType::UDP &&
        (aAddr.raw.family == AF_INET6 || aInfo->ProxyInfo())) {
      establisher = new UDPConnectionEstablisher(aInfo, aAddr, aCaps, aSpeculative, aAllow1918);
      mRefused.AppendElement(establisher);
      if (mOnRefused) {
        mOnRefused();
      }
    } else {
      establisher = new PendingEstablisher(aInfo, aAddr, aCaps, aAllow1918);
    }
    return establisher.forget();
  }
  nsTArray<uint16_t> mFamilies;
  nsTArray<RefPtr<ConnectionEstablisher>> mRefused;
  // Runs before the Start() of the establisher that is refused: what it dispatches runs before what Start() dispatches.
  std::function<void()> mOnRefused;

 private:
  ~Factory() = default;
};

// The connection manager, of which only the removal of the attempt is of interest.
class Delegate final : public HappyEyeballsConnMgrDelegate {
 public:
  already_AddRefed<PendingTransactionInfo> FindTransaction(bool, ConnectionEntry*, nsAHttpTransaction*) override {
    return nullptr;
  }
  nsresult DispatchTransaction(ConnectionEntry*, nsHttpTransaction*, HttpConnectionBase*) override { return NS_OK; }
  void AddTransaction(nsHttpTransaction*, int32_t) override {}
  void ReportSpdyConnection(HttpConnectionBase*, bool, bool) override {}
  void ReportHttp3Connection(HttpConnectionBase*, ConnectionEntry*) override {}
  void ReclaimConnection(HttpConnectionBase*) override {}
  void ProcessSpdyPendingQ(ConnectionEntry*) override {}
  already_AddRefed<ConnectionEntry> HandOffHttp3OnlyConnection(HttpConnectionBase*, ConnectionEntry*) override {
    return nullptr;
  }
  void InsertIntoActiveConns(ConnectionEntry*, HttpConnectionBase*) override {}
  void RemoveConnectionAttempt(ConnectionEntry*, ConnectionAttempt*, bool) override { ++mRemoved; }
  void RecordIPFamilyPreference(ConnectionEntry*, uint16_t) override {}
  void ResetIPFamilyPreference(ConnectionEntry*) override {}
  bool MaybeProcessCoalescingKeys(ConnectionEntry*, const nsTArray<NetAddr>&, bool) override { return false; }
  bool RemoveTransFromPendingQ(ConnectionEntry*, nsHttpTransaction*) override { return false; }
  nsresult StartRetry(ConnectionEntry*, nsHttpTransaction*, uint32_t, bool, bool, bool, bool) override { return NS_OK; }
  int mRemoved = 0;

 private:
  ~Delegate() = default;
};

// One attempt over aInfo, run to its failure, or abandoned between the refusal and the turn that carries it: nothing of it may
// stay alive.
void TheFailedAttemptIsFreed(const std::function<already_AddRefed<nsHttpConnectionInfo>()>& aInfo, bool aAbandon = false) {
  RefPtr<Factory> factory = new Factory();
  RefPtr<Delegate> delegate = new Delegate();
  nsTHashSet<ConnectionEntry*> pendingQSet;
  RefPtr<ConnectionEntry> entry;
  nsWeakPtr weakAttempt;
  RefPtr<HappyEyeballsConnectionAttempt> abandoned;
  int removedAtAbandon = -1;
  OnSts([&] {
    RefPtr<nsHttpConnectionInfo> info = aInfo();
    entry = new ConnectionEntry(info, pendingQSet);
    RefPtr<nsHttpTransaction> request = Request(info);
    RefPtr<HappyEyeballsConnectionAttempt> attempt =
        new HappyEyeballsConnectionAttempt(info, request, 0, /*speculative*/ false, /*urgentStart*/ false);
    attempt->SetAllow1918(true);
    attempt->SetConnectionEstablisherFactoryForTesting(factory);
    attempt->SetConnMgrDelegateForTesting(delegate);
    weakAttempt = do_GetWeakReference(static_cast<nsISupportsWeakReference*>(attempt.get()));
    if (aAbandon) {
      abandoned = attempt;
      factory->mOnRefused = [&] {
        NS_DispatchToCurrentThread(NS_NewRunnableFunction("TestStealthRefusedUdpAbandon", [&] {
          EXPECT_EQ(delegate->mRemoved, 0) << "the refusal was delivered before the attempt was abandoned";
          abandoned->Abandon();
          abandoned = nullptr;
          removedAtAbandon = delegate->mRemoved;
        }));
      };
    }
    EXPECT_EQ(attempt->Init(entry), NS_OK);
  });
  ASSERT_TRUE(SettleUntil([&] { return aAbandon ? removedAtAbandon >= 0 : delegate->mRemoved > 0; }))
      << "the attempt never ended";
  nsWeakPtr weakTransaction;
  OnSts([&] {
    ASSERT_EQ(factory->mRefused.Length(), 1u);
    factory->mOnRefused = nullptr;
    if (aAbandon) {
      EXPECT_EQ(delegate->mRemoved, removedAtAbandon) << "the abandoned attempt was told of its end again";
    }
    RefPtr<ConnectionEstablisher> establisher = factory->mRefused[0];
    factory->mRefused.Clear();
    weakTransaction = do_GetWeakReference(static_cast<nsISupportsWeakReference*>(establisher->Transaction()));
    establisher->AddRef();
    // Only the reference of this test is left: the establisher does not hold itself through its callback.
    EXPECT_EQ(establisher->Release(), 1u) << "the establisher of the refused connection is still held";
  });
  OnSts([] {});
  OnSts([&] {
    nsCOMPtr<nsISupports> alive = do_QueryReferent(weakTransaction);
    EXPECT_FALSE(alive) << "the transaction of the refused connection is still alive";
    alive = do_QueryReferent(weakAttempt);
    EXPECT_FALSE(alive) << "the attempt, with its request, is still alive";
    weakTransaction = nullptr;
    weakAttempt = nullptr;
    entry = nullptr;
  });
}

}  // namespace

TEST(StealthDeclaredNetwork, ARefusedIPv6PeerLeavesNothingOfTheAttempt)
{
  EnsureHttpHandler();
  RoadsWithNoIPv6 roads;
  TheFailedAttemptIsFreed([] { return Http3Info("2001:db8::7"_ns, nullptr, true); });
}

TEST(StealthDeclaredNetwork, AnAttemptAbandonedBeforeTheRefusalArrivesIsFreed)
{
  EnsureHttpHandler();
  RoadsWithNoIPv6 roads;
  TheFailedAttemptIsFreed([] { return Http3Info("2001:db8::7"_ns, nullptr, true); }, /*aAbandon*/ true);
}

TEST(StealthDeclaredNetwork, ASocksRoadWithNoHttp3LeavesNothingOfTheAttempt)
{
  EnsureHttpHandler();
  RoadsWithNoIPv6 roads;
  nsCOMPtr<nsIProtocolProxyService> service = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  ASSERT_TRUE(service);
  // No CARRIES_COHERENT_UDP: the road carries no HTTP/3, so the UDP socket is refused (network/proxy-udp).
  nsCOMPtr<nsIProxyInfo> proxy;
  ASSERT_EQ(service->NewProxyInfoWithAuth("socks"_ns, "127.0.0.1"_ns, 1080, ""_ns, ""_ns, ""_ns, ""_ns, 0, UINT32_MAX,
                                          nullptr, getter_AddRefs(proxy)),
            NS_OK);
  nsProxyInfo* socks = static_cast<nsProxyInfo*>(proxy.get());
  TheFailedAttemptIsFreed([socks] { return Http3Info("192.0.2.1"_ns, socks, true); });
}

TEST(StealthDeclaredNetwork, TheNextAddressStartsWhenTheRefusalArrivesAndNotOnTheTimer)
{
  EnsureHttpHandler();
  RoadsWithNoIPv6 roads;
  nsCOMPtr<nsINativeDNSResolverOverride> dns = do_GetService("@mozilla.org/network/native-dns-override;1");
  ASSERT_TRUE(dns);
  ASSERT_EQ(dns->AddIPOverride("refused-first.family.test"_ns, "2001:db8::7"_ns), NS_OK);
  ASSERT_EQ(dns->AddIPOverride("refused-first.family.test"_ns, "203.0.113.7"_ns), NS_OK);
  RefPtr<Factory> factory = new Factory();
  RefPtr<Delegate> delegate = new Delegate();
  nsTHashSet<ConnectionEntry*> pendingQSet;
  RefPtr<ConnectionEntry> entry;
  RefPtr<HappyEyeballsConnectionAttempt> attempt;
  OnSts([&] {
    RefPtr<nsHttpConnectionInfo> info = Http3Info("refused-first.family.test"_ns, nullptr, true);
    entry = new ConnectionEntry(info, pendingQSet);
    // IPv6 first, whatever the connectivity of the machine that runs the test.
    entry->RecordIPFamilyPreference(PR_AF_INET6);
    RefPtr<nsHttpTransaction> request = Request(info);
    attempt = new HappyEyeballsConnectionAttempt(info, request, NS_HTTP_DISALLOW_HTTPS_RR, false, false);
    attempt->SetAllow1918(true);
    attempt->SetConnectionEstablisherFactoryForTesting(factory);
    attempt->SetConnMgrDelegateForTesting(delegate);
    EXPECT_EQ(attempt->Init(entry), NS_OK);
  });
  EXPECT_TRUE(SettleUntil([&] { return factory->mFamilies.Length() >= 2; }))
      << "the address after the refused one waits for something else than the refusal";
  OnSts([&] {
    ASSERT_GE(factory->mFamilies.Length(), 2u);
    EXPECT_EQ(factory->mFamilies[0], static_cast<uint16_t>(AF_INET6));
    EXPECT_EQ(factory->mFamilies[1], static_cast<uint16_t>(AF_INET));
    attempt->Abandon();
    attempt = nullptr;
    factory->mRefused.Clear();
    entry = nullptr;
  });
  dns->ClearHostOverride("refused-first.family.test"_ns);
}

// Without Happy Eyeballs nothing holds a callback of the connection: the refusal stays where it is, inside Start().
TEST(StealthDeclaredNetwork, WithNoHappyEyeballsARefusedUdpPeerStillFailsAtTheStart)
{
  EnsureHttpHandler();
  RoadsWithNoIPv6 roads;
  OnSts([] {
    RefPtr<nsHttpConnectionInfo> info = Http3Info("2001:db8::7"_ns, nullptr, false);
    NetAddr peer;
    ASSERT_EQ(peer.InitFromString("2001:db8::7"_ns, 443), NS_OK);
    RefPtr<ConnectionEstablisher> establisher = new UDPConnectionEstablisher(info, peer, 0, false, true);
    EXPECT_FALSE(establisher->Start([](auto&&) {}));
    establisher->Close(NS_ERROR_ABORT);
  });
}
