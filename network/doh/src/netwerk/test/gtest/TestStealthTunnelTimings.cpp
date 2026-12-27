/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The statuses a connection gives its transaction for what no loopback socket can make here: the TLS handshake with an HTTPS proxy and with a
// site (there is no TLS server in these tests), and the hold the connection puts on the SENDING_TO of a tunnel of the session
// (StealthTunnelHoldsSendingTo, StealthTunnelSpeculation.h). The transaction is a real nsHttpTransaction, its timings are the ones
// nsHttpTransaction::OnTransportStatus writes, and the statuses are given in the order a connection gives them. The tests of the same
// timings on the real path (a transaction given to the connection manager, a proxy that is a socket on this host) are in
// TestStealthTunnelSpeculation.cpp; they use no function of the correction and run on the code without it. These use the functions of
// the correction, and are in a file of their own for that.

#include <functional>
#include <initializer_list>

#include "gtest/gtest.h"

#include "HttpTrafficAnalyzer.h"
#include "NullHttpTransaction.h"
#include "StealthConnectTestKit.h"
#include "StealthTunnelSpeculation.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/ClassOfService.h"
#include "nsHttp.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpHandler.h"
#include "nsHttpRequestHead.h"
#include "nsHttpTransaction.h"
#include "nsILoadInfo.h"
#include "nsIProtocolHandler.h"
#include "nsIProxyInfo.h"
#include "nsNetCID.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsThreadUtils.h"

using namespace mozilla;
using namespace mozilla::net;
using stealth_connect_test::Kit;

namespace {

// The HTTP handler is the one that gives a request its version, its user agent and the table of header names.
void InitHttp() {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && http);
}

// Runs aFn on the socket thread, where the transactions work, and waits for it.
void OnSts(std::function<void()>&& aFn) {
  nsCOMPtr<nsIEventTarget> sts = gSocketTransportService;
  ASSERT_TRUE(sts);
  NS_DispatchAndSpinEventLoopUntilComplete("TestStealthTunnelTimings"_ns, sts,
                                           NS_NewRunnableFunction("TestStealthTunnelTimings", std::move(aFn)));
}

// One request: the transaction and the head it points to.
struct Request {
  explicit Request(nsHttpConnectionInfo* aCi) : mCi(aCi), mTrans(stealth_connect_test::MakeRequestAsTheChannelDoes(aCi, &mHead)) {}
  nsHttpConnectionInfo* mCi;
  nsHttpRequestHead mHead;
  RefPtr<nsHttpTransaction> mTrans;

  bool Holds(nsresult aStatus, bool aTunnelUp, bool aSiteHandshakeDone) {
    return StealthTunnelHoldsSendingTo(mCi, aStatus, mTrans, aTunnelUp, aSiteHandshakeDone);
  }
  // What nsHttpConnection::OnTransportStatus does: the status goes to the transaction unless the guard holds it.
  void Give(nsresult aStatus, bool aTunnelUp, bool aSiteHandshakeDone) {
    if (!Holds(aStatus, aTunnelUp, aSiteHandshakeDone)) {
      mTrans->OnTransportStatus(nullptr, aStatus, 0);
    }
  }
};

const nsresult kOtherStatuses[] = {NS_NET_STATUS_RESOLVING_HOST,         NS_NET_STATUS_RESOLVED_HOST, NS_NET_STATUS_CONNECTING_TO,
                                   NS_NET_STATUS_CONNECTED_TO,           NS_NET_STATUS_WAITING_FOR,   NS_NET_STATUS_RECEIVING_FROM,
                                   NS_NET_STATUS_TLS_HANDSHAKE_STARTING, NS_NET_STATUS_TLS_HANDSHAKE_ENDED};

}  // namespace

// The hold: a SENDING_TO of the request of a tunnel of the session is held until the connection has the 200 of the proxy and, for an https
// origin, its handshake with the site is done; the other statuses are never held.
TEST(StealthTunnelSpeculation, TheSendingToOfATunnelOfTheSessionIsHeldUntilTheTunnelIsUpAndTheHandshakeWithTheSiteIsDone)
{
  InitHttp();
  Kit k;
  nsHttpConnectionInfo* httpsOriginViaHttp = k.Conn(k.Proxy("http"), "origin.test");
  nsHttpConnectionInfo* httpsOriginViaHttps = k.Conn(k.Proxy("https"), "origin.test");
  nsHttpConnectionInfo* plainOriginViaHttp =
      k.Conn(k.Proxy("http", "gw.test", nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY), "origin.test", false);
  nsHttpConnectionInfo* plainOriginViaHttps =
      k.Conn(k.Proxy("https", "gw.test", nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY), "origin.test", false);
  OnSts([&] {
    for (nsHttpConnectionInfo* ci : {httpsOriginViaHttp, httpsOriginViaHttps}) {
      Request r(ci);
      const char* what = ci == httpsOriginViaHttp ? "https origin via an http proxy" : "https origin via an https proxy";
      for (bool done : {false, true}) {
        EXPECT_TRUE(r.Holds(NS_NET_STATUS_SENDING_TO, /*up*/ false, done)) << what << ": no 200 yet, done " << done;
      }
      EXPECT_TRUE(r.Holds(NS_NET_STATUS_SENDING_TO, /*up*/ true, /*done*/ false)) << what << ": the tunnel is up, the handshake with the site is not done";
      EXPECT_FALSE(r.Holds(NS_NET_STATUS_SENDING_TO, /*up*/ true, /*done*/ true)) << what << ": the tunnel is up and the handshake is done";
      for (nsresult status : kOtherStatuses) {
        for (bool up : {false, true}) {
          for (bool done : {false, true}) {
            EXPECT_FALSE(r.Holds(status, up, done)) << what << ": status " << static_cast<uint32_t>(status);
          }
        }
      }
    }
    // A plain-text origin: nothing to handshake (done is true), the 200 ends the hold. Behind an HTTPS proxy too.
    for (nsHttpConnectionInfo* ci : {plainOriginViaHttp, plainOriginViaHttps}) {
      Request r(ci);
      EXPECT_TRUE(r.Holds(NS_NET_STATUS_SENDING_TO, /*up*/ false, /*done*/ true)) << "plain-text origin: the CONNECT is not answered";
      EXPECT_FALSE(r.Holds(NS_NET_STATUS_SENDING_TO, /*up*/ true, /*done*/ true)) << "plain-text origin: the tunnel is up";
    }
  });
}

// The controls of the hold: no tunnel of the session, no transaction of a request, nothing held. Mozilla's own values.
TEST(StealthTunnelSpeculation, TheSendingToOfWhatIsNoTunnelOfTheSessionOrNoRequestIsNotHeld)
{
  InitHttp();
  Kit k;
  nsHttpConnectionInfo* direct = k.Conn(nullptr, "origin.test");
  nsHttpConnectionInfo* socks = k.Conn(k.Proxy("socks"), "origin.test");
  nsHttpConnectionInfo* absoluteUri = k.Conn(k.Proxy("http"), "origin.test", false);
  nsHttpConnectionInfo* tunnel = k.Conn(k.Proxy("http"), "origin.test");
  OnSts([&] {
    for (nsHttpConnectionInfo* ci : {direct, socks, absoluteUri}) {
      EXPECT_FALSE(StealthIsTunnelOfTheSession(ci));
      Request r(ci);
      for (bool up : {false, true}) {
        for (bool done : {false, true}) {
          EXPECT_FALSE(r.Holds(NS_NET_STATUS_SENDING_TO, up, done)) << "not a tunnel of the session";
        }
      }
    }
    EXPECT_TRUE(StealthIsTunnelOfTheSession(tunnel));
    EXPECT_FALSE(StealthIsTunnelOfTheSession(nullptr));
    // The null transaction that drives a speculative tunnel, and no transaction: the tunnel is the one of the session and nothing is held.
    RefPtr<NullHttpTransaction> null = new NullHttpTransaction(tunnel, nullptr, 0, false);
    EXPECT_FALSE(StealthTunnelHoldsSendingTo(tunnel, NS_NET_STATUS_SENDING_TO, null, false, false));
    EXPECT_FALSE(StealthTunnelHoldsSendingTo(tunnel, NS_NET_STATUS_SENDING_TO, nullptr, false, false));
  });
}

// The timings behind an HTTPS proxy: connectEnd is the end of the handshake with the site, which replaces that of the handshake with the
// proxy, and requestStart is the SENDING_TO of the request, after it. The control gives the same statuses where nothing is held: Mozilla's
// registration keeps the end of the first handshake, as the request began with its SENDING_TO.
TEST(StealthTunnelSpeculation, TheTimingsOfARequestThroughAnHttpsProxyAreTheEndOfTheHandshakeWithTheSiteAndTheRequestAfterIt)
{
  InitHttp();
  Kit k;
  nsHttpConnectionInfo* tunnel = k.Conn(k.Proxy("https"), "origin.test");
  // A SOCKS proxy is no tunnel of the session: the same statuses go to the transaction, whatever they are.
  nsHttpConnectionInfo* control = k.Conn(k.Proxy("socks"), "origin.test");
  OnSts([&] {
    for (nsHttpConnectionInfo* ci : {tunnel, control}) {
      const bool held = ci == tunnel;
      Request r(ci);
      nsHttpTransaction* trans = r.mTrans;
      r.Give(NS_NET_STATUS_CONNECTING_TO, false, false);
      r.Give(NS_NET_STATUS_CONNECTED_TO, false, false);
      const TimeStamp tcpEnd = trans->GetConnectEnd();
      EXPECT_FALSE(tcpEnd.IsNull());
      // The handshake with the proxy (the connection starts it at SetupSSL, with NPNComplete false until it is done).
      r.Give(NS_NET_STATUS_SENDING_TO, false, false);
      r.Give(NS_NET_STATUS_RECEIVING_FROM, false, false);
      r.Give(NS_NET_STATUS_TLS_HANDSHAKE_ENDED, false, true);
      const TimeStamp proxyHandshakeEnd = trans->GetConnectEnd();
      EXPECT_TRUE(proxyHandshakeEnd >= tcpEnd);
      EXPECT_EQ(trans->GetRequestStart().IsNull(), held) << "the handshake with the proxy is not the request";

      // The CONNECT, its answer, and the handshake with the site on the same socket: InitSSLParams sets NPNComplete to false again.
      r.Give(NS_NET_STATUS_SENDING_TO, false, false);
      r.Give(NS_NET_STATUS_WAITING_FOR, false, false);
      r.Give(NS_NET_STATUS_RECEIVING_FROM, true, false);
      r.Give(NS_NET_STATUS_TLS_HANDSHAKE_STARTING, true, false);
      r.Give(NS_NET_STATUS_SENDING_TO, true, false);
      r.Give(NS_NET_STATUS_RECEIVING_FROM, true, false);
      EXPECT_EQ(trans->GetRequestStart().IsNull(), held) << "the handshake with the site is not done";

      const TimeStamp beforeTheEnd = TimeStamp::Now();
      r.Give(NS_NET_STATUS_TLS_HANDSHAKE_ENDED, true, true);
      if (held) {
        EXPECT_TRUE(trans->GetConnectEnd() >= beforeTheEnd) << "connectEnd is the end of the handshake with the site";
        EXPECT_TRUE(trans->GetRequestStart().IsNull());
        r.Give(NS_NET_STATUS_SENDING_TO, true, true);
        const TimeStamp start = trans->GetRequestStart();
        ASSERT_FALSE(start.IsNull()) << "the request is written";
        EXPECT_TRUE(start >= trans->GetConnectEnd()) << "and it began after the connection ended";
      } else {
        EXPECT_EQ(trans->GetConnectEnd(), proxyHandshakeEnd) << "Mozilla: the request began with its first SENDING_TO, connectEnd stays";
        EXPECT_FALSE(trans->GetRequestStart().IsNull());
      }
    }
  });
}
