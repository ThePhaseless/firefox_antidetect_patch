/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp)
//
// The road of the UDP of a PeerConnection, known when the PeerConnection is born.
//
// The type of the road (PcUdpProxy::Kind: Direct, Socks5, Blocked) is decided where Juggler decides the proxy of a road: the launch
// (Browser.setBrowserProxy, Browser.setNoBrowserProxy) and a browser context that has a proxy of its own (Browser.setContextProxy). There
// it is computed, from the nsIProxyInfo the filter of Juggler gives a channel of that road, by the rule of the PeerConnection's own
// lookup (PcUdpProxy::KindFor), and handed to the process that makes the ICE sockets: the socket process when the PeerConnections of
// the content processes use it (media.peerconnection.mtransport_process), the parent otherwise. The command answers after it is there.
// A PeerConnection born after that finds its kind at once (StealthPcUdpProxyLookup), so the first gather of its ICE context knows
// whether its exit carries UDP and which exit it is: the guard of the host addresses (nr_stealth_exit_addrs_guard) is no longer
// asked before the answer of a lookup.
//
//   the answer   what the lookup gave: the record of the road that applies to "stun.invalid" (its bypass list judged on that name, as the
//                lookup did), no record being no proxy when the proxy type of the session is the engine's own (0), read in the parent
//   a context    its own entry when it has a proxy of its own, else the entry of the launch
//   no entry     a proxy that does not come as a record (the system's, a PAC, the manual or the WPAD of the preferences), or a socket
//                process born after the entries were sent (it crashed): the PeerConnection asks the lookup of old (PcUdpProxy::Lookup),
//                and its gather waits for the answer (StealthIceGatherWait.h)

#ifndef mozilla_net_StealthPcUdpRoad_h
#define mozilla_net_StealthPcUdpRoad_h

#include <stdint.h>

#include "StealthPcUdpProxy.h"
#include "mozilla/MozPromise.h"
#include "mozilla/RefPtr.h"

class nsIProxyInfo;

namespace mozilla::net {

// What was declared for one road.
//   Inherit   a context with no proxy of its own: the road of the launch (for the launch, nothing declared)
//   Lookup    a road whose proxy does not come as a record: nothing declared, the lookup answers
//   Declared  the kind (and the SOCKS5 proxy) of the road
enum class PcUdpRoadState : uint8_t { Inherit, Lookup, Declared };

// The process that makes the ICE sockets: keep what was declared. The launch is aForContext false (aUserContextId ignored). aKind and
// aInfo are the kind the declaring side computed and are read for Declared only. Any thread.
void StealthPcUdpRoadKeep(bool aForContext, uint32_t aUserContextId, PcUdpRoadState aState, PcUdpProxy::Kind aKind,
                          const PcUdpProxy::Socks5Info& aInfo);

// The proxy a PeerConnection of the browser context aUserContextId is declared to have: that of the context when it has an entry, else
// that of the launch. Already known (never Resolving). Null when nothing is declared for it (the caller asks the lookup). Any thread.
already_AddRefed<PcUdpProxy> StealthPcUdpRoadOf(uint32_t aUserContextId);

// The limit the service of Juggler gives that last resort: the time nICEr's STUN client takes, with its default schedule
// (100 ms, factor 2, 7 transmits, a final wait of 16 timeouts: 100+200+400+800+1600+3200+4800), to give up on a silent server.
constexpr uint32_t kStealthPcUdpRoadLastResortMs = 11100;

// Parent process, main thread: declare the road of the launch (aForContext false, aHasOwn true) or of a context. aHasOwn false is a
// context with no proxy of its own: its entry is removed and it takes the road of the launch. aProxy is what the filter of Juggler gives a
// channel of the lookup of the road ("https://stun.invalid/"), null when no record applies: that is no proxy (Direct) when the proxy type
// of the session is the engine's own (network.proxy.type 0), else a proxy that does not come as a record (Lookup: nothing is declared).
// The kind is computed here (PcUdpProxy::KindFor) and kept in this process when it makes the ICE sockets, else sent to the socket process
// (a rejection of the message is an answer, like for an exit). The promise is resolved, never rejected: with true when the process that
// makes the ICE sockets has it, false when the message was lost or aGuardMs, the last resort for a process that never answers (it does
// not start, it dies), ended the wait. A rejection of the message already resolves the promise, so the limit is reached only then.
RefPtr<GenericPromise> StealthPcUdpRoadDeclare(bool aForContext, uint32_t aUserContextId, bool aHasOwn, nsIProxyInfo* aProxy,
                                               uint32_t aGuardMs);

// Tests only: forget everything that was declared in this process.
void StealthPcUdpRoadForgetAllForTests();

}  // namespace mozilla::net

#endif  // mozilla_net_StealthPcUdpRoad_h
