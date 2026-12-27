/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthRequestTRRMode.h"

#include "StealthSessionResolver.h"
#include "mozilla/Assertions.h"
#include "mozilla/Maybe.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/StoragePrincipalHelper.h"
#include "mozilla/net/StealthTRRContext.h"
#include "nsCOMPtr.h"
#include "nsHostRecord.h"
#include "nsIChannel.h"
#include "nsIDNSService.h"
#include "nsIURI.h"
#include "nsString.h"
#ifdef DEBUG
#  include "prthread.h"
#endif

namespace mozilla::net {

// A plain thread-local: a scope is opened and closed on one thread, and a
// thread that opened none reads false.
static thread_local bool sRequestIsTheSessions = false;
#ifdef DEBUG
static thread_local StealthRequestTRRModeScope* sInnermostScope = nullptr;
#endif

bool StealthChannelLookupGoesToSessionDoH(nsIChannel* aChannel) {
  if (!aChannel) {
    return false;
  }
  // The lookup the prefetch of the channel makes (nsHttpChannel::MaybeStartDNSPrefetch): the host of its URI as nsDNSPrefetch takes it,
  // the attributes of the network state of the channel and its request mode.
  nsCOMPtr<nsIURI> uri;
  nsAutoCString host;
  if (NS_FAILED(aChannel->GetURI(getter_AddRefs(uri))) || !uri || NS_FAILED(uri->GetAsciiHost(host))) {
    return false;
  }
  OriginAttributes attributes;
  (void)StoragePrincipalHelper::GetOriginAttributesForNetworkState(aChannel, attributes);
  return StealthLookupGoesToSessionDoH(host, attributes, nsIDNSService::GetFlagsFromTRRMode(aChannel->GetTRRMode()));
}

bool StealthRecordGoesToSessionDoH(nsHostRecord* aRecord) {
  if (!aRecord) {
    return false;
  }
  const Maybe<OriginAttributes> context = StealthTRRContextOfSuffix(aRecord->originSuffix);
  OriginAttributes attributes;
  attributes.mUserContextId = context ? context->mUserContextId : 0;
  return StealthLookupGoesToSessionDoH(aRecord->host, attributes, aRecord->flags);
}

StealthRequestTRRModeScope::StealthRequestTRRModeScope(nsIChannel* aChannel) : mPrevious(sRequestIsTheSessions) {
  Open(StealthChannelLookupGoesToSessionDoH(aChannel));
}

StealthRequestTRRModeScope::StealthRequestTRRModeScope(nsHostRecord* aRecord) : mPrevious(sRequestIsTheSessions) {
  Open(StealthRecordGoesToSessionDoH(aRecord));
}

void StealthRequestTRRModeScope::Open(bool aGoesToSessionDoH) {
  sRequestIsTheSessions = aGoesToSessionDoH;
#ifdef DEBUG
  mThread = PR_GetCurrentThread();
  mPreviousInnermost = sInnermostScope;
  sInnermostScope = this;
#endif
}

StealthRequestTRRModeScope::~StealthRequestTRRModeScope() {
#ifdef DEBUG
  MOZ_ASSERT(mThread == PR_GetCurrentThread(), "a request TRR mode scope closes on the thread that opened it");
  MOZ_ASSERT(sInnermostScope == this, "a request TRR mode scope closes only as the innermost one of its thread");
  sInnermostScope = mPreviousInnermost;
#endif
  sRequestIsTheSessions = mPrevious;
}

bool StealthRequestTRRMode(nsIDNSService::ResolverMode* aMode) {
  if (!sRequestIsTheSessions) {
    return false;
  }
  *aMode = nsIDNSService::MODE_TRRONLY;
  return true;
}

nsIDNSService::ResolverMode StealthRequestResolverMode(nsIDNSService::ResolverMode aGlobal) {
  return sRequestIsTheSessions ? nsIDNSService::MODE_TRRONLY : aGlobal;
}

}  // namespace mozilla::net
