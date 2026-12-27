/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthSessionResolver_h
#define mozilla_net_StealthSessionResolver_h

#include "mozilla/DataMutex.h"
#include "mozilla/Maybe.h"
#include "mozilla/RefPtr.h"
#include "nsError.h"
#include "nsIDNSService.h"
#include "nsIRequest.h"
#include "nsITRRSkipReason.h"
#include "nsStringFwd.h"

namespace mozilla {
class OriginAttributes;
}

namespace mozilla::net {

class AddrInfo;
class TRRQuery;

/**
 * A lookup is answered by DoH or by the host's resolver according to the user
 * context it belongs to, never according to the global mode.
 *
 * The global mode (network.trr.mode) stays 0, so a lookup that carries no mode
 * of its own is native. Every lookup enters the host resolver through
 * nsHostResolver::ResolveHost or DetachCallback, the two functions that build
 * the record key from the flags, and there its TRR mode bits are set:
 *  - the context of the lookup has a proxy: TRR_ONLY. The lookup is answered by
 *    DoH only, through the proxy of its context, and when DoH fails it fails
 *    (no fallback to the native resolver);
 *  - the context has none: "TRR disabled", the native resolver, as in retail.
 * Every other flag stays. A context without a proxy is therefore not coupled to
 * the proxied ones, which a global mode of 3 would do.
 *
 * Which contexts have a proxy is the registry of the roads, the transport pref
 * network.trr.stealth.roads (StealthPrefList.yaml, read with StealthRoadFrom),
 * written by Juggler: the entry "*" is the road of the browser as a whole
 * (every context without an entry of its own has it) and the entry of a decimal
 * id is the road of a context that has its own. A context has a proxy when its
 * road has a kind of proxy (http, socks4, socks5), and every context has one
 * when the value is malformed: a malformed value is a fault of the writer, so
 * it never sends a lookup to the host's resolver. The empty value is not
 * malformed: nothing is declared yet, and no context has a proxy. The services
 * that stay on as in retail and ask for "TRR disabled" (connectivity checks,
 * captive portal, OCSP) follow the context of their lookup this way without
 * being edited.
 *
 * Not touched:
 *  - the flag RESOLVE_DISABLE_TRR (a different bit): the main-thread
 *    synchronous resolve and the retries that skip a TRR-only attempt keep
 *    their meaning, and fail closed for a proxied lookup;
 *  - the names the TRR service excludes (network.trr.excluded-domains: the
 *    names of the proxies; and the built-in localhost and local): for them
 *    nsHostResolver::ComputeEffectiveTRRMode turns a TRR_ONLY request into a
 *    native one, as it does for any lookup;
 *  - the host name of the DoH server itself: the DoH request is a "TRR
 *    disabled" request on purpose (resolving the server through DoH would wait
 *    for itself), so that name keeps the flags it asked for.
 */

/**
 * True when the context aUserContextId has a proxy according to aRoads, the
 * value of network.trr.stealth.roads: StealthRoadFrom gives it a road (its own
 * entry, else the entry "*") and that road has a kind of proxy; or the value is
 * malformed, which is a fault of the writer and counts as a proxy for every
 * context, so that no lookup goes to the system resolver and no context is left
 * without its proxy. The empty value, no entry for the context, and an entry
 * with no kind (the direct line) are false. The default context has the id 0.
 * Pure.
 */
bool StealthContextHasProxy(uint32_t aUserContextId, const nsACString& aRoads);

/**
 * The flags a lookup enters the host resolver with, pure: its TRR mode bits
 * are TRR_ONLY when aContextHasProxy and "TRR disabled" otherwise, every other
 * flag stays. When aHostIsTRRServer says the name is the DoH server's own, the
 * flags are returned as they are.
 */
nsIDNSService::DNSFlags StealthResolverFlags(nsIDNSService::DNSFlags aFlags,
                                             bool aContextHasProxy,
                                             bool aHostIsTRRServer);

/**
 * The hook of nsHostResolver::ResolveHost and DetachCallback, the first thing
 * both do with their flags: reads the pref, asks the TRR service for its server
 * (when there is one) and returns the flags to resolve with. aAttrs are the
 * attributes of the lookup, which carry its user context. The session sets the
 * request mode only and never narrows the family of a lookup, which asks for the
 * one its caller gave, as the retail does; whether the exit of the context has
 * IPv6, or IPv4, orders only the finished record (StealthSessionOrderOfTheExit).
 * Any thread.
 */
nsIDNSService::DNSFlags StealthFlagsFollowSession(
    const nsACString& aHost, const OriginAttributes& aAttrs,
    nsIDNSService::DNSFlags aFlags);

/**
 * Whether the host resolver sends this lookup to the DoH of the session: true
 * if and only if the hook (StealthFlagsFollowSession) sets the request mode
 * TRR_ONLY on it as the session's own decision. That holds when there is a TRR
 * service in the process, the user context of aAttrs has a proxy in the
 * registry network.trr.stealth.roads (StealthContextHasProxy), and the name is
 * not the DoH server's own asked for with "TRR disabled" (aFlags are the flags
 * of the lookup). The hook and this function take the decision from one
 * internal function, so there is one reading of the registry. For the code that
 * has to choose a strategy for a lookup before it enters the resolver. Any
 * thread.
 */
bool StealthLookupGoesToSessionDoH(const nsACString& aHost,
                                   const OriginAttributes& aAttrs,
                                   nsIDNSService::DNSFlags aFlags);

/**
 * The context of a lookup of the session: its id when the lookup is the
 * session's, Nothing otherwise. A lookup is the session's when its effective
 * mode is TRR_ONLY (aMode), it asks for no TRR server of its own (aTrrServer
 * is empty) and its context has a proxy according to the pref
 * network.trr.stealth.roads (StealthContextHasProxy). The context comes from
 * the origin suffix of the record as StealthTRRContextOfSuffix reads it (the
 * default context has the id 0). Any thread.
 */
Maybe<uint32_t> StealthSessionContextOfLookup(nsIRequest::TRRMode aMode,
                                              const nsACString& aTrrServer,
                                              const nsACString& aOriginSuffix);

/**
 * The hook of nsHostResolver::CompleteLookupLocked, on the line after
 * `RefPtr<AddrInfo> newRRSet(aNewRRSet);`: where the complete answer of a
 * lookup enters the resolver. TRRQuery has already merged it (merge_rrset, the
 * IPv6 addresses first), and Mozilla has not yet compared it with the record
 * (different_rrset), stored it or ordered it by network.dns.preferIPv6. A lookup
 * of the session whose exit has no IPv6 ends with the IPv4 addresses first,
 * each family in the order it had. The retail on a network with no IPv6
 * receives the answer of the resolver of the OS with the IPv4 addresses first
 * (RFC 6724, with AI_ADDRCONFIG as GetAddrInfo asks for it), while the DoH of
 * the session merges its A and AAAA answers with the IPv6 addresses first.
 * Every consumer of the record reads the order from here: the UDP socket of
 * HTTP/3 (HttpConnectionUDP::Init takes the first address), the TCP connect
 * and the CONNECT through a proxy. aInfo is the answer as it came.
 * A lookup that is not the session's, an exit with both families, an answer of fewer
 * than two addresses or one already in that order is returned as it is, the
 * same AddrInfo (nullptr for nullptr). When the order changes, the result is a
 * new AddrInfo with the addresses in the new order, as the resolver does for
 * network.dns.preferIPv6, and aInfo is left as it was. Mozilla increments the
 * generation of the record when it stores the new answer. Any thread.
 */
already_AddRefed<AddrInfo> StealthSessionOrderOfTheExit(
    nsIRequest::TRRMode aMode, const nsACString& aTrrServer,
    const nsACString& aOriginSuffix, AddrInfo* aInfo);

/**
 * Whether the host resolver tries once more a lookup of a context with a proxy
 * whose DoH request failed to connect, pure. Its answer is true when ALL of
 * these hold:
 *  - the lookup is the session's: its effective mode is TRR_ONLY (aMode), it
 *    asks for no TRR server of its own (aTrrServerEmpty) and its context has a
 *    proxy (aContextHasProxy);
 *  - it is the first attempt (aTrrAttempts is 1): one retry, never a second;
 *  - the lookup failed (NS_FAILED(aFirstAttemptStatus)) and its status is not
 *    NS_ERROR_DEFINITIVE_UNKNOWN_HOST, which TRRQuery gives to a name the
 *    server answered for;
 *  - the channel of the last request that completed (aChannelStatus) is none
 *    of the proxy authentication errors (NS_ERROR_PROXY_UNAUTHORIZED,
 *    NS_ERROR_PROXY_AUTHENTICATION_FAILED): those are
 *    StealthSessionRetriesAfterProxyAuth's;
 *  - the reason that decides the lookup is a connection failure. TRRQuery
 *    decides by the family of the lookup with the reason of each type it asked
 *    for: PR_AF_INET reads the reason of the A request (aAReason), PR_AF_INET6
 *    the one of the AAAA request (aAAAAReason), PR_AF_UNSPEC either of the two,
 *    and any other family decides nothing. A reason is a connection failure
 *    when IsConnectionFailedTRRSkipReason says so, except TRR_TIMEOUT and
 *    TRR_NET_TIMEOUT (the time ran out) and TRR_SERVER_RESPONSE_ERR (the server
 *    answered). A cancellation is TRR_REQ_CANCELLED, which is none of them.
 * The reasons are per type, so the AAAA request that TRRQuery sends after a
 * failed A request, and that closes last with a channel in order, does not
 * hide the failure of the A request.
 */
bool StealthSessionShouldRetryTRR(nsIRequest::TRRMode aMode,
                                  bool aTrrServerEmpty, bool aContextHasProxy,
                                  int32_t aTrrAttempts,
                                  nsresult aFirstAttemptStatus,
                                  nsresult aChannelStatus, uint16_t aAf,
                                  TRRSkippedReason aAReason,
                                  TRRSkippedReason aAAAAReason);

/**
 * The reasons a TRRQuery keeps for its two types: the A request in aAReason
 * and the AAAA request in aAAAAReason, both TRR_UNSET when the record has no
 * TRRQuery (nullptr) or the request was not made. Locks the DataMutex of the
 * record and releases it before returning.
 * The two members are read without the TRRQuery's own lock (mTrrLock). The
 * caller is the hook in the host resolver, which runs inside the last
 * TRRQuery::CompleteLookup, after the count of outstanding requests reached 0:
 * every write of the two members has happened, and no other request of the
 * query is left to write them. Mozilla reads them the same way in
 * TRRQuery::CompleteLookup.
 */
void StealthTRRQueryReasons(DataMutex<RefPtr<TRRQuery>>& aQuery,
                            TRRSkippedReason* aAReason,
                            TRRSkippedReason* aAAAAReason);

/**
 * The rule of nsHostResolver::MaybeRetryTRRLookup: the fields of the record of
 * the lookup (its effective mode, its TRR server, its origin suffix, its
 * attempts, its family, its TRRQuery) and the two values the resolver was given
 * about the attempt (the status of the lookup and the status of the channel of
 * the last request), in the order of MaybeRetryTRRLookup.
 * The context comes from the origin suffix as StealthTRRContextOfSuffix reads it
 * (the default context has the id 0), the registry of the roads from the pref
 * network.trr.stealth.roads as the resolver reads it, and the reasons from
 * StealthTRRQueryReasons. Makes no call outside the process. Takes the lock of
 * the record's TRRQuery and releases it before returning, in the order of
 * DoRetryTRR right after the hook: the resolver's queue lock, then the record's
 * TRRQuery lock. Any thread.
 *
 * A lookup of a container that was removed (StealthContextIsClosed) is never
 * retried: the retry would send a DoH request for a container that is gone.
 */
bool StealthSessionRetryTRR(nsIRequest::TRRMode aMode,
                            const nsACString& aTrrServer,
                            const nsACString& aOriginSuffix,
                            int32_t aTrrAttempts, uint16_t aAf,
                            DataMutex<RefPtr<TRRQuery>>& aQuery,
                            nsresult aFirstAttemptStatus,
                            nsresult aChannelStatus);

/**
 * What a 407 does to a lookup of the session. Nothing when aChannelStatus is
 * not a proxy authentication error or the lookup is not the session's; else
 * Some(true) for one new attempt, on the same thread, and Some(false) when the
 * lookup is over: it had that attempt, its container was removed or it did not
 * fail. Mozilla's branch is not reached: its retry has no limit and it moves
 * the lookups of the whole browser to the main thread for good. Any thread.
 */
Maybe<bool> StealthSessionRetriesAfterProxyAuth(
    nsIRequest::TRRMode aMode, const nsACString& aTrrServer,
    const nsACString& aOriginSuffix, int32_t aTrrAttempts,
    nsresult aFirstAttemptStatus, nsresult aChannelStatus);

/**
 * The hook of nsHostResolver::MaybeRetryTRRLookup: the answer of
 * StealthSessionRetriesAfterProxyAuth when it has one, else the rule above.
 * Some(false) ends the lookup, Some(true or false) is the result of the new
 * attempt (aResolver->*aRetry)(aRecord), Nothing leaves it to Mozilla's code.
 * aRetry is &nsHostResolver::DoRetryTRR, which is private: the resolver names it
 * in the hook, and the caller holds the queue lock it requires.
 */
template <class Resolver, class Record>
Maybe<bool> StealthSessionRetryTRR(
    nsIRequest::TRRMode aMode, const nsACString& aTrrServer,
    const nsACString& aOriginSuffix, int32_t aTrrAttempts, uint16_t aAf,
    DataMutex<RefPtr<TRRQuery>>& aQuery, nsresult aFirstAttemptStatus,
    nsresult aChannelStatus, Resolver* aResolver,
    bool (Resolver::*aRetry)(Record*), Record* aRecord) {
  if (const Maybe<bool> again = StealthSessionRetriesAfterProxyAuth(
          aMode, aTrrServer, aOriginSuffix, aTrrAttempts, aFirstAttemptStatus,
          aChannelStatus)) {
    return Some(*again && (aResolver->*aRetry)(aRecord));
  }
  if (StealthSessionRetryTRR(aMode, aTrrServer, aOriginSuffix, aTrrAttempts,
                             aAf, aQuery, aFirstAttemptStatus,
                             aChannelStatus)) {
    return Some((aResolver->*aRetry)(aRecord));
  }
  return Nothing();
}

/**
 * The hook of nsHostResolver::Init, its first statement: the observer of the
 * containers that are removed is made and registered, the first time, for
 * "contextual-identity-deleted" (the event ContextualIdentityService emits when
 * Juggler removes a container: its subject is {wrappedJSObject:
 * {userContextId, ...}}) and for "xpcom-shutdown".
 *
 * On the event for a container A (userContextId other than 0; the ids of
 * ContextualIdentityService only grow, an id never comes back), on the main
 * thread, A is marked removed (StealthContextIsClosed says true from then on,
 * on every thread), so the lookup of A that fails is not retried
 * (StealthSessionRetryTRR): that is what ends the retry without end of a DoH
 * server that holds its queries.
 * Nothing else is cancelled or closed, as in the retail browser when a
 * container is removed (it closes no connection): a lookup, a DoH request, a
 * proxy answer, a transaction or a connection goes to its end once, the
 * keepalive requests of pagehide included, even when they start after the
 * event, and the idle connections expire as they do there. Nothing is timed:
 * the end of A is the event. Main thread.
 */
void StealthSessionClosedObserve();

/**
 * The DoH of the road of a context did not answer a lookup: Juggler is told,
 * and confirms the road again. Any thread.
 */
void TellTheDoHFailed(uint32_t aContextId);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthSessionResolver_h
