/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthTRRRequest.h"

#include "StealthRoute.h"
#include "StealthSessionResolver.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsDebug.h"
#include "nsIChannel.h"
#include "nsITimer.h"
#include "nsIWeakReferenceUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla::net {

namespace {

// A lookup of the session on a road that can go by name is slow or mute, and nothing tells the two apart at the time of a lookup. It is
// looked at every network.trr.request_timeout_ms, and it goes on up to the time it has at home: a lookup still out at the first look has
// the DoH of its road confirmed again (the notice of a failed lookup), and at any look on a road that says doh-none it ends as its time
// ran out, and the connection goes by name. After the notice the looks come six times as often, for as long as the confirmation may
// take (network.trr.confirmation_timeout_ms, and one look more for its verdict to be written), so that the verdict is read soon after it.
// The channel is held weakly, and the timer ends at the first look that finds the request over.
class StealthLateRequest final : public nsITimerCallback {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS

  static void Watch(nsIChannel* aChannel, uint32_t aContextId) {
    RefPtr<StealthLateRequest> late = new StealthLateRequest(aChannel, aContextId);
    (void)NS_NewTimerWithCallback(getter_AddRefs(late->mTimer), late, StaticPrefs::network_trr_request_timeout_ms(),
                                  nsITimer::TYPE_REPEATING_SLACK);
  }

  NS_IMETHOD Notify(nsITimer*) override {
    RefPtr<StealthLateRequest> self(this);
    nsCOMPtr<nsIChannel> channel = do_QueryReferent(mChannel);
    bool pending = false;
    if (!channel || NS_FAILED(channel->IsPending(&pending)) || !pending) {
      Stop();
      return NS_OK;
    }
    const Maybe<StealthRoad> road = StealthRoadOf(mContextId, nullptr, nullptr);
    if (road && road->mDoHNone) {
      End(channel);
    } else if (mAskedUntil.IsNull()) {
      mAskedUntil = TimeStamp::Now() + TimeDuration::FromMilliseconds(StaticPrefs::network_trr_confirmation_timeout_ms() +
                                                                      StaticPrefs::network_trr_request_timeout_ms());
      (void)mTimer->SetDelay(StaticPrefs::network_trr_request_timeout_ms() / 6);
      TellTheDoHFailed(mContextId);
    } else if (TimeStamp::Now() > mAskedUntil) {
      (void)mTimer->SetDelay(StaticPrefs::network_trr_request_timeout_ms());
    }
    return NS_OK;
  }

 private:
  StealthLateRequest(nsIChannel* aChannel, uint32_t aContextId)
      : mChannel(do_GetWeakReference(aChannel)), mContextId(aContextId) {}
  ~StealthLateRequest() = default;

  void End(nsIChannel* aChannel) {
    Stop();
    aChannel->Cancel(NS_ERROR_NET_TIMEOUT_EXTERNAL);
  }

  void Stop() {
    if (mTimer) {
      mTimer->Cancel();
      mTimer = nullptr;
    }
  }

  const nsWeakPtr mChannel;
  const uint32_t mContextId;
  // Null until the notice of a failed lookup; then the end of the looks that come often.
  TimeStamp mAskedUntil;
  nsCOMPtr<nsITimer> mTimer;
};

NS_IMPL_ISUPPORTS(StealthLateRequest, nsITimerCallback)

}  // namespace

bool StealthTRRApplyContext(const nsACString& aOriginSuffix,
                            nsIChannel* aChannel, nsresult* aRv,
                            uint32_t* aTimeoutMs) {
  const Maybe<OriginAttributes> context =
      StealthTRRContextOfSuffix(aOriginSuffix);
  *aRv = StealthApplyTRRContextToChannel(aChannel, context);
  NS_ENSURE_SUCCESS(*aRv, true);
  if (!aTimeoutMs) {
    return false;
  }
  const uint32_t contextId = context ? context->mUserContextId : 0;
  const Maybe<StealthRoad> road = StealthRoadOf(contextId, nullptr, nullptr);
  if (!road || road->mProxy == StealthRouteProxy::kNone) {
    return false;
  }
  const StealthRoute route = StealthRouteFor(*road, StealthRouteDestination::kName);
  const bool byName = route.mNameFallback || route.mNameToProxy;
  // A request with a time of its own (the confirmation of a road) keeps it.
  if (*aTimeoutMs) {
    return false;
  }
  // The two rounds of a connection (the HTTPS record, then the address) run one after the other: a round has half the time of the
  // TRR-only mode, so that the phase ends in that time, not in twice that time. A lookup the DoH is only slow to answer reads as at home.
  *aTimeoutMs = StaticPrefs::network_trr_request_timeout_mode_trronly_ms() / 2;
  if (byName) {
    StealthLateRequest::Watch(aChannel, contextId);
  }
  return false;
}

bool StealthTRRConnInfoUsable(const nsACString& aOriginSuffix,
                              bool aPrefValue) {
  return aPrefValue && StealthTRRContextOfSuffix(aOriginSuffix).isNothing();
}

}  // namespace mozilla::net
