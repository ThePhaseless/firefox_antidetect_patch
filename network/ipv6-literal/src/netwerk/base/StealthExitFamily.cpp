/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthExitFamily.h"

#include <stdlib.h>
#include <string.h>

#include "StealthRoute.h"
#include "mozilla/net/DNS.h"
#include "nsIDNSRecord.h"
#include "nsString.h"
#include "nsTArray.h"
#ifdef MOZ_WEBRTC
#  include "transport/nr_stealth_network.h"
#endif

namespace mozilla::net {

bool StealthLaunchHasIPv6From(const char* aDeclaration) {
#ifdef MOZ_WEBRTC
  int has = 0;
  if (nr_stealth_declared_has_ipv6(aDeclaration, &has)) {
    return true;
  }
  return has != 0;
#else
  (void)aDeclaration;
  return true;
#endif
}

bool StealthLaunchHasIPv4From(const char* aHasNoIPv4) {
  // The exit has IPv4 unless the launch says it has none, in the one word "1":
  // an absent variable, or any other value, is an exit with IPv4.
  return !(aHasNoIPv4 && !strcmp(aHasNoIPv4, "1"));
}

namespace {

struct StealthLaunchFacts {
  bool mHasIPv4;
  bool mHasIPv6;
};

const StealthLaunchFacts& StealthLaunchExit() {
  // The environment of a process does not change after its start, and the
  // child processes of the browser inherit it.
  static const StealthLaunchFacts sFacts = [] {
    // Two facts, two variables: the IPv6 of the exit is read from the declared
    // network of WebRTC, the IPv4 of the exit from its own variable.
    const char* declaration = getenv("STEALTHFOX_WEBRTC_NETWORK");
    const char* hasNoIPv4 = getenv("STEALTHFOX_EXIT_HAS_NO_IPV4");
    return StealthLaunchFacts{StealthLaunchHasIPv4From(hasNoIPv4),
                              StealthLaunchHasIPv6From(declaration)};
  }();
  return sFacts;
}

}  // namespace

bool StealthLaunchExitHasIPv6() { return StealthLaunchExit().mHasIPv6; }

namespace {

// The road of a context that has a proxy of its own: its own entry, with a kind
// of proxy. The entry "*" is the proxy of the launch, which is no context's
// own, and an entry with no kind is the direct line.
Maybe<StealthRoad> StealthOwnProxyRoad(const Maybe<StealthRoad>& aRoad,
                                       bool aOwnEntry) {
  if (aRoad && aOwnEntry && aRoad->mProxy != StealthRouteProxy::kNone) {
    return aRoad;
  }
  return Nothing();
}

// The road of the context's own proxy, read in one place and in two statements:
// the order in which the arguments of one call are evaluated is unspecified,
// and clang-cl evaluates them from the right, so `own` read beside the call
// that writes it is still false. aRoads is the value to read, or nullptr for
// the declared one (StealthRoadOf). aBrowserWide, when given, receives the entry "*" of the value, whatever the answer is.
Maybe<StealthRoad> StealthOwnProxyRoadOf(
    uint32_t aUserContextId, const nsACString* aRoads,
    Maybe<StealthRoad>* aBrowserWide = nullptr) {
  bool own = false;
  const Maybe<StealthRoad> found =
      aRoads ? StealthRoadFrom(*aRoads, aUserContextId, &own, nullptr,
                               aBrowserWide)
             : StealthRoadOf(aUserContextId, &own, nullptr, aBrowserWide);
  return StealthOwnProxyRoad(found, own);
}

// The fact of one context in one family: the road of its own proxy says it, any
// other context takes the launch's.
bool StealthFamilyOfContext(const Maybe<StealthRoad>& aRoad,
                            bool StealthRoad::* aFamily, bool aLaunchHas) {
  return aRoad ? (*aRoad).*aFamily : aLaunchHas;
}

}  // namespace

bool StealthExitHasIPv6ForTests(uint32_t aUserContextId,
                                const nsACString& aRoads, bool aLaunchHasIPv6) {
  return StealthFamilyOfContext(StealthOwnProxyRoadOf(aUserContextId, &aRoads),
                                &StealthRoad::mV6, aLaunchHasIPv6);
}

bool StealthContextHasIPv6(uint32_t aUserContextId) {
  return StealthFamilyOfContext(StealthOwnProxyRoadOf(aUserContextId, nullptr),
                                &StealthRoad::mV6, StealthLaunchExitHasIPv6());
}

bool StealthContextIPv6Of(uint32_t aUserContextId, nsACString& aAddress) {
  aAddress.Truncate();
  // The road of the context's own proxy when it has one (the rule of
  // StealthContextHasIPv6); any other context, including one whose own entry is
  // the direct line, has the road of the browser, the entry "*".
  Maybe<StealthRoad> browserWide;
  const Maybe<StealthRoad> ownProxy =
      StealthOwnProxyRoadOf(aUserContextId, nullptr, &browserWide);
  const Maybe<StealthRoad>& road = ownProxy.isSome() ? ownProxy : browserWide;
  if (road.isNothing() || !road->mV6) {
    return false;
  }
  aAddress = road->mV6Address;
  return true;
}

bool StealthLaunchExitHasIPv4() { return StealthLaunchExit().mHasIPv4; }

bool StealthExitHasIPv4ForTests(uint32_t aUserContextId,
                                const nsACString& aRoads, bool aLaunchHasIPv4) {
  return StealthFamilyOfContext(StealthOwnProxyRoadOf(aUserContextId, &aRoads),
                                &StealthRoad::mV4, aLaunchHasIPv4);
}

bool StealthContextHasIPv4(uint32_t aUserContextId) {
  return StealthFamilyOfContext(StealthOwnProxyRoadOf(aUserContextId, nullptr),
                                &StealthRoad::mV4, StealthLaunchExitHasIPv4());
}

bool StealthExitHasFamilyOf(const NetAddr& aAddr, bool aExitHasIPv4,
                            bool aExitHasIPv6) {
  return (aAddr.raw.family == AF_INET && aExitHasIPv4) ||
         (aAddr.raw.family == AF_INET6 && aExitHasIPv6);
}

bool StealthExitFamilyFirst(const nsTArray<NetAddr>& aAddrs, bool aExitHasIPv4,
                            bool aExitHasIPv6, nsTArray<NetAddr>* aOut) {
  nsTArray<NetAddr> ordered(aAddrs.Length());
  bool changed = false;
  bool sawOther = false;
  for (const NetAddr& addr : aAddrs) {
    if (StealthExitHasFamilyOf(addr, aExitHasIPv4, aExitHasIPv6)) {
      ordered.AppendElement(addr);
      changed = changed || sawOther;
    } else {
      sawOther = true;
    }
  }
  if (!changed) {
    return false;
  }
  for (const NetAddr& addr : aAddrs) {
    if (!StealthExitHasFamilyOf(addr, aExitHasIPv4, aExitHasIPv6)) {
      ordered.AppendElement(addr);
    }
  }
  *aOut = std::move(ordered);
  return true;
}

nsresult StealthNextAddrOfTheExit(nsIDNSAddrRecord* aRecord, uint16_t aPort,
                                  bool aExitHasIPv4, bool aExitHasIPv6,
                                  NetAddr* aAddr) {
  bool any = false;
  nsresult rv = NS_ERROR_NOT_AVAILABLE;
  NetAddr addr;
  while (NS_SUCCEEDED(rv = aRecord->GetNextAddr(aPort, &addr))) {
    any = true;
    if (StealthExitHasFamilyOf(addr, aExitHasIPv4, aExitHasIPv6)) {
      *aAddr = addr;
      return NS_OK;
    }
  }
  return any ? NS_ERROR_CONNECTION_REFUSED : rv;
}

}  // namespace mozilla::net
