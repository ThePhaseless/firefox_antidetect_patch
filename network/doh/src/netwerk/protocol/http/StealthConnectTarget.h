/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthConnectTarget_h
#define mozilla_net_StealthConnectTarget_h

// STEALTH-HOOK(network/doh)

#include <cstdint>
#include <functional>

#include "ARefBase.h"
#include "mozilla/AlreadyAddRefed.h"
#include "mozilla/Maybe.h"
#include "mozilla/RefPtr.h"
#include "mozilla/TimeStamp.h"
#include "nsError.h"
#include "nsIDNSService.h"
#include "nsIHttpChannelInternal.h"
#include "nsString.h"
#include "nsTArray.h"

#include "StealthCoalescing.h"
#include "StealthProxyName.h"
#include "StealthTunnelCost.h"

/*
 * What the proxy of a connection is told, and what the connection waits for, is the road's (StealthRoute.h: StealthRouteFor, asked for the road
 * of the user context of the connection info and the destination it connects to). The retail Firefox sends the NAME to a proxy
 * (network.proxy.socks5_remote_dns is true, and the CONNECT of an HTTP or HTTPS proxy names the origin), and the IPv4 address through SOCKS4.
 *
 * Behind a proxy the browser resolves every name by DoH through the proxy of the context (StealthSessionResolver.h). Where the road sends the
 * name (an HTTP or HTTPS proxy on every road that does not accept addresses, a SOCKS5 proxy on a names-only or unmeasured road), the
 * transaction waits for our own lookup of the name to finish, and the proxy is then told the name: the lookup was made, and its record serves
 * the DNS phase of the page, but the CONNECT (the HTTP/1.1 request and the HTTP/2 tunnel) names the origin. Where the road accepts addresses
 * through an HTTP or HTTPS proxy, the name is resolved before the transaction reaches a connection and the answer is kept in the connection
 * info of the transaction, and the two places where Mozilla writes the name of the origin into a CONNECT of a proxy of the session write it
 * from there. The address is the first one of the answer, in its order, of a family the road gives (the families of the exit and what the road
 * accepts: StealthRoute::mAddressV4 and mAddressV6), and the connection is refused when the answer has none. A SOCKS proxy on a road that
 * accepts addresses is not held: the socket transport resolves the name, and is sent the address.
 *
 * Where the origin has an HTTPS record that sends the connection elsewhere (another host, another port), the browser connects there, as a
 * user at home does (the record is asked inside a tunnel of the session, StealthChannelAsksForTheRecordInATunnel; a page of an http://
 * origin that has the record is upgraded to https and its TLS goes to the port of the record). The connection info that adopted the record
 * has its routed host and port (nsHttpConnectionInfo::CloneAndAdoptHTTPSSVCRecord), and a tunnel of the session follows them
 * (StealthConnectFollowsTheRecord): the lookup is of the routed host (StealthConnectNameOf), and the CONNECT names its address, or its
 * name where the road sends the name, and its port (StealthConnectPortOf). The SNI, the certificate check and the Host of the request stay
 * the origin's.
 *
 * The HTTP/3 tunnel (Http3StreamTunnel::TryActivating) writes it too, but only a MASQUE proxy opens
 * one (nsHttpConnectionInfo::mIsHttp3ProxyConnection is true only for the proxy type "masque"), and Juggler's setBrowserProxy and
 * setContextProxy do not admit that type: no session has one, so that place is not hooked. Nothing else changes: the SNI, the certificate name, the Host header of the request inside the tunnel and the
 * origin of the connection info are the name, as Origin() says. Behind a proxy of the session a plain-text request is a CONNECT too
 * (the Juggler sets ALWAYS_TUNNEL_VIA_PROXY); the request that is not one, through a proxy that is not the session's, sends the
 * absolute URI and is not touched.
 *
 * The DoH server itself (a connection info of a TRR service channel) is not resolved by DoH, it would wait for itself: its CONNECT
 * goes to network.trr.bootstrapAddr when the road lets the proxy be told that address (StealthRouteFor for the DoH server), and names the
 * server otherwise.
 *
 * The connection a page asks for in advance (<link rel=preconnect>, a speculative connection of the network service) is the same
 * request. Mozilla drops it when a proxy is configured (nsIOService.cpp, IOServiceProxyCallback::OnProxyAvailable: "proxies dont do
 * speculative connect"): a browser behind a proxy, as Mozilla sees it, has nothing to gain from a connection opened ahead. The model
 * here is a user at the exit of the proxy, who opens it. StealthSpeculativeThroughProxy gives the speculative connection of an HTTP,
 * HTTPS, SOCKS5 or SOCKS4 proxy the connection info nsHttpChannel gives the request that follows (the proxy, the attributes, the
 * flags), and hands it to the connection manager: a name is held there by the guard above for the lookup, where the road sends an address and
 * where it sends the name (StealthConnectNeedsTarget), an
 * address is not held, and a connection through a SOCKS proxy on a road that accepts addresses is resolved by its socket transport, as the
 * request's is. It never goes through nsHttpHandler::SpeculativeConnectInternal: that one builds a connection info with no proxy, a connection from this host to the site itself.
 *
 * Mozilla refuses a speculative connection to a local address (RFC1918, link local, unique local): the origin of the connection info
 * when it is a literal (nsHttpConnectionInfo::HostIsLocalIPLiteral) and the socket (the DISABLE_RFC1918 flag of DnsAndConnectSocket).
 * Behind a proxy both judged the proxy, not the site: a proxy at a private address dropped every connection ahead, to any site, and a
 * proxy at a public address let one to a private site go. Here the ban judges the site: HostIsLocalIPLiteral reads the origin, the
 * socket to an HTTP or HTTPS proxy is no longer refused for the address of the proxy (the peer of that socket is the proxy, not the
 * site), and a tunnel whose resolved literal is a local address drops, as a connection with no proxy to that address does. A SOCKS
 * socket keeps the flag where its address is the site's; behind a SOCKS proxy that is sent the name it has no address, and gets none
 * (StealthConnectDisablesRfc1918). allow1918 is raised for one speculative connection:
 * the one that warms the connection of a context to the DoH server (StealthWarmTheDoHOfAContext, netwerk/dns/StealthTRRWarm.h). No page
 * asks for it, and it is the connection the first lookup of the context makes, which no ban stops (DnsAndConnectSocket::Claim raises it
 * the same way for a speculative connection a transaction claims). Every other speculative connection keeps the ban.
 */

class nsIChannel;
class nsIInterfaceRequestor;
class nsIProxyInfo;
class nsIURI;

namespace mozilla {
class OriginAttributes;
}

namespace mozilla::net {

class ConnectionEntry;
class HttpConnectionBase;
class Http2StreamTunnel;
class nsAHttpTransaction;
class nsHttpConnectionInfo;
class nsHttpConnectionMgr;
class nsHttpHandler;
class nsHttpTransaction;
class nsProxyInfo;
class SpeculativeTransaction;
struct StealthRoute;
class NullHttpTransaction;
struct TimingStruct;

enum class StealthConnectState : uint8_t {
  kNone,       // nobody asked yet
  kResolving,  // the lookup is on its way, the transaction waits
  kDone,       // asked and settled: mHost is the literal, or empty when the CONNECT names the origin
};

// One of those that wait for the lookup of a connection info: a transaction (nsHttpTransaction, held by its ARefBase: this header cannot
// see the class) or, when mTransaction is null, a speculative connection (a speculative transaction is no ARefBase): a function that gets
// the answer of the lookup and repeats the connection, or lets it drop (a fallback connection is given its callback).
struct StealthConnectHeld {
  RefPtr<ARefBase> mTransaction;
  std::function<void(nsresult)> mSpeculative;
  // True for a transaction that the manager holds nowhere (the tunnel of an HTTP/2 proxy): the end of the lookup gives it to
  // ProcessNewTransaction again. False for one that is in the pending queue of its entry, where the manager finds it.
  bool mOutOfQueue = false;
};
}  // namespace mozilla::net

// nsTArray relocates its elements with memmove unless a type says otherwise (nsTArray_RelocationStrategy, xpcom/ds/nsTArray.h). The
// std::function of MSVC keeps a pointer to its own inline buffer, so Mozilla declares it to be relocated by its move constructor
// (nsTArray.h:732, MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR_FOR_TEMPLATE(std::function)). A struct that holds one does not inherit that
// declaration: it is made here, and has to come before StealthConnectLiteral instantiates nsTArray<StealthConnectHeld>.
MOZ_DECLARE_RELOCATE_USING_MOVE_CONSTRUCTOR(mozilla::net::StealthConnectHeld)

namespace mozilla::net {

// What a connection info keeps of the lookup (nsHttpConnectionInfo::StealthConnectLiteralOf). Read and written on the socket
// thread, in the process that owns the connection manager. It is not part of the hash key and not serialized: a connection info
// made in the other process, or by a clone, starts at kNone and is settled before its transaction is dispatched.
struct StealthConnectLiteral {
  StealthConnectState mState = StealthConnectState::kNone;
  // A lookup serves one attempt at a connection. The end of the lookup sets the mark; the guard of the attempt it unblocks takes it, and a
  // transaction that stays in the pending queue after that loses it (FinishForManager). Any attempt without the mark looks the origin up
  // again, as a user at home does when a connection is opened: the address comes from the cache of the DNS, the DNS phase is its own.
  bool mJustResolved = false;
  // The address as Origin() would hold it: IPv4 dotted, IPv6 without brackets. Empty = the CONNECT names the origin.
  nsCString mHost;
  // When the lookup of this connection info started and ended: the DNS phase of the connection it opens (StealthConnectDnsPhase).
  // Null when no lookup ran on this object; a clone does not carry them.
  TimeStamp mLookupStart;
  TimeStamp mLookupEnd;
  // Who waited for that lookup: the transactions, by address (compared, never dereferenced), and how many speculative connections did. A
  // connection opened for one of them has mLookupEnd as its connectStart (StealthConnectDnsPhase), and that one leaves the list.
  nsTArray<const ARefBase*> mWaited;
  uint32_t mSpeculationsWaited = 0;
  // The transactions and the speculative connections held while the lookup runs, every one of them, in the order they reached the guard.
  // The end of the lookup takes the list and gives each its answer, once, in that order: the socket thread of Mozilla runs first what
  // reached it first, and a speculative connection that came before a transaction is not made after it.
  nsTArray<StealthConnectHeld> mHeld;
};

// Pure. True when aHost is an IPv4 or IPv6 literal (no brackets): such an origin has no name to resolve.
bool StealthConnectIsLiteral(const nsACString& aHost);

// The route of a connection: StealthRouteFor of the road of the user context of aCi (the registry of the roads, network.trr.stealth.roads)
// for the destination of the connection. The destination is the DoH server when aCi is the connection info of the TRR service channel, an
// address when the origin is a literal, a name otherwise. The kind of the proxy of the road is the registry's; a malformed registry is
// never the direct line: the road is the unmeasured one of the kind of the proxy of aCi (an HTTP or HTTPS proxy, SOCKS5, SOCKS4), with the
// families of the launch (StealthContextHasIPv4 and StealthContextHasIPv6). No road in the registry is the direct line, with the same
// families. A name on a road that sends the name and whose DoH did not answer when the road was born (the token doh-none) is held by
// nothing and is not resolved by the browser (mHoldForLookup and mBrowserResolvesTheOrigin are false): the CONNECT names the origin, as
// the retail browser's does, and the lookup of the origin is Mozilla's strategy of the proxy. Any thread.
StealthRoute StealthRouteOfConnection(const nsHttpConnectionInfo* aCi);

// The ECH configuration a connection info keeps, asked where Mozilla writes it (nsHttpConnectionInfo::SetEchConfig): none when the
// connection goes through a proxy and the session has declared a road through a proxy for its user context (StealthContextHasProxy, the
// entry of the context or "*"; a malformed registry counts as a proxy), aEchConfig otherwise. A direct connection (no proxy, or a host
// the proxy settings of the context leave out) keeps it, and so does a proxy the session has declared no road for: with the engine off
// Mozilla's behaviour holds, and a Firefox behind a SOCKS proxy that resolves names locally has the record and uses ECH. With none, the
// ClientHello carries the name of the origin and the GREASE ECH of a Firefox that has no configuration for it. The HTTPS record itself is
// not touched: the cache of the resolver keeps what the server answered, and the direct connections read it. On a road of the session the
// record comes from the session's own DoH, and a proxy that reads the name of a ClientHello refuses the outer name of an ECH one. Any
// thread.
const nsACString& StealthConnectEchConfig(const nsHttpConnectionInfo* aCi, const nsACString& aEchConfig);

// Any thread. True when a transaction of aCi waits for a lookup of ours: aCi has a proxy, is no wildcard connection info of an HTTP/2
// proxy, is no HTTP/3 origin (connect-udp has its own routed host) and is not a request whose name is left to an HTTP proxy (the absolute
// form, no CONNECT). Then, for the connection info of the DoH server, only a tunnel of an HTTP or HTTPS proxy (its literal is settled by
// StealthConnectSettleTrrServer, nothing is looked up); for any other, exactly when StealthRouteOfConnection(aCi).mHoldForLookup: a name
// through an HTTP or HTTPS tunnel on every road, a name through SOCKS5 on a road that sends the name, never through SOCKS4, never an address;
// and never a name on a road that sends the name and whose DoH did not answer when it was born (doh-none).
bool StealthConnectNeedsTarget(nsHttpConnectionInfo* aCi);

// Pure. The flags of the lookup of the origin: those DnsAndConnectSocket::SetupDnsFlags gives the lookup of a host from the same
// transaction caps (refresh, family, TRR mode of the transaction) and the same RESOLVE_IGNORE_SOCKS_DNS. aCaps are the transaction's.
nsIDNSService::DNSFlags StealthConnectDnsFlags(uint32_t aCaps, bool aIPv4Disabled, bool aIPv6Disabled);

// One lookup of the origin that StealthConnectResolve makes, and the family of the record it gets: kBoth is one lookup for A and AAAA
// (the key of the record has af 0), kIPv4 and kIPv6 are one lookup for a family each (af INET and af INET6).
enum class StealthConnectFamily : uint8_t { kBoth, kIPv4, kIPv6 };
struct StealthConnectAsk {
  nsIDNSService::DNSFlags mFlags;
  StealthConnectFamily mFamily;
};

// Pure. The lookups of the origin of the CONNECT, each with its flags (StealthConnectDnsFlags of the same arguments, with the family of the
// lookup). aPerFamily is the pref network.http.happy_eyeballs_enabled, which Mozilla's prefetch of the channel reads to make a lookup for
// each family (nsHttpChannel::MaybeStartDNSPrefetch, PrefetchHighPerFamily: RESOLVE_DISABLE_IPV6 is the A lookup, RESOLVE_DISABLE_IPV4 the
// AAAA one, and a family is left out when the transaction disables it, or, for IPv6, when aIPv6Off is true, the pref network.dns.disableIPv6).
// The key of the record of the host resolver holds the family (nsHostRecord.cpp:46-52), so the CONNECT asks for the families the prefetch
// asked for and joins its records, where one lookup of both would be a third record and the name would be asked again. With the pref off
// (the prefetch is one lookup, af 0), when one family is left, and when none is (the flags of StealthConnectDnsFlags stand, as they did),
// it is one lookup with StealthConnectDnsFlags.
nsTArray<StealthConnectAsk> StealthConnectAsks(uint32_t aCaps, bool aIPv4Disabled, bool aIPv6Disabled, bool aPerFamily, bool aIPv6Off);

// Pure. The literal the CONNECT of the DoH server names, from the answer of TRRService::MaybeBootstrap (aFound, aBootstrap: the value
// of network.trr.bootstrapAddr): the address when the service has one for the server and it is an address, empty otherwise.
nsCString StealthConnectTrrLiteral(bool aFound, const nsACString& aBootstrap);

// Gives the connection info its literal (empty: the CONNECT names the origin), the state kDone and the mark of a lookup just ended.
void StealthConnectSettle(nsHttpConnectionInfo* aCi, const nsACString& aLiteral);

// Settles the connection info of a DoH server connection with network.trr.bootstrapAddr when the service has it for the server,
// with nothing otherwise, and with nothing when the road tells the proxy the name of the server
// (StealthRouteOfConnection(aCi).mNameToProxy: the CONNECT names it). No lookup. Returns true when a literal was found.
bool StealthConnectSettleTrrServer(nsHttpConnectionInfo* aCi);

// One lookup of the hold as the decision of its end reads it (StealthConnectHoldDecide). mUsable: it ended with an address the road can use
// (on the road that sends the name to the proxy any address; on the road that sends an address, one of a family the road gives, the rule of
// ChooseConnectAddress). mPreferred: it is the lookup of the preferred family. mEndedAt is read only when mEnded is true.
struct StealthConnectHoldLookup {
  bool mEnded = false;
  bool mUsable = false;
  bool mPreferred = false;
  mozilla::TimeStamp mEndedAt;
};

// What the hold does next: kWait (nothing to decide until another lookup ends), kTimer (decide again after mTimerMs), kGo (the hold ends and
// goes on with the records that ended), kFailed (every lookup ended and none has an address to use).
enum class StealthConnectHoldVerdict : uint8_t { kWait, kTimer, kGo, kFailed };
struct StealthConnectHoldDecision {
  StealthConnectHoldVerdict mVerdict = StealthConnectHoldVerdict::kWait;
  uint32_t mTimerMs = 0;
};

// Pure: no state and no clock of its own. When the hold of a CONNECT ends: the rule with which Happy Eyeballs of Mozilla moves on from the
// DNS phase to the connections (third_party/rust/happy-eyeballs/src/lib.rs), for the lookups of the origin of the hold.
//  - no lookup ended with a usable address: kFailed when all ended, kWait otherwise;
//  - one did, and the lookup of the preferred family ended, with an address or without (move_on_without_timeout, lib.rs:1936-2000, the
//    answer for the preferred family at :1976-1986): kGo;
//  - one did, and since the FIRST completion of any lookup the delay has passed (move_on_with_timeout, lib.rs:2003-2028; the timer,
//    lib.rs:1232-1250, runs from the earliest completion): kGo; otherwise kTimer with the milliseconds that remain (rounded up);
//  - with one lookup only (the pref off, or one family left, StealthConnectAsks) its end decides: kGo with a usable address, kFailed without.
// aDelayMs is StealthConnectResolutionDelayMs(). aCount is the length of aLookups.
StealthConnectHoldDecision StealthConnectHoldDecide(const StealthConnectHoldLookup* aLookups, size_t aCount, mozilla::TimeStamp aNow,
                                                    uint32_t aDelayMs);

// The resolution delay of Happy Eyeballs of Mozilla, read from its source: max(10, network.http.happy_eyeballs_resolution_delay) ms
// (netwerk/protocol/http/happy_eyeballs_glue/src/lib.rs:98-101; the pref is 25, StaticPrefList.yaml:17354).
uint32_t StealthConnectResolutionDelayMs();

// Starts the lookups of the origin of aCi, with the attributes of the connection info and StealthConnectAsks(aCaps, ...) (one lookup, or one
// per family with the pref of Happy Eyeballs on). aDone runs, on the thread that called this, when StealthConnectHoldDecide says the hold ends
// (the last lookup, or the answer with an address the preferred family or the delay of Happy Eyeballs allows to go on with; the lookups
// that are still running are not cancelled, their late end is dropped): with NS_OK once the literal is in the connection info (state
// kDone), with the error of the lookups otherwise (state back to kNone). The preferred family is the one of the exit of the route (the
// families of the road, StealthRoute::mFamilyV6), never the connectivity of this host. The address of the CONNECT is the first of the records
// that ended, in the order of the record of one lookup of both families (the order the DoH answer of the host resolver has: the AAAA
// addresses and then the A ones), of a family the exit has. An error from this function means the lookups did not start and aDone will not run.
nsresult StealthConnectResolve(nsHttpConnectionInfo* aCi, uint32_t aCaps, std::function<void(nsresult)>&& aDone);

// Puts aTrans (an nsHttpTransaction) at the end of the list of those waiting for the lookup of aTarget. Returns the length of the list.
size_t StealthConnectHold(StealthConnectLiteral& aTarget, ARefBase* aTrans, bool aOutOfQueue = false);

// StealthConnectFinish for transactions (nsHttpTransaction): the same answers, aProcess(transaction) (the transaction goes back to the
// manager) or aClose(transaction, error).
void StealthConnectFinishTransactions(nsHttpConnectionInfo* aCi, nsresult aStatus,
                                      const std::function<nsresult(nsHttpTransaction*)>& aProcess,
                                      const std::function<void(nsHttpTransaction*, nsresult)>& aClose);

// The lookup of aCi is over with aStatus (NS_OK: the literal is in aCi). Takes the list of those that wait, transactions and speculative
// connections together, and gives every one its answer once, in the order they reached the guard. A transaction: on success
// aResume(transaction) and, when that fails, aClose(transaction, that error); on failure of the lookup aClose(transaction, aStatus), except on a
// road that tells the proxy the name (StealthRouteOfConnection(aCi).mNameToProxy): there the connection info is settled with an empty literal
// (the CONNECT names the origin) before any is resumed, and every transaction is resumed as on success. Road that sends an address: closed.
// A speculative connection: its function is given the answer the transactions get (NS_OK on the road that tells the proxy the name,
// aStatus on a road that sends an address). The list is empty afterwards.
void StealthConnectFinish(nsHttpConnectionInfo* aCi, nsresult aStatus, const std::function<nsresult(ARefBase*)>& aResume,
                          const std::function<void(ARefBase*, nsresult)>& aClose);

// nsHttpConnectionInfo::Clone: a clone made after the lookup is over keeps its literal (a transaction that is told to leave HTTP/2
// replaces its connection info by a clone). A lookup that is still running stays with the original.
// DispatchTransaction carries the literal of the entry to the connection info of the transaction too: its CONNECT would name the origin, and
// its connection would have no DNS phase.
void StealthConnectCarryLiteral(const nsHttpConnectionInfo* aFrom, nsHttpConnectionInfo* aTo);

// nsHttpConnectionMgr, where a new connection is about to be opened for a transaction (MakeNewConnection, and the new tunnel of an
// HTTP/2 proxy): a transaction that goes on an open connection needs no lookup. True: the origin of the CONNECT is not resolved yet.
// In MakeNewConnection the transaction stays in the pending queue (the manager answers NS_ERROR_NOT_AVAILABLE) and the queue of its
// connection info is processed when the lookup is over; with aOutOfQueue the manager holds it nowhere and gets it again
// (ProcessNewTransaction). A lookup that failed closes it with the error on a road that sends an address; on a road that sends the name
// it goes on and its CONNECT names the origin. False with a literal: it is carried to aEntryCi, the connection info of the entry, from
// which the connections that are not opened for a transaction (a speculative one) get it.
bool StealthConnectTargetPending(nsHttpConnectionMgr* aMgr, nsHttpTransaction* aTrans, nsHttpConnectionInfo* aEntryCi = nullptr,
                                 bool aOutOfQueue = false);

// DnsAndConnectSocket::TransportSetup::SetupConn, after BootstrapTimings: the DNS phase of a connection to a proxy is the lookup of the
// origin that was waited for before it was opened, taken from the connection info of the transaction it is opened for. A connection
// with no such lookup is left as it is. With no aConn (StealthConnectTargetPending, at the new tunnel of an HTTP/2 proxy) the times go
// to the transaction of aTrans, since a tunnel hands it no connect phase.
void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans);
// The same for the hook of SetupConn, which has the connect phase of the connection too (that of aNullTrans where the connection is opened for a
// null transaction, else aObserved): it records the cost of the tunnel of its SOCKS5 proxy (StealthTunnelCost.h) first. A connection opened
// for one who waited for the lookup then has the end of the lookup as its connectStart: at a user at home Happy Eyeballs takes it when it
// decides to connect (HappyEyeballsConnectionAttempt.cpp:591-592), ours reaches its socket only after the queue of the manager. A
// connection opened for one that did not wait keeps the start of its socket.
void StealthConnectDnsPhase(HttpConnectionBase* aConn, nsAHttpTransaction* aTrans, NullHttpTransaction* aNullTrans,
                            const TimingStruct& aObserved);

// nsHttpConnectionMgr::DoSpeculativeConnectionInternal, first statement. A speculative connection that would CONNECT to a name takes
// the way of a transaction: with no literal yet the origin is resolved (StealthConnectResolve: the attributes and the flags of the
// connection) and the connection is made again when the lookup is over, through the public DoSpeculativeConnection with the same
// arguments, the way SpeculativeTransaction::OnHTTPSRRAvailable repeats it (SpeculativeTransaction.cpp:61). A lookup that fails lets the
// speculative connection drop, and a fallback connection (HTTP/3) is given its callback as Mozilla's code gives it when it cannot make the
// connection (InvokeCallback), so the transaction waiting for it falls back. On a road that tells the proxy the name the connection is held for
// the lookup too, and a lookup with no answer lets it go on: its CONNECT names the origin. True: the connection is held, the
// caller returns, or it drops because its literal is a local address and the transaction does not allow RFC1918 (StealthConnectLiteralIsRefused; the connection made again after the lookup comes back
// through here, so this is the one place). A tunnel of an HTTP or HTTPS proxy whose literal is there (or none is needed) is made by a
// StealthTunnelSpeculation in place of aTrans, once (StealthTunnelSpeculationFor): the manager is given it again and the call is true.
// False: it goes on now (it is no such tunnel, or it already is that transaction, or it is the DoH server of a direct connection,
// whose literal is settled here from the pref).
// Before any of that: the speculative connection that warms the DoH connection of a context (StealthTRRWarmIsSpeculation, netwerk/dns/StealthTRRWarm.h)
// is dropped when aEnt, the connection entry of its connection info, already has a connection (idle or active) or an attempt at one
// (DnsAndConnectSocket): a second warm of the same key, or a warm that comes while a lookup of the same key is opening its connection, would
// open a second socket and send a second CONNECT to the proxy. Mozilla's condition (DoSpeculativeConnectionInternal, nsHttpConnectionMgr.cpp:3828-3833)
// looks only at the idle connections and at RestrictConnections(), which is false for an entry that has not seen HTTP/2 (mUsingSpdy,
// ConnectionEntry.cpp:233-236) even with an attempt or an active connection on it, so it lets the second one through. Every other
// speculative connection (a preconnect, the fallback of HTTP/3) is left to that condition. aEnt may be null (nothing is dropped). The warm is
// known by the type of its transaction (StealthTRRWarmTransaction), never by its callbacks. The StealthTunnelSpeculation the guard makes in its
// place carries no mark: it is made in the same call, after this check, and comes back to an entry that has not changed since.
bool StealthConnectSpeculationPending(nsHttpConnectionMgr* aMgr, ConnectionEntry* aEnt, SpeculativeTransaction* aTrans, bool aFetchHTTPSRR);

// DnsAndConnectSocket::SetupConn, the branch of the idle connections: Mozilla's `FirstHopSSL() && !UsingConnect()` says that a null
// transaction can drive the connection to its end (the handshake with the site). It cannot drive a CONNECT (UsingConnect is true for every
// tunnel), so for the tunnel of a proxy the connection stays in the pool, and FirstHopSSL is false for a tunnel to a plain-text origin, where
// there is no handshake but the CONNECT. A StealthTunnelSpeculation can drive both (StealthTunnelSpeculation.h): true for it,
// aMozillaDrives (Mozilla's expression, as it is) for every other transaction, a null transaction of Mozilla's among them, and for no
// transaction at all.
bool StealthTunnelDrivesConnect(nsAHttpTransaction* aTransaction, bool aMozillaDrives);

// The same for a connection info: aResume(status) runs when the lookup is over (at once, with the result of the call, if the lookup
// could not start); aOnLookupEnd(status) is what the lookup does when it ends (the caller's StealthConnectFinish). True: held. False, with no
// lookup started, when the connection info needs none or has its literal.
bool StealthConnectHoldSpeculation(nsHttpConnectionInfo* aCi, uint32_t aCaps, std::function<void(nsresult)>&& aResume,
                                   const std::function<void(nsresult)>& aOnLookupEnd);

// nsHttpConnectionMgr::DoSpeculativeConnectionInternal, the line after the declaration of `strategy` (aStrategy is what Mozilla's
// GetProxyDNSStrategyHelper gave for the proxy of aCi). The one thing the connection manager does with the strategy there is to ask for the
// HTTPS record of the origin (the condition at :3805), so the strategy is ORIGIN where the speculative connection of a tunnel of the session
// asks for it (the decision StealthSpeculativeAsksForHTTPSRR shares: the browser resolves the origin with the DoH of the session, as the
// channel that follows does, StealthChannelResolvesTheOrigin, and the origin is https, where the retail browser at the exit asks for the
// record) and aStrategy otherwise. Behind an HTTP or an HTTPS proxy a plain-text origin does not ask: HTTPSRecordResolver.cpp:60-63 lets the
// record be asked where FirstHopSSL() is true, which is the TLS to the HTTPS proxy there and EndToEndSSL() at the exit with no proxy.
// Behind an HTTP or an HTTPS proxy only a tunnel (aCi->UsingConnect(), born in nsHttpConnectionInfo::Init) is resolved by the browser, which
// every request behind a proxy of the session is; a plain-text request through a proxy that is not the session's sends the absolute URI to the
// proxy, which resolves the name. A road that sends the name and whose DoH did not answer when it was born (doh-none) resolves nothing in
// the browser: aStrategy stands there too. Any other connection keeps aStrategy.
nsIHttpChannelInternal::ProxyDNSStrategy StealthSpeculationDNSStrategy(const nsHttpConnectionInfo* aCi,
                                                                       nsIHttpChannelInternal::ProxyDNSStrategy aStrategy);

// Any thread. True when a request through aCi is the SOCKS5 proxy of the session, with the lookup of its origin going to the DoH of the session: aCi
// has a proxy, the proxy is SOCKS5 (StealthIsSocks5), its flags do not leave the name to the proxy
// (nsIProxyInfo::TRANSPARENT_PROXY_RESOLVES_HOST), and the browser resolves the origin with the DoH of the session
// (SessionDoHResolves, the one judgement of a lookup, given the name, the attributes and the TRR mode of aCi: the list of the session is read there and nowhere else). There the
// connection is made by Happy Eyeballs, which resolves the origin by the DoH of the session and connects through the SOCKS5 proxy to the address
// of the answer, as a request with no proxy does. Null aCi, any other proxy (HTTP, HTTPS, SOCKS4, MASQUE, none) and any other lookup are false:
// Mozilla's value stands.
bool StealthHappyEyeballsThroughTheSessionProxy(const nsHttpConnectionInfo* aCi);

// AltSvcMapping::GetConnectionInfo (AlternateServices.cpp:463), AltSvcCache::UpdateAltServiceMapping (:939) and
// Http3FirstAltSvcMapping::GetConnectionInfo (:1188): whether the connection info they build has Happy Eyeballs. aProxy and aAttrs are the
// parameters of the function, the ones the connection info is built from (nsHttpConnectionInfo::Init keeps them as they are); it has the default
// TRR mode, where the rule of the lookup does not read the name. aMozilla is Mozilla's expression (the pref network.http.happy_eyeballs_enabled
// and no proxy), returned as it is when it is true; otherwise true when the pref is on and aProxy is the SOCKS5 proxy of the session, with the
// lookup of the origin going to the DoH of the session (the same decision as StealthHappyEyeballsThroughTheSessionProxy of that connection info).
bool StealthHappyEyeballsWithProxy(nsProxyInfo* aProxy, const OriginAttributes& aAttrs, bool aMozilla);

// nsHttpChannel::BeginConnect, canUseHappyEyeballs (nsHttpChannel.cpp:8365): whether the proxy of the request turns Happy Eyeballs off.
// aMozilla is Mozilla's mProxyInfo, the proxy the request has (null: none). Mozilla's proxy turns it off except when it is the SOCKS5 proxy of
// the session (StealthHappyEyeballsThroughTheSessionProxy of aCi, the connection info the request has). The rest of canUseHappyEyeballs is Mozilla's.
bool StealthProxyTurnsHappyEyeballsOff(const nsHttpConnectionInfo* aCi, nsIProxyInfo* aMozilla);

// HappyEyeballsConnectionAttempt::CreateHappyEyeballs (HappyEyeballsConnectionAttempt.cpp:190): whether the attempt prefers IPv4. aMozilla is Mozilla's
// ShouldPreferIPv4DueToNoIPv6Connectivity() (the connectivity of this host). Through the SOCKS5 proxy of the session the connection leaves from
// the exit, so the answer is that of the exit of the context: IPv4 is preferred when the exit has no IPv6 (StealthContextHasIPv6). Any other
// connection keeps aMozilla.
bool StealthPreferIPv4ForTheExit(const nsHttpConnectionInfo* aCi, bool aMozilla);

// HTTPSRecordResolver::FetchHTTPSRRInternal (HTTPSRecordResolver.cpp:94): whether the resolver checks the HTTPS record against the canonical
// name of the origin, with a lookup of the address of its own (af 0, the flag of the canonical name). aMozilla is Mozilla's
// network.dns.https_rr_check_record_with_cname. A user at home with the pref of Happy Eyeballs on has no such resolver: the attempt of Happy
// Eyeballs takes the records of the HTTPS lookup as they are (HappyEyeballsConnectionAttempt.cpp:2206, "TODO: Handle aNoHttp2, aNoHttp3, and
// aCname") and asks for A and AAAA once, in the prefetch of the channel. So where the browser resolves the origin with the DoH of the session
// (SessionDoHResolvesTheOriginOf, the rule of the speculative connection and of the channel) with that pref on, the check is not made: false;
// everywhere else aMozilla stands. A request that has no Happy Eyeballs at home even with the pref on keeps the check: a WebSocket upgrade or a
// WebTransport session while network.http.happy_eyeballs_upgrade_enabled is off (nsHttpChannel.cpp:8370-8373, canUseHappyEyeballs); there the
// transaction has the resolver at home (nsHttpTransaction.cpp:393-405 asks for it where the caps have no Happy Eyeballs). aTrans is the
// transaction of the resolver (mTransaction): the upgrade is read from its request head, which nsHttpTransaction::Init has set (:268) before it
// makes the resolver (:405), and the session of WebTransport from mIsForWebTransport, which the channel sets before Init
// (nsHttpChannel.cpp:2222). A speculative transaction is no upgrade. aCi and aTrans are the members mConnInfo and mTransaction. Any thread that
// holds the lock of the resolver (the transaction is read under it).
bool StealthHttpsRecordChecksTheCname(const nsHttpConnectionInfo* aCi, nsAHttpTransaction* aTrans, bool aMozilla);

// Pure. True when the speculative connection through aProxyInfo is the one of a user at the exit, who opens it: the lookup succeeded
// (aStatus), the proxy is not "direct", and it is an HTTP, HTTPS, SOCKS5 or SOCKS4 proxy. A MASQUE proxy and no proxy are false:
// Mozilla's code goes on.
bool StealthSpeculativeProxyConnects(nsIProxyInfo* aProxyInfo, nsresult aStatus);

// Pure. The origin attributes of the connection info of a speculative connection through a proxy. nsHttpChannel gives the request that
// follows the attributes of the regular principal when a proxy is set (nsHttpChannel.cpp:8188-8197, unless
// privacy.partition.network_state.connection_with_proxy is true): no partition key. The attributes a page hands the network service
// (Document::MaybePreconnect) are those of the partitioned principal, so the key is taken out, or the connection would sit under a hash
// key no request asks for. With the pref true the request keeps the network-state attributes, and so does this one (aGivenByCaller: they
// came with the call; otherwise the key is made from aURI, as nsHttpHandler::SpeculativeConnectInternal makes it).
OriginAttributes StealthSpeculativeProxyAttributes(const OriginAttributes& aAttributes, bool aGivenByCaller, nsIURI* aURI);

// The connection info of a speculative connection through aProxy to the origin of aURI, as nsHttpChannel::BeginConnect and the
// "Finalize ConnectionInfo flags" of nsHttpChannel.cpp:1245-1263 make it for the request that follows: the same constructor (the proxy,
// the user name of the URI, the attributes, https or not), anonymous, private, no HTTP/2 when the handler excludes the origin, and
// HTTP/3 as HttpBaseChannel::Http3Allowed has it for the proxy (allowed behind a SOCKS5 proxy whose road carries UDP, off behind an HTTP, HTTPS, SOCKS4
// or no-UDP SOCKS5 proxy: "[!h3]" in the key). Behind a proxy Alt-Svc accepts (a SOCKS one) and for an https origin the handler has a mapping for, the
// connection info is the one of the mapping (the alternate route and the protocol token in the key), as the request takes it. With
// these the hash key is the one of the request, and it finds the connection. aHandler may be null: no exclusion and no mapping. Null
// when the URI has no host or port.
already_AddRefed<nsHttpConnectionInfo> StealthSpeculativeConnectionInfo(nsIURI* aURI, nsProxyInfo* aProxy,
                                                                        const OriginAttributes& aAttributes, bool aAnonymous,
                                                                        nsHttpHandler* aHandler);

// The connection info StealthSpeculativeThroughProxy hands to the connection manager, for the channel the network service made for the
// URI (its URI is the origin after the HTTPS-only upgrade, its flags say anonymous), the callbacks of the caller and the attributes the
// caller gave (none: those of the principal of the channel, else of the load context of the callbacks). It always has aProxyInfo as its
// proxy. Null: Mozilla's code goes on (no proxy that connects, no host, a plain-text origin through an HTTP or HTTPS proxy that is not a tunnel, which a proxy of the session
// never is).
already_AddRefed<nsHttpConnectionInfo> StealthSpeculativeConnectionOfTheProxy(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo,
                                                                              nsresult aStatus, nsIInterfaceRequestor* aCallbacks,
                                                                              const mozilla::Maybe<mozilla::OriginAttributes>& aOriginAttributes);

// Pure. Whether the speculative connection through a proxy asks the connection manager for the HTTPS record of the origin: ECH is on
// (nsHttpHandler::EchConfigEnabled, as nsHttpHandler::SpeculativeConnectInternal has it), the connection info has no Happy Eyeballs (with it the
// attempt of Happy Eyeballs asks for the record itself) and it is no tunnel (CONNECT) or
// is a tunnel of the session that asks where the retail browser at the exit asks: the browser resolves the origin with the DoH of the session
// and the origin is https (the same decision as StealthSpeculationDNSStrategy). There the channel that follows asks for the record too
// (StealthChannelAsksForTheRecordInATunnel), so both sit under the same key. Any other tunnel keeps the record off, as httpsRRAllowed of
// nsHttpChannel::BeginConnect does. aCi is the connection info StealthSpeculativeConnectionOfTheProxy made.
bool StealthSpeculativeAsksForHTTPSRR(const nsHttpConnectionInfo* aCi);

// IOServiceProxyCallback::OnProxyAvailable, first statement (the proxy of the speculative connection of the network service is known).
// True: the speculative connection is a connection of a user at the exit and it has been handed to the connection manager (or
// there is nothing to do: the handler is not active), the caller returns. That is a tunnel (https) through an HTTP or HTTPS proxy, to a
// name or to an address, and any origin through a SOCKS5 or SOCKS4 proxy. False: Mozilla's code goes on, a direct connection as
// before, a plain-text origin through an HTTP or HTTPS proxy that is not a tunnel (none of the session's) and a MASQUE proxy as Mozilla drops them. A failed answer of the proxy
// service (aStatus) is true, with nothing connected, for a context whose proxy is mandatory (StealthProxyIsMandatory, the context of
// the load info of aChannel): its request aborts then (StealthChannelOnProxyAnswer, StealthTRRFailClosed), and the connection Mozilla's
// code would open there is a direct one. For any other context a failed answer is false, Mozilla's code goes on. The arguments are
// those of StealthSpeculativeConnectionOfTheProxy.
bool StealthSpeculativeThroughProxy(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo, nsresult aStatus, nsIInterfaceRequestor* aCallbacks,
                                    const mozilla::Maybe<mozilla::OriginAttributes>& aOriginAttributes);

// Pure. nsHttpConnectionInfo::HostIsLocalIPLiteral, the host it tests: the origin of the site, never the host of the proxy. aMozillaHost
// is Mozilla's expression (the host of the proxy when there is one, the origin otherwise), returned as it is when aCi has no proxy.
const char* StealthConnectSiteHost(const nsHttpConnectionInfo* aCi, const char* aMozillaHost);

// Pure. DnsAndConnectSocket::TransportSetup::SetupStreams, the condition that gives the socket DISABLE_RFC1918. aMozillaDisables is
// Mozilla's expression (!Allow1918(): the socket refuses a local peer), returned as it is where the socket has an address to judge (no
// proxy; SOCKS that does not resolve the host: the address is the site's). False where it has none: an HTTP or HTTPS proxy (the peer is the
// proxy, and the ban judges the site, StealthConnectLiteralIsRefused) and a SOCKS proxy sent the name (TRANSPARENT_PROXY_RESOLVES_HOST, SOCKS4
// too), whose socket holds the placeholder 0.0.0.0 (nsSocketTransport2.cpp:1015-1017): the proxy resolves the name, no address of the user's
// network is in play, and the flag on 0.0.0.0 would refuse every speculative socket, a preconnect and a fallback connection alike.
// aMozillaDisables false: false, always.
bool StealthConnectDisablesRfc1918(const nsHttpConnectionInfo* aCi, bool aMozillaDisables);

// Pure. True when a speculative connection through the tunnel of aCi drops: its literal is settled (kDone, not empty), it is a local
// address (NetAddr::IsIPAddrLocal) and aAllow1918 is false (the absent value of the speculative transaction is false, as in
// nsHttpConnectionMgr::DoSpeculativeConnectionInternal). A literal that is public, no literal and no lookup done are false.
bool StealthConnectLiteralIsRefused(nsHttpConnectionInfo* aCi, bool aAllow1918);

// Pure. True where the tunnel of aCi is a tunnel of the session (an HTTP or HTTPS proxy whose lookups go to the DoH of the session, so the
// browser resolves the origin itself and asks the HTTPS record, StealthChannelResolvesTheOrigin) and the connection info adopted a record
// of the origin that sends it elsewhere: another host, or another port, the routed host and port of the connection info
// (nsHttpConnectionInfo::CloneAndAdoptHTTPSSVCRecord). There the CONNECT goes where a user at home connects, which is the host and the port
// of the record, never the origin's. Behind a proxy that is not the session's the record is not asked and the connection info has none.
bool StealthConnectFollowsTheRecord(const nsHttpConnectionInfo* aCi);

// Pure. The name the browser resolves for aCi, and the name a CONNECT carries where the road sends the name: the routed host of the record
// where StealthConnectFollowsTheRecord, the origin otherwise.
const nsCString& StealthConnectNameOf(const nsHttpConnectionInfo* aCi);

// The host a CONNECT names, in place of the origin Mozilla writes. aOrigin is Mozilla's expression, returned as it is when the
// connection info has no literal and follows no record (with a record that sends it elsewhere it is the host of the record). The returned
// text lives as long as the connection info (the transaction holds it).
// An IPv6 literal is returned without brackets, as Origin() would be: NS_GenerateHostPort brackets it.
const char* StealthConnectHostOf(nsHttpConnectionInfo* aCi, const char* aOrigin);
const char* StealthConnectHost(nsAHttpTransaction* aTrans, const char* aOrigin);
// The port a CONNECT names: the port of the record where StealthConnectFollowsTheRecord, aOriginPort (Mozilla's expression) otherwise.
int32_t StealthConnectPortOf(const nsHttpConnectionInfo* aCi, int32_t aOriginPort);
int32_t StealthConnectPort(nsAHttpTransaction* aTrans, int32_t aOriginPort);
int32_t StealthConnectPort(Http2StreamTunnel* aStream, int32_t aOriginPort);
// The HTTP/2 tunnel writes ":authority" by hand (Mozilla joins the origin, ":" and the port): the literal we put is returned as
// NS_GenerateHostPort writes a host without a port (an IPv6 address between brackets, its zone dropped), the function the HTTP/1.1 CONNECT
// line writes it with. The origin of a connection info with no literal is returned as Mozilla's expression gives it, without brackets.
nsCString StealthConnectHost(Http2StreamTunnel* aStream, const nsACString& aOrigin);
nsCString StealthConnectAuthorityOf(nsHttpConnectionInfo* aCi, const nsACString& aOrigin);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthConnectTarget_h
