/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* STEALTH-HOOK(fingerprint/webrtc/declared-network): the guard of nr_ice_set_local_addresses (nr_stealth_addrs.h). */

#include <string.h>

#include <vector>

#include "StealthExitFamily.h"
#include "StealthIceResolverContext.h"
#include "nr_socket_proxy_config.h"

// nICEr is C++: its headers are not wrapped in extern "C". After Mozilla's headers: csi_platform.h defines strlcpy and the
// log levels as macros (nr_socket_prsock.cpp keeps them away from Mozilla's includes), as nr_stealth_network.cpp does.
// The config header first: the definitions nICEr is built with.
// clang-format off
#include "nr_stealth_nicer_config.h"
#include <csi_platform.h>
#include "nr_api.h"
#include "transport_addr.h"
#include "local_addr.h"
#include "nr_socket.h"
#include "nr_socket_local.h"
#include "ice_ctx.h"
#include "nr_stealth_addrs.h"
// clang-format on

#include "nr_stealth_network.h"
#include "nricectx.h"

namespace mozilla {

namespace {

// The IPv6 entry nr_stealth_ipv6_placeholder makes for the list of an exit that has IPv6: the unspecified address.
bool IsPlaceholder(const nr_local_addr& aAddr) {
  return aAddr.addr.ip_version == NR_IPV6 && nr_stealth_addr_is_wildcard_ip(&aAddr.addr);
}

// The NrIceCtx behind a nICEr context: the object of the socket factory it was given (NrIceCtx::Initialize). A context
// whose factory is another one (a unit test's own) is no NrIceCtx's, and gives null.
NrIceCtx* NrIceCtxOf(nr_ice_ctx* aCtx) {
  nr_socket_factory* factory = aCtx ? aCtx->socket_factory : nullptr;
  if (!factory || !factory->obj || !factory->vtbl || factory->vtbl->create_socket != nr_socket_local_create) {
    return nullptr;
  }
  return static_cast<NrIceCtx*>(factory->obj);
}

// The user context of the PeerConnection of `aCtx`. A context with no proxy config (not a PeerConnection's, or a test's)
// is the default context.
uint32_t UserContextOf(nr_ice_ctx* aCtx) {
  if (NrIceCtx* ice = NrIceCtxOf(aCtx)) {
    if (NrSocketProxyConfig* config = ice->GetProxyConfig().get()) {
      return StealthIceResolverAttributes(*config).mUserContextId;
    }
  }
  return 0;
}

// Whether the guard of nr_ice_set_local_addresses is running its own call of that function on this thread. That call reaches the
// guard again (the guard is the function's first statement) and must return 0 in every case, so that Mozilla's body runs once on
// the list the guard made. No property of the list says the list is the guard's own: whether it holds the placeholder depends on
// the road of the context, and a list the road gives an IPv6 entry to is a list the guard would change again. The sign is
// limited to the thread (the call is synchronous, on the thread of the ICE context) and to the call (GuardCall clears it).
thread_local bool sInGuardCall = false;

struct GuardCall {
  GuardCall() { sInGuardCall = true; }
  ~GuardCall() { sInGuardCall = false; }
  GuardCall(const GuardCall&) = delete;
  GuardCall& operator=(const GuardCall&) = delete;
};

// The IPv6 address of the exit of the PeerConnection whose user context is `aUserContextId`: the address its road carries
// (net::StealthContextIPv6Of), born once in the core's measurement of the exit. It is the same address whether the exit carries
// UDP or not. A road that has no address gives none: an address is
// never invented, and the connection gathers on IPv4 alone, as an exit with no IPv6 does.
bool IPv6AddressOfTheExit(uint32_t aUserContextId, nr_transport_addr* aAddress) {
  nsAutoCString text;
  if (!net::StealthContextIPv6Of(aUserContextId, text)) {
    // At the level the neighbouring session facts are written at (nr_stealth_network.cpp, Fail), so a diagnosis log has it.
    r_log(NR_LOG_STUN, LOG_ERR, "Stealth: the road of this connection carries no IPv6 address of its exit: no IPv6 host address");
    return false;
  }
  return nr_str_port_to_transport_addr(text.get(), nullptr, 0, IPPROTO_UDP, aAddress) == 0 && aAddress->ip_version == NR_IPV6 &&
         !nr_stealth_addr_is_wildcard_ip(aAddress);
}

// `aEntry` (the placeholder) with the address `aExit` in place of its own: the adapter's name, type, speed and flags stay.
bool WithAddress(nr_local_addr* aEntry, const nr_transport_addr& aExit) {
  char ip[64];
  nr_transport_addr addr;
  if (nr_transport_addr_get_addrstring(&aExit, ip, sizeof(ip)) ||
      nr_str_port_to_transport_addr(ip, nullptr, 0, aEntry->addr.protocol, &addr) || addr.ip_version != NR_IPV6 ||
      nr_stealth_addr_is_wildcard_ip(&addr)) {
    return false;
  }
  (void)strlcpy(addr.ifname, aEntry->addr.ifname, sizeof(addr.ifname));
  aEntry->addr = addr;
  return true;
}

}  // namespace

}  // namespace mozilla

/* nr_ice_set_local_addresses, first statement (nr_stealth_addrs.h): the list of the launch becomes the list of the exit of this
 * PeerConnection, and nICEr's own function runs on it, whole, so its filter judges the true address. The IPv6 host entry is a
 * fact of the road of the context of the PeerConnection (net::StealthContextHasIPv6), not of the launch: with IPv6 on the road
 * the list has it, after the IPv4 entries as the launch's list has it, with the IPv6 address of the exit that the road carries
 * (net::StealthContextIPv6Of, born once in the core's measurement of the exit, so it is there from the first gather and whether
 * or not the exit carries UDP) in place of the placeholder (the placeholder is added when the launch's list had none); without
 * IPv6 on the road the list has none, and where the road has the family but no address the list has none either. The call this function makes finds the sign of
 * the guard and returns 0: Mozilla's body runs once, on the list a retail PC would have. */
extern "C" int nr_stealth_exit_addrs_guard(nr_ice_ctx* aCtx, nr_local_addr* aAddrs, int aCount, int* aStatus) {
  if (!aAddrs || aCount <= 0 || mozilla::sInGuardCall) {
    return 0;
  }
  bool hasPlaceholder = false;
  bool hasIPv6 = false;
  for (int i = 0; i < aCount; ++i) {
    hasPlaceholder = hasPlaceholder || mozilla::IsPlaceholder(aAddrs[i]);
    hasIPv6 = hasIPv6 || aAddrs[i].addr.ip_version == NR_IPV6;
  }

  const uint32_t userContextId = mozilla::UserContextOf(aCtx);
  const bool wantIPv6 = mozilla::net::StealthContextHasIPv6(userContextId);
  // An IPv6 entry the list already has is not the guard's to add to: only the launch's placeholder, or none at all.
  const bool addPlaceholder = wantIPv6 && !hasIPv6;
  if (!hasPlaceholder && !addPlaceholder) {
    return 0;
  }

  nr_transport_addr exitAddress;
  bool haveAddress = false;
  if (wantIPv6) {
    haveAddress = mozilla::IPv6AddressOfTheExit(userContextId, &exitAddress);
  } else {
    r_log(NR_LOG_STUN, LOG_DEBUG, "Stealth: the context of this connection has no IPv6: no IPv6 host address");
  }

  std::vector<nr_local_addr> out;
  out.reserve(aCount + 1);
  for (int i = 0; i < aCount; ++i) {
    nr_local_addr entry;
    memset(&entry, 0, sizeof(entry));
    if (nr_local_addr_copy(&entry, &aAddrs[i])) {
      *aStatus = R_INTERNAL;
      return 1;
    }
    if (mozilla::IsPlaceholder(aAddrs[i]) && (!haveAddress || !mozilla::WithAddress(&entry, exitAddress))) {
      continue;  // this connection has no IPv6 address: it gathers on IPv4 alone
    }
    out.push_back(entry);
  }
  if (addPlaceholder && haveAddress) {
    nr_local_addr entry;
    memset(&entry, 0, sizeof(entry));
    if (nr_stealth_ipv6_placeholder(&entry)) {
      *aStatus = R_INTERNAL;
      return 1;
    }
    if (mozilla::WithAddress(&entry, exitAddress)) {
      out.push_back(entry);
    }
  }
  if (!hasPlaceholder && out.size() == static_cast<size_t>(aCount)) {
    return 0;  // the road has IPv6 and no address: the list stays what it is
  }

  mozilla::GuardCall inGuardCall;
  *aStatus = nr_ice_set_local_addresses(aCtx, out.data(), static_cast<int>(out.size()));
  return 1;
}
