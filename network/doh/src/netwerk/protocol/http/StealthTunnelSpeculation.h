/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthTunnelSpeculation_h
#define mozilla_net_StealthTunnelSpeculation_h

// STEALTH-HOOK(network/doh)

#include <cstdint>

#include "SpeculativeTransaction.h"
#include "mozilla/AlreadyAddRefed.h"
#include "mozilla/RefPtr.h"
#include "mozilla/UniquePtr.h"
#include "nsError.h"
#include "nsString.h"

/*
 * The speculative connection through an HTTP or HTTPS proxy that CONNECTs and handshakes with the site, as the connection a retail
 * Firefox makes ahead of the request does.
 *
 * Mozilla gives the connection a speculative transaction opens to the proxy no CONNECT: DnsAndConnectSocket::SetupConn drives a null
 * transaction to finish the handshake only when the connection info does not use CONNECT ("the NullHttpTransaction does not know how to
 * drive Connect"), and puts the connection in the pool otherwise. A null transaction cannot: its WriteSegments closes at once
 * (NullHttpTransaction.cpp), so the answer of the proxy is never read. Behind a proxy the site saw nothing before the request, where it
 * sees an accept and a ClientHello from a browser with no proxy.
 *
 * StealthTunnelSpeculation is that transaction. The guard of the speculative connection (StealthConnectSpeculationPending) gives it to
 * the manager in place of the plain SpeculativeTransaction once the origin of the tunnel is known (the literal of StealthConnectTarget.h,
 * or none when the URL has an address), with the same connection info, callbacks, caps and limits, and it is made once: what the guard
 * is given again is it. DnsAndConnectSocket::SetupConn then drives it as a null transaction, in one place: the branch of the idle connections, where
 * StealthTunnelDrivesConnect says so in place of Mozilla's `FirstHopSSL() && !UsingConnect()` (FirstHopSSL is false for a tunnel to a
 * plain-text origin, and UsingConnect is true for every tunnel; the connection is put in the idle list first, as Mozilla puts it, and
 * a transaction of the page that is queued takes it there, as it does today). nsHttpConnection does the rest as for any transaction:
 * it writes the CONNECT from the request head (MakeConnectString names the literal the same hook gives it), and when the proxy
 * answers it calls WriteSegments, which here reads the head of that answer and gives it to the connection (OnHeadersAvailable ->
 * HandleTunnelResponse: the state of the tunnel, the TLS handshake with the site on the same socket, or on the TLS layer of an HTTPS
 * proxy). From the 200 on the transaction is a null one: the handshake ends, ReadSegments closes it and the connection goes to the
 * pool, where the request that follows finds it by its hash key. An answer other than 200 closes the transaction with the error
 * Mozilla gives a CONNECT refused (HttpProxyResponseToErrorCode, as TRRServiceChannel does for a transaction with no channel): the
 * speculative connection fails in silence, as one does.
 *
 * The request head is that of a null transaction (NullHttpTransaction::RequestHead), and the CONNECT carries no Proxy-Authorization: the
 * first CONNECT of a request of Mozilla's has none for a proxy of any type, and is answered 407 (the proxy info of a page holds no header; the
 * engine gives it only to the DoH server's, SessionRoute.js proxyAuthorizationHeaderFor). For a proxy with credentials (its proxy info carries the
 * connection isolation key, the digest of the credentials) there is no StealthTunnelSpeculation (StealthTunnelSpeculationFor): the speculative
 * connection stays Mozilla's, which sends no CONNECT behind a tunnel.
 * One CONNECT is not left without the header: the one to the DoH server (the connection info of the TRR service channel,
 * nsHttpConnectionInfo::GetIsTrrServiceChannel). The request of the DoH server has no authentication provider to answer a 407
 * (TRRServiceChannel), so it sends the Proxy-Authorization of its proxy info with its CONNECT up front, for a proxy of any type
 * (TRRServiceChannel::BeginConnect), and the connection ahead of it (StealthWarmTheDoHOfAContext, netwerk/dns/StealthTRRWarm.h) is that
 * request's CONNECT made sooner: it carries the same header, or the proxy of a context with credentials would answer it 407 and the lookup
 * would open its own tunnel after all. The header of that CONNECT is born in one place, whatever transaction writes it
 * (StealthDohConnectAuthorization, in nsHttpConnection::MakeConnectString), not in the head of each transaction.
 *
 * The timings of the request that follows are the other half, and a page reads them as a user with no proxy has them: connectStart at the
 * start of the TCP connection, secureConnectionStart at the start of the TLS handshake with the site (none for a plain-text origin),
 * connectEnd at its end (the 200 of the proxy for a plain-text origin), requestStart after connectEnd. Three places give Mozilla's
 * registration of them (nsHttpTransaction::OnTransportStatus, and for the null transaction of the speculative connection
 * nsHttpConnection::SetEvent, PostProcessNPNSetup and HandOffConnectPhase) what it needs, and it runs unchanged:
 *  - StealthTunnelHoldsStatus, the guard of nsHttpConnection::OnTransportStatus. Mozilla's transaction stamps requestStart on the first
 *    NS_NET_STATUS_SENDING_TO it is given, and the first one it gets behind a tunnel is the CONNECT: from then on the TLS handshake with the
 *    site cannot move connectEnd (the same function stamps it only while requestStart is null), and the page reads a connection of a few
 *    milliseconds and a request that began before the site was reached. The connection does not give the transaction of a request the
 *    SENDING_TO of a tunnel of the session until the tunnel of the connection is up (it has the 200 of the proxy) and its handshake with the
 *    site is done (TlsHandshaker::NPNComplete: true at once for a plain-text origin). It reads the state of the connection, not of the
 *    transaction: a second request on a tunnel that is up, and a request that takes a connection the speculative transaction brought up,
 *    have no CONNECT of their own.
 *  - StealthTunnelStartsHandshakeLater, the guard of TlsHandshaker::ReportSecureConnectionStart. Mozilla reports the start of the TLS
 *    handshake when it sets the connection up (SetupSSL, for an https origin or an HTTPS proxy), before the CONNECT. The report is left for
 *    the call that comes with the handshake with the site (InitSSLParams at the 200, or EnsureNPNComplete), and is never made for a
 *    plain-text origin behind an HTTPS proxy, whose handshake is the proxy's.
 *  - StealthTunnelAnswered, the notice of nsHttpConnection::HandleTunnelResponse. For a plain-text origin the 200 is the end of the
 *    connection: it is written as connectEnd on the transaction of the request (SetConnectEnd), or on the connect phase of the connection
 *    when the null transaction of the speculative connection drives the CONNECT (SetEvent, as the end of a handshake), which hands it to the request.
 * The other statuses go through, and so does every SENDING_TO of a transaction that is not a request (the null transaction of the speculative
 * connection, an HTTP/2 session) and of a connection that is not a tunnel of the session.
 *
 * Not done here: an HTTPS proxy that answers h2 takes the tunnel of a request as a stream (Http2StreamTunnel), and no transaction that
 * is not an nsHttpTransaction opens one (nsHttpConnection::AddTransaction); there the connection to the proxy is made and warmed, and
 * the transaction is reset (nsHttpConnection::StartSpdy, ResetTransaction).
 */


namespace mozilla::net {

class nsHttpConnectionInfo;
class nsHttpRequestHead;
class nsHttpResponseHead;

// c0ad2379-11c4-4010-9a0c-041d67225795
#define STEALTHTUNNELSPECULATION_IID \
  {0xc0ad2379, 0x11c4, 0x4010, {0x9a, 0x0c, 0x04, 0x1d, 0x67, 0x22, 0x57, 0x95}}

// The head of the answer of a proxy to a CONNECT, read from the bytes the socket gives, as nsHttpTransaction reads the head of any answer
// (ParseHead and ParseLineSegment): the status line (nsHttpResponseHead::ParseStatusLine) and the header lines
// (nsHttpResponseHead::ParseHeaderLine), up to the empty line; an interim answer (1xx but 101) is dropped and the next one is read. No
// socket, no connection: bytes in, a head out.
class StealthTunnelHeadReader {
 public:
  // aMaxBytes: the most the head may hold (network.http.max_response_header_size), the same limit the transaction gives it.
  explicit StealthTunnelHeadReader(uint32_t aMaxBytes);
  ~StealthTunnelHeadReader();

  // Takes the bytes of the answer. *aConsumed is how many of them belong to the head: all of them while the head is not whole, up to and
  // including the empty line when it is (the rest is what follows the head and is the caller's). NS_OK: more is wanted or Done(); an
  // error: the answer is no HTTP head (it does not begin with HTTP/, the status line or a header line does not parse, or it is longer
  // than aMaxBytes) and the connection to the proxy is not to be used.
  nsresult Feed(const char* aData, uint32_t aCount, uint32_t* aConsumed);

  bool Done() const { return mDone; }
  // The head once Done(); null before the first byte.
  nsHttpResponseHead* Head() const { return mHead.get(); }
  // Forgets what was read: the connection asked for another answer (the reset of HandleTunnelResponse).
  void Reset();

 private:
  uint32_t mMaxBytes;
  uint32_t mBytes = 0;
  bool mHaveStatusLine = false;
  bool mDone = false;
  nsCString mLine;
  UniquePtr<nsHttpResponseHead> mHead;
};

enum class StealthTunnelPhase : uint8_t {
  kAwaitingHead,  // the CONNECT is written or on its way: WriteSegments reads the answer of the proxy
  kUp,            // the proxy said 200: a null transaction from here
  kRefused,       // the proxy said something else, or no HTTP: the transaction is closed with its error
};

class StealthTunnelSpeculation final : public SpeculativeTransaction {
 public:
  NS_DECL_ISUPPORTS_INHERITED
  NS_INLINE_DECL_STATIC_IID(STEALTHTUNNELSPECULATION_IID)

  // The arguments of the speculative transaction it stands for (SpeculativeTransaction.h): aCaps are its Caps(), which already hold what
  // the manager added.
  StealthTunnelSpeculation(nsHttpConnectionInfo* aConnInfo, nsIInterfaceRequestor* aCallbacks, uint32_t aCaps);

  // The answer of the proxy to the CONNECT while the tunnel is not up; a null transaction after.
  nsresult WriteSegments(nsAHttpSegmentWriter* aWriter, uint32_t aCount, uint32_t* aCountWritten) override;

  StealthTunnelPhase Phase() const { return mPhase; }

 private:
  ~StealthTunnelSpeculation() override;

  StealthTunnelPhase mPhase = StealthTunnelPhase::kAwaitingHead;
  StealthTunnelHeadReader mHead;
};

// Pure. The speculative transaction that stands for aTrans, or null when aTrans stays what it is: it is already a StealthTunnelSpeculation
// (the one birth), it is the transaction of a fallback, or its connection info is not the tunnel of an HTTP or HTTPS proxy of the
// session: StealthSpeculativeProxyConnects says the proxy is the exit of a speculative connection (not direct, not MASQUE), and the
// connection info says it is an HTTP or HTTPS proxy that CONNECTs (UsingHttpProxy, UsingConnect), not the wildcard of an HTTP/2 proxy and
// no HTTP/3 origin. Never for no proxy, a SOCKS proxy or a plain-text origin that is not tunnelled (behind a proxy of the session every origin is),
// and never for an http proxy whose proxy info holds credentials, unless the connection is the DoH server's (see above). The new transaction has the connection
// info, the callbacks, the caps, the limit of parallel connections, ignoreIdle and allow1918 of aTrans.
already_AddRefed<SpeculativeTransaction> StealthTunnelSpeculationFor(SpeculativeTransaction* aTrans);

class nsAHttpTransaction;
class HttpConnectionBase;
class nsHttpConnection;
class TlsHandshaker;

// Pure. True when aCi is the connection info of a tunnel through an HTTP or HTTPS proxy of the session: StealthSpeculativeProxyConnects says
// the proxy is the exit of a connection (not direct, not MASQUE), and the connection info says it is an HTTP or HTTPS proxy that CONNECTs
// (UsingHttpProxy, UsingConnect), not the wildcard of an HTTP/2 proxy and no HTTP/3 origin. Its credentials are not part of the shape. It is
// the one condition of the tunnel of the session: StealthTunnelSpeculationFor (the transaction that drives the tunnel ahead of the request)
// and StealthTunnelHoldsSendingTo (the timings of the request that opens it) read it here, so they cover the same set.
bool StealthIsTunnelOfTheSession(nsHttpConnectionInfo* aCi);

// Pure. True when the SENDING_TO that a connection with the connection info aCi has for aTrans is not given to it: aStatus is
// NS_NET_STATUS_SENDING_TO, aCi is a tunnel of the session, aTrans is the transaction of a request (an nsHttpTransaction), and either
// aTunnelUp is false (the connection has not had the 200 of the proxy to a CONNECT) or aSiteHandshakeDone is false (the connection has an
// end-to-end TLS handshake with the site that is not done; behind an HTTPS proxy the TLS handshake with the proxy comes first, and the
// CONNECT is not answered yet). aSiteHandshakeDone is true for a connection with nothing to handshake: a plain-text origin, where the 200
// is the end.
bool StealthTunnelHoldsSendingTo(nsHttpConnectionInfo* aCi, nsresult aStatus, nsAHttpTransaction* aTrans, bool aTunnelUp,
                                 bool aSiteHandshakeDone);

// Pure. True when aConn has the 200 of a proxy to a CONNECT (the head the connection
// keeps, HttpConnectionBase::GetProxyConnectResponseHead: it stays while the connection lives, whoever asked for the CONNECT).
bool StealthTunnelIsUp(HttpConnectionBase* aConn);

// The guard of nsHttpConnection::OnTransportStatus: aConn is the connection that is given the status of its socket, aStatus the status,
// aHandshaker the handshaker of the connection (TlsHandshaker::NPNComplete is false from the start of an end-to-end TLS handshake until it
// ends, and true for a connection that has none). True: the status stays with the connection.
bool StealthTunnelHoldsStatus(nsHttpConnection* aConn, nsresult aStatus, const RefPtr<TlsHandshaker>& aHandshaker);

// The guard of TlsHandshaker::ReportSecureConnectionStart: aOwner is the connection of the handshaker. True while the connection is a tunnel
// of the session without the 200 of its proxy: the start of its TLS handshake is not the start of the one with the site.
bool StealthTunnelStartsHandshakeLater(const RefPtr<nsHttpConnection>& aOwner);

// The notice of nsHttpConnection::HandleTunnelResponse: the proxy of the connection aConn answered its CONNECT with aHead. For a tunnel of the
// session to a plain-text origin the 200 is the end of the connection, as the end of the TCP connection to the site is where a user with no
// proxy has it: it is written where the request will read it, on its transaction or on the connect phase the connection hands over.
void StealthTunnelAnswered(nsHttpConnection* aConn, const nsHttpResponseHead& aHead);

// The hook of nsHttpConnection::MakeConnectString, after the line that copies the Proxy-Authorization of the transaction: the one place where
// the header of a CONNECT to the DoH server is born. aTrans is the transaction the CONNECT is written for (whatever it is: the request of the
// DoH server, TRRServiceChannel's or the main thread's, or a null transaction Mozilla makes for the connection, DnsAndConnectSocket.cpp:730-741,
// or the speculative transaction of the tunnel), aConnect the head of the CONNECT. When the connection info is the DoH server's
// (nsHttpConnectionInfo::GetIsTrrServiceChannel), its proxy info holds a Proxy-Authorization (ProxyAuthorizationHeader: the engine gives the
// proxy info of the DoH server one, and none to a page's, SessionRoute.js proxyAuthorizationHeaderFor) and the head holds none yet, the head
// gets it, in the place where the copy puts it: the CONNECT of the DoH server carries it up front whatever transaction writes it, for a proxy
// of any type as TRRServiceChannel does (TRRServiceChannel.cpp:467-477). A request of a page, a connection info that is not the DoH server's,
// a proxy info without the header, and a head that already holds one (TRRServiceChannel, an https proxy of Mozilla's provider) are left as they
// are. Without it a CONNECT written for a null transaction goes out with none, the proxy with credentials answers 407, there is no callback to
// answer, and the resolver opens the next one without end (nsHostResolver.cpp:1414-1419).
// The credential reaches the proxy only: it is in the head of the CONNECT, never in the head of the request sent inside the tunnel.
void StealthDohConnectAuthorization(nsAHttpTransaction* aTrans, nsHttpRequestHead* aConnect);

}  // namespace mozilla::net

#endif  // mozilla_net_StealthTunnelSpeculation_h
