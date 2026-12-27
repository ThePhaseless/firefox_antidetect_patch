/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// What a road behind a proxy asks of its DoH server when the road is born: the connection to the server, opened before the first lookup
// (the warm), and the confirmation that the server answers through that proxy (the confirmation).
//
// THE WARM. Behind a proxy every context that is not the default one has its own connection to the DoH server: the key of the connection
// carries the user context (StealthTRRConnectionAttributes, netwerk/ipc/StealthTRRContext.cpp), so the first lookup of a context finds
// nothing open and pays the connection to the proxy, the CONNECT and the TLS handshake with the server inside the DNS phase of its first
// navigation. Mozilla opens the connection of its DoH server ahead of the first lookup too (TRRService::MaybeSpeculativeConnectToTRR,
// netwerk/dns/TRRService.cpp), for the one connection the browser has; here the same is done for the connection of a context.
//
// How: a channel of the DoH server is made as the one of a lookup is (the same URI of the service, the same context in its load info, the
// same load flag, the same request mode, the same flag of a service channel), so that its proxy comes from the same filter and its
// connection info is built, by the same code (TRRServiceChannel::BeginConnect), with the same key. It carries a mark, a property of the
// channel, and Mozilla's code is not copied: where the channel would start its transaction (TRRServiceChannel::Connect) a guard of ours
// asks the connection manager for a speculative connection with the connection info the channel has just finished, and ends the channel
// with no transaction (StealthTRRWarmConnect). The warm makes no query. The first lookup of the context finds the connection open or being
// opened and claims it, as it claims any speculative connection.
//
// One connection for a key: when the entry of the connection manager for the key of the warm already has a connection or an attempt at one (a warm that
// came before, or a lookup that is opening its connection), the speculative connection of the warm is dropped there (StealthConnectSpeculationPending,
// netwerk/protocol/http/StealthConnectTarget.h), and no second socket and no second CONNECT reach the proxy.
//
// THE CONFIRMATION. Mozilla in mode 2 does not trust a DoH server until one query has been answered: an NS query for the name of the
// pref network.trr.confirmationNS (example.com), made by TRR::SendHTTPRequest with a timeout of its own (network.trr.confirmation_timeout_ms,
// 6 s), and its answer is the criterion (TRRService::ConfirmationContext, TRRService.cpp:805-834 and CompleteConfirmation). The session does the same when the road
// of a context is born, because behind a proxy the DoH of the session may not answer at all (the proxy refuses the CONNECT to the server, or
// lets it through and the server is mute), and the browser must know it before the first page: a road whose DoH does not answer is a road
// where the browser does not resolve the origin (the token doh-none of the roads, netwerk/base/StealthRoute.h) and the proxy is told the name,
// as the retail browser behind that proxy does, which waits for no lookup of its own.
//
// How: a TRR request of Mozilla's own class for the NS name, with no host record (the constructor Mozilla uses to verify a domain), made on
// the thread of the lookups, through the same channel code, the same filter and the same key as a lookup: one connection, one CONNECT (the
// confirmation is the first transaction on the connection the warm opened, and claims it). It is not a lookup of the session: it has no
// host record, so it fills no cache of hosts and no host is blocked by it, and the scope of the request mode that TRR::SendHTTPRequest opens
// is the one of no record (StealthRecordGoesToSessionDoH of nothing is false: not TRR-only, StealthRequestTRRModeScope).
//
// THE TIME. The confirmation has one time, the one Mozilla gives its own (network.trr.confirmation_timeout_ms, 6000): the first
// connection (the proxy, the CONNECT, the handshake) and the answer are all in it, and any answer inside it confirms. Never the 30 s of
// the TRR-only mode (TRRService::GetRequestTimeout is not asked: the request carries its own timeout, TRR.cpp, SendHTTPRequest), and the
// context waits for the verdict before it opens. One new attempt when the CONNECT or the handshake is refused or broken, the rule of
// every lookup of the session (StealthSessionShouldRetryTRR), and none when the time ran out or the server answered with an error.

#ifndef mozilla_net_StealthTRRWarm_h
#define mozilla_net_StealthTRRWarm_h

#include <cstdint>
#include <functional>

#include "mozilla/AlreadyAddRefed.h"
#include "nsError.h"
#include "nsITRRSkipReason.h"
#include "nsStringFwd.h"
#include "nscore.h"

// Defined where this header declares the confirmation of the DoH of a road (StealthConfirmTheDoHOfAContext and what it is made of): the gtests
// that ask for it are compiled against the engine as it was before the confirmation too, where the macro is not there, and fail with a message.
#define STEALTH_DOH_CONFIRMATION 1

class nsIChannel;
class nsIEventTarget;
class nsIURI;

namespace mozilla::net {

class SpeculativeTransaction;
class TRRService;

// The friend of TRRService and of DNSUtils that the warm and its gtest go through: what the warm needs of the two private members, and nothing else.
//  - LookupTarget: the target the lookups of the service run on (TRRService::MainThreadOrTRRTarget, the one function TRR::DefaultTarget asks), so
//    the warm runs where a lookup runs, whatever the service decides (its thread, the socket thread, or the main thread after a proxy that asked for
//    credentials);
//  - CreateDoHChannel: the channel of the DoH server made as TRR makes it for a lookup (DNSUtils::CreateChannelHelper).
struct StealthTRRWarmAccess {
  static already_AddRefed<nsIEventTarget> LookupTarget(TRRService* aService);
  static nsresult CreateDoHChannel(nsIURI* aUri, nsIChannel** aResult);
  // A name as if the hosts file of the machine listed it, for the gtests of TRRService::IsExcludedFromTRR.
  static void AddHostsName(TRRService* aService, const nsACString& aName);
};

/**
 * Opens the connection to the DoH server of the browser context aUserContextId, which the first lookup of the context would open. Parent
 * process, main thread; nothing waits for it: the work goes to the target the lookups of the DoH service run on, and the call returns at
 * once. Nothing is done:
 *  - for the default context (the connection of the browser is Mozilla's);
 *  - when the lookups of the context do not go to the DoH of the session. The decision is the one the resolver takes for every lookup
 *    (StealthLookupGoesToSessionDoH, StealthSessionResolver.h), read from the roads the session declared (network.trr.stealth.roads), so
 *    a context with no proxy, and a browser with no TRR service, are left as they are;
 *  - when the service has no server, or sends its requests by oblivious HTTP (the connection is then to a relay, which no lookup of ours
 *    asks for), or its lookups run on the main thread (the target TRR::DefaultTarget gives, TRRService::MainThreadOrTRRTarget: a channel made
 *    there is an HTTP channel with no guard, and opening it would send a request). Otherwise the work runs on that same target.
 */
void StealthWarmTheDoHOfAContext(uint32_t aUserContextId);

/**
 * True when aTransaction is the speculative transaction the warm gave the connection manager (StealthTRRWarmConnect makes it, a subclass of
 * SpeculativeTransaction with an IID of its own; it is recognised by its type, as StealthTunnelSpeculation is). Any thread. It never asks the
 * callbacks of the transaction for anything: those of a speculative connection of Mozilla's are a page's or a service's, and an interface asked
 * of them from the socket thread may touch what belongs to the main thread. The guard of the manager (StealthConnectSpeculationPending,
 * netwerk/protocol/http/StealthConnectTarget.h) drops the speculative connection of the warm when its connection entry already has a
 * connection or an attempt at one; no other speculative connection is asked.
 */
bool StealthTRRWarmIsSpeculation(SpeculativeTransaction* aTransaction);

/**
 * What the confirmation does after an attempt ended: it is over and the DoH answered (kConfirmed), it makes one new attempt (kTryAgain), or
 * it is over and the DoH did not answer (kNotConfirmed).
 */
enum class StealthConfirmationStep : uint8_t { kConfirmed, kTryAgain, kNotConfirmed };

/**
 * The one decision after an attempt of the confirmation of the context aUserContextId, which ended with aStatus (the status Mozilla's TRR
 * request passes to its resolver: success only when the answer was decoded, as for the confirmation of Mozilla), aChannelStatus (the status of
 * its channel) and aReason (why the request was skipped or failed), aAttempt being 1 for the first attempt and 2 for the second.
 *  - A success confirms, and so does any DNS answer that decoded whole, with any rcode (aReason TRR_NXDOMAIN, TRR_RCODE_FAIL or TRR_NO_ANSWERS:
 *    TRR::HandleDecodeError): the DoH answered, and the token doh-none says it was mute. What the server said about the name of the
 *    confirmation (a resolver or a lab with no zone for it answers NXDOMAIN) is not what the confirmation asks.
 *  - A failure of the first attempt is tried once more when it is the failure the lookups of the session try once more
 *    (StealthSessionShouldRetryTRR, StealthSessionResolver.h: the connection to the proxy or to the server failed, the time did not run out,
 *    the server did not answer with an error) and the container was not removed meanwhile (StealthContextIsClosed).
 *  - Every other failure (no answer: the connection, the handshake, the time, an HTTP status that is not 200, a body that does not parse),
 *    and any failure of the second attempt, does not confirm.
 * Pure; any thread.
 */
StealthConfirmationStep StealthConfirmationStepAfter(nsresult aStatus, nsresult aChannelStatus, mozilla::net::TRRSkippedReason aReason,
                                                     uint32_t aUserContextId, uint32_t aAttempt);

/**
 * The confirmation itself, with everything it reads given: one NS request for aConfirmationNS to the DoH server of the TRR service, through
 * the road of the context aUserContextId (0: the default context), on aTarget (null: the target of the lookups of the service, the main
 * thread when it has none). An attempt ends after aTimeoutMs.
 * aDone(true) is called, once, on the main thread, when the server answered (or an attempt
 * could not even be started: nothing is known of the server then); aDone(false) when it did not (the time ran out, the handshake or the CONNECT
 * failed on the second attempt too, or the HTTP answer was not a 200 with a DNS message). Main thread. A TRR service that does not exist: aDone(true).
 */
void StealthRunTheDoHConfirmation(uint32_t aUserContextId, nsIEventTarget* aTarget, uint32_t aTimeoutMs,
                                  const nsACString& aConfirmationNS, std::function<void(bool)>&& aDone);

/**
 * Whether the DoH of the road of the context aUserContextId (0: the default context) answers
 * through its proxy: the confirmation of Mozilla in mode 2 (StealthRunTheDoHConfirmation) with network.trr.confirmationNS and
 * network.trr.confirmation_timeout_ms, read from the prefs. The answer is aDone(true), on the main thread, exactly once, also when the
 * confirmation is not applicable, which is Mozilla's own "nothing to confirm": no TRR service, the requests by oblivious HTTP, the lookups
 * of the service on the main thread (the target TRR::DefaultTarget gives), no server, network.trr.confirmationNS empty or "skip", and a
 * context whose lookups do not go to the DoH of the session (StealthLookupGoesToSessionDoH: no proxy on its road). aDone(false) means the
 * DoH did not answer: Juggler writes it in the road. Parent process, main thread; the call returns at once.
 * `userContextId` 0 is the road of the default context (its own entry `0` of network.trr.stealth.roads when it has a proxy, the entry `*` of
 * the launch when it has none), N the road of the context N.
 */
void StealthConfirmTheDoHOfAContext(uint32_t aUserContextId, std::function<void(bool)>&& aDone);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthTRRWarm_h
