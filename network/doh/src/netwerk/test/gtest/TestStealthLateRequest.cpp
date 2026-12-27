/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// A DoH request of the session that is late on a road that can go by name (StealthTRRRequest.cpp). The request is a real
// channel to a server that accepts the connection and never answers.

#include "StealthTRRRequest.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/Services.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TimeStamp.h"
#include "nsComponentManagerUtils.h"
#include "nsContentUtils.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsILoadInfo.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsIServerSocket.h"
#include "nsIStreamListener.h"
#include "nsITimer.h"
#include "nsNetUtil.h"
#include "nsPrintfCString.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla::net {

namespace {

constexpr uint32_t kStepMs = 100;
constexpr uint32_t kGuardMs = 30000;

class LateListener final : public nsIStreamListener {
 public:
  NS_DECL_ISUPPORTS
  NS_IMETHOD OnStartRequest(nsIRequest*) override { return NS_OK; }
  NS_IMETHOD OnDataAvailable(nsIRequest*, nsIInputStream*, uint64_t, uint32_t) override { return NS_ERROR_FAILURE; }
  NS_IMETHOD OnStopRequest(nsIRequest*, nsresult aStatus) override {
    mStatus = aStatus;
    mStopped = true;
    return NS_OK;
  }
  bool mStopped = false;
  nsresult mStatus = NS_OK;

 private:
  ~LateListener() = default;
};
NS_IMPL_ISUPPORTS(LateListener, nsIStreamListener, nsIRequestObserver)

class FailedLookupNotices final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS
  NS_IMETHOD Observe(nsISupports*, const char*, const char16_t* aData) override {
    if (nsDependentString(aData).EqualsLiteral("9")) {
      ++mCount;
    }
    return NS_OK;
  }
  uint32_t mCount = 0;

 private:
  ~FailedLookupNotices() = default;
};
NS_IMPL_ISUPPORTS(FailedLookupNotices, nsIObserver)

// Runs the main thread until aDone, for at most aMs.
template <typename Done>
void SpinFor(uint32_t aMs, Done&& aDone) {
  nsCOMPtr<nsITimer> wake;
  ASSERT_EQ(NS_NewTimerWithFuncCallback(getter_AddRefs(wake), [](nsITimer*, void*) {}, nullptr, 20,
                                        nsITimer::TYPE_REPEATING_SLACK, "StealthLateRequestTest"_ns),
            NS_OK);
  const TimeStamp end = TimeStamp::Now() + TimeDuration::FromMilliseconds(aMs);
  SpinEventLoopUntil("StealthLateRequestTest"_ns, [&]() { return aDone() || TimeStamp::Now() > end; });
  wake->Cancel();
}

}  // namespace

// The request has the time of a lookup at home; a lookup still out after network.trr.request_timeout_ms has the DoH of its road
// confirmed again, once, and goes on; on a road that says doh-none it ends at the next look, as its time ran out. A road of
// addresses only is not looked at.
TEST(TestStealthLateRequest, ALateRequestGoesOnUntilItsRoadSaysDoHNone)
{
  nsAutoCString roads;
  const bool hadRoads = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", roads));
  const uint32_t oldStep = Preferences::GetUint("network.trr.request_timeout_ms");
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "9=http,address,v4"_ns), NS_OK);
  ASSERT_EQ(Preferences::SetUint("network.trr.request_timeout_ms", kStepMs), NS_OK);

  nsCOMPtr<nsIServerSocket> server = do_CreateInstance("@mozilla.org/network/server-socket;1");
  ASSERT_TRUE(server);
  ASSERT_EQ(server->Init(-1, true, -1), NS_OK);
  int32_t port = 0;
  ASSERT_EQ(server->GetPort(&port), NS_OK);

  nsCOMPtr<nsIObserverService> observers = services::GetObserverService();
  RefPtr<FailedLookupNotices> notices = new FailedLookupNotices();
  ASSERT_EQ(observers->AddObserver(notices, "stealth-doh-lookup-failed", false), NS_OK);

  nsCOMPtr<nsIURI> uri;
  ASSERT_EQ(NS_NewURI(getter_AddRefs(uri), nsPrintfCString("http://127.0.0.1:%d/dns-query", port)), NS_OK);
  nsCOMPtr<nsIChannel> channel;
  ASSERT_EQ(NS_NewChannel(getter_AddRefs(channel), uri, nsContentUtils::GetSystemPrincipal(),
                          nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL, nsIContentPolicy::TYPE_OTHER),
            NS_OK);
  nsresult rv = NS_ERROR_FAILURE;
  uint32_t timeoutMs = 0;
  EXPECT_FALSE(StealthTRRApplyContext("^userContextId=9"_ns, channel, &rv, &timeoutMs));
  EXPECT_EQ(timeoutMs, Preferences::GetUint("network.trr.request_timeout_mode_trronly_ms") / 2);
  RefPtr<LateListener> listener = new LateListener();
  ASSERT_EQ(channel->AsyncOpen(listener), NS_OK);

  // A road that takes addresses only has no name to go by: its late lookup is not looked at. Ten steps, then the request is ended.
  SpinFor(kStepMs * 10, [&]() { return notices->mCount > 0 || listener->mStopped; });
  EXPECT_EQ(notices->mCount, 0u) << "a late lookup on a road of addresses only has the DoH confirmed again";
  EXPECT_FALSE(listener->mStopped);
  channel->Cancel(NS_BINDING_ABORTED);
  SpinFor(kGuardMs, [&]() { return listener->mStopped; });
  ASSERT_TRUE(listener->mStopped);

  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "9=http,name,address,v4"_ns), NS_OK);
  ASSERT_EQ(NS_NewChannel(getter_AddRefs(channel), uri, nsContentUtils::GetSystemPrincipal(),
                          nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL, nsIContentPolicy::TYPE_OTHER),
            NS_OK);
  timeoutMs = 0;
  EXPECT_FALSE(StealthTRRApplyContext("^userContextId=9"_ns, channel, &rv, &timeoutMs));
  listener = new LateListener();
  ASSERT_EQ(channel->AsyncOpen(listener), NS_OK);

  // The events are waited for, not a time: the guard only ends a run where they never come.
  SpinFor(kGuardMs, [&]() { return notices->mCount > 0 || listener->mStopped; });
  EXPECT_GT(notices->mCount, 0u) << "no notice of the late lookup in the 30 s of the guard";
  SpinFor(kStepMs * 3, [&]() { return listener->mStopped; });
  EXPECT_FALSE(listener->mStopped) << "a request that is only late is cut";
  EXPECT_EQ(notices->mCount, 1u) << "the DoH of the road is not confirmed again, or once a step";

  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "9=http,name,address,v4,doh-none"_ns), NS_OK);
  SpinFor(kGuardMs, [&]() { return listener->mStopped; });
  EXPECT_TRUE(listener->mStopped) << "a request on a road that says doh-none goes on";
  EXPECT_EQ(listener->mStatus, NS_ERROR_NET_TIMEOUT_EXTERNAL);

  if (!listener->mStopped) {
    channel->Cancel(NS_BINDING_ABORTED);
    SpinFor(kGuardMs, [&]() { return listener->mStopped; });
  }
  observers->RemoveObserver(notices, "stealth-doh-lookup-failed");
  server->Close();
  Preferences::SetUint("network.trr.request_timeout_ms", oldStep);
  if (hadRoads) {
    Preferences::SetCString("network.trr.stealth.roads", roads);
  } else {
    Preferences::ClearUser("network.trr.stealth.roads");
  }
}

}  // namespace mozilla::net
