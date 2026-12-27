/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthTRRContext_h
#define mozilla_net_StealthTRRContext_h

#include <cstdint>

#include "mozilla/Maybe.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/net/StealthRequestTRRMode.h"
#include "nsCOMPtr.h"
#include "nsError.h"
#include "nsILoadInfo.h"
#include "nsStringFwd.h"

class nsIChannel;
class nsILoadInfo;
class nsIProxyInfo;
class nsIPrincipal;
class nsISocketTransport;

namespace mozilla::net {

class nsHttpConnectionInfo;
class TRRLoadInfo;

/**
 * Behind a proxy the DNS-over-HTTPS request leaves by the proxy of the browser
 * context whose lookup caused it. The proxy filter (Juggler's) answers per
 * userContextId of the channel's load info, so the load info of the DoH channel
 * and of the stand-in channel of its proxy lookup carry that id.
 *
 * The context of a lookup, taken from its origin suffix: Nothing for the
 * default context (the browser's proxy answers it, as upstream), else the
 * attributes with the userContextId alone.
 */
Maybe<OriginAttributes> StealthTRRContextOfSuffix(
    const nsACString& aOriginSuffix);

/**
 * The context a DoH channel carries, from its load info (any thread: the load
 * info of a TRR channel is a TRRLoadInfo when the channel is off the main
 * thread). Nothing for the default context.
 */
Maybe<OriginAttributes> StealthTRRContextOfLoadInfo(nsILoadInfo* aLoadInfo);

/**
 * The same from a channel (TRRServiceChannel::ResolveProxy passes itself): the
 * context of its load info.
 */
Maybe<OriginAttributes> StealthTRRContextOf(nsIChannel* aChannel);

/**
 * Gives a load info the context. Nothing: left as it is. A context that cannot
 * be given is an error, never a silent default: the request would leave by the
 * wrong proxy.
 */
nsresult StealthApplyTRRContext(nsILoadInfo* aLoadInfo,
                                const Maybe<OriginAttributes>& aContext);

/**
 * The same on the load info of a channel (main thread or the TRR thread).
 */
nsresult StealthApplyTRRContextToChannel(
    nsIChannel* aChannel, const Maybe<OriginAttributes>& aContext);

/**
 * A request made on behalf of the TLS of a page leaves by the proxy, and its
 * name is resolved by the resolver, of the browser context of that page. The
 * OCSP request of a certificate keeps of the page's attributes only the first
 * party domain and the private browsing id (Mozilla's rule, which stays); this
 * adds the userContextId, the one the proxy filter answers by. The default
 * context stays the default one.
 */
void StealthKeepRequestContext(const OriginAttributes& aPage,
                               OriginAttributes& aRequest);

/**
 * The attributes of the socket transport that carries a TLS: the TLS layered
 * over a tunnel (the transport of an HTTPS proxy or of an HTTP/2 tunnel) is
 * made for the page whose connection it is, so its socket control must know
 * that page's context, not the default one. The default attributes when there
 * is no transport.
 */
OriginAttributes StealthTransportContext(nsISocketTransport* aTransport);

/**
 * The same, as a value for the argument of Mozilla's call: aUpstream is the
 * attributes Mozilla's code passes (the default ones), kept when there is no
 * transport or it has none. TLSTransportLayer::Init passes itself, which
 * forwards GetOriginAttributes to the transport it layers over.
 */
OriginAttributes StealthTransportContext(nsISocketTransport* aTransport,
                                         const OriginAttributes& aUpstream);

/**
 * The attributes of the connection info of the DoH request carried by aChannel
 * (TRRServiceChannel::BeginConnect): the context of its load info, so the
 * tunnel is not shared between credentials of different contexts; aUpstream
 * (the default attributes Mozilla's code passes) for the default context.
 */
OriginAttributes StealthTRRConnectionAttributes(
    nsIChannel* aChannel, const OriginAttributes& aUpstream);

/**
 * The guard of TRRServiceChannel::Connect, the point where the channel is about to start its transaction and has finished its connection
 * info: whether the channel only warms the connection of its context (StealthWarmTheDoHOfAContext, netwerk/dns/StealthTRRWarm.h, which
 * marks it). A marked channel asks the connection manager for a speculative connection with aConnInfo and aCaps, the key and the flags
 * the transaction of the channel would have connected with, and the caller ends the channel with no transaction. An unmarked channel
 * (every channel of a lookup) is left to Mozilla's code: false, nothing done. The channel's thread. Defined in netwerk/dns/StealthTRRWarm.cpp.
 */
bool StealthTRRWarmConnect(nsIChannel* aChannel, nsHttpConnectionInfo* aConnInfo, uint32_t aCaps);

/**
 * The context of a proxy lookup (ProxyConfigLookup::Create), without a parameter of Mozilla's signatures. The same
 * course as the load info of StealthDocumentChannel.h, one slot for the context of the DoH request that caused the
 * lookup (main thread only):
 *
 *  - TRRServiceChannel::ResolveProxy sets the context of its load info on the statement before Create
 *    (StealthSetTRRLookupContext); it is "pending". Any other caller sets none.
 *  - The first statement of Create takes it (StealthEnterTRRLookupContext): pending becomes "active" and pending is
 *    empty again; a Create nobody set a context for makes the active one empty. A context never reaches a lookup it was
 *    not set for.
 *  - Where Create builds the stand-in channel (parent process) the active context is given to it
 *    (StealthApplyTRRLookupContext). In the socket process ProxyConfigLookupChild::Create sends it in a message of
 *    PSocketProcess (always, empty when empty) right before the constructor of PProxyConfigLookup; the parent keeps it
 *    in the slot of the socket process actor (StealthParkTRRLookupContext, from
 *    SocketProcessParent::RecvStealthProxyLookupOrigin) and the constructor takes it
 *    (StealthTakeParkedTRRLookupContext, first statement of RecvPProxyConfigLookupConstructor). The messages of one
 *    protocol arrive in the order they were sent; the take empties the slot and the next message overwrites it.
 */
void StealthSetTRRLookupContext(const Maybe<OriginAttributes>& aContext);
void StealthSetTRRLookupContext(nsIChannel* aChannel);
void StealthEnterTRRLookupContext();
Maybe<OriginAttributes> StealthActiveTRRLookupContext();
// True: the context could not be given, *aRv is the error and the caller returns it (a lookup never goes on with a stand-in
// channel of the wrong context: it would leave by the wrong proxy).
bool StealthApplyTRRLookupContext(nsIChannel* aChannel, nsresult* aRv);
void StealthParkTRRLookupContext(const void* aOwner,
                                 const Maybe<OriginAttributes>& aContext);
void StealthTakeParkedTRRLookupContext(const void* aOwner);

// ProxyConfigLookupChild::Create (socket process), as StealthSendLookupLoadInfo. aActor is the SocketProcessChild.
template <typename ActorT>
void StealthSendTRRLookupContext(ActorT* aActor) {
  (void)aActor->SendStealthProxyLookupOrigin(StealthActiveTRRLookupContext());
}

/**
 * Fail closed. When the proxy of a DoH request could not be learned, upstream
 * goes on DIRECT ("we just failover to DIRECT when proxy resolution fails"),
 * which would send the name from the host's own address while the session is
 * behind a proxy. The request fails instead, with the error this returns: a
 * cancellation keeps its own code, any other failure is "the proxy cannot be
 * reached".
 */
nsresult StealthTRRProxyFailure(nsresult aProxyStatus);

/**
 * The same rule for the nsHttpChannel of a DoH request. DNS runs in the parent
 * when there is no socket process, and after a proxy 401/407 the request is
 * sent from the main thread, where DNSUtils::CreateChannelHelper makes a real
 * nsHttpChannel whose own OnProxyAvailable fails over to DIRECT. True when the
 * channel is a TRR service channel (TRR.cpp marks it) whose proxy lookup failed
 * and that was not cancelled: it must end with StealthTRRProxyFailure. Every
 * other channel keeps upstream's behaviour.
 */
bool StealthFailClosedOnProxyFailure(nsresult aProxyStatus,
                                     bool aIsTRRServiceChannel,
                                     bool aCanceled);

/**
 * What the two channel classes do with that rule, once, in the header: a
 * template over the channel class, whose AsyncAbort (HttpAsyncAborter) and
 * CloseCacheEntry are public. True: the channel is ended and the caller returns
 * at once; false: nothing was done and upstream's code goes on.
 *
 * nsHttpChannel (a DoH request made on the main thread): the rule above, then
 * the cache entry is closed, as upstream does when BeginConnect fails.
 */
template <typename ChannelT>
bool StealthTRRFailClosed(ChannelT* aChannel, nsresult aProxyStatus,
                          bool aIsTRRServiceChannel, bool aCanceled) {
  if (!StealthFailClosedOnProxyFailure(aProxyStatus, aIsTRRServiceChannel,
                                       aCanceled)) {
    return false;
  }
  aChannel->CloseCacheEntry(false);
  (void)aChannel->AsyncAbort(StealthTRRProxyFailure(aProxyStatus));
  return true;
}

/**
 * TRRServiceChannel: the same rule for a channel that is one by construction,
 * and has no cache entry. A failed lookup of the channel's proxy ends it unless
 * it was cancelled (aCanceled; the start of the request has no cancellation to
 * consult and passes false).
 */
template <typename ServiceChannelT>
bool StealthTRRServiceFailClosed(ServiceChannelT* aChannel,
                                 nsresult aProxyStatus, bool aCanceled) {
  if (!StealthFailClosedOnProxyFailure(aProxyStatus, true, aCanceled)) {
    return false;
  }
  (void)aChannel->AsyncAbort(StealthTRRProxyFailure(aProxyStatus));
  return true;
}

/**
 * A channel of a context that has a proxy never goes out DIRECT because the
 * lookup of its proxy failed. aIsTRRServiceChannel is what the hook of
 * nsHttpChannel passed alone before: a DoH request is always mandatory. Any
 * other channel is when the user context of its load info has a proxy in the
 * declared registry of the roads (network.trr.stealth.roads: its own entry or
 * the entry "*", with a kind of proxy; StealthContextHasProxy), the registry
 * the resolver already follows for the names, or when that registry is
 * malformed (a fault of the writer: every context is taken as one with a
 * proxy). A channel of a context without a proxy keeps upstream's behaviour (a
 * failed lookup goes on DIRECT). Defined in
 * netwerk/dns/StealthSessionResolver.cpp.
 *
 * The first form is pure (the registry is a parameter), the second reads the
 * pref and the context of aLoadInfo (null: the default context). Any thread.
 */
bool StealthProxyIsMandatory(bool aIsTRRServiceChannel, uint32_t aUserContextId,
                             const nsACString& aRoads);
bool StealthProxyIsMandatory(bool aIsTRRServiceChannel, nsILoadInfo* aLoadInfo);

/**
 * Whether the container aUserContextId was removed: ContextualIdentityService
 * emitted "contextual-identity-deleted" for it (StealthSessionClosedObserve,
 * netwerk/dns/StealthSessionResolver.h, hears it). The ids of the service only
 * grow, so a removed id is removed for good. The default context (0) is never
 * removed. Only one thing reads it: the lookup of a removed container is not
 * retried (StealthSessionRetryTRR). A DoH request of the container starts, and
 * a proxy answer that arrives after the event connects, as they do in the
 * retail browser when a tab closes: nothing that is out is cut. Defined in
 * netwerk/dns/StealthSessionResolver.cpp. Any thread.
 */
bool StealthContextIsClosed(uint32_t aUserContextId);

/**
 * A DoH request exists only because a context has a proxy, so a proxy answer
 * that leaves it DIRECT is never a road for it: no proxy info at all (the
 * filter of the session found no proxy for the channel, e.g. its context left
 * the registry, or the bypass list matched the DoH host) or a "direct" one.
 * True: that answer must end the request, not connect it. Pure. Defined in
 * netwerk/dns/StealthSessionResolver.cpp.
 */
bool StealthTRRProxyAnswerRefused(nsIProxyInfo* aProxyInfo);

/**
 * The status the fail-closed rule above reads for the answer of a proxy lookup
 * (status and proxy info as OnProxyAvailable receives them): the failure of the
 * lookup as it is; an answer that is OK but refused (aIsTRRServiceChannel and
 * StealthTRRProxyAnswerRefused) is NS_ERROR_PROXY_CONNECTION_REFUSED, so it
 * ends the same way a failed lookup does. Any other channel keeps its status.
 */
nsresult StealthTRRProxyAnswer(nsresult aStatus, nsIProxyInfo* aProxyInfo,
                               bool aIsTRRServiceChannel);

/**
 * The hooks of the two channel classes, as the values their calls take.
 *
 * Proxy lookup (MaybeResolveProxyAndBeginConnect): aLookup is what
 * ResolveProxy() returned. A failed lookup that must fail closed ends the
 * channel (above) and gives NS_OK, which makes the caller return as it does for
 * a lookup that went well; any other result is aLookup, unchanged. The
 * TRRServiceChannel form is for a channel that is one by construction (the
 * start of the request has no cancellation to consult); the nsHttpChannel form
 * makes the proxy mandatory when its context has one.
 *
 * Proxy answer (OnProxyAvailable): the answer of the lookup as the channel
 * receives it. True: the channel was ended and the caller returns NS_OK at
 * once; false: nothing was done. The cancellation, the kind of channel and its
 * load info are read through the public members of the channel.
 */
template <typename ServiceChannelT>
nsresult StealthTRRServiceProxyLookup(ServiceChannelT* aChannel,
                                      nsresult aLookup) {
  return StealthTRRServiceFailClosed(aChannel, aLookup, false) ? NS_OK
                                                               : aLookup;
}

template <typename ServiceChannelT>
bool StealthTRRServiceOnProxyAnswer(ServiceChannelT* aChannel,
                                    nsresult aStatus,
                                    nsIProxyInfo* aProxyInfo) {
  bool canceled = false;
  (void)aChannel->GetCanceled(&canceled);
  return StealthTRRServiceFailClosed(
      aChannel, StealthTRRProxyAnswer(aStatus, aProxyInfo, true), canceled);
}

template <typename ChannelT>
nsresult StealthChannelProxyLookup(ChannelT* aChannel, nsresult aLookup) {
  if (NS_SUCCEEDED(aLookup)) return aLookup;
  bool isTRR = false;
  (void)aChannel->GetIsTRRServiceChannel(&isTRR);
  bool canceled = false;
  (void)aChannel->GetCanceled(&canceled);
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  return StealthTRRFailClosed(aChannel, aLookup,
                              StealthProxyIsMandatory(isTRR, loadInfo.get()),
                              canceled)
             ? NS_OK
             : aLookup;
}

template <typename ChannelT>
bool StealthChannelOnProxyAnswer(ChannelT* aChannel, nsresult aStatus,
                                 nsIProxyInfo* aProxyInfo) {
  bool isTRR = false;
  (void)aChannel->GetIsTRRServiceChannel(&isTRR);
  bool canceled = false;
  (void)aChannel->GetCanceled(&canceled);
  nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
  return StealthTRRFailClosed(
      aChannel, StealthTRRProxyAnswer(aStatus, aProxyInfo, isTRR),
      StealthProxyIsMandatory(isTRR, loadInfo.get()), canceled);
}

/**
 * The strategy of a request through a proxy for the DNS of its origin
 * (nsHttpChannel::ComputeProxyDNSStrategy): Mozilla gives PROXY, the proxy
 * resolves, to every proxy but "socks" (GetProxyDNSStrategyHelper, which has
 * no context to read). Where the lookup of the origin goes to the DoH of the
 * session, the browser resolves the origin itself, so the strategy is ORIGIN,
 * and the prefetch of the channel (nsHttpChannel::MaybeStartDNSPrefetch) and
 * the speculative connection ask for it as they do for a "socks" proxy. Behind
 * an HTTP or an HTTPS proxy the browser resolves the origin only for a tunnel
 * (CONNECT), which the connection info of the channel says
 * (nsHttpConnectionInfo::UsingConnect, born in nsHttpConnectionInfo::Init):
 * every request behind a proxy of the session is one, a plain-text request
 * too (the Juggler sets ALWAYS_TUNNEL_VIA_PROXY); a plain-text request through
 * a proxy that is not the session's sends the absolute URI to the proxy, which
 * resolves the name, so its strategy stays PROXY. A channel with
 * an HTTP or an HTTPS proxy and no connection info has not chosen yet, and
 * keeps Mozilla's value. True when the channel has a proxy that is not one of
 * those, or whose connection info is a tunnel, and the lookup the prefetch of
 * the channel makes (its host, the attributes of its network state and the
 * request mode of the channel) is the one StealthLookupGoesToSessionDoH says
 * goes to the session's DoH: the caller returns ORIGIN. False for a channel
 * with no proxy (Mozilla gives ORIGIN there), for a plain-text request behind
 * an HTTP or an HTTPS proxy that is not a tunnel, for a lookup that stays native: Mozilla's code
 * goes on, and for a road whose DoH did not answer (the token doh-none, StealthRoute::mBrowserResolvesTheOrigin false): the proxy is told the name and the
 * strategy stays Mozilla's PROXY, as the retail browser behind a proxy that gets the name. aConnInfo is the connection info of the channel
 * (HttpBaseChannel::mConnectionInfo), null before BeginConnect has made it.
 * Defined in netwerk/protocol/http/StealthConnectTarget.cpp. Main thread.
 */
bool StealthChannelResolvesTheOrigin(nsIChannel* aChannel, const nsHttpConnectionInfo* aConnInfo);

/**
 * nsHttpChannel::BeginConnect, the line of httpsRRAllowed that asks `!mConnectionInfo->UsingConnect()`: whether the channel asks for
 * the HTTPS record of its origin. aMozillaAsks is Mozilla's value (`!UsingConnect()`). True when that is true, or when
 * StealthChannelResolvesTheOrigin says the browser resolves the origin: inside a tunnel (CONNECT) of a proxy of the session the
 * session resolves the name with its DoH, and the page sees a direct road, so the record is asked as Firefox retail asks it with no
 * proxy. Never false where Mozilla says true. aChannel and aConnInfo are those of StealthChannelResolvesTheOrigin (aConnInfo is
 * HttpBaseChannel::mConnectionInfo, made by that line of BeginConnect). Defined in netwerk/protocol/http/StealthConnectTarget.cpp.
 * Main thread.
 */
bool StealthChannelAsksForTheRecordInATunnel(nsIChannel* aChannel, const nsHttpConnectionInfo* aConnInfo, bool aMozillaAsks);

/**
 * The Safe Browsing completion (gethash) of a page load is requested in the
 * browser context of that page, so it takes that context's proxy and resolver.
 * nsUrlClassifierDBService::Classify knows the page's principal; the lookup
 * callbacks are made inside it, and the completion callback reads the context
 * it was made in, to hand it on to the completer (the JS side keeps one
 * completion road per context, so a request never mixes contexts).
 *
 * The context of the lookup being set up on this thread: the userContextId of
 * the innermost live StealthLookupContextScope, 0 (the default context) when
 * there is none.
 */
uint32_t StealthCurrentLookupContext();

/**
 * Makes aUserContextId (or that of aPrincipal; null: the default context) the
 * lookup context of this thread for the life of the scope, then restores the
 * previous one. Scopes nest. (A literal 0 is ambiguous between the two forms:
 * pass a uint32_t variable or a principal.)
 */
class StealthLookupContextScope final {
 public:
  explicit StealthLookupContextScope(uint32_t aUserContextId);
  explicit StealthLookupContextScope(nsIPrincipal* aPrincipal);
  ~StealthLookupContextScope();

  StealthLookupContextScope(const StealthLookupContextScope&) = delete;
  StealthLookupContextScope& operator=(const StealthLookupContextScope&) =
      delete;

 private:
  uint32_t mPrevious;
};

/**
 * The out parameter of the attribute getter that hands the context of a lookup
 * to its completion callback (nsIUrlClassifierHashCompleterCallback
 * .userContextId). NS_ERROR_INVALID_POINTER for a null out parameter.
 */
nsresult StealthLookupContextOut(uint32_t aContext, uint32_t* aOut);

// TRRLoadInfo::SetOriginAttributes keeps what it is given (Mozilla's refuses),
// so a DNS-over-HTTPS request carries the context of the lookup that caused it
// and its proxy filter sees it. aField is TRRLoadInfo's member; *aRv is the
// result of the setter. Always true.
bool StealthTRRSetOriginAttributes(OriginAttributes& aField,
                                   const OriginAttributes& aValue,
                                   nsresult* aRv);

// TRRLoadInfo::Clone: the clone of a load info that carries a context carries
// it too (a redirect of the DoH request is made on a clone, and stays in the
// same context, so it leaves by the same proxy). aClone is the object Clone has
// just made, handed back for Clone to own; the attributes of aFrom are read
// through StealthLoadInfoAccess (a friend of TRRLoadInfo) and set by the setter
// of aClone (the one above).
TRRLoadInfo* StealthTRRCloneContext(const TRRLoadInfo* aFrom,
                                    TRRLoadInfo* aClone);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthTRRContext_h
