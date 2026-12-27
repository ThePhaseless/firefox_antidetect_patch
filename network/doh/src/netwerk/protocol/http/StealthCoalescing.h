/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthCoalescing_h
#define mozilla_net_StealthCoalescing_h

// STEALTH-HOOK(network/doh)

#include "nsError.h"
#include "nsTArrayForwardDeclare.h"

class nsIDNSAddrRecord;

/*
 * One HTTP/2 connection for a site behind a proxy, which is what a browser with no proxy has.
 *
 * WHAT A SERVER AND A PAGE READ. A page that asks a new name for six things at once makes the browser open six connections. With no proxy each of
 * them has a key made of the address it goes to (ConnectionEntry::mCoalescingKeys): when the first is ready the others are found to be doubles of
 * it, their requests move to the first and they close with no request on them. The same key puts on one connection two names that have one
 * address and a certificate that covers both. Behind any proxy Mozilla makes no key (ConnectionEntry::MaybeProcessCoalescingKeys gives up where
 * UsingProxy() is true, because a browser that sends the name to a proxy does not know the address), so every double is used: the server sees six
 * connections with one request each, and the page sees six connect times in its resource timings where a browser with no proxy has one. One
 * visit is enough to tell.
 *
 * WHAT IS KNOWN HERE. The model is a user at the exit of the proxy, and the session does know the address: the browser resolves the name with the
 * DoH of the session before the connection goes on (StealthConnectTarget.h). So the connections behind a proxy have their keys:
 *  - From the address of the SITE, never from the one of the proxy. On a road that accepts addresses through SOCKS the socket resolved the name
 *    itself and has the record. Everywhere else the record is in the cache of the DNS service, put there by the lookup of the session, and it is
 *    read from there (RESOLVE_OFFLINE: a read never starts a lookup). Nothing of it is kept by this file.
 *  - Made by Mozilla. The function that makes the keys of a connection with no proxy is called on the description of this connection with its
 *    proxy taken away, and what it answers is the key of the user at the exit.
 *  - With the road in them. To that text is added what the hash key of a connection says of its proxy (kind, host, port, user, digest of the
 *    password, isolation key, who resolves the name) and of its context. Mozilla joins a connection whose host is the one asked for without looking
 *    at the certificate (Http2Session::RealJoinConnection), so a key that said nothing of the road would put on one connection a host that is
 *    excluded from the proxy and one that goes through it, or the hosts of two proxies of one context. Two sessions are told apart by the user
 *    context id, which is in Mozilla's text already.
 *
 * With Happy Eyeballs (that SOCKS5 proxy, addresses sent) the attempt has the addresses of the origin itself, and the keys are made from those
 * (StealthCoalescingKeysOfAttempt), where Mozilla makes them: when its two lookups are over.
 *
 * WHEN. Where a browser with no proxy makes them: at the first connection of the entry whose lookup is over, before the CONNECT is written
 * (DnsAndConnectSocket::OnTransportStatus, NS_NET_STATUS_CONNECTING_TO); the requests that wait on the entry are then offered the connection that
 * is already there (ProcessSpdyPendingQ). On a road that sends the name a speculative connection does not wait for the lookup, so at that point the
 * address may not be known yet: there the keys are made when the lookup ends, before the requests that waited for it go on (LookupEnded).
 *
 * WHERE THERE IS NO KEY, and the doubles are used as before:
 *  - the session declared no road through a proxy for the user context (StealthContextHasProxy): with the engine off Mozilla's behaviour holds;
 *  - the address is not known: the DoH gave no answer, or the road resolves nothing (StealthRoute::mBrowserResolvesTheOrigin is false);
 *  - an HTTPS or a MASQUE proxy: the first HTTP/2 session of such a connection is the one with the PROXY, reported under the entry of the site
 *    before it is moved (nsHttpConnection::StartSpdy), and with a key it would be taken for a connection to the site;
 *  - the connection of the DoH server, which no page asks for.
 *
 * THE ADDRESS OF A CONNECTION WHOSE PROXY WAS TOLD THE NAME is not known, only what the session resolved is: the first address of the entry of a
 * family the exit has. The proxy may have gone to another one. Two names are joined only when the certificate the server showed covers both, and a
 * server that does not serve the second name answers 421, which Mozilla repeats on a connection of its own.
 */

namespace mozilla::net {

class ConnectionEntry;
class HttpConnectionBase;
class nsHttpConnectionInfo;
class nsHttpConnectionMgr;
union NetAddr;

// ConnectionEntry::MaybeProcessCoalescingKeys(nsIDNSAddrRecord*, bool), first statement. True: aEnt is behind a proxy and has just been given its
// keys (the caller goes on as after keys of its own). False: it has no proxy, or no key can be made; Mozilla's code goes on, and behind a proxy it
// makes none. aSocketRecord is the record of the socket: the site's behind a SOCKS proxy that is sent an address, the proxy's behind an HTTP one,
// null where the socket resolved nothing. Socket thread.
bool StealthCoalescingKeys(ConnectionEntry* aEnt, nsIDNSAddrRecord* aSocketRecord, bool aIsHttp3);

// ConnectionEntry::MaybeProcessCoalescingKeys(const nsTArray<NetAddr>&, bool), first statement. A connection with Happy Eyeballs behind a proxy (the
// SOCKS5 proxy of the session that is sent addresses) does not go through the record above: the attempt hands the addresses of the origin that it
// resolved itself. True: they made the keys of aEnt. False for every connection without Happy Eyeballs, whose addresses here are those of a socket,
// the PROXY's behind an HTTP one. Socket thread.
bool StealthCoalescingKeysOfAttempt(ConnectionEntry* aEnt, const nsTArray<NetAddr>& aAddresses, bool aIsHttp3);

// nsHttpConnectionMgr::FindCoalescableConnection, where the address of a connection that has the key is looked for among the addresses of the
// entry: *aRv and *aAddr are what aConn->GetPeerAddr has just given. Behind a proxy that has the connection the peer of the socket is the proxy: they
// become the address of the site the connection stands for, or an error where it is not known. Anywhere else they stay. Socket thread.
void StealthSiteAddrOf(HttpConnectionBase* aConn, NetAddr* aAddr, nsresult* aRv);

// What needs the entries of the connection manager (nsHttpConnectionMgr has it as a friend).
class StealthCoalescing final {
 public:
  StealthCoalescing() = delete;

  // The lookup of the origin of aCi is over, and the requests that waited for it have not gone on yet (FinishForManager, StealthConnectTarget.cpp). An
  // entry that has a connection, or one on its way, and no key gets its keys now: the connection started before the address was known. An entry with
  // neither is left alone: its first connection makes them, where a browser with no proxy does. Socket thread.
  static void LookupEnded(nsHttpConnectionMgr* aMgr, nsHttpConnectionInfo* aCi);

  // The address of the site for a connection that belongs to the proxy: the first one of its entry of a family the exit has.
  static nsresult AddressAtTheExit(nsHttpConnectionInfo* aCi, NetAddr* aAddr);
};

}  // namespace mozilla::net

#endif  // mozilla_net_StealthCoalescing_h
