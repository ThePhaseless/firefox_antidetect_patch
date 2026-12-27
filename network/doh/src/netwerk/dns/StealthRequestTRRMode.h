/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The resolver mode Mozilla reads for a request of the session. Mozilla asks
// the mode in two places (nsDNSService::GetCurrentTrrMode, which the HTTP
// channel reads to decide on the HTTPS RR upgrade, the DNS prefetch and the
// connect, and TRRService::GetRequestTimeout, which the DoH request reads to
// choose its timeout). For a request of the session both must answer what a
// retail Firefox in TRR mode 3 answers, and everywhere else the global mode
// stays as it is.

#ifndef mozilla_net_StealthRequestTRRMode_h
#define mozilla_net_StealthRequestTRRMode_h

#include "mozilla/Attributes.h"
#include "nsIDNSService.h"
#include "nsIRequest.h"
#ifdef DEBUG
#  include "prthread.h"
#endif

class nsHostRecord;
class nsIChannel;

namespace mozilla::net {

/**
 * Why the mode is TRR_ONLY: a browser context that has a proxy lives as a
 * retail Firefox in TRR mode 3 would, with every lookup answered by DoH only,
 * and its lookups are TRR_ONLY by the resolver hook (StealthFlagsFollowSession,
 * StealthSessionResolver.h). The global mode (network.trr.mode) stays 0, so the
 * code of Mozilla that asks the mode would otherwise see a mode 0 browser
 * making TRR_ONLY lookups, a state no retail Firefox is in. The two functions
 * below answer the mode of the request in hand, from the scope below; the
 * branches of Mozilla run unchanged on that answer.
 */

/**
 * Whether the lookup the prefetch of aChannel makes goes to the DoH of the
 * session: the host of its URI as nsDNSPrefetch takes it, the attributes of the
 * network state of the channel and its request mode, given to
 * StealthLookupGoesToSessionDoH (StealthSessionResolver.h), which is the one
 * decision. False for a null channel, one with no URI and one with no host.
 * Main thread (it reads the load info of the channel).
 */
bool StealthChannelLookupGoesToSessionDoH(nsIChannel* aChannel);

/**
 * The same decision for the record of a lookup: its host, the attributes of its
 * origin suffix (the default context, id 0, when the suffix names none, as
 * StealthSessionRetryTRR reads it) and its flags, given to
 * StealthLookupGoesToSessionDoH. False for a null record. Any thread.
 */
bool StealthRecordGoesToSessionDoH(nsHostRecord* aRecord);

/**
 * Makes the request in hand, a channel or a host record, the one whose mode is
 * asked, for the life of the scope. The constructor decides at once, with
 * StealthChannelLookupGoesToSessionDoH or StealthRecordGoesToSessionDoH (so
 * with the decision of StealthLookupGoesToSessionDoH, and no other reading of
 * the pref network.trr.stealth.roads), whether the request is the session's,
 * and keeps the answer in a thread-local flag; the destructor restores the flag
 * it found. Scopes nest: the innermost one decides. The flag belongs to the
 * thread, so the scope opens and closes on one thread; in a debug build a scope
 * that closes on another thread, or that is not the innermost one of its thread
 * when it closes, asserts.
 *
 * The scope is opened only by the hooks of Mozilla's code that carry the marker
 * STEALTH-HOOK(network/doh): the first line of nsHttpChannel::BeginConnect,
 * MaybeStartDNSPrefetch and MaybeUseHTTPSRRForUpgrade (the channel) and of
 * TRR::SendHTTPRequest (the record of the lookup). (A literal nullptr is
 * ambiguous between the two forms: pass a typed pointer.)
 */
class MOZ_RAII StealthRequestTRRModeScope final {
 public:
  explicit StealthRequestTRRModeScope(nsIChannel* aChannel);
  explicit StealthRequestTRRModeScope(nsHostRecord* aRecord);
  ~StealthRequestTRRModeScope();

  StealthRequestTRRModeScope(const StealthRequestTRRModeScope&) = delete;
  StealthRequestTRRModeScope& operator=(const StealthRequestTRRModeScope&) =
      delete;

 private:
  void Open(bool aGoesToSessionDoH);

  bool mPrevious;
#ifdef DEBUG
  PRThread* mThread;
  StealthRequestTRRModeScope* mPreviousInnermost;
#endif
};

/**
 * The hook of nsDNSService::GetCurrentTrrMode: inside a live scope whose
 * request is the session's, writes *aMode = MODE_TRRONLY and returns true (the
 * caller returns at once). Otherwise returns false and leaves *aMode alone, and
 * the code of Mozilla answers the global mode as it does without the hook.
 * Any thread (the scope is read on the thread that opened it).
 */
bool StealthRequestTRRMode(nsIDNSService::ResolverMode* aMode);

/**
 * The hook of TRRService::GetRequestTimeout: MODE_TRRONLY inside a live scope
 * whose request is the session's, aGlobal (the mode of the TRR service)
 * otherwise. Any thread.
 */
nsIDNSService::ResolverMode StealthRequestResolverMode(
    nsIDNSService::ResolverMode aGlobal);

/**
 * The hook of TRRService::IsExcludedFromTRR: whether the hosts file of the
 * machine makes a lookup of a name it lists (aListed) skip DoH. The condition
 * reads the mode of the LOOKUP (aMode), never a pref or the global mode. A
 * lookup that asks for TRR only is the lookup of a road with a proxy
 * (StealthSessionResolver.h): its name goes to the proxy, and the file does not
 * count for it. A context without a proxy, also beside one with a proxy, stays
 * as in retail, and so does a user who sets network.trr.mode 3 with no proxy:
 * their lookups carry no TRR only mode of their own. Pure.
 */
inline bool StealthHostsFileCounts(nsIRequest::TRRMode aMode, bool aListed) {
  return aMode != nsIRequest::TRR_ONLY_MODE && aListed;
}

}  // namespace mozilla::net

#endif  // mozilla_net_StealthRequestTRRMode_h
