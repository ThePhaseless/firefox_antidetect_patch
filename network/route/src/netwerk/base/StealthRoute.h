/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthRoute_h
#define mozilla_net_StealthRoute_h

#include <stdint.h>

#include "mozilla/Maybe.h"
#include "nsString.h"

namespace mozilla::net {

/**
 * How a destination is reached through a road. This file is the one place that
 * says it; the code that connects and the code that holds a connection for a
 * lookup ask StealthRouteFor and do what it answers.
 *
 * A ROAD is the record the core measures for one proxy, or for the direct line
 * of the machine: the kind of the proxy (HTTP, SOCKS4, SOCKS5, or none), which
 * forms of destination the proxy accepts in a tunnel (a name, an address, the
 * port 80) and what the exit behind it has (IPv4, IPv6, UDP). The roads of a
 * browser travel in one value, the registry of the roads (StealthRoadFrom): one
 * entry for the browser as a whole and one for each context that has a proxy of
 * its own. A road is a fact of the proxy, measured once; nothing here guesses
 * it from the destination that happens to be asked for.
 *
 * THE RULE. With no proxy (the direct line, as the retail Firefox) the system
 * resolves, nothing waits for a lookup of ours, the proxy receives nothing,
 * and the families are those of the line. With a proxy (the kind the road
 * carries):
 *  - The names are resolved by the session's own resolver (DNS over HTTPS), so
 *    the lookup is the one the declared line makes and not one of the host.
 *  - The proxy may receive an address of a family only when the road accepts
 *    addresses and the exit has that family: an IPv6 address is never sent to
 *    an exit that has no IPv6, nor an IPv4 one to an exit that has no IPv4.
 *  - A typed entry with no form token (the core could not measure the exit, so
 *    every form is unmeasured) is the road nothing was measured on, not a
 *    malformed one: the proxy receives what the retail Firefox sends to that
 *    kind of proxy. Refusing such a road would ask the environment of the
 *    user more than the retail does. HTTP and SOCKS5 accept no address on it,
 *    so they receive the name (the host of the CONNECT of an HTTP proxy, and
 *    network.proxy.socks5_remote_dns, true in the retail).
 *  - A SOCKS4 proxy never receives a name, measured or not: the retail
 *    resolves itself and sends the IPv4 address (network.proxy.socks_remote_dns
 *    is false), and SOCKS4 has no IPv6. So it receives an IPv4 address when
 *    the exit has IPv4, and no form of ours otherwise; nothing waits, the
 *    transport resolves, as on any SOCKS road that receives addresses.
 *  - The families are those of the exit.
 *  - The route does not say where datagrams go: the proxy info of the session
 *    does (udpFlagFor, juggler/SessionRoute.js), from the same fact of the
 *    core: through a SOCKS5 relay only, and only when the line has UDP whole.
 *  - A request to an http:// URL goes to an HTTP proxy in a tunnel to port 80
 *    only where the proxy accepts that tunnel, and in Mozilla's absolute form
 *    (the request line carries the whole URL) otherwise. The route does not
 *    carry it: the proxy info of the session does (tunnelFlagFor,
 *    juggler/SessionRoute.js), from the road's forms. SOCKS has no
 *    such form: it always tunnels.
 *  - By what is asked for:
 *      A name: through an HTTP proxy the connection waits for our own lookup of
 *        the name to finish. Through SOCKS it waits only when the proxy
 *        receives the name (the road does not accept an address); on a SOCKS
 *        road that accepts addresses nothing waits, the address comes from the
 *        lookup the transport itself makes. The proxy receives the name, not an
 *        address, when the road does not accept an address (the lookup is made
 *        and its answer is kept for the page, but the proxy is told the name);
 *        when the road accepts addresses, it receives the address the lookup
 *        gave.
 *        The one exception is a road whose DoH did not answer when the road was
 *        born (the token doh-none, StealthRoad::mDoHNone) and that sends the
 *        name, or accepts it beside the address: the retail browser behind that proxy sends the name and waits
 *        for no lookup of its own, so there nothing waits and the browser does
 *        not resolve the origin at all (mHoldForLookup and
 *        mBrowserResolvesTheOrigin are false): Mozilla's strategy of the proxy
 *        stands, with no lookup of the origin, no HTTPS record and no check of
 *        the CNAME. The proxy is told the name as before and the resolver stays
 *        the session's. For a name, a road that accepts both forms has the
 *        name alone from then on (an address would come from a lookup that
 *        never answers), and a road with no name form does not change (it
 *        sends an address, and its lookup is the transport's).
 *      A literal address written in the URL: nothing is looked up and nothing
 *        waits. The literal goes as it is written, and the token doh-none
 *        changes nothing: a literal needs no lookup, so it keeps the address
 *        form and the local refusal of a family the exit lacks. Juggler gives
 *        a literal of a SOCKS road the flag of a road whose DoH answered
 *        (SessionRoute.proxyInfoForChannel). On a road that accepts only
 *        names the proxy refuses it, and Mozilla's own error stays, as it does
 *        for any user of such a proxy.
 *      The DoH server itself: nothing waits, because the channel that carries
 *        the DoH cannot wait for the DoH. Its bootstrap is one IPv4 literal,
 *        so the proxy receives that address only when the road accepts
 *        addresses and the exit has IPv4; an exit with no IPv4, or a road that
 *        refuses addresses, reaches it by name, except through SOCKS4, which
 *        never sends a name.
 *
 * PER ROAD, NOT PER DESTINATION. Whether the proxy receives a name or an
 * address for a name is decided by the road and by nothing else: the same
 * answer on SOCKS and on HTTP CONNECT, for the page's hosts and for any other.
 * A rule per destination (this host by name, that one by address, according to
 * what the host is or what it resolved to) would make the proxy see a mix that
 * no browser sends through that proxy, and a site on the other side of the
 * proxy can tell. What a road accepts is measured, so the rule only follows it.
 *
 * THE DOH SERVER IS A DESTINATION LIKE THE OTHERS. It goes through the same
 * road by the same rule; what is special is only what it knows about itself:
 * the DoH has nothing to resolve it with, so it is told by one IPv4 literal
 * and does not wait. That is why its case is a third value of the destination
 * and not a branch around the rule: the road decides whether the literal can
 * be used (the road accepts addresses and the exit has IPv4), and if it
 * cannot, the name is sent, as it would be for any other name.
 */

// The kind of the proxy of a road, from the type token of its entry.
enum class StealthRouteProxy : uint8_t { kNone, kHttp, kSocks4, kSocks5 };

// One road = the record the core measures for one proxy (or the direct line):
// the kind of the proxy, the forms the proxy accepts, and the exit.
struct StealthRoad {
  // The kind of the proxy; kNone is the direct line of the machine.
  StealthRouteProxy mProxy = StealthRouteProxy::kNone;
  // The proxy accepts a tunnel to a NAME (SOCKS ATYP 3; HTTP CONNECT host:port).
  bool mName = false;
  // The proxy accepts a tunnel to an ADDRESS (SOCKS ATYP 1/4; CONNECT 192.0.2.1:443
  // or [v6]:443).
  bool mAddress = false;
  // The exit (the line) has IPv4.
  bool mV4 = false;
  // The exit has IPv6: true exactly when the road carries the address of the
  // exit (mV6Address), so the family and the address cannot disagree.
  bool mV6 = false;
  // The IPv6 address of the exit, in its canonical text: the address the core
  // measured once, which the host IPv6 entry of a PeerConnection takes
  // (StealthContextIPv6Of). Empty when the exit has no IPv6.
  nsCString mV6Address;
  // The DoH of this road did not answer when the road was born: the confirmation of the DoH of the session through this proxy (the one
  // Mozilla makes in mode 2, one NS query for network.trr.confirmationNS, StealthConfirmTheDoHOfAContext, netwerk/dns/StealthTRRWarm.h)
  // ended with no answer. Written by Juggler in the entry as the token `doh-none`; the absence of the token is "confirmed, or not
  // applicable, or not tried yet". A fact of the road like the others, read in one place (StealthRouteFor).
  bool mDoHNone = false;
};

/**
 * The road of a context, from the text of the registry of the roads. Pure, any
 * thread.
 *
 * The grammar is strict, because one writer produces it exactly, so anything
 * else is malformed:
 *   value = [ entry *( ";" entry ) ]
 *           no whitespace anywhere, no empty entry (so no leading or trailing
 *           ";"); the empty value is no road yet, not a malformed one
 *   entry = key "=" token *( "," token )
 *   key   = "*" (the road of the browser as a whole: every context with no
 *           entry of its own) or a decimal uint32 user context id: digits
 *           only, no sign, no leading zero except "0" itself, at most
 *           4294967295
 *   token = http | socks4 | socks5 (the kind of the proxy, at most one in an
 *           entry, sets mProxy), or name | address | v4 | udp |
 *           doh-none (each at most once in an entry; each sets the field of
 *           the same name, doh-none sets mDoHNone), or
 *           v6:<address> (at most once; the exit has IPv6 and this is its
 *           address: it sets mV6 and mV6Address). Juggler writes doh-none
 *           last (type, name, address, v4, v6:<address>, udp,
 *           doh-none); the reader takes the words in any order. On an entry
 *           with no kind of proxy (the direct line) it is read and has no
 *           effect.
 *   address = an IPv6 address in text (hex digits, ":" and "."), which
 *           PR_StringToNetAddr reads as IPv6 and which is not the unspecified
 *           address, the loopback nor an IPv4-mapped one. A bare "v6" is
 *           malformed: the core measures the address of the exit once, writes
 *           it here, and the engine takes the IPv6 host address of a
 *           PeerConnection from here and from nowhere else. mV6Address is the
 *           canonical text of the address.
 * An entry has at least one of v4 and v6 (an exit has a family). An entry with
 * a kind of proxy needs no form token: a typed entry with none of name,
 * address is the road nothing was measured on (the core could not
 * measure the exit), it is well formed, and the proxy receives the name, as the
 * retail Firefox sends it. An entry with no kind is the direct line: the forms
 * it lists are neither required nor forbidden. A key appears at most once in
 * the value. If any entry is malformed the whole value is malformed and the
 * answer is Nothing for every id: a value is never read in part. The empty
 * value is no road for any id (Nothing) and is NOT malformed.
 *
 * Otherwise the answer is the entry whose key is the decimal id of the context;
 * if there is none, the entry "*"; if there is none either, Nothing. When
 * aOwnEntry is given, it is set to true when the answer is the entry of the id
 * and to false otherwise (the entry "*", or Nothing).
 *
 * aMalformed, when given, tells a malformed value from the two other ways to
 * get Nothing: it is set to true when the value breaks the grammar (Nothing for
 * every id) and to false otherwise (the empty value, or a well-formed value
 * with no entry for the id and no "*").
 *
 * aBrowserWide, when given, is set to the entry "*" of the value (Nothing when
 * there is none, or when the value is empty or malformed), whatever the answer
 * is: the road of the browser as a whole, which a context whose own entry is
 * the direct line (no kind of proxy) still has behind it.
 *
 * The rule for the readers. A malformed value is a fault of the writer, never
 * a road. The reader that decides whether a context has a proxy
 * (StealthContextHasProxy) takes a malformed value as a proxy for every
 * context, so that a fault of the writer never sends a lookup to the system
 * resolver nor leaves a context without its proxy. The exit families
 * (StealthExitFamily.cpp) read it as no entry: the families of the launch.
 */
mozilla::Maybe<StealthRoad> StealthRoadFrom(
    const nsACString& aRoads, uint32_t aUserContextId,
    bool* aOwnEntry = nullptr, bool* aMalformed = nullptr,
    mozilla::Maybe<StealthRoad>* aBrowserWide = nullptr);

/**
 * A copy of the pref network.trr.stealth.roads, read under the lock of its
 * DataMutex: the one reading of the pref in the engine. Any thread.
 */
nsCString StealthDeclaredRoads();

/**
 * The road of a context from the pref (StealthDeclaredRoads handed to
 * StealthRoadFrom). aOwnEntry, aMalformed and aBrowserWide as in
 * StealthRoadFrom. Any thread. The session resolver asks the pref for a yes or
 * no instead, with StealthContextHasProxy (netwerk/dns/StealthSessionResolver.cpp).
 */
mozilla::Maybe<StealthRoad> StealthRoadOf(
    uint32_t aUserContextId, bool* aOwnEntry = nullptr,
    bool* aMalformed = nullptr,
    mozilla::Maybe<StealthRoad>* aBrowserWide = nullptr);

enum class StealthRouteDestination : uint8_t {
  kName,          // a host name
  kAddress,       // a literal address written in the URL
  kTheDoHServer,  // the server of the DoH of the session
};

struct StealthRoute {
  // The connection waits for our own lookup to finish.
  bool mHoldForLookup = false;
  // The browser resolves the origin itself, with the DoH of the session, for the page: the strategy of the channel is ORIGIN, the HTTPS
  // record is asked, the CNAME is checked. True everywhere but one place: a name on a road that sends the name whose DoH did not answer
  // (doh-none), where the retail browser leaves the name to the proxy and resolves nothing. Read in one place per consumer
  // (StealthChannelResolvesTheOrigin and SessionDoHResolvesTheOriginOf, netwerk/protocol/http/StealthConnectTarget.cpp).
  bool mBrowserResolvesTheOrigin = true;
  // The proxy receives the name (after our lookup), not an address.
  bool mNameToProxy = false;
  // An HTTP road with the name form: a connection whose lookup did not answer goes on by name, which this proxy takes. The time the
  // lookups of the session get on a road follows from this and from mNameToProxy (StealthTRRApplyContext).
  bool mNameFallback = false;
  // The proxy may receive an IPv4 address.
  bool mAddressV4 = false;
  // The proxy may receive an IPv6 address.
  bool mAddressV6 = false;
  // The line the machine declares has IPv6 (the family the CONNECT prefers).
  bool mFamilyV6 = false;
};

/**
 * The one rule of how a destination is reached through a road, as described at
 * the top of this file. Pure, any thread.
 */
StealthRoute StealthRouteFor(const StealthRoad& aRoad,
                             StealthRouteDestination aDestination);

/**
 * Whether the proxy of ONE entry of the registry is told the name: the answer
 * StealthRouteFor gives for the road of that entry, for the DoH server when
 * aTheDoHServer and for a name otherwise (mNameToProxy). This is the one
 * implementation Juggler asks, through XPCOM (nsIJugglerExitReflex), when it
 * builds the proxy info of a SOCKS record, so that the flag the proxy info
 * carries is the one the engine's connection follows.
 *
 * aEntry is one entry without its key, as Juggler writes it: tokens only (for
 * example "socks5,name,v4"). It is read as the value "0=" + aEntry by
 * StealthRoadFrom, so the grammar is the registry's. An aEntry that holds ";"
 * or "=" is not one entry and is malformed. A malformed entry sets *aMalformed
 * to true and the answer is false; otherwise *aMalformed is false. An entry
 * with no kind of proxy is the direct line, and answers false. Pure, any
 * thread.
 */
bool StealthNameGoesToTheProxy(const nsACString& aEntry, bool aTheDoHServer,
                               bool* aMalformed);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthRoute_h
