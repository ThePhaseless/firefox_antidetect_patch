/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthTRRContext.h"

#include "TRRLoadInfo.h"
#include "mozilla/net/SocketProcessParent.h"
#include "nsCOMPtr.h"
#include "nsDebug.h"
#include "nsIChannel.h"
#include "nsILoadInfo.h"
#include "nsIPrincipal.h"
#include "nsISocketTransport.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla::net {

// The access `friend struct StealthLoadInfoAccess;` in TRRLoadInfo.h gives: the
// member is read as it is, through a const reference, so no const_cast of ours
// stands in for the missing const of the XPIDL getter.
struct StealthLoadInfoAccess {
  static const OriginAttributes& OriginAttributesOf(const TRRLoadInfo* aFrom) {
    return aFrom->mOriginAttributes;
  }
};

static const uint32_t kStealthDefaultUserContextId = 0;

static Maybe<OriginAttributes> StealthContextOfAttributes(
    const OriginAttributes& aAttrs) {
  if (aAttrs.mUserContextId == kStealthDefaultUserContextId) {
    return Nothing();
  }
  OriginAttributes context;
  context.mUserContextId = aAttrs.mUserContextId;
  return Some(context);
}

Maybe<OriginAttributes> StealthTRRContextOfSuffix(
    const nsACString& aOriginSuffix) {
  OriginAttributes attrs;
  if (!attrs.PopulateFromSuffix(aOriginSuffix)) {
    return Nothing();
  }
  return StealthContextOfAttributes(attrs);
}

Maybe<OriginAttributes> StealthTRRContextOfLoadInfo(nsILoadInfo* aLoadInfo) {
  if (!aLoadInfo) {
    return Nothing();
  }
  OriginAttributes attrs;
  if (NS_FAILED(aLoadInfo->GetOriginAttributes(&attrs))) {
    return Nothing();
  }
  return StealthContextOfAttributes(attrs);
}

Maybe<OriginAttributes> StealthTRRContextOf(nsIChannel* aChannel) {
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  return StealthTRRContextOfLoadInfo(loadInfo);
}

nsresult StealthApplyTRRContext(nsILoadInfo* aLoadInfo,
                                const Maybe<OriginAttributes>& aContext) {
  if (aContext.isNothing()) {
    return NS_OK;
  }
  NS_ENSURE_TRUE(aLoadInfo, NS_ERROR_UNEXPECTED);
  return aLoadInfo->SetOriginAttributes(*aContext);
}

nsresult StealthApplyTRRContextToChannel(
    nsIChannel* aChannel, const Maybe<OriginAttributes>& aContext) {
  if (aContext.isNothing()) {
    return NS_OK;
  }
  NS_ENSURE_TRUE(aChannel, NS_ERROR_UNEXPECTED);
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  return StealthApplyTRRContext(loadInfo, aContext);
}

namespace {

// Main thread only (the header says why). Never freed: it holds nothing between two lookups.
struct TRRLookupContextState {
  Maybe<OriginAttributes> mPending;
  Maybe<OriginAttributes> mActive;
  const void* mParkedOwner = nullptr;
  Maybe<OriginAttributes> mParked;
};

TRRLookupContextState* TRRLookupState() {
  if (!NS_IsMainThread()) {
    return nullptr;
  }
  static TRRLookupContextState* sState = new TRRLookupContextState();
  return sState;
}

}  // namespace

void StealthSetTRRLookupContext(const Maybe<OriginAttributes>& aContext) {
  if (TRRLookupContextState* state = TRRLookupState()) {
    state->mPending = aContext;
  }
}

void StealthSetTRRLookupContext(nsIChannel* aChannel) {
  StealthSetTRRLookupContext(StealthTRRContextOf(aChannel));
}

void StealthEnterTRRLookupContext() {
  if (TRRLookupContextState* state = TRRLookupState()) {
    state->mActive = std::move(state->mPending);
    state->mPending.reset();
  }
}

Maybe<OriginAttributes> StealthActiveTRRLookupContext() {
  TRRLookupContextState* state = TRRLookupState();
  return state ? state->mActive : Maybe<OriginAttributes>();
}

bool StealthApplyTRRLookupContext(nsIChannel* aChannel, nsresult* aRv) {
  nsresult rv = StealthApplyTRRContextToChannel(aChannel,
                                                StealthActiveTRRLookupContext());
  if (NS_FAILED(rv)) {
    *aRv = rv;
    return true;
  }
  return false;
}

void StealthParkTRRLookupContext(const void* aOwner,
                                 const Maybe<OriginAttributes>& aContext) {
  if (TRRLookupContextState* state = TRRLookupState()) {
    state->mParkedOwner = aOwner;
    state->mParked = aContext;
  }
}

void StealthTakeParkedTRRLookupContext(const void* aOwner) {
  if (TRRLookupContextState* state = TRRLookupState()) {
    state->mPending.reset();
    if (state->mParkedOwner == aOwner) {
      state->mPending = std::move(state->mParked);
    }
    state->mParked.reset();
    state->mParkedOwner = nullptr;
  }
}

mozilla::ipc::IPCResult SocketProcessParent::RecvStealthProxyLookupOrigin(
    const Maybe<OriginAttributes>& aOriginAttributes) {
  StealthParkTRRLookupContext(this, aOriginAttributes);
  return IPC_OK();
}

void StealthKeepRequestContext(const OriginAttributes& aPage,
                               OriginAttributes& aRequest) {
  aRequest.mUserContextId = aPage.mUserContextId;
}

OriginAttributes StealthTransportContext(nsISocketTransport* aTransport) {
  return StealthTransportContext(aTransport, OriginAttributes());
}

OriginAttributes StealthTransportContext(nsISocketTransport* aTransport,
                                         const OriginAttributes& aUpstream) {
  OriginAttributes attrs = aUpstream;
  if (aTransport) {
    (void)aTransport->GetOriginAttributes(&attrs);
  }
  return attrs;
}

OriginAttributes StealthTRRConnectionAttributes(
    nsIChannel* aChannel, const OriginAttributes& aUpstream) {
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  return StealthTRRContextOfLoadInfo(loadInfo).valueOr(aUpstream);
}

nsresult StealthTRRProxyFailure(nsresult aProxyStatus) {
  if (aProxyStatus == NS_ERROR_ABORT || aProxyStatus == NS_BINDING_ABORTED) {
    return aProxyStatus;
  }
  return NS_ERROR_PROXY_CONNECTION_REFUSED;
}

bool StealthFailClosedOnProxyFailure(nsresult aProxyStatus,
                                     bool aIsTRRServiceChannel,
                                     bool aCanceled) {
  return NS_FAILED(aProxyStatus) && aIsTRRServiceChannel && !aCanceled;
}

// A plain thread-local: the scope is opened and the lookup callbacks are made
// on the same (main) thread, and a thread that opened none reads 0.
static thread_local uint32_t sStealthLookupContext =
    kStealthDefaultUserContextId;

uint32_t StealthCurrentLookupContext() { return sStealthLookupContext; }

StealthLookupContextScope::StealthLookupContextScope(uint32_t aUserContextId)
    : mPrevious(sStealthLookupContext) {
  sStealthLookupContext = aUserContextId;
}

StealthLookupContextScope::StealthLookupContextScope(nsIPrincipal* aPrincipal)
    : StealthLookupContextScope(
          aPrincipal ? aPrincipal->OriginAttributesRef().mUserContextId
                     : kStealthDefaultUserContextId) {}

StealthLookupContextScope::~StealthLookupContextScope() {
  sStealthLookupContext = mPrevious;
}

nsresult StealthLookupContextOut(uint32_t aContext, uint32_t* aOut) {
  NS_ENSURE_ARG_POINTER(aOut);
  *aOut = aContext;
  return NS_OK;
}

bool StealthTRRSetOriginAttributes(OriginAttributes& aField,
                                   const OriginAttributes& aValue,
                                   nsresult* aRv) {
  aField = aValue;
  *aRv = NS_OK;
  return true;
}

TRRLoadInfo* StealthTRRCloneContext(const TRRLoadInfo* aFrom,
                                    TRRLoadInfo* aClone) {
  (void)aClone->SetOriginAttributes(
      StealthLoadInfoAccess::OriginAttributesOf(aFrom));
  return aClone;
}

}  // namespace mozilla::net
