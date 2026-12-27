/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh): see StealthConnectTarget.h.

#include "StealthConnectTarget.h"

#include <string.h>

#include <algorithm>
#include <cmath>
#include <utility>

#include "AlternateServices.h"
#include "ConnectionEntry.h"
#include "Http2StreamTunnel.h"
#include "HttpConnectionBase.h"
#include "NullHttpTransaction.h"
#include "TRRService.h"
#include "mozilla/Components.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/StaticPrefs_privacy.h"
#include "mozilla/StoragePrincipalHelper.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/DNS.h"
#include "mozilla/net/StealthTRRContext.h"
#include "mozilla/net/StealthTRRWarm.h"
#include "nsAHttpTransaction.h"
#include "nsCOMPtr.h"
#include "nsHttp.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpConnectionMgr.h"
#include "nsHttpHandler.h"
#include "nsHttpTransaction.h"
#include "SpeculativeTransaction.h"
#include "nsIChannel.h"
#include "nsICancelable.h"
#include "nsIDNSListener.h"
#include "nsIDNSRecord.h"
#include "nsIDNSService.h"
#include "nsIInterfaceRequestor.h"
#include "nsIInterfaceRequestorUtils.h"
#include "nsILoadContext.h"
#include "nsILoadInfo.h"
#include "nsIPrincipal.h"
#include "nsIProxiedChannel.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsISiteSecurityService.h"
#include "nsITimer.h"
#include "nsIURI.h"
#include "nsNetUtil.h"
#include "nsProxyInfo.h"
#include "nsThreadUtils.h"
#include "StealthExitFamily.h"
#include "StealthRoute.h"
#include "StealthSessionResolver.h"
#include "StealthHttp3Socks.h"
#include "StealthTunnelSpeculation.h"
#include "StealthPcUdpProxy.h"

namespace mozilla::net {

bool StealthConnectIsLiteral(const nsACString& aHost) {
  NetAddr addr;
  return !aHost.IsEmpty() && NS_SUCCEEDED(addr.InitFromString(aHost));
}

// Behind an HTTP or an HTTPS proxy the browser resolves the origin only for a tunnel (CONNECT), which the connection info says
// (UsingConnect, born in nsHttpConnectionInfo::Init: end-to-end TLS, an HTTP/3 proxy or RESOLVE_ALWAYS_TUNNEL). Behind a proxy of the
// session every request is a tunnel, a plain-text one too: the Juggler sets ALWAYS_TUNNEL_VIA_PROXY where it builds the proxy info
// (SessionRoute.js, tunnelFlagFor), so UsingConnect is true and the name is the browser's. Where a proxy info does not come from the
// session and carries no such flag, a plain-text request sends the absolute URI to the proxy, which resolves the name, as Mozilla's code
// does for any other proxy. The one place of the rule: the strategy of the channel and of the speculative connection and the preconnect
// read it here.
static bool NameIsLeftToTheHttpProxy(const nsHttpConnectionInfo* aCi) {
  return aCi->UsingHttpProxy() && !aCi->UsingConnect();
}

// The kind of the proxy a connection info carries, as the road names it: an HTTP or an HTTPS proxy is an HTTP road, "socks4" is SOCKS4, any
// other SOCKS proxy is SOCKS5, and no proxy (or "direct") is none. Read from the proxy info of the connection and nowhere else.
static StealthRouteProxy ProxyKindOfTheConnection(nsProxyInfo* aProxy) {
  if (!aProxy || aProxy->IsDirect()) {
    return StealthRouteProxy::kNone;
  }
  if (aProxy->IsHTTP() || aProxy->IsHTTPS()) {
    return StealthRouteProxy::kHttp;
  }
  if (aProxy->IsSOCKS()) {
    return aProxy->Type() && !strcmp(aProxy->Type(), "socks4") ? StealthRouteProxy::kSocks4 : StealthRouteProxy::kSocks5;
  }
  return StealthRouteProxy::kNone;
}

// The route of the road of the user context aContextId for aDestination: the one place the registry of the roads is read for a request, whether it
// is a connection (StealthRouteOfConnection) or a channel that has not made its connection info yet (RouteOfTheChannel). aProxy is the proxy the
// request has: it names the kind of the road when the registry is malformed.
static StealthRoute RouteOfContext(uint32_t aContextId, StealthRouteDestination aDestination, nsProxyInfo* aProxy) {
  bool malformed = false;
  const Maybe<StealthRoad> found = StealthRoadOf(aContextId, nullptr, &malformed);
  if (found) {
    return StealthRouteFor(*found, aDestination);
  }
  // No road, or a malformed registry. Either way the families are the exit family readers' (the launch's: a malformed value reads as no
  // entry there). Nothing is the direct line, as StealthContextHasProxy says for the resolver. A malformed value is a fault of the writer and
  // never the direct line: the road is the unmeasured one of the kind of the proxy the request carries, so the session resolves, and the
  // proxy is told what the retail tells that kind of proxy.
  StealthRoad road;
  road.mV4 = StealthContextHasIPv4(aContextId);
  road.mV6 = StealthContextHasIPv6(aContextId);
  if (malformed) {
    road.mProxy = ProxyKindOfTheConnection(aProxy);
  }
  return StealthRouteFor(road, aDestination);
}

const nsACString& StealthConnectEchConfig(const nsHttpConnectionInfo* aCi, const nsACString& aEchConfig) {
  if (aCi->UsingProxy() && StealthContextHasProxy(aCi->GetOriginAttributes().mUserContextId, StealthDeclaredRoads())) {
    return EmptyCString();
  }
  return aEchConfig;
}

StealthRoute StealthRouteOfConnection(const nsHttpConnectionInfo* aCi) {
  // The DoH server is told by the flag of its connection info, never by its name; an origin written as a literal is an address.
  StealthRouteDestination destination = StealthRouteDestination::kName;
  if (aCi->GetIsTrrServiceChannel()) {
    destination = StealthRouteDestination::kTheDoHServer;
  } else if (StealthConnectIsLiteral(aCi->GetOrigin())) {
    destination = StealthRouteDestination::kAddress;
  }
  return RouteOfContext(aCi->GetOriginAttributes().mUserContextId, destination, aCi->ProxyInfo());
}

// The route of the request of a channel: the route of its connection when it has made its connection info (the one place the connection
// is judged), and otherwise the route of the road of the context of its network state for the host of its URI, which is what that
// connection info will be made of. The channel is a request of a page, never the DoH server's.
static StealthRoute RouteOfTheChannel(nsIChannel* aChannel, const nsHttpConnectionInfo* aConnInfo, nsProxyInfo* aProxy) {
  if (aConnInfo) {
    return StealthRouteOfConnection(aConnInfo);
  }
  StealthRouteDestination destination = StealthRouteDestination::kName;
  nsCOMPtr<nsIURI> uri;
  nsAutoCString host;
  if (NS_SUCCEEDED(aChannel->GetURI(getter_AddRefs(uri))) && uri && NS_SUCCEEDED(uri->GetAsciiHost(host)) && StealthConnectIsLiteral(host)) {
    destination = StealthRouteDestination::kAddress;
  }
  OriginAttributes attributes;
  (void)StoragePrincipalHelper::GetOriginAttributesForNetworkState(aChannel, attributes);
  return RouteOfContext(attributes.mUserContextId, destination, aProxy);
}

bool StealthConnectNeedsTarget(nsHttpConnectionInfo* aCi) {
  if (!aCi || !aCi->UsingProxy() || aCi->IsWildCard() || aCi->IsHttp3() || NameIsLeftToTheHttpProxy(aCi)) {
    return false;
  }
  if (aCi->GetIsTrrServiceChannel()) {
    // The DoH server is held by nothing (it would wait for itself): its literal is settled without a lookup, in the tunnel of an HTTP or an
    // HTTPS proxy, the only connection that writes it (StealthConnectSettleTrrServer).
    return aCi->UsingHttpProxy() && aCi->UsingConnect();
  }
  return StealthRouteOfConnection(aCi).mHoldForLookup;
}

nsIDNSService::DNSFlags StealthConnectDnsFlags(uint32_t aCaps, bool aIPv4Disabled, bool aIPv6Disabled) {
  nsIDNSService::DNSFlags flags = nsIDNSService::RESOLVE_DEFAULT_FLAGS;
  if (aCaps & NS_HTTP_REFRESH_DNS) {
    flags = nsIDNSService::RESOLVE_BYPASS_CACHE;
  }
  if ((aCaps & NS_HTTP_DISABLE_IPV4) || aIPv4Disabled) {
    flags |= nsIDNSService::RESOLVE_DISABLE_IPV4;
  } else if ((aCaps & NS_HTTP_DISABLE_IPV6) || aIPv6Disabled) {
    flags |= nsIDNSService::RESOLVE_DISABLE_IPV6;
  }
  flags |= nsIDNSService::GetFlagsFromTRRMode(NS_HTTP_TRR_MODE_FROM_FLAGS(aCaps));
  flags |= nsIDNSService::RESOLVE_IGNORE_SOCKS_DNS;
  return flags;
}

nsTArray<StealthConnectAsk> StealthConnectAsks(uint32_t aCaps, bool aIPv4Disabled, bool aIPv6Disabled, bool aPerFamily, bool aIPv6Off) {
  const nsIDNSService::DNSFlags flags = StealthConnectDnsFlags(aCaps, aIPv4Disabled, aIPv6Disabled);
  nsTArray<StealthConnectAsk> asks;
  // The families the prefetch of the channel asks for (nsHttpChannel.cpp:8588-8591, the arguments of PrefetchHighPerFamily): the A lookup
  // unless IPv4 is disabled, the AAAA one unless IPv6 is disabled or off. StealthConnectDnsFlags never has both disabled, so flags has at
  // most one of RESOLVE_DISABLE_IPV4 and RESOLVE_DISABLE_IPV6.
  const bool ipv4 = !(flags & nsIDNSService::RESOLVE_DISABLE_IPV4);
  const bool ipv6 = !(flags & nsIDNSService::RESOLVE_DISABLE_IPV6) && !aIPv6Off;
  if (!aPerFamily || (!ipv4 && !ipv6)) {
    asks.AppendElement(StealthConnectAsk{flags, StealthConnectFamily::kBoth});
    return asks;
  }
  if (ipv4) {
    asks.AppendElement(StealthConnectAsk{flags | nsIDNSService::RESOLVE_DISABLE_IPV6, StealthConnectFamily::kIPv4});
  }
  if (ipv6) {
    asks.AppendElement(StealthConnectAsk{flags | nsIDNSService::RESOLVE_DISABLE_IPV4, StealthConnectFamily::kIPv6});
  }
  return asks;
}

nsCString StealthConnectTrrLiteral(bool aFound, const nsACString& aBootstrap) {
  // The pref is the address of the server: anything that is not one is no address, and the CONNECT names the server.
  return aFound && StealthConnectIsLiteral(aBootstrap) ? nsCString(aBootstrap) : nsCString();
}

void StealthConnectSettle(nsHttpConnectionInfo* aCi, const nsACString& aLiteral) {
  StealthConnectLiteral& target = aCi->StealthConnectLiteralOf();
  target.mHost = aLiteral;
  target.mState = StealthConnectState::kDone;
  target.mJustResolved = true;
}

bool StealthConnectSettleTrrServer(nsHttpConnectionInfo* aCi) {
  // The road tells the proxy the name of the server (an exit with no IPv4 cannot reach the IPv4 address of the bootstrap pref; a road that
  // accepts no address cannot be sent it; the road nothing was measured on goes by name, as the retail): the CONNECT names the server.
  if (StealthRouteOfConnection(aCi).mNameToProxy) {
    StealthConnectSettle(aCi, EmptyCString());
    return false;
  }
  nsAutoCString bootstrap;
  TRRService* service = TRRService::Get();
  const bool found = service && service->MaybeBootstrap(aCi->GetOrigin(), bootstrap);
  StealthConnectSettle(aCi, StealthConnectTrrLiteral(found, bootstrap));
  return !aCi->StealthConnectLiteralOf().mHost.IsEmpty();
}

uint32_t StealthConnectResolutionDelayMs() {
  // The same expression as the glue of Happy Eyeballs (happy_eyeballs_glue/src/lib.rs:98-101): the time of the retail, read from its pref.
  return std::max<uint32_t>(10, StaticPrefs::network_http_happy_eyeballs_resolution_delay());
}

StealthConnectHoldDecision StealthConnectHoldDecide(const StealthConnectHoldLookup* aLookups, size_t aCount, TimeStamp aNow, uint32_t aDelayMs) {
  StealthConnectHoldDecision decision;
  bool allEnded = true;
  bool usable = false;
  bool preferredEnded = aCount == 1;
  const StealthConnectHoldLookup* first = nullptr;
  for (size_t i = 0; i < aCount; ++i) {
    const StealthConnectHoldLookup& lookup = aLookups[i];
    if (!lookup.mEnded) {
      allEnded = false;
      continue;
    }
    usable = usable || lookup.mUsable;
    preferredEnded = preferredEnded || lookup.mPreferred;
    if (!first || lookup.mEndedAt < first->mEndedAt) {
      first = &lookup;
    }
  }
  if (!usable) {
    decision.mVerdict = allEnded ? StealthConnectHoldVerdict::kFailed : StealthConnectHoldVerdict::kWait;
    return decision;
  }
  // move_on_without_timeout: an address, and the preferred family answered (third_party/rust/happy-eyeballs/src/lib.rs:1962-1986).
  if (preferredEnded) {
    decision.mVerdict = StealthConnectHoldVerdict::kGo;
    return decision;
  }
  // move_on_with_timeout: an address, and the delay passed since a lookup completed (lib.rs:2003-2028; the timer measures it from the earliest
  // completion, lib.rs:1236-1247).
  const TimeDuration delay = TimeDuration::FromMilliseconds(static_cast<double>(aDelayMs));
  const TimeDuration elapsed = aNow - first->mEndedAt;
  if (elapsed >= delay) {
    decision.mVerdict = StealthConnectHoldVerdict::kGo;
    return decision;
  }
  decision.mVerdict = StealthConnectHoldVerdict::kTimer;
  decision.mTimerMs = static_cast<uint32_t>(std::ceil((delay - elapsed).ToMilliseconds()));
  return decision;
}

namespace {

// One lookup of the origin of a connection info, or one lookup for each family (StealthConnectAsks). Each lookup has a listener of its own
// (StealthConnectAnswer) that says which one ended. The hold ends, and the answer goes into the connection info and then to the function the
// caller gave, when StealthConnectHoldDecide says so: with every lookup ended, or sooner when one has an address and the preferred family has
// answered or the delay of Happy Eyeballs has passed since the first completion, as the connections of Happy Eyeballs start at home. The
// lookups still running are not cancelled (the prefetch of the channel joins their records); their late end is dropped. It lives while the
// DNS service holds a listener of it, or its timer is armed.
//
// The route is taken once, at the start: the road of the proxy the connection info carries, even if the registry changes while the lookup
// runs.
class StealthConnectLookup final {
 public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(StealthConnectLookup)

  StealthConnectLookup(nsHttpConnectionInfo* aCi, std::function<void(nsresult)>&& aDone)
      : mCi(aCi), mDone(std::move(aDone)) {}

  nsresult Start(uint32_t aCaps);
  void OnAnswer(size_t aIndex, nsIDNSRecord* aRec, nsresult aStatus);

 private:
  ~StealthConnectLookup() = default;

  void Decide();
  void Finish();

  // One lookup: its request while it runs, and its answer once it ended.
  struct Pending {
    nsCOMPtr<nsICancelable> mRequest;
    bool mEnded = false;
    nsresult mStatus = NS_OK;
    nsCOMPtr<nsIDNSAddrRecord> mRecord;
    bool mUsable = false;
    bool mPreferred = false;
    TimeStamp mEndedAt;
  };
  static constexpr size_t kMaxLookups = 2;

  RefPtr<nsHttpConnectionInfo> mCi;
  std::function<void(nsresult)> mDone;
  Pending mPending[kMaxLookups];
  size_t mCount = 0;
  bool mFinished = false;
  StealthRoute mRoute;
  // The delay of Happy Eyeballs, armed while one lookup has an address and the preferred family has not answered. Cancelled by Finish.
  nsCOMPtr<nsITimer> mTimer;
};

// The listener of one lookup of a StealthConnectLookup.
class StealthConnectAnswer final : public nsIDNSListener {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIDNSLISTENER

  StealthConnectAnswer(StealthConnectLookup* aLookup, size_t aIndex) : mLookup(aLookup), mIndex(aIndex) {}

 private:
  ~StealthConnectAnswer() = default;

  RefPtr<StealthConnectLookup> mLookup;
  const size_t mIndex;
};

NS_IMPL_ISUPPORTS(StealthConnectAnswer, nsIDNSListener)

NS_IMETHODIMP
StealthConnectAnswer::OnLookupComplete(nsICancelable* aRequest, nsIDNSRecord* aRec, nsresult aStatus) {
  mLookup->OnAnswer(mIndex, aRec, aStatus);
  return NS_OK;
}

nsresult StealthConnectLookup::Start(uint32_t aCaps) {
  nsresult rv;
  nsCOMPtr<nsIDNSService> dns = mozilla::components::DNS::Service(&rv);
  NS_ENSURE_SUCCESS(rv, rv);
  mRoute = StealthRouteOfConnection(mCi);
  StealthConnectLiteral& target = mCi->StealthConnectLiteralOf();
  target.mState = StealthConnectState::kResolving;
  target.mLookupStart = TimeStamp::Now();
  target.mLookupEnd = TimeStamp();
  target.mWaited.Clear();
  target.mSpeculationsWaited = 0;
  const nsTArray<StealthConnectAsk> asks =
      StealthConnectAsks(aCaps, mCi->GetIPv4Disabled(), mCi->GetIPv6Disabled(), StaticPrefs::network_http_happy_eyeballs_enabled(),
                         StaticPrefs::network_dns_disableIPv6());
  MOZ_ASSERT(!asks.IsEmpty() && asks.Length() <= kMaxLookups);
  mCount = asks.Length();
  // The preferred family: the one CreateHappyEyeballs gives the attempt (HappyEyeballsConnectionAttempt.cpp:182-192): IPv4 only when the connection info
  // disables IPv6 (one lookup, StealthConnectAsks), otherwise IPv6 unless StealthPreferIPv4ForTheExit says IPv4, which is the exit of the context
  // having no IPv6 (StealthContextHasIPv6, the families of the road) and never the connectivity of this host.
  const StealthConnectFamily preferredFamily = mRoute.mFamilyV6 ? StealthConnectFamily::kIPv6 : StealthConnectFamily::kIPv4;
  for (size_t i = 0; i < mCount; ++i) {
    mPending[i].mPreferred = mCount == 1 || asks[i].mFamily == preferredFamily;
    RefPtr<StealthConnectAnswer> answer = new StealthConnectAnswer(this, i);
    rv = dns->AsyncResolveNative(StealthConnectNameOf(mCi), nsIDNSService::RESOLVE_TYPE_DEFAULT, asks[i].mFlags, nullptr, answer,
                                 GetCurrentSerialEventTarget(), mCi->GetOriginAttributes(), getter_AddRefs(mPending[i].mRequest));
    if (NS_FAILED(rv)) {
      // The lookup did not start, and aDone will not run: the ones that did start are dropped, and their answers are not waited for.
      mFinished = true;
      for (size_t j = 0; j < i; ++j) {
        if (mPending[j].mRequest) {
          mPending[j].mRequest->Cancel(NS_ERROR_ABORT);
        }
        mPending[j].mRequest = nullptr;
      }
      mPending[i].mRequest = nullptr;
      target.mState = StealthConnectState::kNone;
      return rv;
    }
  }
  return NS_OK;
}

// The address the CONNECT names: the first one of the records, in their order, of a family the exit of the context has
// (StealthContextHasIPv4, StealthContextHasIPv6). The rule is StealthNextAddrOfTheExit's: the lookups ask for A and AAAA as the retail does, so the
// records can hold both, and the retail connects to the first address its host can reach. No record with an address is a name that does not
// resolve; records whose addresses are all of a family the exit does not have are a connection that is refused
// (StealthNextAddrOfTheExit says it), as the retail refuses a name that has only an AAAA record on a host with no IPv6.
nsresult ChooseConnectAddress(const nsTArray<nsCOMPtr<nsIDNSAddrRecord>>& aRecords, bool aExitHasIPv4, bool aExitHasIPv6, nsACString& aHost) {
  bool refused = false;
  for (const nsCOMPtr<nsIDNSAddrRecord>& record : aRecords) {
    NetAddr addr;
    nsresult rv = StealthNextAddrOfTheExit(record.get(), 0, aExitHasIPv4, aExitHasIPv6, &addr);
    if (rv == NS_ERROR_CONNECTION_REFUSED) {
      refused = true;
      continue;
    }
    if (NS_FAILED(rv)) {
      continue;
    }
    char buf[kIPv6CStrBufSize];
    if (!addr.ToStringBuffer(buf, sizeof(buf))) {
      return NS_ERROR_UNKNOWN_HOST;
    }
    aHost.Assign(buf);
    return NS_OK;
  }
  return refused ? NS_ERROR_CONNECTION_REFUSED : NS_ERROR_UNKNOWN_HOST;
}

// Whether the record of one lookup has an address the hold can use: where the road sends the name to the proxy any address (the answer is not
// the address of the CONNECT, only a sign that the name resolved), where it sends an address one of a family the road gives, by the rule of
// ChooseConnectAddress. The record is walked with GetNextAddr and put back to its start for the choice that follows.
static bool RecordHasUsableAddress(nsIDNSAddrRecord* aRecord, const StealthRoute& aRoute) {
  if (!aRecord) {
    return false;
  }
  nsTArray<nsCOMPtr<nsIDNSAddrRecord>> records;
  records.AppendElement(aRecord);
  nsAutoCString host;
  const bool any = aRoute.mNameToProxy;
  const nsresult rv = ChooseConnectAddress(records, any || aRoute.mAddressV4, any || aRoute.mAddressV6, host);
  aRecord->Rewind();
  return NS_SUCCEEDED(rv);
}

void StealthConnectLookup::OnAnswer(size_t aIndex, nsIDNSRecord* aRec, nsresult aStatus) {
  RefPtr<StealthConnectLookup> keepAlive(this);
  if (mFinished || aIndex >= mCount) {
    return;
  }
  Pending& pending = mPending[aIndex];
  pending.mRequest = nullptr;
  pending.mEnded = true;
  pending.mStatus = aStatus;
  pending.mEndedAt = TimeStamp::Now();
  if (NS_SUCCEEDED(aStatus)) {
    pending.mRecord = do_QueryInterface(aRec);
    pending.mUsable = RecordHasUsableAddress(pending.mRecord.get(), mRoute);
  }
  Decide();
}

void StealthConnectLookup::Decide() {
  if (mFinished) {
    return;
  }
  StealthConnectHoldLookup lookups[kMaxLookups];
  for (size_t i = 0; i < mCount; ++i) {
    lookups[i].mEnded = mPending[i].mEnded;
    lookups[i].mUsable = mPending[i].mUsable;
    lookups[i].mPreferred = mPending[i].mPreferred;
    lookups[i].mEndedAt = mPending[i].mEndedAt;
  }
  const StealthConnectHoldDecision decision = StealthConnectHoldDecide(lookups, mCount, TimeStamp::Now(), StealthConnectResolutionDelayMs());
  switch (decision.mVerdict) {
    case StealthConnectHoldVerdict::kWait:
      return;
    case StealthConnectHoldVerdict::kTimer: {
      // One timer, for what remains of the delay since the first completion; a later answer asks again and the timer is made again.
      if (mTimer) {
        mTimer->Cancel();
        mTimer = nullptr;
      }
      RefPtr<StealthConnectLookup> self(this);
      nsresult rv = NS_NewTimerWithCallback(getter_AddRefs(mTimer), [self](nsITimer*) { self->Decide(); }, decision.mTimerMs,
                                            nsITimer::TYPE_ONE_SHOT, "StealthConnectLookup::Decide"_ns, GetCurrentSerialEventTarget());
      if (NS_FAILED(rv)) {
        // No timer: the hold goes on with the answer it has, rather than wait for lookups that may be slow.
        mTimer = nullptr;
        Finish();
      }
      return;
    }
    case StealthConnectHoldVerdict::kGo:
    case StealthConnectHoldVerdict::kFailed:
      Finish();
      return;
  }
}

void StealthConnectLookup::Finish() {
  mFinished = true;
  if (mTimer) {
    mTimer->Cancel();
    mTimer = nullptr;
  }

  // The lookups end with what one lookup of both families ended with: success when one of the records came, and the error of the lookups
  // otherwise (a name that the DoH server answered for is that one, the AAAA lookup's status after it, as TRRQuery::CompleteLookup has it).
  bool succeeded = false;
  nsresult failure = mPending[mCount - 1].mStatus;
  for (size_t i = 0; i < mCount; ++i) {
    if (!mPending[i].mEnded) {
      // Still running: the hold ends without it, and its late end is dropped (mFinished). It is not cancelled: its record is the prefetch's.
      continue;
    }
    if (NS_SUCCEEDED(mPending[i].mStatus)) {
      succeeded = true;
    } else if (mPending[i].mStatus == NS_ERROR_DEFINITIVE_UNKNOWN_HOST) {
      failure = NS_ERROR_DEFINITIVE_UNKNOWN_HOST;
    }
  }
  nsresult rv = succeeded ? NS_OK : failure;
  nsAutoCString host;
  // Where the proxy is told the name (the road sends it) the lookup served the DNS phase of the page and its answer is not used: the literal
  // stays empty and the CONNECT names the origin. Otherwise the answer is the address of the CONNECT, of a family the road gives.
  if (NS_SUCCEEDED(rv) && !mRoute.mNameToProxy) {
    // The order of the record of one lookup of both families: the AAAA addresses and then the A ones (merge_rrset, TRRQuery.cpp:19-36);
    // the lookups of a family are made A first, so the last one is the first.
    nsTArray<nsCOMPtr<nsIDNSAddrRecord>> records;
    for (size_t i = mCount; i > 0; --i) {
      if (mPending[i - 1].mRecord) {
        records.AppendElement(mPending[i - 1].mRecord);
      }
    }
    rv = ChooseConnectAddress(records, mRoute.mAddressV4, mRoute.mAddressV6, host);
    // A record without an address is a name that does not resolve, whatever the service called it.
    if (NS_SUCCEEDED(rv) && !StealthConnectIsLiteral(host)) {
      rv = NS_ERROR_UNKNOWN_HOST;
    }
  }

  StealthConnectLiteral& target = mCi->StealthConnectLiteralOf();
  target.mLookupEnd = TimeStamp::Now();
  if (NS_SUCCEEDED(rv)) {
    target.mHost = host;
    target.mState = StealthConnectState::kDone;
    target.mJustResolved = true;
  } else {
    target.mHost.Truncate();
    target.mState = StealthConnectState::kNone;
  }

  std::function<void(nsresult)> done = std::move(mDone);
  mDone = nullptr;
  if (done) {
    done(rv);
  }
}

}  // namespace

// The one place of the rule of a lookup: whether the lookup of aOrigin with the attributes aAttrs and the TRR mode aMode goes to the DoH of the
// session (the list of the session is read there, once, and nowhere else). Every other function of the file asks it, with what its caller has.
static bool SessionDoHResolves(const nsACString& aOrigin, const OriginAttributes& aAttrs, nsIRequest::TRRMode aMode) {
  return StealthLookupGoesToSessionDoH(aOrigin, aAttrs, nsIDNSService::GetFlagsFromTRRMode(aMode));
}

// The rule for a connection info: the browser resolves the origin of aCi itself, and the lookup it makes (the origin, the attributes and the
// TRR mode of aCi) goes to the DoH of the session. The strategy of the speculative connection and the HTTPS record of the preconnect read it
// here, so they judge one lookup by one rule.
// A road whose DoH did not answer when it was born (doh-none) and that sends the name does not make the browser resolve the origin: the
// retail browser behind that proxy sends the name and resolves nothing (StealthRoute::mBrowserResolvesTheOrigin, read from the route of the
// connection, the one place it is said).
static bool SessionDoHResolvesTheOriginOf(const nsHttpConnectionInfo* aCi) {
  return aCi && !NameIsLeftToTheHttpProxy(aCi) && SessionDoHResolves(aCi->GetOrigin(), aCi->GetOriginAttributes(), aCi->GetTRRMode()) &&
         StealthRouteOfConnection(aCi).mBrowserResolvesTheOrigin;
}

// The one decision of the speculative connection of a tunnel of the session: it asks for the HTTPS record where the retail browser at the exit
// asks, which is where the browser resolves the origin with the DoH of the session and the origin is https. Mozilla lets the record be asked
// where FirstHopSSL() is true (HTTPSRecordResolver.cpp:60-63), and FirstHopSSL() is EndToEndSSL() || mUsingHttpsProxy
// (nsHttpConnectionInfo.h:274): at the exit with no proxy it is EndToEndSSL(), so an http:// origin asks for nothing, but behind an HTTPS proxy
// it is the TLS to the proxy, and the record of a plain-text origin would be asked, and waited for, before the connection that follows. The
// strategy that the connection manager reads (StealthSpeculationDNSStrategy) and the preconnect (StealthSpeculativeAsksForHTTPSRR) read it here.
static bool SessionTunnelAsksForHTTPSRR(const nsHttpConnectionInfo* aCi) {
  return SessionDoHResolvesTheOriginOf(aCi) && aCi->EndToEndSSL();
}

// The one place of the rule of Happy Eyeballs behind the proxy of the session: the proxy is SOCKS5, it does not leave the name to the proxy
// (TRANSPARENT_PROXY_RESOLVES_HOST), and the lookup of the origin (its name, the attributes and the TRR mode) goes to the DoH of the
// session, which SessionDoHResolves says. The functions below and the speculative connection read it from here, with the proxy, the
// attributes, the name and the TRR mode of the connection info they have, or of the one that is about to be built.
static bool HappyEyeballsThroughTheSessionProxy(nsProxyInfo* aProxy, const OriginAttributes& aAttrs, const nsACString& aOrigin,
                                                nsIRequest::TRRMode aMode) {
  return aProxy && StealthIsSocks5(aProxy) && !(aProxy->Flags() & nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST) &&
         SessionDoHResolves(aOrigin, aAttrs, aMode);
}

bool StealthHappyEyeballsThroughTheSessionProxy(const nsHttpConnectionInfo* aCi) {
  return aCi && HappyEyeballsThroughTheSessionProxy(aCi->ProxyInfo(), aCi->GetOriginAttributes(), aCi->GetOrigin(), aCi->GetTRRMode());
}

// The three hooks of Alt-Svc call it before the connection info is built, with aProxy and aAttrs it is built from (nsHttpConnectionInfo::Init
// keeps them as they are). That connection info has TRR_DEFAULT_MODE (Init), and in that mode the rule of a lookup does not read the name
// (RouteOfLookup, StealthSessionResolver.cpp, reads it only with TRR disabled): for that reason no name is passed.
bool StealthHappyEyeballsWithProxy(nsProxyInfo* aProxy, const OriginAttributes& aAttrs, bool aMozilla) {
  return aMozilla || (StaticPrefs::network_http_happy_eyeballs_enabled() &&
                      HappyEyeballsThroughTheSessionProxy(aProxy, aAttrs, EmptyCString(), nsIRequest::TRR_DEFAULT_MODE));
}

bool StealthProxyTurnsHappyEyeballsOff(const nsHttpConnectionInfo* aCi, nsIProxyInfo* aMozilla) {
  return aMozilla && !StealthHappyEyeballsThroughTheSessionProxy(aCi);
}

bool StealthPreferIPv4ForTheExit(const nsHttpConnectionInfo* aCi, bool aMozilla) {
  if (StealthHappyEyeballsThroughTheSessionProxy(aCi)) {
    // The connection leaves from the exit of the context, so it is the family of that exit that decides, never the connectivity of this host.
    return !StealthContextHasIPv6(aCi->GetOriginAttributes().mUserContextId);
  }
  return aMozilla;
}

bool StealthHttpsRecordChecksTheCname(const nsHttpConnectionInfo* aCi, nsAHttpTransaction* aTrans, bool aMozilla) {
  // The pref is the one the prefetch of the channel reads (nsHttpChannel.cpp:8583) and the one of the lookups of the CONNECT
  // (StealthConnectAsks): where it is on, the lookups of the origin are per family and the user at home has no check of the CNAME.
  if (!aMozilla || !StaticPrefs::network_http_happy_eyeballs_enabled() || !SessionDoHResolvesTheOriginOf(aCi)) {
    return aMozilla;
  }
  // The request that has no Happy Eyeballs at home with the pref on, as canUseHappyEyeballs says (nsHttpChannel.cpp:8370-8373): an upgrade or a
  // WebTransport session with the pref of the upgrade off. The channel sets the Upgrade header of the request head (nsHttpChannel.cpp:2040-2041)
  // and mIsForWebTransport (:2222) before it makes the transaction, and Init sets the head (nsHttpTransaction.cpp:268) before the resolver.
  nsHttpTransaction* trans = aTrans ? aTrans->QueryHttpTransaction() : nullptr;
  return trans && (trans->IsWebsocketUpgrade() || trans->IsForWebTransport()) && !StaticPrefs::network_http_happy_eyeballs_upgrade_enabled();
}

nsresult StealthConnectResolve(nsHttpConnectionInfo* aCi, uint32_t aCaps, std::function<void(nsresult)>&& aDone) {
  RefPtr<StealthConnectLookup> lookup = new StealthConnectLookup(aCi, std::move(aDone));
  return lookup->Start(aCaps);
}

size_t StealthConnectHold(StealthConnectLiteral& aTarget, ARefBase* aTrans, bool aOutOfQueue) {
  aTarget.mHeld.AppendElement(StealthConnectHeld{RefPtr<ARefBase>(aTrans), nullptr, aOutOfQueue});
  return aTarget.mHeld.Length();
}

void StealthConnectFinish(nsHttpConnectionInfo* aCi, nsresult aStatus, const std::function<nsresult(ARefBase*)>& aResume,
                          const std::function<void(ARefBase*, nsresult)>& aClose) {
  // The list is taken first: a transaction that is resumed may reach the guard again, and none is answered twice.
  nsTArray<StealthConnectHeld> held = std::move(aCi->StealthConnectLiteralOf().mHeld);
  aCi->StealthConnectLiteralOf().mHeld.Clear();
  StealthConnectLiteral& waited = aCi->StealthConnectLiteralOf();
  waited.mWaited.Clear();
  waited.mSpeculationsWaited = 0;
  for (const StealthConnectHeld& one : held) {
    if (one.mTransaction) {
      waited.mWaited.AppendElement(one.mTransaction.get());
    } else {
      ++waited.mSpeculationsWaited;
    }
  }
  // A lookup with no answer on a road that tells the proxy the name: the answer was never to be sent (OnLookupComplete leaves it out), so the
  // transactions go on and the CONNECT names the origin, as the retail's does with no lookup. The connection info is settled with an empty
  // literal before any transaction is resumed: a resumed transaction reaches StealthConnectTargetPending again and finds it settled, so it is
  // not held a second time. A road that sends an address has nothing to send and closes them. A speculative connection is given the same answer as
  // the transactions.
  // The same on an HTTP road that also sends the name when the lookup had no answer (NS_ERROR_UNKNOWN_HOST): a name the server
  // answered for as not existing (NS_ERROR_DEFINITIVE_UNKNOWN_HOST) and a family the road lacks (NS_ERROR_CONNECTION_REFUSED)
  // stay errors. The connection info stays by name.
  const auto takesTheName = [aCi, aStatus]() {
    const StealthRoute route = StealthRouteOfConnection(aCi);
    return route.mNameToProxy || (route.mNameFallback && aStatus == NS_ERROR_UNKNOWN_HOST);
  };
  nsresult forTransactions = aStatus;
  if (NS_FAILED(aStatus) && aCi->StealthConnectLiteralOf().mState != StealthConnectState::kDone && takesTheName()) {
    StealthConnectSettle(aCi, EmptyCString());
    forTransactions = NS_OK;
  }
  // In the order they reached the guard, the transactions and the speculative connections alike.
  for (const StealthConnectHeld& one : held) {
    if (!one.mTransaction) {
      one.mSpeculative(forTransactions);
      continue;
    }
    if (NS_FAILED(forTransactions)) {
      aClose(one.mTransaction, forTransactions);
      continue;
    }
    nsresult rv = aResume(one.mTransaction);
    if (NS_FAILED(rv)) {
      aClose(one.mTransaction, rv);
    }
  }
}

void StealthConnectFinishTransactions(nsHttpConnectionInfo* aCi, nsresult aStatus,
                                      const std::function<nsresult(nsHttpTransaction*)>& aProcess,
                                      const std::function<void(nsHttpTransaction*, nsresult)>& aClose) {
  StealthConnectFinish(
      aCi, aStatus,
      [&aProcess](ARefBase* aTransaction) { return aProcess(static_cast<nsHttpTransaction*>(aTransaction)); },
      [&aClose](ARefBase* aTransaction, nsresult aError) { aClose(static_cast<nsHttpTransaction*>(aTransaction), aError); });
}

void StealthConnectCarryLiteral(const nsHttpConnectionInfo* aFrom, nsHttpConnectionInfo* aTo) {
  const StealthConnectLiteral& from = const_cast<nsHttpConnectionInfo*>(aFrom)->StealthConnectLiteralOf();
  if (from.mState == StealthConnectState::kDone) {
    StealthConnectSettle(aTo, from.mHost);
    // The literal, not the lookup: an attempt of aTo looks the origin up itself.
    aTo->StealthConnectLiteralOf().mJustResolved = false;
  }
}

// The end of a lookup, for the transactions and the speculative connections that wait on a connection info. A transaction that is in the
// pending queue of its entry stays there and the queue is processed (a cancelled one is out of it); a lookup that failed on a road that
// sends an address cancels it with the error, which closes it and takes it out of the queue. One that the manager holds nowhere (mOutOfQueue)
// is given to the manager again, or closed with the error. On a road that tells the proxy the name a lookup with no answer goes on as one
// that answered, and the CONNECT names the origin (StealthConnectFinish). The speculative connections are given the same answer as the
// transactions.
static void FinishForManager(nsHttpConnectionMgr* aMgr, nsHttpConnectionInfo* aCi, nsresult aStatus) {
  RefPtr<nsHttpConnectionMgr> mgr(aMgr);
  // The address is known now: an entry whose connection started before it was gets the key of the site (StealthCoalescing.h).
  StealthCoalescing::LookupEnded(mgr, aCi);
  nsTArray<ARefBase*> outOfQueue;
  for (const StealthConnectHeld& one : aCi->StealthConnectLiteralOf().mHeld) {
    if (one.mTransaction && one.mOutOfQueue) {
      outOfQueue.AppendElement(one.mTransaction.get());
    }
  }
  bool queued = false;
  StealthConnectFinishTransactions(
      aCi, aStatus,
      [&](nsHttpTransaction* aTransaction) {
        if (outOfQueue.Contains(static_cast<ARefBase*>(aTransaction))) {
          return mgr->ProcessNewTransaction(aTransaction);
        }
        queued = true;
        return NS_OK;
      },
      [&](nsHttpTransaction* aTransaction, nsresult aError) {
        if (outOfQueue.Contains(static_cast<ARefBase*>(aTransaction))) {
          aTransaction->Close(aError);
        } else if (!aTransaction->Connection() && !aTransaction->IsDone() && NS_SUCCEEDED(aTransaction->Status())) {
          (void)mgr->CancelTransaction(aTransaction, aError);
        }
      });
  if (queued) {
    (void)mgr->ProcessPendingQ(aCi);
  }
  // ProcessPendingQ put an event on this thread, and the guard it reaches takes the mark. What is still queued after it has no lookup left:
  // the event below runs after that one.
  RefPtr<nsHttpConnectionInfo> keep(aCi);
  (void)GetCurrentSerialEventTarget()->Dispatch(
      NS_NewRunnableFunction("StealthConnectMarkSpent", [keep] { keep->StealthConnectLiteralOf().mJustResolved = false; }));
}

static void StartLookup(nsHttpConnectionMgr* aMgr, nsHttpConnectionInfo* aCi, uint32_t aCaps) {
  RefPtr<nsHttpConnectionMgr> mgr(aMgr);
  RefPtr<nsHttpConnectionInfo> keep(aCi);
  nsresult rv = StealthConnectResolve(aCi, aCaps, [mgr, keep](nsresult aStatus) { FinishForManager(mgr, keep, aStatus); });
  if (NS_FAILED(rv)) {
    FinishForManager(mgr, aCi, rv);
  }
}

// A transaction is held once: the manager asks again for one that waits in the pending queue, every time the queue is processed.
static void HoldOnce(StealthConnectLiteral& aTarget, nsHttpTransaction* aTrans, bool aOutOfQueue) {
  for (const StealthConnectHeld& one : aTarget.mHeld) {
    if (one.mTransaction.get() == static_cast<ARefBase*>(aTrans)) {
      return;
    }
  }
  StealthConnectHold(aTarget, aTrans, aOutOfQueue);
}

bool StealthConnectTargetPending(nsHttpConnectionMgr* aMgr, nsHttpTransaction* aTrans, nsHttpConnectionInfo* aEntryCi, bool aOutOfQueue) {
  nsHttpConnectionInfo* ci = aTrans->ConnectionInfo();
  // A cancelled transaction is dropped by the manager itself.
  if (!ci || NS_FAILED(aTrans->Status())) {
    return false;
  }
  StealthConnectLiteral& target = ci->StealthConnectLiteralOf();
  if (target.mState == StealthConnectState::kResolving) {
    // Another transaction on the same connection info, or this one asked again: it waits for the same lookup.
    HoldOnce(target, aTrans, aOutOfQueue);
    return true;
  }
  if (target.mState != StealthConnectState::kDone || !target.mJustResolved) {
    if (!StealthConnectNeedsTarget(ci)) {
      return false;
    }
    if (!ci->GetIsTrrServiceChannel()) {
      HoldOnce(target, aTrans, aOutOfQueue);
      StartLookup(aMgr, ci, aTrans->Caps());
      return true;
    }
    // The DoH server is not resolved by DoH (it would wait for itself): the pref, or its name as before.
    StealthConnectSettleTrrServer(ci);
  }
  target.mJustResolved = false;
  if (aEntryCi) {
    StealthConnectCarryLiteral(ci, aEntryCi);
  }
  if (aOutOfQueue) {
    // The new tunnel of an HTTP/2 proxy is the only caller with no queue.
    StealthConnectDnsPhase(nullptr, aTrans);
  }
  return false;
}

// The connectStart of a connection opened for one who waited for the lookup (aTrans, or a speculative connection that waited where aSpeculative)
// is the end of that lookup, the moment the connection was decided, as Happy Eyeballs takes it at a user at home
// (HappyEyeballsConnectionAttempt.cpp:591-592): one value, the clock is not read again. Each one who waited is served once.
static void StartTheConnectionAtTheEndOfTheLookup(StealthConnectLiteral& aTarget, HttpConnectionBase* aConn, nsAHttpTransaction* aTrans,
                                                  bool aSpeculative) {
  bool waited = false;
  if (aSpeculative) {
    waited = aTarget.mSpeculationsWaited > 0;
    if (waited) {
      --aTarget.mSpeculationsWaited;
    }
  } else if (const ARefBase* request = static_cast<ARefBase*>(aTrans->QueryHttpTransaction())) {
    waited = aTarget.mWaited.RemoveElement(request);
  }
  if (waited && !aTarget.mLookupEnd.IsNull()) {
    aConn->SetConnectBootstrapTimings(aTarget.mLookupEnd, TimeStamp(), TimeStamp(), TimeStamp());
  }
}

void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans, NullHttpTransaction* aNullTrans,
                            const TimingStruct& aObserved) {
  const TimingStruct connect = aNullTrans ? aNullTrans->Timings() : aObserved;
  // The cost of the tunnel of this proxy (StealthTunnelCost.h), from a connection made without Happy Eyeballs: the DoH connection of the
  // session is one, and the first of every session and context.
  StealthTunnelCostRecordConnect(aTrans->ConnectionInfo(), connect.connectStart, connect.tcpConnectEnd);
  if (nsHttpConnectionInfo* ci = aTrans->ConnectionInfo()) {
    StartTheConnectionAtTheEndOfTheLookup(ci->StealthConnectLiteralOf(), aConn, aTrans, !!aNullTrans);
  }
  StealthConnectDnsPhase(aConn, aTrans);
}

void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans) {
  nsHttpConnectionInfo* ci = aTrans->ConnectionInfo();
  if (!ci) {
    return;
  }
  const StealthConnectLiteral& target = ci->StealthConnectLiteralOf();
  if (target.mLookupStart.IsNull() || target.mLookupEnd.IsNull()) {
    return;
  }
  if (aConn) {
    aConn->SetDnsBootstrapTimings(target.mLookupStart, target.mLookupEnd);
  } else if (nsHttpTransaction* request = aTrans->QueryHttpTransaction()) {
    // A tunnel has no connect phase of its own, so HttpConnectionBase::HandOffConnectPhase hands the request nothing of its
    // connection (it waits for a connectStart): the request takes the times of the lookup itself.
    request->SetDomainLookupStart(target.mLookupStart, false);
    request->SetDomainLookupEnd(target.mLookupEnd, false);
  }
}

bool StealthConnectHoldSpeculation(nsHttpConnectionInfo* aCi, uint32_t aCaps, std::function<void(nsresult)>&& aResume,
                                   const std::function<void(nsresult)>& aOnLookupEnd) {
  if (!StealthConnectNeedsTarget(aCi)) {
    return false;
  }
  StealthConnectLiteral& target = aCi->StealthConnectLiteralOf();
  if (target.mState == StealthConnectState::kDone) {
    return false;
  }
  if (aCi->GetIsTrrServiceChannel()) {
    // The DoH server is not resolved by DoH: its literal is the pref, or nothing, with no lookup.
    StealthConnectSettleTrrServer(aCi);
    return false;
  }
  target.mHeld.AppendElement(StealthConnectHeld{nullptr, std::move(aResume)});
  if (target.mState == StealthConnectState::kResolving) {
    return true;  // a lookup of the same connection info is on its way: this one is answered with it
  }
  std::function<void(nsresult)> onEnd = aOnLookupEnd;
  nsresult rv = StealthConnectResolve(aCi, aCaps, [onEnd](nsresult aStatus) { onEnd(aStatus); });
  if (NS_FAILED(rv)) {
    onEnd(rv);
  }
  return true;
}

// A tunnel to a local literal is dropped by the ban (StealthConnectLiteralIsRefused), never made.
static bool GiveTheTunnelItsTransaction(nsHttpConnectionMgr* aMgr, SpeculativeTransaction* aTrans, bool aFetchHTTPSRR) {
  if (StealthConnectLiteralIsRefused(aTrans->ConnectionInfo(), aTrans->Allow1918().valueOr(false))) {
    return false;
  }
  RefPtr<SpeculativeTransaction> tunnel = StealthTunnelSpeculationFor(aTrans);
  if (!tunnel) {
    return false;
  }
  aMgr->DoSpeculativeConnection(tunnel, aFetchHTTPSRR);
  return true;
}

// The warm of the DoH connection of a context finds its connection already there or on its way: the entry of its connection info has an idle
// connection, an active one (a tunnel being made, or one a lookup is using) or an attempt at one. Mozilla's own condition for a speculative
// connection (nsHttpConnectionMgr::DoSpeculativeConnectionInternal, nsHttpConnectionMgr.cpp:3828-3833) counts the idle connections and asks
// ConnectionEntry::RestrictConnections(); that is false for an entry that has not seen HTTP/2 (mUsingSpdy, ConnectionEntry.cpp:233-236),
// whatever else is on it, so a second warm of the same key, or a warm that comes while a lookup of the key is opening its connection, would make
// a second socket and send a second CONNECT to the proxy. The warm is the only speculative connection asked here: a preconnect and the
// fallback of HTTP/3 keep Mozilla's condition.
static bool StealthWarmFindsItsConnection(ConnectionEntry* aEnt, SpeculativeTransaction* aTrans) {
  if (!aEnt || aEnt->IdleConnectionsLength() + aEnt->ActiveConnsLength() + aEnt->DnsAndConnectSocketsLength() == 0) {
    return false;
  }
  // The warm is told by the type of its transaction, never by its callbacks: those of any other speculative connection are Mozilla's, and asking
  // them for an interface from the socket thread touches objects of the main thread. The tunnel the guard gives the warm in place of its
  // transaction (GiveTheTunnelItsTransaction) is made after this check, in the same call, and when it comes back through here the entry has
  // not changed since, so it needs no mark.
  return StealthTRRWarmIsSpeculation(aTrans);
}

bool StealthConnectSpeculationPending(nsHttpConnectionMgr* aMgr, ConnectionEntry* aEnt, SpeculativeTransaction* aTrans, bool aFetchHTTPSRR) {
  if (StealthWarmFindsItsConnection(aEnt, aTrans)) {
    return true;  // dropped: Mozilla creates nothing, and the connection that is there is the one the lookup claims
  }
  RefPtr<nsHttpConnectionMgr> mgr(aMgr);
  RefPtr<SpeculativeTransaction> trans(aTrans);
  RefPtr<nsHttpConnectionInfo> ci(aTrans->ConnectionInfo());
  if (StealthConnectHoldSpeculation(
          ci, aTrans->Caps(),
          [mgr, trans, aFetchHTTPSRR](nsresult aStatus) {
            // The lookup ended: the connection is made again, from the top.
            if (NS_SUCCEEDED(aStatus)) {
              mgr->DoSpeculativeConnection(trans, aFetchHTTPSRR);
              return;
            }
            // The lookup failed: the speculative connection drops, as one that fails does, but a fallback connection has a real transaction
            // waiting on its callback to move off a connection that may never come up. It is given the callback as Mozilla's own code gives
            // it when the connection cannot be made (nsHttpConnectionMgr.cpp, DoSpeculativeConnectionInternal: InvokeCallback()), so the
            // transaction falls back and is not left to the timeout of HTTP/3.
            if (trans->IsForFallback()) {
              trans->InvokeCallback();
            }
          },
          [mgr, ci](nsresult aStatus) { FinishForManager(mgr, ci, aStatus); })) {
    return true;
  }
  if (aEnt) {
    StealthConnectCarryLiteral(ci, aEnt->mConnInfo);
  }
  // The literal is there, and the connection info of the entry, which a connection of the entry is made from, has it too.
  // A tunnel of an HTTP or HTTPS proxy is driven to its end by a transaction that can (the manager is given it with the
  // same arguments); what comes back through here is that transaction, which stays.
  if (GiveTheTunnelItsTransaction(mgr, aTrans, aFetchHTTPSRR)) {
    return true;
  }
  // The ban on a local address judges the literal, the site's address, as it judges a connection with no proxy. The connection made again
  // after a lookup comes back through here.
  return StealthConnectLiteralIsRefused(ci, aTrans->Allow1918().valueOr(false));
}

const char* StealthConnectSiteHost(const nsHttpConnectionInfo* aCi, const char* aMozillaHost) {
  return aCi && aCi->UsingProxy() ? aCi->Origin() : aMozillaHost;
}

bool StealthConnectDisablesRfc1918(const nsHttpConnectionInfo* aCi, bool aMozillaDisables) {
  if (!aMozillaDisables || !aCi) {
    return aMozillaDisables;
  }
  if (aCi->UsingHttpProxy()) {
    return false;
  }
  // The flag judges an address: a socket to a local one is refused (nsSocketTransport2.cpp:1399), so that a page cannot make the browser
  // reach into the user's network. Behind a SOCKS proxy that is sent the name (TRANSPARENT_PROXY_RESOLVES_HOST, the condition under which
  // Mozilla gives the socket its placeholder, nsSocketTransport2.cpp:1015-1017, SOCKS4 too) the socket has no address: the proxy resolves
  // the name and no address of the user's network is in play. The placeholder is 0.0.0.0, which counts as local, so with the flag the check
  // judges nothing and refuses every speculative socket (the preconnect and the fallback connection of HTTP/3) before it connects. No
  // speculative socket gets the flag there. Where the socket has an address (SOCKS that does not resolve the host, no proxy) Mozilla's value
  // stays.
  nsProxyInfo* proxy = aCi->ProxyInfo();
  return !(proxy && proxy->IsSOCKS() && (proxy->Flags() & nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST));
}

bool StealthConnectLiteralIsRefused(nsHttpConnectionInfo* aCi, bool aAllow1918) {
  if (!aCi || aAllow1918) {
    return false;
  }
  const StealthConnectLiteral& target = aCi->StealthConnectLiteralOf();
  NetAddr addr;
  return target.mState == StealthConnectState::kDone && !target.mHost.IsEmpty() && NS_SUCCEEDED(addr.InitFromString(target.mHost)) &&
         addr.IsIPAddrLocal();
}

bool StealthChannelResolvesTheOrigin(nsIChannel* aChannel, const nsHttpConnectionInfo* aConnInfo) {
  // A channel with no proxy gets ORIGIN from Mozilla's code, and there is nothing to read.
  nsCOMPtr<nsIProxiedChannel> proxied = do_QueryInterface(aChannel);
  nsCOMPtr<nsIProxyInfo> proxyInfo;
  if (!proxied || NS_FAILED(proxied->GetProxyInfo(getter_AddRefs(proxyInfo))) || !proxyInfo) {
    return false;
  }
  nsCOMPtr<nsProxyInfo> proxy = do_QueryInterface(proxyInfo);
  // Behind an HTTP or an HTTPS proxy only a tunnel is resolved here, and the connection info says whether the request is one. With no
  // connection info the channel has not chosen yet, and Mozilla's value stands; an HTTP/3 (MASQUE) proxy always tunnels (UsingConnect is
  // true for it in nsHttpConnectionInfo::Init), so it is not left to the proxy here.
  if (aConnInfo) {
    if (NameIsLeftToTheHttpProxy(aConnInfo)) {
      return false;
    }
  } else if (proxy && (proxy->IsHTTP() || (proxy->IsHTTPS() && !proxy->IsHttp3Proxy()))) {
    return false;
  }
  // The lookup of the origin goes to the DoH of the session, and the road does not say the browser resolves nothing: a road whose DoH did
  // not answer when it was born (doh-none) and that sends the name leaves the name to the proxy, as the retail browser does, and Mozilla's
  // strategy of the proxy stands (no lookup of the origin, no HTTPS record).
  return StealthChannelLookupGoesToSessionDoH(aChannel) && RouteOfTheChannel(aChannel, aConnInfo, proxy.get()).mBrowserResolvesTheOrigin;
}

bool StealthChannelAsksForTheRecordInATunnel(nsIChannel* aChannel, const nsHttpConnectionInfo* aConnInfo, bool aMozillaAsks) {
  // Inside a tunnel of a proxy of the session the browser resolves the origin with the DoH of the session, and the page sees a direct
  // road, so the record is asked as Firefox retail asks it with no proxy. Mozilla's value is kept where it is true.
  // HTTP/3 stays off behind an HTTP or an HTTPS proxy (HttpBaseChannel::Http3Allowed, HttpBaseChannel.cpp:6752-6761, which sets
  // NS_HTTP_DISALLOW_HTTP3 at nsHttpChannel.cpp:8256-8258), so a record that names h3 does not move the tunnel to it; the host and the port of
  // the record do move it: the CONNECT of a tunnel of the session names them where the connection info adopted the record
  // (StealthConnectFollowsTheRecord, StealthConnectHostOf and StealthConnectPortOf), as a user at home connects to the record's port.
  return aMozillaAsks || StealthChannelResolvesTheOrigin(aChannel, aConnInfo);
}

nsIHttpChannelInternal::ProxyDNSStrategy StealthSpeculationDNSStrategy(const nsHttpConnectionInfo* aCi,
                                                                       nsIHttpChannelInternal::ProxyDNSStrategy aStrategy) {
  // The one thing the connection manager does with it is the condition of the HTTPS record (nsHttpConnectionMgr.cpp:3805).
  if (SessionTunnelAsksForHTTPSRR(aCi)) {
    return nsIHttpChannelInternal::PROXY_DNS_STRATEGY_ORIGIN;
  }
  return aStrategy;
}

bool StealthSpeculativeProxyConnects(nsIProxyInfo* aProxyInfo, nsresult aStatus) {
  nsAutoCString type;
  if (NS_FAILED(aStatus) || !aProxyInfo || NS_FAILED(aProxyInfo->GetType(type)) || type.EqualsLiteral("direct")) {
    return false;
  }
  // nsProxyInfo::IsHTTPS is true for a MASQUE proxy too (nsProxyInfo.cpp:175-177), the HTTP/3 one, whose tunnel is another: it is left
  // out by itself.
  nsCOMPtr<nsProxyInfo> proxy = do_QueryInterface(aProxyInfo);
  return proxy && (proxy->IsHTTP() || proxy->IsHTTPS() || proxy->IsSOCKS()) && !proxy->IsHttp3Proxy();
}

OriginAttributes StealthSpeculativeProxyAttributes(const OriginAttributes& aAttributes, bool aGivenByCaller, nsIURI* aURI) {
  OriginAttributes attributes(aAttributes);
  if (!StaticPrefs::privacy_partition_network_state_connection_with_proxy()) {
    attributes.StripAttributes(OriginAttributes::STRIP_PARTITION_KEY);
  } else if (!aGivenByCaller) {
    StoragePrincipalHelper::UpdateOriginAttributesForNetworkState(aURI, attributes);
  }
  return attributes;
}

// STEALTH-MIRROR(speculative-connect-info) nsHttpHandler::SpeculativeConnectInternal, nsHttpHandler.cpp at FIREFOX_159_0_RELEASE:
// the same connection info, with the proxy.
// STEALTH-MIRROR(beginconnect-altsvc-conditions) nsHttpChannel::BeginConnect, nsHttpChannel.cpp at FIREFOX_159_0_RELEASE: when a request
// takes the Alt-Svc mapping of its origin.
already_AddRefed<nsHttpConnectionInfo> StealthSpeculativeConnectionInfo(nsIURI* aURI, nsProxyInfo* aProxy,
                                                                        const OriginAttributes& aAttributes, bool aAnonymous,
                                                                        nsHttpHandler* aHandler) {
  nsAutoCString host;
  int32_t port = -1;
  if (NS_FAILED(aURI->GetAsciiHost(host)) || host.IsEmpty() || NS_FAILED(aURI->GetPort(&port))) {
    return nullptr;
  }
  nsAutoCString username;
  (void)aURI->GetUsername(username);

  // The constructor call of nsHttpChannel::BeginConnect, with the proxy (nsHttpChannel.cpp:8246-8247).
  RefPtr<nsHttpConnectionInfo> ci =
      new nsHttpConnectionInfo(host, port, ""_ns, username, aProxy, aAttributes, aURI->SchemeIs("https"));

  // HTTP/3 as HttpBaseChannel::Http3Allowed has it for the proxy (HttpBaseChannel.cpp:6752-6761, the same predicate: only a SOCKS5 proxy
  // that carries UDP, or none, lets it through); the channel sets NS_HTTP_DISALLOW_HTTP3 otherwise (nsHttpChannel.cpp:8255-8258), which is
  // Http3Policy::Disabled and "[!h3]" in the key.
  const bool http3 = StealthSocksProxyIsHttp3Capable(aProxy, aProxy->IsHttp3Proxy());

  // The Alt-Svc mapping of the origin, when the request that follows takes one (nsHttpChannel.cpp:8261-8268). The conditions of that
  // expression that a request with nothing special meets: no connection info of its own (!mConnectionInfo: it has none, :8261), the
  // channel allows Alt-Svc (LoadAllowAltSvc, :8261, true by default, HttpBaseChannel.cpp:230), it is no WebTransport (:8262), HTTP/2 or HTTP/3
  // is allowed (:8262; HTTP/2 unless the handler excludes the origin, :8253, HTTP/3 as above), the proxy is one Alt-Svc accepts
  // (AcceptableProxy, :8264: a SOCKS proxy, never an HTTP or HTTPS one), the scheme is http or https (:8265), and the mapping the
  // cache has for the origin under these attributes (:8266-8268; AltSvcCache::GetAltServiceMapping only looks for an https origin and
  // for one the handler allows, AlternateServices.cpp:985-994). Not taken: a fresh connection (LOAD_FRESH_CONNECTION, :8263), a flag
  // of the request the preconnect does not have, and the user name: the channel does not look at it (the connection info of the
  // mapping has the user name the mapping was made with), where nsHttpHandler::SpeculativeConnectInternal asks for none (:2555).
  RefPtr<nsHttpConnectionInfo> plain = ci;
  const bool http2 = !(aHandler && aHandler->IsHttp2Excluded(plain));
  nsAutoCString scheme;
  if (aHandler && (http2 || http3) && AltSvcMapping::AcceptableProxy(aProxy) && NS_SUCCEEDED(aURI->GetScheme(scheme)) &&
      (scheme.EqualsLiteral("http") || scheme.EqualsLiteral("https"))) {
    RefPtr<AltSvcMapping> mapping =
        aHandler->GetAltServiceMapping(scheme, host, port, aAttributes.IsPrivateBrowsing(), aAttributes, http2, http3);
    if (mapping) {
      // :8311-8312, with the proxy and the attributes of the request. The connection info has the proxy, as the one above.
      ci = nullptr;
      mapping->GetConnectionInfo(getter_AddRefs(ci), aProxy, aAttributes);
    }
  }

  // The flags nsHttpChannel gives it before it hands it on, those that are in the hash key and are not the default of a request that
  // asks nothing more: anonymous, private, no HTTP/2 for an origin the handler excludes (a connection that is not HTTP/3, :8397-8402),
  // and the HTTP/3 policy above (:1258).
  const bool noSpdy = aHandler && !ci->IsHttp3() && aHandler->IsHttp2Excluded(ci);
  ci = ci->Mutate()
           .SetAnonymous(aAnonymous)
           .SetPrivate(aAttributes.IsPrivateBrowsing())
           .SetNoSpdy(noSpdy)
           .SetHttp3Policy(http3 ? Http3Policy::Allowed : Http3Policy::Disabled)
           .Finalize();
  return ci.forget();
}

// STEALTH-MIRROR(speculative-connect-attributes) nsHttpHandler::SpeculativeConnectInternal, nsHttpHandler.cpp at FIREFOX_159_0_RELEASE:
// the attributes the connection is keyed under and the HSTS upgrade.
already_AddRefed<nsHttpConnectionInfo> StealthSpeculativeConnectionOfTheProxy(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo,
                                                                              nsresult aStatus, nsIInterfaceRequestor* aCallbacks,
                                                                              const Maybe<OriginAttributes>& aOriginAttributes) {
  if (!aChannel || !gHttpHandler || !StealthSpeculativeProxyConnects(aProxyInfo, aStatus)) {
    return nullptr;
  }
  nsCOMPtr<nsProxyInfo> proxy = do_QueryInterface(aProxyInfo);
  nsCOMPtr<nsIURI> uri;
  if (!proxy || NS_FAILED(aChannel->GetURI(getter_AddRefs(uri))) || !uri) {
    return nullptr;
  }

  // The attributes nsHttpHandler::SpeculativeConnectInternal picks: the ones the caller gave, else those of the principal, else those of
  // the load context of the callbacks.
  OriginAttributes attributes;
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  nsCOMPtr<nsIPrincipal> principal = loadInfo->GetLoadingPrincipal();
  nsCOMPtr<nsILoadContext> loadContext = do_GetInterface(aCallbacks);
  if (aOriginAttributes) {
    attributes = *aOriginAttributes;
  } else if (principal) {
    attributes = principal->OriginAttributesRef();
  } else if (loadContext) {
    loadContext->GetOriginAttributes(attributes);
  }

  // A host the user's browser has pinned to HTTPS is asked for over HTTPS (the same upgrade as in SpeculativeConnectInternal; an https URI
  // has nothing to upgrade). With no security service Mozilla's code goes on, as it does when it finds none.
  if (uri->SchemeIs("http")) {
    nsISiteSecurityService* sss = gHttpHandler->GetSSService();
    if (!sss) {
      return nullptr;
    }
    bool isStsHost = false;
    nsCOMPtr<nsIURI> upgraded;
    if (NS_SUCCEEDED(sss->IsSecureURI(uri, attributes, &isStsHost)) && isStsHost &&
        NS_SUCCEEDED(NS_GetSecureUpgradedURI(uri, getter_AddRefs(upgraded)))) {
      uri = upgraded;
    }
  }

  nsLoadFlags loadFlags = 0;
  aChannel->GetLoadFlags(&loadFlags);
  RefPtr<nsHttpConnectionInfo> ci = StealthSpeculativeConnectionInfo(
      uri, proxy, StealthSpeculativeProxyAttributes(attributes, aOriginAttributes.isSome(), uri),
      !!(loadFlags & nsIRequest::LOAD_ANONYMOUS), gHttpHandler);
  // Through an HTTP or HTTPS proxy only a tunnel is a connection ahead of the request (CONNECT), and behind a proxy of the session every
  // origin is one (RESOLVE_ALWAYS_TUNNEL); a plain-text origin through a proxy that is not the session's is asked the absolute URI on
  // the connection to the proxy, and Mozilla's code goes on with it, as before. A SOCKS proxy is asked for any origin.
  // A connection info with no proxy is never returned: it would be a connection from this host to the site.
  if (!ci || !ci->ProxyInfo() || NameIsLeftToTheHttpProxy(ci)) {
    return nullptr;
  }
  // The request that follows has Happy Eyeballs where its proxy is the SOCKS5 proxy of the session (the hook of nsHttpChannel::BeginConnect, with
  // the same decision), and the preconnect is that request: the same flag, so the same key.
  // The connection info of the preconnect is built in StealthSpeculativeConnectionInfo, which gives no TRR mode (the default one).
  if (StealthHappyEyeballsWithProxy(ci->ProxyInfo(), ci->GetOriginAttributes(), false)) {
    ci = ci->Mutate().SetHappyEyeballsEnabled(true).Finalize();
  }
  return ci.forget();
}

bool StealthSpeculativeAsksForHTTPSRR(const nsHttpConnectionInfo* aCi) {
  // The preconnect asks for the HTTPS record when ECH is on, as nsHttpHandler::SpeculativeConnectInternal does (EchConfigEnabled),
  // except inside a tunnel (CONNECT) that is not one of the session: there the channel that follows keeps the record off, as Mozilla's
  // httpsRRAllowed does. Inside a tunnel of the session, where the browser resolves the origin with the DoH of the session, the channel
  // asks for the record (StealthChannelAsksForTheRecordInATunnel), so the preconnect asks for it too, and both sit under the same key,
  // where the retail browser at the exit asks: an https origin. The tunnel part is SessionTunnelAsksForHTTPSRR, the one the strategy of the
  // speculative connection reads.
  // A connection info with Happy Eyeballs does not ask: the attempt of Happy Eyeballs asks for the record itself, as
  // nsHttpHandler.cpp:2597-2603 has it (fetchHTTPSRR is false there).
  // STEALTH-MIRROR(httpsrr-off-in-a-tunnel) nsHttpChannel::BeginConnect, nsHttpChannel.cpp at FIREFOX_159_0_RELEASE
  // STEALTH-MIRROR(speculative-httpsrr-when-ech) nsHttpHandler::SpeculativeConnectInternal, nsHttpHandler.cpp at FIREFOX_159_0_RELEASE
  return nsHttpHandler::EchConfigEnabled() && !aCi->GetHappyEyeballsEnabled() && (!aCi->UsingConnect() || SessionTunnelAsksForHTTPSRR(aCi));
}

bool StealthSpeculativeThroughProxy(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo, nsresult aStatus, nsIInterfaceRequestor* aCallbacks,
                                    const Maybe<OriginAttributes>& aOriginAttributes) {
  if (!aChannel) {
    return false;
  }
  // The answer of the proxy service failed. A request of a context that must have a proxy aborts then and goes nowhere
  // (StealthChannelOnProxyAnswer, StealthTRRFailClosed: netwerk/ipc/StealthTRRContext.h), where Mozilla's code opens the speculative
  // connection direct (nsIOService.cpp, OnProxyAvailable): from this host to the site. So nothing is connected for such a context.
  // Any other context keeps Mozilla's behaviour.
  if (NS_FAILED(aStatus)) {
    nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
    return StealthProxyIsMandatory(false, loadInfo.get());
  }
  if (!StealthSpeculativeProxyConnects(aProxyInfo, aStatus)) {
    return false;
  }
  if (!gHttpHandler || !gHttpHandler->Active()) {
    return true;  // shutting down: there is nothing to connect, and Mozilla's code would have dropped it
  }
  RefPtr<nsHttpConnectionInfo> ci =
      StealthSpeculativeConnectionOfTheProxy(aChannel, aProxyInfo, aStatus, aCallbacks, aOriginAttributes);
  if (!ci) {
    return false;
  }
  // The connection manager, never nsHttpHandler::SpeculativeConnectInternal (a connection info of a request with no proxy: a
  // connection from this host to the site): the connection info above has the proxy, and it is the only one this function makes.
  // The call is Mozilla's own speculative connection with the HTTPS record (nsHttpHandler::MaybeSpeculativeConnectWithHTTPSRR, the
  // one nsHttpHandler::SpeculativeConnectInternal and nsHttpChannel::SpeculativeConnect make): it ticks the Wi-Fi as they do and asks
  // the connection manager for the record as StealthSpeculativeAsksForHTTPSRR says. The connection info has Happy Eyeballs where the request
  // that follows has it (StealthSpeculativeConnectionOfTheProxy): through the SOCKS5 proxy of the session, and nowhere else.
  // The guard at the head of DoSpeculativeConnectionInternal holds a speculative connection for the lookup of the address where the road
  // sends an address and where it sends the name (StealthConnectNeedsTarget, StealthConnectHoldSpeculation): the lookup is the DNS phase of
  // the connection, as for a user at home. Through a SOCKS proxy on a road that accepts
  // addresses the socket transport of the connection does the lookup, as it does for the request: the speculative connection is a
  // DnsAndConnectSocket too (nsHttpConnectionMgr.cpp:3833), and its CheckProxyConfig (DnsAndConnectSocket.cpp:128-158, SOCKS at :133,
  // StealthSocksResolvesHost at :140) and SetupDnsFlags (:161, RESOLVE_IGNORE_SOCKS_DNS at :218) are the request's, so there is nothing to hold.
  (void)gHttpHandler->MaybeSpeculativeConnectWithHTTPSRR(ci.get(), aCallbacks, 0, StealthSpeculativeAsksForHTTPSRR(ci));
  return true;
}

bool StealthConnectFollowsTheRecord(const nsHttpConnectionInfo* aCi) {
  // The routed host of a connection info is empty unless the record sent the connection to another host or another port (the constructor
  // with a routed host keeps it only then, nsHttpConnectionInfo.cpp:65-68), so a record that says the origin is not followed: the CONNECT is
  // the one Mozilla writes. An HTTP or HTTPS proxy only: a SOCKS connection takes the routed host and port in its socket (Mozilla's code),
  // and the connection of the DoH server has no record.
  return aCi && aCi->UsingHttpProxy() && !aCi->GetIsTrrServiceChannel() && !aCi->GetRoutedHost().IsEmpty() &&
         SessionDoHResolvesTheOriginOf(aCi);
}

const nsCString& StealthConnectNameOf(const nsHttpConnectionInfo* aCi) {
  return StealthConnectFollowsTheRecord(aCi) ? aCi->GetRoutedHost() : aCi->GetOrigin();
}

const char* StealthConnectHostOf(nsHttpConnectionInfo* aCi, const char* aOrigin) {
  if (!aCi) {
    return aOrigin;
  }
  const StealthConnectLiteral& target = aCi->StealthConnectLiteralOf();
  // While a later attempt looks the same connection info up again, mHost still holds the address this one was opened for.
  if ((target.mState != StealthConnectState::kDone && target.mState != StealthConnectState::kResolving) || target.mHost.IsEmpty()) {
    // The road sends the name (or the lookup gave none): the name of the record where the connection info follows one, the origin otherwise.
    return StealthConnectFollowsTheRecord(aCi) ? aCi->RoutedHost() : aOrigin;
  }
  return target.mHost.get();
}

int32_t StealthConnectPortOf(const nsHttpConnectionInfo* aCi, int32_t aOriginPort) {
  return StealthConnectFollowsTheRecord(aCi) ? aCi->RoutedPort() : aOriginPort;
}

int32_t StealthConnectPort(nsAHttpTransaction* aTrans, int32_t aOriginPort) {
  return StealthConnectPortOf(aTrans->ConnectionInfo(), aOriginPort);
}

int32_t StealthConnectPort(Http2StreamTunnel* aStream, int32_t aOriginPort) {
  return StealthConnectPortOf(aStream->ConnectionInfo(), aOriginPort);
}

const char* StealthConnectHost(nsAHttpTransaction* aTrans, const char* aOrigin) {
  return StealthConnectHostOf(aTrans->ConnectionInfo(), aOrigin);
}

nsCString StealthConnectAuthorityOf(nsHttpConnectionInfo* aCi, const nsACString& aOrigin) {
  const char* host = StealthConnectHostOf(aCi, nullptr);
  if (!host) {
    return nsCString(aOrigin);
  }
  // The authority of the address we put is written by the function Mozilla writes every host of a request with (the HTTP/1.1 CONNECT
  // line, nsHttpConnection::MakeConnectString, calls it on the same text): no port, the caller joins it. Its error (a zone that starts
  // the host) is left as that line leaves it, with what it wrote.
  nsCString authority;
  NS_GenerateHostPort(nsDependentCString(host), -1, authority);
  return authority;
}

nsCString StealthConnectHost(Http2StreamTunnel* aStream, const nsACString& aOrigin) {
  return StealthConnectAuthorityOf(aStream->ConnectionInfo(), aOrigin);
}

}  // namespace mozilla::net
