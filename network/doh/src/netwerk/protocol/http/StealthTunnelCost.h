/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthTunnelCost_h
#define mozilla_net_StealthTunnelCost_h

// STEALTH-HOOK(network/doh)

// What a tunnel through the proxy of the session costs. Through that proxy the timer of the second attempt of Happy Eyeballs, which runs from the
// start of the attempt, counts the tunnel too (the way to the proxy and the CONNECT), so a site that answers at once for a browser at the exit is
// still unanswered here when the timer fires, and a second attempt goes out that the retail browser never makes: the site sees it. The delay of
// the attempts is therefore Mozilla's pref plus the cost of the tunnel of that proxy.
//
// The cost is measured, never asked for: connectStart to tcpConnectEnd of the connections of the browser through a SOCKS5 proxy. The DoH
// connection of the session is made without Happy Eyeballs and is the first of every session and context, so the value is there when the first
// site starts; every attempt of Happy Eyeballs that connects adds its own, so the value follows the tunnels of a proxy that changes. An attempt
// gives ITS OWN start and end (ConnectionEstablisher), never the start of the first attempt of the race, which the winner's connection is told:
// that one holds the delay itself, and behind a dead address each record would make the next delay longer without end. It is the LARGEST of the last eight durations of that proxy (host, port, user): an error on the large side
// removes a second attempt that no site can know is missing, an error on the small side adds an abandoned one that the site sees. No duration
// yet is 0, which is Mozilla's delay.

#include <cstdint>

#include "mozilla/TimeStamp.h"
#include "nsStringFwd.h"

namespace mozilla::net {

class nsHttpConnectionInfo;

// The proxies remembered. A browser that changes the user of its proxy at every context would add one each time: past this the record is emptied,
// and a proxy is measured again by its next connection.
inline constexpr uint32_t kStealthTunnelCostProxies = 256;

// Any thread. A connection of aCi whose TCP connect ended: recorded where its proxy is SOCKS5 and both times are there, else nothing.
void StealthTunnelCostRecordConnect(const nsHttpConnectionInfo* aCi, TimeStamp aConnectStart, TimeStamp aTcpConnectEnd);
void StealthTunnelCostRecord(const nsACString& aHost, int32_t aPort, const nsACString& aUser, uint32_t aMilliseconds);
uint32_t StealthTunnelCostOf(const nsACString& aHost, int32_t aPort, const nsACString& aUser);

// For the time of one Happy Eyeballs Init, on the thread that runs it: stealth_tunnel_cost_ms() gives the cost of the proxy of aCi where
// StealthHappyEyeballsThroughTheSessionProxy(aCi), and 0 everywhere else (direct, any other proxy, after the scope ends).
class StealthTunnelCostScope final {
 public:
  explicit StealthTunnelCostScope(const nsHttpConnectionInfo* aCi);
  ~StealthTunnelCostScope();
  StealthTunnelCostScope(const StealthTunnelCostScope&) = delete;
  StealthTunnelCostScope& operator=(const StealthTunnelCostScope&) = delete;
};

}  // namespace mozilla::net

// Read by happy_eyeballs_glue/src/stealth_tunnel.rs, which adds it to the delay between two connection attempts.
extern "C" uint32_t stealth_tunnel_cost_ms();

#endif
