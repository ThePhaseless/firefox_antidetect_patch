/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthIPv6Literal_h
#define mozilla_net_StealthIPv6Literal_h

#include "mozilla/net/DNS.h"
#include "nsCOMPtr.h"
#include "prerror.h"
#include "nsStringFwd.h"
#include "prio.h"

class nsIUDPSocket;

namespace mozilla::net {

class HttpConnectionBase;
class nsAHttpTransaction;
class nsHttpConnectionInfo;
class nsSocketTransport;

/**
 * When the exit of a context has no IPv6 (StealthContextHasIPv6, see
 * StealthExitFamily.h), a hostname never resolves to an IPv6 address, but a
 * literal does: nsHostResolver::FromIPLiteral gives http://[2001:db8::1]/
 * straight to the socket, and the host's own IPv6 route decides. The exit has
 * none, so the connection fails the way connect() fails on a Windows machine
 * that has the IPv6 stack and no IPv6 route.
 *
 * StealthIPv6ConnectError is that answer for one destination, as an NSPR
 * error code (0 = connect as usual). It is pure: aIPv6Disabled is "the exit has
 * no IPv6".
 *  - A global, unique-local, site-local or other routable address: no route,
 *    WSAENETUNREACH, PR_NETWORK_UNREACHABLE_ERROR.
 *  - The unspecified address and a multicast address: WSAEADDRNOTAVAIL,
 *    PR_ADDRESS_NOT_AVAILABLE_ERROR, whatever the routes are.
 *  - ::1 connects. A link-local address (fe80::/10) is left to the OS: it
 *    needs an interface, and what comes back is the OS's own. An IPv4-mapped
 *    address is not a route question: StealthConnectError judges it.
 * Both codes become NS_ERROR_CONNECTION_REFUSED in ErrorAccordingToNSPR
 * (StealthConnect sets the error of a destination behind a SOCKS proxy so that
 * it stays NS_ERROR_CONNECTION_REFUSED).
 */
PRErrorCode StealthIPv6ConnectError(const NetAddr& aAddr, bool aIPv6Disabled);

/**
 * The exit's families are a fact about destinations, never about the road to
 * the user's own proxy: a proxy reached over IPv6 is a proxy the host reaches,
 * whatever the exit has, and it is not judged.
 *
 * What the address in front of a connect is.
 *  - kDirect: an address this host connects to, chosen by a page or by DNS.
 *  - kBehindSocksProxy: the destination of a connection a SOCKS proxy makes.
 *    The exit of the context is the proxy's, and it has no IPv6 when the
 *    context says so: the destination is judged by the route rule like a
 *    direct one.
 */
enum class StealthConnectTarget {
  kDirect,
  kBehindSocksProxy,
};

/**
 * StealthConnectError is the answer for one connect, as an NSPR error code
 * (0 = connect as usual). It is pure: aIPv6Disabled is "the exit has no IPv6".
 *  - kBehindSocksProxy: the route rule (StealthIPv6ConnectError), as for a
 *    direct connection; the IPv4-mapped rule below is not applied to it.
 *  - A direct connection to an IPv4-mapped literal (::ffff:0:0/96, not
 *    ::ffff:0:a.b.c.d and not ::a.b.c.d): WSAEADDRNOTAVAIL,
 *    PR_ADDRESS_NOT_AVAILABLE_ERROR, on every OS and whatever the exit
 *    has. A Firefox-style socket has IPV6_V6ONLY on, and a Windows connect()
 *    to a mapped address fails; a dual-stack Linux socket would connect over
 *    IPv4.
 *  - Otherwise StealthIPv6ConnectError.
 */
PRErrorCode StealthConnectError(const NetAddr& aAddr,
                                StealthConnectTarget aTarget,
                                bool aIPv6Disabled);

/**
 * PR_Connect(aFd, aPrAddr, aTimeout) unless StealthConnectError refuses aAddr
 * (the same address as aPrAddr), in which case nothing is sent: PR_FAILURE and
 * the error, as a failed connect() leaves it (PR_SetError(error, 0)). For
 * kBehindSocksProxy the error is set the way the SOCKS layer of Mozilla sets
 * the rejection of a destination by its proxy: PR_SetError(PR_UNKNOWN_ERROR,
 * error), the real error in the OS error. nsSocketTransport::InitiateSocket
 * reads it from there and gives NS_ERROR_CONNECTION_REFUSED, as it does for a
 * connection with no proxy, so no proxy failover starts. aExitHasIPv6 is the fact of the
 * exit this connection goes out by (StealthContextHasIPv6 of its context).
 */
PRStatus StealthConnect(PRFileDesc* aFd, const NetAddr& aAddr,
                        StealthConnectTarget aTarget, bool aExitHasIPv6,
                        const PRNetAddr* aPrAddr, PRIntervalTime aTimeout);

/**
 * The connect of nsSocketTransport::InitiateSocket (every TCP connection: pages, fetch, XHR, WebSocket,
 * Happy Eyeballs, DoH, a connection to an HTTP proxy), in place of PR_Connect(aFd, aPrAddr, aTimeout). It takes the
 * transport's own fields and decides what aAddr is as the transport knows it. With no proxy host (aProxyHost empty)
 * it is a destination this host connects to (kDirect). With a proxy host and a transparent transport
 * (aProxyTransparent) it is the destination a SOCKS proxy reaches (kBehindSocksProxy). Both are judged by the connect
 * above. With a proxy host and a transport that is not transparent it is the address of an HTTP or HTTPS proxy, the
 * road to the user's proxy: it is not judged, PR_Connect takes it as it is.
 */
PRStatus StealthConnect(const NetAddr& aAddr, bool aProxyTransparent,
                        const nsACString& aProxyHost, bool aExitHasIPv6,
                        PRFileDesc* aFd, const PRNetAddr* aPrAddr,
                        PRIntervalTime aTimeout);

/**
 * The same connect as the transport calls it, in place of PR_Connect(aFd, aPrAddr, aTimeout): the transport's own
 * mNetAddr, mProxyTransparent and mProxyHost are the three arguments above, and the fact of the exit is the one of the
 * transport's user context (mOriginAttributes.mUserContextId; nsSocketTransport has one friend of ours,
 * StealthSocketTransportAccess).
 */
PRStatus StealthConnect(nsSocketTransport* aTransport, PRFileDesc* aFd,
                        const PRNetAddr* aPrAddr, PRIntervalTime aTimeout);

/**
 * The UDP socket of an HTTP/3 connection, as it is bound: a peer that is a
 * routable IPv6 address, when the exit has no IPv6, whether the connection
 * goes out directly or through a SOCKS5 proxy (the peer is then the
 * destination the proxy would reach). The OS of a machine with no IPv6 route
 * refuses it (WSAENETUNREACH); the bind of a socket of that family is where a
 * host that has IPv6 would let it through. For a lookup of the session the
 * record puts the addresses of the family of the exit first
 * (StealthSessionOrderOfTheExit), so the first address Init takes is IPv6 on
 * an exit with no IPv6 only when the record has no IPv4 address (an IPv6
 * literal, a name with only an AAAA record). Pure. The address class is the one
 * of StealthIPv6ConnectError that has no route: loopback, link-local,
 * IPv4-mapped, multicast and the unspecified address are not refused.
 */
bool StealthUdpPeerIsUnreachable(const NetAddr& aPeer, bool aExitHasIPv6);

/**
 * The hook of HttpConnectionUDP::InitCommon, before the socket is bound: true
 * when the connection's peer is refused (StealthUdpPeerIsUnreachable for its
 * connection info: not in a tunnel, with or without a SOCKS5 proxy, the exit
 * of its user context; the connection to an HTTP/3 proxy (MASQUE) is exempt,
 * its peer is the proxy and not the destination). The caller fails the
 * connection with NS_ERROR_CONNECTION_REFUSED, the answer of
 * ErrorAccordingToNSPR for the OS's refusal, through StealthUdpRefusal.
 */
bool StealthUdpPeerRefused(HttpConnectionBase* aConn, const NetAddr& aPeer,
                           bool aIsInTunnel);

/**
 * What HttpConnectionUDP::InitCommon returns when it refuses its UDP peer
 * (StealthUdpPeerRefused, or a SOCKS5 road with no HTTP/3).
 *
 * A connection of a Happy Eyeballs attempt must not fail inside Init(): the
 * establisher that made it would keep its completion callback, which holds the
 * establisher itself, the attempt, the request and the window for ever
 * (ConnectionEstablisher::Start returns false and nothing runs the callback).
 * So for such a connection the result is NS_OK, aReason is kept in
 * aErrorBeforeConnect and the socket, never bound, is dropped;
 * StealthUdpRefusedActivate then fails it after it is created. With Happy
 * Eyeballs off nothing holds a callback, and the result is aReason.
 */
nsresult StealthUdpRefusal(const nsHttpConnectionInfo* aInfo, nsresult aReason,
                           nsresult& aErrorBeforeConnect,
                           nsCOMPtr<nsIUDPSocket>& aSocket);

/**
 * The guard of HttpConnectionUDP::Activate: true for a connection that
 * StealthUdpRefusal let be created. Its transaction is closed with the reason
 * in the next turn of the socket thread, so the failure reaches the attempt the
 * way any other does, and the next address starts at once. Nothing is bound,
 * nothing is sent, and HTTP/3 is not excluded for the origin.
 */
bool StealthUdpRefusedActivate(const nsHttpConnectionInfo* aInfo,
                               bool aHasSession, nsresult aErrorBeforeConnect,
                               nsAHttpTransaction* aTrans);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthIPv6Literal_h
