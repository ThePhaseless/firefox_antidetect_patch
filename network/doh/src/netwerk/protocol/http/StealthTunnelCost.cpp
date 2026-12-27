/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)

#include "StealthTunnelCost.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <string>

#include "StealthConnectTarget.h"
#include "StealthPcUdpProxy.h"
#include "mozilla/StaticMutex.h"
#include "nsHttpConnectionInfo.h"
#include "nsProxyInfo.h"
#include "nsString.h"

namespace mozilla::net {

namespace {

constexpr uint32_t kStealthTunnelCostsKept = 8;

struct StealthTunnelDurations {
  uint32_t mMilliseconds[kStealthTunnelCostsKept] = {};
  uint32_t mNext = 0;
};

StaticMutex sStealthTunnelCostLock;

// One entry per proxy, at most kStealthTunnelCostProxies.
std::map<std::string, StealthTunnelDurations>& StealthTunnelCosts() {
  static auto* costs = new std::map<std::string, StealthTunnelDurations>();
  return *costs;
}

std::string StealthTunnelCostKey(const nsACString& aHost, int32_t aPort, const nsACString& aUser) {
  std::string key(aHost.BeginReading(), aHost.Length());
  key.push_back('\0');
  key += std::to_string(aPort);
  key.push_back('\0');
  key.append(aUser.BeginReading(), aUser.Length());
  return key;
}

thread_local uint32_t tStealthTunnelCost = 0;

}  // namespace

void StealthTunnelCostRecordConnect(const nsHttpConnectionInfo* aCi, TimeStamp aConnectStart, TimeStamp aTcpConnectEnd) {
  nsProxyInfo* proxy = aCi ? aCi->ProxyInfo() : nullptr;
  if (proxy && StealthIsSocks5(proxy) && !aConnectStart.IsNull() && !aTcpConnectEnd.IsNull()) {
    StealthTunnelCostRecord(proxy->Host(), proxy->Port(), proxy->Username(),
                            static_cast<uint32_t>(std::ceil((aTcpConnectEnd - aConnectStart).ToMilliseconds())));
  }
}

void StealthTunnelCostRecord(const nsACString& aHost, int32_t aPort, const nsACString& aUser, uint32_t aMilliseconds) {
  StaticMutexAutoLock lock(sStealthTunnelCostLock);
  const std::string key = StealthTunnelCostKey(aHost, aPort, aUser);
  if (StealthTunnelCosts().size() >= kStealthTunnelCostProxies && !StealthTunnelCosts().count(key)) {
    StealthTunnelCosts().clear();
  }
  StealthTunnelDurations& durations = StealthTunnelCosts()[key];
  durations.mMilliseconds[durations.mNext] = aMilliseconds;
  durations.mNext = (durations.mNext + 1) % kStealthTunnelCostsKept;
}

uint32_t StealthTunnelCostOf(const nsACString& aHost, int32_t aPort, const nsACString& aUser) {
  StaticMutexAutoLock lock(sStealthTunnelCostLock);
  auto found = StealthTunnelCosts().find(StealthTunnelCostKey(aHost, aPort, aUser));
  if (found == StealthTunnelCosts().end()) {
    return 0;
  }
  return *std::max_element(found->second.mMilliseconds, found->second.mMilliseconds + kStealthTunnelCostsKept);
}

StealthTunnelCostScope::StealthTunnelCostScope(const nsHttpConnectionInfo* aCi) {
  if (StealthHappyEyeballsThroughTheSessionProxy(aCi)) {
    nsProxyInfo* proxy = aCi->ProxyInfo();
    tStealthTunnelCost = StealthTunnelCostOf(proxy->Host(), proxy->Port(), proxy->Username());
  }
}

StealthTunnelCostScope::~StealthTunnelCostScope() { tStealthTunnelCost = 0; }

}  // namespace mozilla::net

extern "C" uint32_t stealth_tunnel_cost_ms() { return mozilla::net::tStealthTunnelCost; }
