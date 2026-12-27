/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthSessionResolver.h"

#include <cmath>
#include <cstring>

#include "StealthExitFamily.h"
#include "StealthRoute.h"
#include "TRRQuery.h"
#include "TRRService.h"
#include "js/PropertyAndElement.h"  // JS_GetProperty
#include "js/RootingAPI.h"
#include "js/Value.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/Maybe.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Services.h"
#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/ScriptSettings.h"
#include "mozilla/net/DNS.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsCOMPtr.h"
#include "nsILoadInfo.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsIURI.h"
#include "nsIXPConnect.h"
#include "nsNetUtil.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsTHashSet.h"
#include "nsThreadUtils.h"
#include "prnetdb.h"

namespace mozilla::net {

bool StealthContextHasProxy(uint32_t aUserContextId, const nsACString& aRoads) {
  // The entry of the context, or the entry "*" when it has none of its own;
  // an entry with no kind of proxy is the direct line. A malformed value is a
  // fault of the writer and never "no proxy": every context has one, so no
  // lookup goes to the system resolver and no channel goes out DIRECT.
  bool malformed = false;
  const Maybe<StealthRoad> road =
      StealthRoadFrom(aRoads, aUserContextId, nullptr, &malformed);
  return malformed || (road && road->mProxy != StealthRouteProxy::kNone);
}

nsIDNSService::DNSFlags StealthResolverFlags(nsIDNSService::DNSFlags aFlags,
                                             bool aContextHasProxy,
                                             bool aHostIsTRRServer) {
  if (aHostIsTRRServer) {
    return aFlags;
  }
  // The request mode lives in two bits of the flags. The IDL names the value
  // "disabled" (RESOLVE_TRR_DISABLED_MODE); TRR_ONLY is 3, both bits, which is
  // also RESOLVE_TRR_MODE_MASK, so it is built from the request mode.
  const nsIDNSService::DNSFlags mode =
      aContextHasProxy
          ? nsIDNSService::GetFlagsFromTRRMode(nsIRequest::TRR_ONLY_MODE)
          : nsIDNSService::RESOLVE_TRR_DISABLED_MODE;
  return static_cast<nsIDNSService::DNSFlags>(
      (aFlags & ~nsIDNSService::RESOLVE_TRR_MODE_MASK) | mode);
}

// The host name of the DoH server, read from the service's URI.
static bool HostIsTRRServer(TRRService* aService, const nsACString& aHost) {
  nsAutoCString uri;
  aService->GetURI(uri);
  if (uri.IsEmpty()) {
    return false;
  }
  nsCOMPtr<nsIURI> url;
  nsresult rv = NS_NewURI(getter_AddRefs(url), uri);
  if (NS_FAILED(rv) || !url) {
    return false;
  }
  nsAutoCString serverHost;
  return NS_SUCCEEDED(url->GetAsciiHost(serverHost)) &&
         aHost.Equals(serverHost, nsCaseInsensitiveCStringComparator);
}

// What the session does with a lookup. This is the one place that reads the
// pref and decides; the flags of the host resolver and the choice of the
// strategy of a channel both follow it.
enum class StealthLookupRoute {
  // Not the session's: there is no TRR service in this process. The flags stay.
  kNotOurs,
  // The name is the DoH server's own, asked for with "TRR disabled". The flags
  // stay.
  kTheDoHServer,
  // The context has a proxy: DoH only, through its proxy.
  kSessionDoH,
  // The context has none: the native resolver, as in retail.
  kNativeResolver,
};

static StealthLookupRoute RouteOfLookup(const nsACString& aHost,
                                        const OriginAttributes& aAttrs,
                                        nsIDNSService::DNSFlags aFlags) {
  TRRService* service = TRRService::Get();
  if (!service) {
    return StealthLookupRoute::kNotOurs;
  }
  // Only the DoH request itself asks for "TRR disabled" for the name of its
  // server, so any other request is not worth reading the server's URI for.
  if ((aFlags & nsIDNSService::RESOLVE_TRR_MODE_MASK) ==
          nsIDNSService::RESOLVE_TRR_DISABLED_MODE &&
      HostIsTRRServer(service, aHost)) {
    return StealthLookupRoute::kTheDoHServer;
  }
  return StealthContextHasProxy(aAttrs.mUserContextId,
                                StealthDeclaredRoads())
             ? StealthLookupRoute::kSessionDoH
             : StealthLookupRoute::kNativeResolver;
}

nsIDNSService::DNSFlags StealthFlagsFollowSession(
    const nsACString& aHost, const OriginAttributes& aAttrs,
    nsIDNSService::DNSFlags aFlags) {
  const StealthLookupRoute route = RouteOfLookup(aHost, aAttrs, aFlags);
  if (route == StealthLookupRoute::kNotOurs ||
      route == StealthLookupRoute::kTheDoHServer) {
    return aFlags;
  }
  return StealthResolverFlags(aFlags, route == StealthLookupRoute::kSessionDoH,
                              false);
}

bool StealthLookupGoesToSessionDoH(const nsACString& aHost,
                                   const OriginAttributes& aAttrs,
                                   nsIDNSService::DNSFlags aFlags) {
  return RouteOfLookup(aHost, aAttrs, aFlags) ==
         StealthLookupRoute::kSessionDoH;
}

// The reason is a connection failure that the server did not answer and the
// time did not cut short.
static bool IsRetriedConnectionFailure(TRRSkippedReason aReason) {
  return IsConnectionFailedTRRSkipReason(aReason) &&
         aReason != TRRSkippedReason::TRR_TIMEOUT &&
         aReason != TRRSkippedReason::TRR_NET_TIMEOUT &&
         aReason != TRRSkippedReason::TRR_SERVER_RESPONSE_ERR;
}

bool StealthSessionShouldRetryTRR(nsIRequest::TRRMode aMode,
                                  bool aTrrServerEmpty, bool aContextHasProxy,
                                  int32_t aTrrAttempts,
                                  nsresult aFirstAttemptStatus,
                                  nsresult aChannelStatus, uint16_t aAf,
                                  TRRSkippedReason aAReason,
                                  TRRSkippedReason aAAAAReason) {
  // The lookup of the session, on its first attempt.
  if (aMode != nsIRequest::TRR_ONLY_MODE || !aTrrServerEmpty ||
      !aContextHasProxy || aTrrAttempts != 1) {
    return false;
  }
  // A lookup that failed, and not for a name the server answered for.
  if (NS_SUCCEEDED(aFirstAttemptStatus) ||
      aFirstAttemptStatus == NS_ERROR_DEFINITIVE_UNKNOWN_HOST) {
    return false;
  }
  // The proxy authentication errors are StealthSessionRetriesAfterProxyAuth's, which the hook asks first.
  if (aChannelStatus == NS_ERROR_PROXY_UNAUTHORIZED ||
      aChannelStatus == NS_ERROR_PROXY_AUTHENTICATION_FAILED) {
    return false;
  }
  // The reason that decides the lookup, by family, as TRRQuery decides it.
  switch (aAf) {
    case PR_AF_INET:
      return IsRetriedConnectionFailure(aAReason);
    case PR_AF_INET6:
      return IsRetriedConnectionFailure(aAAAAReason);
    case PR_AF_UNSPEC:
      return IsRetriedConnectionFailure(aAReason) ||
             IsRetriedConnectionFailure(aAAAAReason);
    default:
      return false;
  }
}

void StealthTRRQueryReasons(DataMutex<RefPtr<TRRQuery>>& aQuery,
                            TRRSkippedReason* aAReason,
                            TRRSkippedReason* aAAAAReason) {
  *aAReason = TRRSkippedReason::TRR_UNSET;
  *aAAAAReason = TRRSkippedReason::TRR_UNSET;
  auto query = aQuery.Lock();
  if (query.ref()) {
    *aAReason = query.ref()->mTRRAFailReason;
    *aAAAAReason = query.ref()->mTRRAAAAFailReason;
  }
}

Maybe<uint32_t> StealthSessionContextOfLookup(nsIRequest::TRRMode aMode,
                                              const nsACString& aTrrServer,
                                              const nsACString& aOriginSuffix) {
  if (aMode != nsIRequest::TRR_ONLY_MODE || !aTrrServer.IsEmpty()) {
    return Nothing();
  }
  const Maybe<OriginAttributes> context =
      StealthTRRContextOfSuffix(aOriginSuffix);
  const uint32_t contextId = context ? context->mUserContextId : 0;
  if (!StealthContextHasProxy(contextId, StealthDeclaredRoads())) {
    return Nothing();
  }
  return Some(contextId);
}

already_AddRefed<AddrInfo> StealthSessionOrderOfTheExit(
    nsIRequest::TRRMode aMode, const nsACString& aTrrServer,
    const nsACString& aOriginSuffix, AddrInfo* aInfo) {
  RefPtr<AddrInfo> same(aInfo);
  if (!aInfo || aInfo->Addresses().Length() < 2) {
    return same.forget();
  }
  const Maybe<uint32_t> context =
      StealthSessionContextOfLookup(aMode, aTrrServer, aOriginSuffix);
  if (!context) {
    return same.forget();
  }
  const bool hasIPv4 = StealthContextHasIPv4(*context);
  const bool hasIPv6 = StealthContextHasIPv6(*context);
  if (hasIPv4 && hasIPv6) {
    return same.forget();
  }
  nsTArray<NetAddr> ordered;
  if (!StealthExitFamilyFirst(aInfo->Addresses(), hasIPv4, hasIPv6, &ordered)) {
    return same.forget();
  }
  auto builder = aInfo->Build();
  builder.SetAddresses(std::move(ordered));
  return builder.Finish();
}

// The DoH of the road of a context did not answer a lookup that is not tried again: Juggler is told, and confirms the road again
// (TargetRegistry.js, confirmTheDoHOfARoadThatFailed), as Mozilla confirms its DoH again after a failure (RetryTRRConfirm). The
// lookup is completed on the resolver's thread, the observers are of the main one.
void TellTheDoHFailed(uint32_t aContextId) {
  NS_DispatchToMainThread(NS_NewRunnableFunction(
      "mozilla::net::TellTheDoHFailed", [aContextId]() {
        if (nsCOMPtr<nsIObserverService> observers =
                mozilla::services::GetObserverService()) {
          nsAutoString data;
          data.AppendInt(aContextId);
          observers->NotifyObservers(nullptr, "stealth-doh-lookup-failed",
                                     data.get());
        }
      }));
}

bool StealthSessionRetryTRR(nsIRequest::TRRMode aMode,
                            const nsACString& aTrrServer,
                            const nsACString& aOriginSuffix,
                            int32_t aTrrAttempts, uint16_t aAf,
                            DataMutex<RefPtr<TRRQuery>>& aQuery,
                            nsresult aFirstAttemptStatus,
                            nsresult aChannelStatus) {
  // A container that was removed has no lookup to try again.
  const Maybe<OriginAttributes> owner = StealthTRRContextOfSuffix(aOriginSuffix);
  if (owner && StealthContextIsClosed(owner->mUserContextId)) {
    return false;
  }
  const Maybe<uint32_t> context =
      StealthSessionContextOfLookup(aMode, aTrrServer, aOriginSuffix);
  TRRSkippedReason reasonA;
  TRRSkippedReason reasonAAAA;
  StealthTRRQueryReasons(aQuery, &reasonA, &reasonAAAA);
  const bool again = StealthSessionShouldRetryTRR(
      aMode, aTrrServer.IsEmpty(), context.isSome(), aTrrAttempts,
      aFirstAttemptStatus, aChannelStatus, aAf, reasonA, reasonAAAA);
  // Not for a name the server answered for. A reason of the family the lookup did not ask for is unset.
  if (!again && context && NS_FAILED(aFirstAttemptStatus) &&
      aFirstAttemptStatus != NS_ERROR_DEFINITIVE_UNKNOWN_HOST &&
      (IsConnectionFailedTRRSkipReason(reasonA) ||
       IsConnectionFailedTRRSkipReason(reasonAAAA))) {
    TellTheDoHFailed(*context);
  }
  return again;
}

Maybe<bool> StealthSessionRetriesAfterProxyAuth(
    nsIRequest::TRRMode aMode, const nsACString& aTrrServer,
    const nsACString& aOriginSuffix, int32_t aTrrAttempts,
    nsresult aFirstAttemptStatus, nsresult aChannelStatus) {
  if ((aChannelStatus != NS_ERROR_PROXY_UNAUTHORIZED &&
       aChannelStatus != NS_ERROR_PROXY_AUTHENTICATION_FAILED) ||
      StealthSessionContextOfLookup(aMode, aTrrServer, aOriginSuffix)
          .isNothing()) {
    return Nothing();
  }
  const Maybe<OriginAttributes> owner = StealthTRRContextOfSuffix(aOriginSuffix);
  return Some(aTrrAttempts <= 1 && NS_FAILED(aFirstAttemptStatus) &&
              !(owner && StealthContextIsClosed(owner->mUserContextId)));
}

bool StealthProxyIsMandatory(bool aIsTRRServiceChannel, uint32_t aUserContextId,
                             const nsACString& aRoads) {
  return aIsTRRServiceChannel ||
         StealthContextHasProxy(aUserContextId, aRoads);
}

bool StealthProxyIsMandatory(bool aIsTRRServiceChannel, nsILoadInfo* aLoadInfo) {
  if (aIsTRRServiceChannel) {
    return true;
  }
  // A load info is always there for a channel; a missing one is the default
  // context, which the registry answers for (the entry "*" or "0").
  return StealthProxyIsMandatory(
      false, aLoadInfo ? aLoadInfo->GetOriginAttributes().mUserContextId : 0,
      StealthDeclaredRoads());
}

bool StealthTRRProxyAnswerRefused(nsIProxyInfo* aProxyInfo) {
  if (!aProxyInfo) {
    return true;
  }
  nsAutoCString type;
  return NS_FAILED(aProxyInfo->GetType(type)) || type.EqualsLiteral("direct");
}

nsresult StealthTRRProxyAnswer(nsresult aStatus, nsIProxyInfo* aProxyInfo,
                               bool aIsTRRServiceChannel) {
  if (NS_SUCCEEDED(aStatus) && aIsTRRServiceChannel &&
      StealthTRRProxyAnswerRefused(aProxyInfo)) {
    return NS_ERROR_PROXY_CONNECTION_REFUSED;
  }
  return aStatus;
}

// ---------------------------------------------------------------------------
// A container that is removed
// ---------------------------------------------------------------------------

namespace {

// The ids of the containers that were removed. Written on the main thread by the observer below, read by any thread
// (StealthContextIsClosed). The ids of ContextualIdentityService only grow (++_lastUserContextId), so an id is never taken
// out. Made on the first removal and freed when XPCOM is done shutting down.
StaticMutex sStealthClosedMutex;
nsTHashSet<uint32_t>* sStealthClosed MOZ_GUARDED_BY(sStealthClosedMutex) =
    nullptr;

void StealthMarkContextClosed(uint32_t aUserContextId) {
  MOZ_ASSERT(NS_IsMainThread());
  StaticMutexAutoLock lock(sStealthClosedMutex);
  if (!sStealthClosed) {
    sStealthClosed = new nsTHashSet<uint32_t>();
    RunOnShutdown(
        [] {
          StaticMutexAutoLock lock(sStealthClosedMutex);
          delete sStealthClosed;
          sStealthClosed = nullptr;
        },
        ShutdownPhase::XPCOMShutdownFinal);
  }
  sStealthClosed->Insert(aUserContextId);
}

// The id of the container the event is about: the subject of "contextual-identity-deleted" is a JS object
// {wrappedJSObject: {userContextId, name, icon, color}} (ContextualIdentityService.getIdentityObserverOutput), which XPConnect
// hands to a C++ observer as an nsIXPConnectWrappedJS. Nothing when the subject is not that or holds no whole number from 1 to
// 2^32-1 (the default container is never removed).
Maybe<uint32_t> StealthRemovedContextOf(nsISupports* aSubject) {
  nsCOMPtr<nsIXPConnectWrappedJS> wrapped = do_QueryInterface(aSubject);
  if (!wrapped) {
    return Nothing();
  }
  dom::AutoJSAPI jsapi;
  if (!jsapi.Init(wrapped->GetJSObjectGlobal())) {
    return Nothing();
  }
  JSContext* cx = jsapi.cx();
  JS::Rooted<JSObject*> subject(cx, wrapped->GetJSObject());
  JS::Rooted<JS::Value> holder(cx);
  JS::Rooted<JS::Value> id(cx);
  if (!subject || !JS_GetProperty(cx, subject, "wrappedJSObject", &holder) ||
      !holder.isObject()) {
    jsapi.ClearException();
    return Nothing();
  }
  JS::Rooted<JSObject*> identity(cx, &holder.toObject());
  if (!JS_GetProperty(cx, identity, "userContextId", &id) || !id.isNumber()) {
    jsapi.ClearException();
    return Nothing();
  }
  const double value = id.toNumber();
  if (!(value >= 1) || value > double(UINT32_MAX) || value != std::floor(value)) {
    return Nothing();
  }
  return Some(static_cast<uint32_t>(value));
}

constexpr const char kStealthContainerDeleted[] =
    "contextual-identity-deleted";
constexpr const char kStealthXpcomShutdown[] = "xpcom-shutdown";

// One observer for the process. It marks the containers that are removed, so that the lookup of one is not retried
// (StealthSessionRetryTRR); nothing else is cancelled or closed. Main thread only.
class StealthSessionClosedObserver final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIOBSERVER

  static void Watch();

 private:
  ~StealthSessionClosedObserver() = default;
};

StaticRefPtr<StealthSessionClosedObserver> sStealthClosedObserver;

NS_IMPL_ISUPPORTS(StealthSessionClosedObserver, nsIObserver)

/* static */ void StealthSessionClosedObserver::Watch() {
  if (sStealthClosedObserver || !NS_IsMainThread()) {
    return;
  }
  nsCOMPtr<nsIObserverService> service = services::GetObserverService();
  if (!service) {
    return;
  }
  RefPtr<StealthSessionClosedObserver> observer =
      new StealthSessionClosedObserver();
  if (NS_FAILED(
          service->AddObserver(observer, kStealthContainerDeleted, false))) {
    return;
  }
  if (NS_FAILED(service->AddObserver(observer, kStealthXpcomShutdown, false))) {
    service->RemoveObserver(observer, kStealthContainerDeleted);
    return;
  }
  sStealthClosedObserver = observer;
}

NS_IMETHODIMP StealthSessionClosedObserver::Observe(nsISupports* aSubject,
                                                    const char* aTopic,
                                                    const char16_t*) {
  MOZ_ASSERT(NS_IsMainThread());
  if (!std::strcmp(aTopic, kStealthXpcomShutdown)) {
    RefPtr<StealthSessionClosedObserver> self(this);
    if (nsCOMPtr<nsIObserverService> service = services::GetObserverService()) {
      service->RemoveObserver(this, kStealthContainerDeleted);
      service->RemoveObserver(this, kStealthXpcomShutdown);
    }
    sStealthClosedObserver = nullptr;
    return NS_OK;
  }
  if (std::strcmp(aTopic, kStealthContainerDeleted)) {
    return NS_OK;
  }
  const Maybe<uint32_t> removed = StealthRemovedContextOf(aSubject);
  if (!removed) {
    return NS_OK;
  }
  // The container is marked removed: a retry reads it from now on (StealthSessionRetryTRR). Nothing else is cancelled or
  // closed: no lookup, request, transaction or connection, as in the retail browser when a container is removed.
  StealthMarkContextClosed(*removed);
  return NS_OK;
}

}  // namespace

bool StealthContextIsClosed(uint32_t aUserContextId) {
  if (aUserContextId == 0) {
    return false;
  }
  StaticMutexAutoLock lock(sStealthClosedMutex);
  return sStealthClosed && sStealthClosed->Contains(aUserContextId);
}

void StealthSessionClosedObserve() { StealthSessionClosedObserver::Watch(); }

}  // namespace mozilla::net
