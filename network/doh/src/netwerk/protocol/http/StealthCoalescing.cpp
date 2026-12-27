/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh): see StealthCoalescing.h.

#include "StealthCoalescing.h"

#include <utility>

#include "ConnectionEntry.h"
#include "HttpConnectionBase.h"
#include "StealthConnectTarget.h"
#include "StealthExitFamily.h"
#include "StealthRoute.h"
#include "StealthSessionResolver.h"
#include "mozilla/Components.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/net/DNS.h"
#include "nsCOMPtr.h"
#include "nsHashKeys.h"
#include "nsHttp.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpConnectionMgr.h"
#include "nsHttpHandler.h"
#include "nsIDNSRecord.h"
#include "nsIDNSService.h"
#include "nsIProxyInfo.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsTHashSet.h"

namespace mozilla::net {

// Whether the connections of aCi can have a key (StealthCoalescing.h, "WHERE THERE IS NO KEY"; the address is asked for afterwards).
static bool RoadCanHaveAKey(const nsHttpConnectionInfo* aCi) {
  // With the engine off Mozilla's behaviour holds: a proxy the session declared no road for has no key (StealthConnectEchConfig asks the same).
  return aCi->UsingProxy() && !aCi->UsingHttpsProxy() && !aCi->IsWildCard() && !aCi->GetIsTrrServiceChannel() &&
         StealthContextHasProxy(aCi->GetOriginAttributes().mUserContextId, StealthDeclaredRoads());
}

// The proxy has the connection to the site, and the socket has only the one to the proxy: a tunnel of an HTTP proxy, and a SOCKS proxy that is told
// the name. A SOCKS proxy that is sent an address leaves it in the socket.
static bool TheProxyKnowsTheAddress(const nsHttpConnectionInfo* aCi) {
  return aCi->UsingHttpProxy() || (aCi->ProxyFlag() & nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST);
}

// The name the connection of aCi goes to: behind an HTTP proxy the one its CONNECT stands for, behind a SOCKS proxy the routed host where the
// connection info has one, because that is the host its socket is given.
static const nsCString& NameTheConnectionGoesTo(const nsHttpConnectionInfo* aCi) {
  const bool originOrConnect = aCi->UsingHttpProxy() || aCi->GetRoutedHost().IsEmpty();
  return originOrConnect ? StealthConnectNameOf(aCi) : aCi->GetRoutedHost();
}

// The addresses of the site of aCi, all of them, as the DNS service lists them; none when they are not known.
static nsTArray<NetAddr> AddressesOfTheSite(const nsHttpConnectionInfo* aCi, nsIDNSAddrRecord* aSocketRecord) {
  nsTArray<NetAddr> addresses;
  // The host of the socket is the site behind a SOCKS proxy, and the proxy behind an HTTP one, whose record is never read here.
  if (aSocketRecord && !aCi->UsingHttpProxy()) {
    (void)aSocketRecord->GetAddresses(addresses);
    return addresses;
  }
  if (!StealthRouteOfConnection(aCi).mBrowserResolvesTheOrigin) {
    return addresses;
  }
  nsCOMPtr<nsIDNSService> dns = mozilla::components::DNS::Service();
  if (!dns) {
    return addresses;
  }
  // The records the lookup of the CONNECT left (StealthConnectAsks says which they are), read with the same flags so that they are found under the
  // same key of the host resolver, and only read. The one of IPv6 comes first, as it does in the record of one lookup of both families.
  const nsTArray<StealthConnectAsk> asks =
      StealthConnectAsks(NS_HTTP_TRR_FLAGS_FROM_MODE(aCi->GetTRRMode()), aCi->GetIPv4Disabled(), aCi->GetIPv6Disabled(),
                         StaticPrefs::network_http_happy_eyeballs_enabled(), StaticPrefs::network_dns_disableIPv6());
  for (size_t i = asks.Length(); i > 0; --i) {
    nsCOMPtr<nsIDNSRecord> record;
    if (NS_FAILED(dns->ResolveNative(NameTheConnectionGoesTo(aCi), asks[i - 1].mFlags | nsIDNSService::RESOLVE_OFFLINE,
                                     aCi->GetOriginAttributes(), getter_AddRefs(record)))) {
      continue;
    }
    nsCOMPtr<nsIDNSAddrRecord> answer = do_QueryInterface(record);
    nsTArray<NetAddr> some;
    if (answer && NS_SUCCEEDED(answer->GetAddresses(some))) {
      addresses.AppendElements(some);
    }
  }
  return addresses;
}

// The connection of aCi as a browser with no proxy would describe it: everything the key of a connection is made of, and no proxy.
static already_AddRefed<nsHttpConnectionInfo> WithNoProxy(nsHttpConnectionInfo* aCi) {
  RefPtr<nsHttpConnectionInfo> direct =
      new nsHttpConnectionInfo(aCi->GetOrigin(), aCi->OriginPort(), aCi->GetNPNToken(), aCi->GetUsername(), nullptr, aCi->GetOriginAttributes(),
                               aCi->EndToEndSSL(), aCi->IsHttp3());
  return direct->Mutate()
      .SetAnonymous(aCi->GetAnonymous())
      .SetPrivate(aCi->GetPrivate())
      .SetFallbackConnection(aCi->GetFallbackConnection())
      .Finalize();
}

// The road of aCi in Mozilla's words: the hash key of a connection to any site through the same proxy, in the same context. The password is in it
// as a digest (nsHttpConnectionInfo::BuildHashKey), and a field Mozilla adds to tell two proxies apart comes with it.
static nsCString RoadOf(const nsHttpConnectionInfo* aCi) {
  RefPtr<nsHttpConnectionInfo> anySite =
      new nsHttpConnectionInfo("*"_ns, 443, ""_ns, ""_ns, aCi->ProxyInfo(), aCi->GetOriginAttributes(), /* endToEndSSL */ true);
  return nsCString(anySite->HashKey());
}

// Whether aEnt is behind a proxy, can have keys and has none yet.
static bool WantsKeys(const ConnectionEntry* aEnt) {
  return aEnt->mConnInfo && RoadCanHaveAKey(aEnt->mConnInfo) && aEnt->mCoalescingKeys.IsEmpty();
}

// aEnt wants keys (WantsKeys) and aAddresses are those of its site: Mozilla makes the keys of the connection with no proxy, the road is added.
static bool KeysAtTheExit(ConnectionEntry* aEnt, const nsTArray<NetAddr>& aAddresses, bool aIsHttp3) {
  nsHttpConnectionInfo* ci = aEnt->mConnInfo;
  // An entry with no connection and nothing in its queue, for the length of this call: it is asked for its keys and goes away.
  nsTHashSet<ConnectionEntry*> noQueue;
  RefPtr<nsHttpConnectionInfo> direct = WithNoProxy(ci);
  RefPtr<ConnectionEntry> atTheExit = new ConnectionEntry(direct, noQueue);
  if (!aEnt->AllowHttp2()) {
    atTheExit->DisallowHttp2();
  }
  if (!atTheExit->MaybeProcessCoalescingKeys(aAddresses, aIsHttp3)) {
    return false;
  }
  const nsCString road = RoadOf(ci);
  for (CoalescingKey& key : atTheExit->mCoalescingKeys) {
    key.mString.AppendLiteral("viaRoad ");
    key.mString.Append(road);
    key.mHash = HashString(key.mString);
  }
  aEnt->mCoalescingKeys = std::move(atTheExit->mCoalescingKeys);
  aEnt->mAddresses = std::move(atTheExit->mAddresses);
  return !aEnt->mCoalescingKeys.IsEmpty();
}

bool StealthCoalescingKeys(ConnectionEntry* aEnt, nsIDNSAddrRecord* aSocketRecord, bool aIsHttp3) {
  if (!WantsKeys(aEnt)) {
    return false;
  }
  const nsTArray<NetAddr> addresses = AddressesOfTheSite(aEnt->mConnInfo, aSocketRecord);
  return !addresses.IsEmpty() && KeysAtTheExit(aEnt, addresses, aIsHttp3);
}

bool StealthCoalescingKeysOfAttempt(ConnectionEntry* aEnt, const nsTArray<NetAddr>& aAddresses, bool aIsHttp3) {
  // Without Happy Eyeballs these are the addresses of a socket, and behind an HTTP proxy they are the PROXY's.
  return WantsKeys(aEnt) && aEnt->mConnInfo->GetHappyEyeballsEnabled() && !aAddresses.IsEmpty() && KeysAtTheExit(aEnt, aAddresses, aIsHttp3);
}

void StealthSiteAddrOf(HttpConnectionBase* aConn, NetAddr* aAddr, nsresult* aRv) {
  nsHttpConnectionInfo* ci = aConn->ConnectionInfo();
  // The datagrams of HTTP/3 are sent to the address of the site, through SOCKS too.
  if (!ci || !ci->UsingProxy() || aConn->UsingHttp3() || !TheProxyKnowsTheAddress(ci)) {
    return;
  }
  *aRv = StealthCoalescing::AddressAtTheExit(ci, aAddr);
}

void StealthCoalescing::LookupEnded(nsHttpConnectionMgr* aMgr, nsHttpConnectionInfo* aCi) {
  // The pref that turns the keys off for a browser with no proxy turns them off here.
  if (!aMgr || !aCi->UsingProxy() || !StaticPrefs::network_http_http2_coalesce_hostnames()) {
    return;
  }
  RefPtr<ConnectionEntry> ent = aMgr->FindConnectionEntry(aCi);
  if (!ent || ent->DnsAndConnectSocketsLength() + ent->ActiveConnsLength() + ent->IdleConnectionsLength() == 0) {
    return;
  }
  if (!StealthCoalescingKeys(ent, nullptr, false)) {
    return;
  }
  // Where the lookup was slower than a whole connection, the one that is ready was reported when the entry had no key. It is reported again, so that
  // it is found under the key, or retired when there is already one for the address.
  RefPtr<HttpConnectionBase> ready = ent->GetH2orH3ActiveConn(false, true);
  if (ready) {
    aMgr->UpdateCoalescingForNewConn(ready, ent, false);
  }
}

nsresult StealthCoalescing::AddressAtTheExit(nsHttpConnectionInfo* aCi, NetAddr* aAddr) {
  RefPtr<ConnectionEntry> ent = gHttpHandler->ConnMgr()->FindConnectionEntry(aCi);
  if (!ent) {
    return NS_ERROR_FAILURE;
  }
  const uint32_t context = aCi->GetOriginAttributes().mUserContextId;
  for (const NetAddr& addr : ent->mAddresses) {
    if (addr.raw.family == AF_INET6 ? StealthContextHasIPv6(context) : StealthContextHasIPv4(context)) {
      *aAddr = addr;
      return NS_OK;
    }
  }
  return NS_ERROR_FAILURE;
}

}  // namespace mozilla::net
