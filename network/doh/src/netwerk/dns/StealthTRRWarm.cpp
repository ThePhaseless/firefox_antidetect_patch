/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthTRRWarm.h"

#include "DNSUtils.h"
#include "StealthSessionResolver.h"
#include "StealthTRRRequest.h"
#include "TRR.h"
#include "TRRService.h"
#include "SpeculativeTransaction.h"
#include "TRRServiceChannel.h"
#include "mozilla/Atomics.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsCOMPtr.h"
#include "nsHttp.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpHandler.h"
#include "nsIChannel.h"
#include "nsIDNSService.h"
#include "nsIHttpChannel.h"
#include "nsIHttpChannelInternal.h"
#include "nsIInputStream.h"
#include "nsIInterfaceRequestor.h"
#include "nsIPropertyBag2.h"
#include "nsIRequest.h"
#include "nsISpeculativeConnect.h"
#include "nsIStreamListener.h"
#include "nsIEventTarget.h"
#include "nsIURI.h"
#include "nsIWritablePropertyBag2.h"
#include "nsHostResolver.h"
#include "nsNetUtil.h"
#include "nsQueryObject.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "nsXULAppAPI.h"
#include "prnetdb.h"

namespace mozilla::net {

already_AddRefed<nsIEventTarget> StealthTRRWarmAccess::LookupTarget(TRRService* aService) { return aService->MainThreadOrTRRTarget(); }

nsresult StealthTRRWarmAccess::CreateDoHChannel(nsIURI* aUri, nsIChannel** aResult) { return DNSUtils::CreateChannelHelper(aUri, aResult); }
void StealthTRRWarmAccess::AddHostsName(TRRService* aService, const nsACString& aName) { aService->AddEtcHosts({nsCString(aName)}); }

namespace {

// The mark of the channel that only warms the connection: a property of the channel (nsIWritablePropertyBag2 of HttpBaseChannel), no
// flag and no bit of Mozilla's numbered spaces. The gtest of the guard (TestStealthTRRWarm.cpp) writes the same name.
constexpr nsLiteralString kStealthTRRWarmOnly = u"trr.warm-connection-only"_ns;

// The listener of the channel that warms: nothing is asked of the server, so there is nothing to hear.
class StealthTRRWarmListener final : public nsIStreamListener {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

 private:
  ~StealthTRRWarmListener() = default;
};

NS_IMPL_ISUPPORTS(StealthTRRWarmListener, nsIStreamListener, nsIRequestObserver)

NS_IMETHODIMP StealthTRRWarmListener::OnStartRequest(nsIRequest*) { return NS_OK; }

NS_IMETHODIMP StealthTRRWarmListener::OnDataAvailable(nsIRequest*, nsIInputStream*, uint64_t, uint32_t) { return NS_OK; }

NS_IMETHODIMP StealthTRRWarmListener::OnStopRequest(nsIRequest*, nsresult) { return NS_OK; }

// What the speculative connection of the warm is given as its callbacks: the limits it has with none (the ones of the handler), and
// the leave to connect to an address of the user's own network. The ban on those addresses (Bug 853423) keeps a page from making the
// browser reach into the network of the user; this connection is made by no page, it is the one the first lookup of the context makes
// (which no ban stops), so a proxy on a loopback or private address, or a DoH server given as such an address by the pref of its
// bootstrap, is connected as the lookup connects them.
class StealthTRRWarmOverride final : public nsIInterfaceRequestor, public nsISpeculativeConnectionOverrider {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIINTERFACEREQUESTOR
  NS_DECL_NSISPECULATIVECONNECTIONOVERRIDER

 private:
  ~StealthTRRWarmOverride() = default;
};

NS_IMPL_ADDREF(StealthTRRWarmOverride)
NS_IMPL_RELEASE(StealthTRRWarmOverride)
NS_INTERFACE_MAP_BEGIN(StealthTRRWarmOverride)
  NS_INTERFACE_MAP_ENTRY(nsIInterfaceRequestor)
  NS_INTERFACE_MAP_ENTRY(nsISpeculativeConnectionOverrider)
  NS_INTERFACE_MAP_ENTRY_AMBIGUOUS(nsISupports, nsIInterfaceRequestor)
NS_INTERFACE_MAP_END

NS_IMETHODIMP StealthTRRWarmOverride::GetInterface(const nsIID& aIid, void** aResult) {
  if (NS_SUCCEEDED(QueryInterface(aIid, aResult)) && *aResult) {
    return NS_OK;
  }
  return NS_ERROR_NO_INTERFACE;
}

NS_IMETHODIMP StealthTRRWarmOverride::GetParallelSpeculativeConnectLimit(uint32_t* aLimit) {
  *aLimit = gHttpHandler ? gHttpHandler->ParallelSpeculativeConnectLimit() : 0;
  return NS_OK;
}

NS_IMETHODIMP StealthTRRWarmOverride::GetIgnoreIdle(bool* aIgnoreIdle) {
  *aIgnoreIdle = false;
  return NS_OK;
}

NS_IMETHODIMP StealthTRRWarmOverride::GetAllow1918(bool* aAllow) {
  *aAllow = true;
  return NS_OK;
}

// 6d0c1b64-3f2e-4a4f-9b47-5e2c8f0a7d13
#define STEALTHTRRWARMTRANSACTION_IID \
  {0x6d0c1b64, 0x3f2e, 0x4a4f, {0x9b, 0x47, 0x5e, 0x2c, 0x8f, 0x0a, 0x7d, 0x13}}

// The speculative transaction of the warm: the mark the guard of the connection manager reads (StealthTRRWarmIsSpeculation). It is a plain
// SpeculativeTransaction that only has an IID of its own, as StealthTunnelSpeculation has (netwerk/protocol/http/StealthTunnelSpeculation.h), so
// the guard asks the transaction, on the socket thread, for its own type (do_QueryObject) and never asks the callbacks of a transaction, which may
// be Mozilla's and may hold objects of the main thread.
class StealthTRRWarmTransaction final : public SpeculativeTransaction {
 public:
  NS_DECL_ISUPPORTS_INHERITED
  NS_INLINE_DECL_STATIC_IID(STEALTHTRRWARMTRANSACTION_IID)

  StealthTRRWarmTransaction(nsHttpConnectionInfo* aConnInfo, nsIInterfaceRequestor* aCallbacks, uint32_t aCaps)
      : SpeculativeTransaction(aConnInfo, aCallbacks, aCaps) {}

 private:
  ~StealthTRRWarmTransaction() override = default;
};

NS_IMPL_ADDREF_INHERITED(StealthTRRWarmTransaction, NullHttpTransaction)
NS_IMPL_RELEASE_INHERITED(StealthTRRWarmTransaction, NullHttpTransaction)

NS_INTERFACE_MAP_BEGIN(StealthTRRWarmTransaction)
  NS_INTERFACE_MAP_ENTRY_CONCRETE(StealthTRRWarmTransaction)
NS_INTERFACE_MAP_END_INHERITING(NullHttpTransaction)

// What TRR::SendHTTPRequest gives the channel of a lookup, and only what the connection of that channel depends on (TRR.cpp:310-353):
//  - the context of the lookup in the load info of the channel (the hook StealthTRRApplyContext, called with the suffix of the lookup):
//    the proxy filter answers by it, and the attributes of the connection info are those of the load info;
//  - the load flag LOAD_ANONYMOUS, which makes the connection anonymous. The other load flags of the request (no cache, no URL
//    classifier) do not enter the connection info, and nothing between the opening of a service channel and its connection reads them;
//  - the request mode "TRR disabled", which is part of the key of the connection ([TRR:1]) and gives the name of the server the flags
//    that keep its own lookup from waiting for itself;
//  - the flag of the channel of the TRR service, which the proxy filter reads to give the DoH server the proxy info of the DoH server
//    and the connection info reads for the same.
// There is no SetConnectionInfo: for a context that is not the default one the connection info of the service is never used
// (StealthTRRConnInfoUsable), and the channel makes its own, as the channel of the lookup does.
void StealthWarmOnTheTRRThread(const nsCString& aUri, const nsCString& aOriginSuffix) {
  nsCOMPtr<nsIURI> uri;
  if (NS_FAILED(NS_NewURI(getter_AddRefs(uri), aUri))) {
    return;
  }
  nsCOMPtr<nsIChannel> channel;
  if (NS_FAILED(StealthTRRWarmAccess::CreateDoHChannel(uri, getter_AddRefs(channel))) || !channel) {
    return;
  }
  // Only the channel of the TRR thread carries the guard that turns it into a warm: any other class is not opened, it would send a
  // request.
  RefPtr<TRRServiceChannel> serviceChannel = do_QueryObject(channel);
  nsCOMPtr<nsIHttpChannel> httpChannel = do_QueryInterface(channel);
  nsCOMPtr<nsIHttpChannelInternal> internalChannel = do_QueryInterface(channel);
  nsCOMPtr<nsIWritablePropertyBag2> bag = do_QueryInterface(channel);
  if (!serviceChannel || !httpChannel || !internalChannel || !bag) {
    return;
  }
  nsresult rv = NS_OK;
  if (StealthTRRApplyContext(aOriginSuffix, channel, &rv)) {
    return;
  }
  if (NS_FAILED(channel->SetLoadFlags(nsIRequest::LOAD_ANONYMOUS)) || NS_FAILED(httpChannel->SetTRRMode(nsIRequest::TRR_DISABLED_MODE)) ||
      NS_FAILED(internalChannel->SetIsTRRServiceChannel(true)) || NS_FAILED(bag->SetPropertyAsBool(kStealthTRRWarmOnly, true))) {
    return;
  }
  RefPtr<StealthTRRWarmListener> listener = new StealthTRRWarmListener();
  (void)channel->AsyncOpen(listener);
}

}  // namespace

void StealthWarmTheDoHOfAContext(uint32_t aUserContextId) {
  MOZ_ASSERT(NS_IsMainThread());
  if (aUserContextId == 0 || !XRE_IsParentProcess()) {
    return;
  }
  TRRService* service = TRRService::Get();
  if (!service || StaticPrefs::network_trr_use_ohttp()) {
    return;
  }
  // The decision of the resolver for the lookup of a name of a page of this context (no flag of its own, so the name is not read).
  OriginAttributes attributes;
  attributes.mUserContextId = aUserContextId;
  if (!StealthLookupGoesToSessionDoH(""_ns, attributes, nsIDNSService::RESOLVE_DEFAULT_FLAGS)) {
    return;
  }
  nsAutoCString uri;
  service->GetURI(uri);
  nsCOMPtr<nsIEventTarget> target = StealthTRRWarmAccess::LookupTarget(service);
  // The lookups run on the main thread (the service has no thread, or has given it up): CreateChannelHelper would make an nsHttpChannel
  // there, with no guard, and opening it would send a request. Nothing is warmed.
  if (uri.IsEmpty() || !target || target->IsOnCurrentThread()) {
    return;
  }
  // The TLS of the connection needs the security service. The connection manager initialises it when a speculative connection is asked
  // on the main thread (nsHttpConnectionMgr::SpeculativeConnect); the guard asks from the thread of the lookups, so it is done here.
  net_EnsurePSMInit();

  nsAutoCString suffix;
  attributes.CreateSuffix(suffix);
  nsCString serverUri(uri);
  nsCString originSuffix(suffix);
  (void)target->Dispatch(NS_NewRunnableFunction("StealthWarmTheDoHOfAContext",
                                                [serverUri, originSuffix]() { StealthWarmOnTheTRRThread(serverUri, originSuffix); }),
                         NS_DISPATCH_NORMAL);
}

// Whether the DoH server answered. The request of Mozilla gives the reason only when it decoded a body (TRR::On200Response, then
// TRR::HandleDecodeError): the HTTP answer was a 200 with a DNS message that parsed to its last byte, and the reason is the rcode of that
// message: NXDOMAIN (3), another rcode (SERVFAIL, REFUSED), or an answer with nothing in it. The server answered, and what it said about the name
// is not what the confirmation asks (Mozilla's own confirmation reads any rcode but 0 as a failure of the NS name, and a lab or a resolver that
// has no zone for the name of the confirmation answers NXDOMAIN to it). Every other failure is a DoH that did not answer: no connection, a broken
// handshake, the time, an HTTP status that is not 200, a body that does not parse (TRR_DECODE_FAILED).
static bool StealthTheDoHAnswered(TRRSkippedReason aReason) {
  return aReason == TRRSkippedReason::TRR_NXDOMAIN || aReason == TRRSkippedReason::TRR_RCODE_FAIL ||
         aReason == TRRSkippedReason::TRR_NO_ANSWERS;
}

StealthConfirmationStep StealthConfirmationStepAfter(nsresult aStatus, nsresult aChannelStatus, TRRSkippedReason aReason,
                                                     uint32_t aUserContextId, uint32_t aAttempt) {
  if (NS_SUCCEEDED(aStatus) || StealthTheDoHAnswered(aReason)) {
    return StealthConfirmationStep::kConfirmed;
  }
  // The one new attempt is the rule of every lookup of the session (StealthSessionRetryTRR): the lookup is the session's (TRR-only, no server
  // of its own, a context that has a proxy: all three are what the confirmation is), the first attempt failed to connect or to shake hands and
  // the time did not run out. The A family is the one whose reason is read; the NS request has one reason only.
  if (aAttempt == 1 && !StealthContextIsClosed(aUserContextId) &&
      StealthSessionShouldRetryTRR(nsIRequest::TRR_ONLY_MODE, true, true, int32_t(aAttempt), aStatus, aChannelStatus, PR_AF_INET, aReason,
                                   TRRSkippedReason::TRR_UNSET)) {
    return StealthConfirmationStep::kTryAgain;
  }
  return StealthConfirmationStep::kNotConfirmed;
}

namespace {

// The confirmation as a resolver of Mozilla's TRR request: the request for the NS name has no host record, so it reports to the resolver it was
// given (TRR::ReturnData and TRR::FailData, with a null record), which here is this object and never the host resolver of the browser: no
// record of the cache of hosts is made, found or filled, and the blocklist of the service is not asked. Its completion runs on the thread of
// the request, so the object is thread-safe; the answer is given to the caller on the main thread.
class StealthDoHConfirmation final : public AHostResolver {
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(StealthDoHConfirmation, override)

 public:
  StealthDoHConfirmation(uint32_t aUserContextId, const nsACString& aOriginSuffix, const nsACString& aConfirmationNS,
                         uint32_t aTimeoutMs, nsIEventTarget* aTarget, std::function<void(bool)>&& aDone)
      : mUserContextId(aUserContextId),
        mOriginSuffix(aOriginSuffix),
        mConfirmationNS(aConfirmationNS),
        mTimeoutMs(aTimeoutMs),
        mTarget(aTarget),
        mDone(std::move(aDone)) {}

  // The request of attempt aAttempt, given to the thread of the lookups. The timeout is the one of the request (TRR::SendHTTPRequest takes
  // it from the request when it has one, and asks the service for none), the purpose the one of Mozilla's confirmation, the connection the
  // one every lookup of the context uses (no fresh connection: the first attempt claims the one the warm opened, and the second the one the
  // proxy or the server left).
  nsresult StartAttempt(uint32_t aAttempt) {
    mAttempt = aAttempt;
    nsAutoCString host(mConfirmationNS);
    RefPtr<TRR> request = new TRR(this, host, TRRTYPE_NS, mOriginSuffix, false, false, mTarget.get());
    request->SetTimeout(mTimeoutMs);
    request->SetPurpose(TRR::Confirmation);
    return mTarget->Dispatch(request.forget());
  }

  // The answer for the caller, once, on the main thread.
  void Deliver(bool aConfirmed) {
    RefPtr<StealthDoHConfirmation> self(this);
    (void)NS_DispatchToMainThread(NS_NewRunnableFunction("StealthDoHConfirmation::Deliver", [self, aConfirmed]() {
      std::function<void(bool)> done = std::move(self->mDone);
      self->mDone = nullptr;
      if (done) {
        done(aConfirmed);
      }
    }));
  }

  LookupStatus CompleteLookup(nsHostRecord*, nsresult aStatus, AddrInfo*, bool, const nsACString&, TRRSkippedReason aReason,
                              TRR* aRequest) override {
    const nsresult channelStatus = aRequest ? aRequest->ChannelStatus() : NS_OK;
    const uint32_t attempt = mAttempt;
    switch (StealthConfirmationStepAfter(aStatus, channelStatus, aReason, mUserContextId, attempt)) {
      case StealthConfirmationStep::kConfirmed:
        Deliver(true);
        break;
      case StealthConfirmationStep::kTryAgain:
        if (NS_FAILED(StartAttempt(attempt + 1))) {
          Deliver(false);
        }
        break;
      case StealthConfirmationStep::kNotConfirmed:
        Deliver(false);
        break;
    }
    return LOOKUP_OK;
  }

  // The request is of type NS: the one that asks for a type with a result of its own is not made.
  LookupStatus CompleteLookupByType(nsHostRecord*, nsresult, TypeRecordResultType&, TRRSkippedReason, uint32_t, bool) override {
    return LOOKUP_OK;
  }

 private:
  // A request that was dropped before it reported (the thread of the lookups was shut down with it queued) leaves the caller with no answer:
  // nothing is known of the server, so it is given the one that changes nothing.
  ~StealthDoHConfirmation() {
    if (mDone) {
      std::function<void(bool)> done = std::move(mDone);
      (void)NS_DispatchToMainThread(NS_NewRunnableFunction("StealthDoHConfirmation::Dropped", [done]() { done(true); }));
    }
  }

  const uint32_t mUserContextId;
  const nsCString mOriginSuffix;
  const nsCString mConfirmationNS;
  const uint32_t mTimeoutMs;
  nsCOMPtr<nsIEventTarget> mTarget;
  Atomic<uint32_t> mAttempt{0};
  // Set on the main thread, given back on the main thread.
  std::function<void(bool)> mDone;
};

}  // namespace

void StealthRunTheDoHConfirmation(uint32_t aUserContextId, nsIEventTarget* aTarget, uint32_t aTimeoutMs,
                                  const nsACString& aConfirmationNS, std::function<void(bool)>&& aDone) {
  MOZ_ASSERT(NS_IsMainThread());
  TRRService* service = TRRService::Get();
  if (!service || aConfirmationNS.IsEmpty()) {
    aDone(true);
    return;
  }
  nsCOMPtr<nsIEventTarget> target(aTarget);
  if (!target) {
    target = StealthTRRWarmAccess::LookupTarget(service);
  }
  if (!target) {
    target = GetMainThreadSerialEventTarget();
  }
  OriginAttributes attributes;
  attributes.mUserContextId = aUserContextId;
  nsAutoCString suffix;
  attributes.CreateSuffix(suffix);
  RefPtr<StealthDoHConfirmation> confirmation =
      new StealthDoHConfirmation(aUserContextId, suffix, aConfirmationNS, aTimeoutMs, target, std::move(aDone));
  if (NS_FAILED(confirmation->StartAttempt(1))) {
    // No request left: nothing is known of the server.
    confirmation->Deliver(true);
  }
}

void StealthConfirmTheDoHOfAContext(uint32_t aUserContextId, std::function<void(bool)>&& aDone) {
  MOZ_ASSERT(NS_IsMainThread());
  // The cases Mozilla has nothing to confirm in, as the warm has nothing to open: the answer is the one that changes nothing.
  TRRService* service = TRRService::Get();
  if (!XRE_IsParentProcess() || !service || StaticPrefs::network_trr_use_ohttp()) {
    aDone(true);
    return;
  }
  // Mozilla confirms with no name to confirm for "skip" (TRRService::ConfirmationContext, resetConfirmation).
  nsAutoCString confirmationNS;
  if (NS_FAILED(Preferences::GetCString("network.trr.confirmationNS", confirmationNS)) || confirmationNS.IsEmpty() ||
      confirmationNS.EqualsLiteral("skip")) {
    aDone(true);
    return;
  }
  // The decision of the resolver for the lookup of a name of a page of this context: only a context whose road has a proxy confirms.
  OriginAttributes attributes;
  attributes.mUserContextId = aUserContextId;
  if (!StealthLookupGoesToSessionDoH(""_ns, attributes, nsIDNSService::RESOLVE_DEFAULT_FLAGS)) {
    aDone(true);
    return;
  }
  nsAutoCString uri;
  service->GetURI(uri);
  nsCOMPtr<nsIEventTarget> target = StealthTRRWarmAccess::LookupTarget(service);
  // The lookups run on the main thread (the service has no thread, or has given it up): the warm is not made there either.
  if (uri.IsEmpty() || !target || target->IsOnCurrentThread()) {
    aDone(true);
    return;
  }
  // The TLS of the connection needs the security service, as for the warm: the connection manager initialises it for a speculative connection
  // asked on the main thread, and the request goes to the thread of the lookups.
  net_EnsurePSMInit();
  StealthRunTheDoHConfirmation(aUserContextId, target, StaticPrefs::network_trr_confirmation_timeout_ms(), confirmationNS,
                               std::move(aDone));
}

bool StealthTRRWarmConnect(nsIChannel* aChannel, nsHttpConnectionInfo* aConnInfo, uint32_t aCaps) {
  nsCOMPtr<nsIPropertyBag2> bag = do_QueryInterface(aChannel);
  bool marked = false;
  if (!bag || NS_FAILED(bag->HasKey(kStealthTRRWarmOnly, &marked)) || !marked) {
    return false;
  }
  // The speculative connection of the connection info the channel has finished and the caps it has: the manager gives it, through the
  // guard of DoSpeculativeConnectionInternal (StealthConnectSpeculationPending), the CONNECT of the tunnel of an HTTP or HTTPS proxy, and
  // makes the socket of a SOCKS proxy and drives its TLS, as for the connection of a page. The caps carry the request mode of the
  // channel, which the lookup of the proxy and of the server in the socket follow.
  // The transaction is made here, marked, and not by the manager: the guard knows the warm by the type of its transaction. Given a
  // transaction, the manager does not make its own, but gives it the same limits (nsHttpConnectionMgr::SpeculativeConnect, :575-580); the
  // caps it adds to the one it makes (:567-568) are added here, the ones it would have given.
  if (aConnInfo && gHttpHandler && gHttpHandler->Active()) {
    // The one object is the callbacks of the transaction and the overrider the manager reads the limits from; it is thread-safe, so it is
    // released on whichever thread lets go of the transaction, with no aggregation to move its release.
    RefPtr<StealthTRRWarmOverride> callbacks = new StealthTRRWarmOverride();
    uint32_t caps = aCaps | (aConnInfo->GetAnonymous() ? NS_HTTP_LOAD_ANONYMOUS : 0) | NS_HTTP_ERROR_SOFTLY;
    RefPtr<StealthTRRWarmTransaction> transaction = new StealthTRRWarmTransaction(aConnInfo, callbacks, caps);
    (void)gHttpHandler->SpeculativeConnect(aConnInfo, callbacks, aCaps, transaction);
  }
  return true;
}

bool StealthTRRWarmIsSpeculation(SpeculativeTransaction* aTransaction) {
  // The type of the transaction, nothing of its callbacks: they are Mozilla's for any other speculative connection, and asking them for an
  // interface touches what they hold, which may belong to the main thread. Any thread; no reference is kept.
  RefPtr<StealthTRRWarmTransaction> warm = do_QueryObject(aTransaction);
  return !!warm;
}

}  // namespace mozilla::net
