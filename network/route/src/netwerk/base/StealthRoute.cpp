/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthRoute.h"

#include <string.h>

#include <iterator>

#include "mozilla/StaticPrefs_network.h"
#include "mozilla/net/DNS.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla::net {

namespace {

// One token of an entry and the field of the road it sets.
struct StealthRoadToken {
  const char* mWord;
  bool StealthRoad::* mField;
};

constexpr StealthRoadToken kStealthRoadTokens[] = {
    {"name", &StealthRoad::mName},   {"address", &StealthRoad::mAddress},
    {"v4", &StealthRoad::mV4},     {"doh-none", &StealthRoad::mDoHNone},
};

// The token of the IPv6 family of the exit: "v6:" and the address. It is no
// entry of the table above because it carries a value; a bare "v6" is no word
// of the grammar.
constexpr char kStealthRoadV6Prefix[] = "v6:";
constexpr size_t kStealthRoadV6PrefixLength = sizeof(kStealthRoadV6Prefix) - 1;

// One token of an entry that names the kind of the proxy.
struct StealthRoadKind {
  const char* mWord;
  StealthRouteProxy mProxy;
};

constexpr StealthRoadKind kStealthRoadKinds[] = {
    {"http", StealthRouteProxy::kHttp},
    {"socks4", StealthRouteProxy::kSocks4},
    {"socks5", StealthRouteProxy::kSocks5},
};

// The key of an entry: "*", or a decimal uint32 in its one canonical spelling
// (digits only, no sign, no leading zero except "0" itself, at most
// 4294967295). Sets *aStar for "*" and *aId otherwise.
bool StealthRoadParseKey(const char* aBegin, const char* aEnd, bool* aStar,
                         uint32_t* aId) {
  size_t length = aEnd - aBegin;
  if (length == 0) {
    return false;
  }
  if (length == 1 && *aBegin == '*') {
    *aStar = true;
    return true;
  }
  if (length > 10 || (length > 1 && *aBegin == '0')) {
    return false;
  }
  uint64_t value = 0;
  for (const char* c = aBegin; c < aEnd; ++c) {
    if (*c < '0' || *c > '9') {
      return false;
    }
    value = value * 10 + uint64_t(*c - '0');
  }
  if (value > UINT32_MAX) {
    return false;
  }
  *aStar = false;
  *aId = uint32_t(value);
  return true;
}

// The address of a "v6:<address>" token, in the canonical text. The one rule of
// what the address of an exit is: an IPv6 address in text (nothing but hex
// digits, ":" and "." in it) that NSPR reads as IPv6, which is not the
// unspecified address, the loopback nor an IPv4-mapped one (none of them is the
// address of an exit a PeerConnection can have as its host address).
bool StealthRoadParseV6Address(const char* aBegin, const char* aEnd,
                               nsCString* aCanonical) {
  if (aBegin == aEnd) {
    return false;
  }
  for (const char* c = aBegin; c < aEnd; ++c) {
    const bool hex = (*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f') ||
                     (*c >= 'A' && *c <= 'F');
    if (!hex && *c != ':' && *c != '.') {
      return false;
    }
  }
  NetAddr addr;
  if (NS_FAILED(addr.InitFromString(nsDependentCSubstring(aBegin, aEnd)))) {
    return false;
  }
  if (addr.raw.family != AF_INET6 || addr.IsIPAddrAny() ||
      addr.IsLoopbackAddr() || addr.IsIPAddrV4Mapped()) {
    return false;
  }
  // The size ToStringBuffer asks of the platform for an IPv6 address (65 on
  // Windows): a shorter buffer is refused there, whatever the address is.
  char text[kIPv6CStrBufSize];
  if (!addr.ToStringBuffer(text, sizeof(text))) {
    return false;
  }
  aCanonical->Assign(text);
  return true;
}

// The tokens of an entry, split on ",": each one a known word, none twice, none
// empty, at most one of them the kind of the proxy. Sets the fields of *aRoad.
bool StealthRoadParseTokens(const char* aBegin, const char* aEnd,
                            StealthRoad* aRoad) {
  bool seen[std::size(kStealthRoadTokens)] = {};
  const char* p = aBegin;
  for (;;) {
    const char* comma = static_cast<const char*>(memchr(p, ',', aEnd - p));
    const char* tokenEnd = comma ? comma : aEnd;
    size_t length = tokenEnd - p;
    if (length > kStealthRoadV6PrefixLength &&
        !memcmp(p, kStealthRoadV6Prefix, kStealthRoadV6PrefixLength)) {
      // The value of the token has no "," in it (the split is on it), so the
      // address runs to the end of the token.
      if (aRoad->mV6 ||
          !StealthRoadParseV6Address(p + kStealthRoadV6PrefixLength, tokenEnd,
                                     &aRoad->mV6Address)) {
        return false;
      }
      aRoad->mV6 = true;
      if (!comma) {
        return true;
      }
      p = comma + 1;
      continue;
    }
    bool known = false;
    for (const StealthRoadKind& kind : kStealthRoadKinds) {
      if (length == strlen(kind.mWord) && !memcmp(p, kind.mWord, length)) {
        if (aRoad->mProxy != StealthRouteProxy::kNone) {
          return false;
        }
        aRoad->mProxy = kind.mProxy;
        known = true;
        break;
      }
    }
    for (size_t i = 0; !known && i < std::size(kStealthRoadTokens); ++i) {
      const char* word = kStealthRoadTokens[i].mWord;
      if (length == strlen(word) && !memcmp(p, word, length)) {
        if (seen[i]) {
          return false;
        }
        seen[i] = true;
        aRoad->*(kStealthRoadTokens[i].mField) = true;
        known = true;
        break;
      }
    }
    if (!known) {
      return false;
    }
    if (!comma) {
      return true;
    }
    p = comma + 1;
  }
}

// One entry: key "=" tokens. An exit has a family, and that is all that is
// asked: a road with a proxy and no form token is the road nothing was
// measured on, and it goes by name (StealthRouteFor), as the retail does.
bool StealthRoadParseEntry(const char* aBegin, const char* aEnd, bool* aStar,
                           uint32_t* aId, StealthRoad* aRoad) {
  const char* equals =
      static_cast<const char*>(memchr(aBegin, '=', aEnd - aBegin));
  if (!equals) {
    return false;
  }
  if (!StealthRoadParseKey(aBegin, equals, aStar, aId) ||
      !StealthRoadParseTokens(equals + 1, aEnd, aRoad)) {
    return false;
  }
  return aRoad->mV4 || aRoad->mV6;
}

// The answer of a malformed value: Nothing, and *aMalformed set when given.
mozilla::Maybe<StealthRoad> StealthRoadMalformed(bool* aMalformed) {
  if (aMalformed) {
    *aMalformed = true;
  }
  return mozilla::Nothing();
}

}  // namespace

mozilla::Maybe<StealthRoad> StealthRoadFrom(
    const nsACString& aRoads, uint32_t aUserContextId, bool* aOwnEntry,
    bool* aMalformed, mozilla::Maybe<StealthRoad>* aBrowserWide) {
  if (aOwnEntry) {
    *aOwnEntry = false;
  }
  if (aBrowserWide) {
    *aBrowserWide = mozilla::Nothing();
  }
  if (aMalformed) {
    *aMalformed = false;
  }
  // The empty value is no road yet, not a malformed one.
  if (aRoads.IsEmpty()) {
    return mozilla::Nothing();
  }
  const char* p = aRoads.BeginReading();
  const char* end = p + aRoads.Length();
  mozilla::Maybe<StealthRoad> own;
  mozilla::Maybe<StealthRoad> browserWide;
  bool seenBrowserWide = false;
  AutoTArray<uint32_t, 8> seenIds;
  // The whole value is read before anything is answered: one malformed entry,
  // wherever it is, gives no road to any context and marks the value malformed.
  for (;;) {
    const char* semicolon =
        static_cast<const char*>(memchr(p, ';', end - p));
    const char* entryEnd = semicolon ? semicolon : end;
    bool star = false;
    uint32_t id = 0;
    StealthRoad road;
    if (!StealthRoadParseEntry(p, entryEnd, &star, &id, &road)) {
      return StealthRoadMalformed(aMalformed);
    }
    if (star) {
      if (seenBrowserWide) {
        return StealthRoadMalformed(aMalformed);
      }
      seenBrowserWide = true;
      browserWide = mozilla::Some(road);
    } else {
      if (seenIds.Contains(id)) {
        return StealthRoadMalformed(aMalformed);
      }
      seenIds.AppendElement(id);
      if (id == aUserContextId) {
        own = mozilla::Some(road);
      }
    }
    if (!semicolon) {
      break;
    }
    p = semicolon + 1;
  }
  if (aBrowserWide) {
    *aBrowserWide = browserWide;
  }
  if (own.isSome()) {
    if (aOwnEntry) {
      *aOwnEntry = true;
    }
    return own;
  }
  return browserWide;
}

nsCString StealthDeclaredRoads() {
  auto declared = StaticPrefs::network_trr_stealth_roads();
  return *declared;
}

mozilla::Maybe<StealthRoad> StealthRoadOf(
    uint32_t aUserContextId, bool* aOwnEntry, bool* aMalformed,
    mozilla::Maybe<StealthRoad>* aBrowserWide) {
  return StealthRoadFrom(StealthDeclaredRoads(), aUserContextId, aOwnEntry,
                         aMalformed, aBrowserWide);
}

StealthRoute StealthRouteFor(const StealthRoad& aRoad,
                             StealthRouteDestination aDestination) {
  const StealthRouteProxy proxy = aRoad.mProxy;
  StealthRoute route;
  route.mFamilyV6 = aRoad.mV6;
  if (proxy == StealthRouteProxy::kNone) {
    // The direct line, as the retail: the system resolves, nothing waits and
    // the proxy receives nothing. The destination does not matter.
    return route;
  }
  // SOCKS4 carries an IPv4 address and nothing else, whatever forms were
  // measured, as the retail sends it: network.proxy.socks_remote_dns is false
  // (no name), and the protocol has no IPv6.
  const bool socks4 = proxy == StealthRouteProxy::kSocks4;
  // A road that takes both forms and whose DoH did not answer when it was born has
  // the name alone for a name: an address would come from a lookup that never
  // answers. A literal needs no lookup, so it keeps the address form of the road,
  // and with it the local refusal of a family the exit lacks.
  const bool address =
      socks4 ||
      (aRoad.mAddress && !(aDestination == StealthRouteDestination::kName &&
                           aRoad.mDoHNone && aRoad.mName));
  route.mAddressV4 = address && aRoad.mV4;
  route.mAddressV6 = !socks4 && address && aRoad.mV6;
  switch (aDestination) {
    case StealthRouteDestination::kName:
      // Decided per road, never per destination. Through an HTTP proxy the
      // connection waits for the lookup; through SOCKS only when the proxy
      // receives the name, because a SOCKS road that accepts addresses takes
      // its address from the lookup of the transport. SOCKS4 never receives
      // a name.
      route.mNameToProxy = !address;
      route.mHoldForLookup =
          proxy == StealthRouteProxy::kHttp || route.mNameToProxy;
      route.mNameFallback = proxy == StealthRouteProxy::kHttp && aRoad.mName;
      // The DoH of the road did not answer when the road was born, and the
      // proxy is told the name: the retail browser behind that proxy waits for
      // no lookup of its own and resolves nothing, so nothing waits and the
      // browser does not resolve the origin (mNameToProxy stays:
      // the lookups of the session still go to its DoH, and the proxy is told
      // the name). A road with no name form keeps its route: it sends an address,
      // and its lookup is the transport's.
      if (aRoad.mDoHNone && route.mNameToProxy) {
        route.mHoldForLookup = false;
        route.mBrowserResolvesTheOrigin = false;
      }
      break;
    case StealthRouteDestination::kAddress:
      // The literal goes as written; on a names-only road the proxy refuses it
      // and Mozilla's own error stays.
      route.mHoldForLookup = false;
      route.mNameToProxy = false;
      break;
    case StealthRouteDestination::kTheDoHServer:
      // The DoH channel does not wait for the DoH. Its bootstrap is one IPv4
      // literal: an exit without IPv4, or a road that refuses addresses,
      // reaches it by name, but through SOCKS4, which never sends a name.
      route.mHoldForLookup = false;
      route.mNameToProxy = !socks4 && !(aRoad.mAddress && aRoad.mV4);
      break;
  }
  return route;
}

bool StealthNameGoesToTheProxy(const nsACString& aEntry, bool aTheDoHServer,
                               bool* aMalformed) {
  if (aMalformed) {
    *aMalformed = false;
  }
  // One entry and no key: a separator or a key of its own makes it more.
  bool malformed = aEntry.FindChar(';') != kNotFound ||
                   aEntry.FindChar('=') != kNotFound;
  mozilla::Maybe<StealthRoad> road;
  if (!malformed) {
    nsAutoCString value("0="_ns);
    value.Append(aEntry);
    road = StealthRoadFrom(value, 0, nullptr, &malformed);
  }
  if (malformed || !road) {
    if (aMalformed) {
      *aMalformed = true;
    }
    return false;
  }
  return StealthRouteFor(*road, aTheDoHServer
                                    ? StealthRouteDestination::kTheDoHServer
                                    : StealthRouteDestination::kName)
      .mNameToProxy;
}

}  // namespace mozilla::net
