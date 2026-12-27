/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The speculative connection through an HTTP or HTTPS proxy that CONNECTs and handshakes with the site (StealthTunnelSpeculation.h).
// What is run here is the real code: the transaction, the function the guard calls to make it (StealthTunnelSpeculationFor), the
// function the two hooks of DnsAndConnectSocket::SetupConn call (StealthTunnelDrivesConnect), the real writer of the CONNECT
// (nsHttpConnection::MakeConnectString, which reads the request head of the transaction), and its WriteSegments with a connection
// and a socket that are stand-ins, the answers of a proxy as bytes. The last cases run the whole path against a proxy that is a
// socket on this host: a speculative connection to a name through an HTTP proxy writes the CONNECT, and the ClientHello of the site
// follows the 200 on the same socket; a proxy that refuses is left in silence. Each case has its control: Mozilla's own transactions
// (the plain speculative one, the null one) give Mozilla's values, and the CONNECT of the transaction has no Proxy-Authorization, as the
// CONNECT of Mozilla's own transactions has none, except where the first CONNECT of Mozilla's request has one: an https proxy with
// credentials (nsHttpChannelAuthProvider.cpp:1597-1608), and the DoH server. An http proxy with credentials gets no transaction of ours.

#include <algorithm>
#include <atomic>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <string>

#include "gtest/gtest.h"

#include "HttpConnectionBase.h"
#include "HttpTrafficAnalyzer.h"
#include "NullHttpTransaction.h"
#include "ScopedNSSTypes.h"
#include "SpeculativeTransaction.h"
#include "StealthConnectTarget.h"
#include "StealthConnectTestKit.h"
#include "StealthTunnelSpeculation.h"
#include "mozilla/Components.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/ClassOfService.h"
#include "mozilla/net/DashboardTypes.h"
#include "nsAHttpConnection.h"
#include "nsAHttpTransaction.h"
#include "nsCOMPtr.h"
#include "nsHttp.h"
#include "nsHttpConnection.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpConnectionMgr.h"
#include "nsHttpHandler.h"
#include "nsHttpRequestHead.h"
#include "nsHttpResponseHead.h"
#include "nsHttpTransaction.h"
#include "nsIDNSService.h"
#include "nsIInputStream.h"
#include "nsILoadInfo.h"
#include "nsIProtocolHandler.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsIStreamListener.h"
#include "nsISupportsPriority.h"
#include "nsITransport.h"
#include "nsNetCID.h"
#include "nsProxyInfo.h"
#include "nsQueryObject.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsStreamUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "prerror.h"
#include "prinrval.h"
#include "prio.h"
#include "prnetdb.h"

using namespace mozilla;
using namespace mozilla::net;

namespace {

// The HTTP handler is the one that gives a request its version, its user agent and the table of header names.
void InitHttp() {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && http);
  // NSS is brought up here, on the main thread. The connection to an https origin asks for the "ssl" socket provider on the socket thread,
  // which brings NSS up by waiting for the main thread when nothing did it before, and the main thread of these tests waits in PR_Accept
  // for that very connection.
  EXPECT_TRUE(EnsureNSSInitializedChromeOrContent());
}

// Holds what a test makes for as long as the test runs, so that the functions are given plain pointers.
struct Kit {
  nsTArray<RefPtr<nsProxyInfo>> mProxies;
  nsTArray<RefPtr<nsHttpConnectionInfo>> mConnections;

  nsProxyInfo* Proxy(const char* aType, const char* aHost = "gw.test", int32_t aPort = 8080, const nsACString& aAuthorization = ""_ns,
                     uint32_t aFlags = 0, const nsACString& aIsolationKey = ""_ns) {
    nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    if (!ps) {
      return nullptr;
    }
    nsCOMPtr<nsIProxyInfo> info;
    nsresult rv = ps->NewProxyInfoWithAuth(nsDependentCString(aType), nsDependentCString(aHost), aPort, ""_ns, ""_ns, aAuthorization,
                                           aIsolationKey, aFlags, UINT32_MAX, nullptr, getter_AddRefs(info));
    if (NS_FAILED(rv) || !info) {
      return nullptr;
    }
    mProxies.AppendElement(static_cast<nsProxyInfo*>(info.get()));
    return mProxies.LastElement();
  }

  // A MASQUE (HTTP/3) proxy, the type only NewMASQUEProxyInfo makes.
  nsProxyInfo* Masque() {
    nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    if (!ps) {
      return nullptr;
    }
    nsCOMPtr<nsIProxyInfo> info;
    nsresult rv = ps->NewMASQUEProxyInfo("gw.test"_ns, 8443, "https://gw.test:8443/.well-known/masque/udp/{target_host}/{target_port}/"_ns,
                                         ""_ns, ""_ns, 0, UINT32_MAX, nullptr, getter_AddRefs(info));
    if (NS_FAILED(rv) || !info) {
      return nullptr;
    }
    mProxies.AppendElement(static_cast<nsProxyInfo*>(info.get()));
    return mProxies.LastElement();
  }

  // aTls: https:// (a tunnel through an HTTP or HTTPS proxy); false: http:// (the absolute URI, no tunnel).
  nsHttpConnectionInfo* Conn(nsProxyInfo* aProxy, const char* aOrigin, bool aTls = true) {
    mConnections.AppendElement(new nsHttpConnectionInfo(nsDependentCString(aOrigin), aTls ? 443 : 80, ""_ns, ""_ns, aProxy,
                                                        OriginAttributes(), aTls, false));
    return mConnections.LastElement();
  }
};

// A pref set for the length of a test and given back to what it was.
class PrefGuard {
 public:
  PrefGuard(const char* aName, const nsCString& aValue) : mName(aName) {
    mHad = NS_SUCCEEDED(Preferences::GetCString(aName, mOld));
    EXPECT_EQ(Preferences::SetCString(aName, aValue), NS_OK);
  }
  ~PrefGuard() {
    if (mHad) {
      Preferences::SetCString(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  bool mHad = false;
  nsCString mOld;
};

// The CONNECT request of the tunnel of a transaction, as nsHttpConnection::MakeConnectString writes it for the proxy: the function that
// reads the request head of the transaction and the one the hook of the literal sits in.
nsCString ConnectTextOf(nsAHttpTransaction* aTrans) {
  nsHttpRequestHead head;
  nsAutoCString text;
  nsresult rv = nsHttpConnection::MakeConnectString(aTrans, &head, text, false);
  EXPECT_TRUE(NS_SUCCEEDED(rv));
  return nsCString(text);
}

bool Has(const nsCString& aText, const char* aPart) { return aText.Find(aPart) != kNotFound; }

// A connection that takes what the transaction gives it and says what a connection says to the head of a CONNECT answer: it asks for a
// reset on the 200 (nsHttpConnection::HandleTunnelResponse) and leaves everything else to the transaction.
class FakeConnection final : public nsAHttpConnection {
 public:
  NS_INLINE_DECL_REFCOUNTING_INHERITED(FakeConnection, nsAHttpConnection)
  NS_DECL_NSAHTTPCONNECTION(mNothing)

  // What it was given.
  uint32_t mHeadsGiven = 0;
  uint16_t mStatusGiven = 0;
  uint32_t mDontReuseCalls = 0;
  nsCString mPushedBack;
  // What it answers.
  bool mResetOn200 = true;
  RefPtr<nsAHttpConnection> mNothing;  // the connection the forwarding methods of the macro would forward to: none

 private:
  ~FakeConnection() = default;
};

nsresult FakeConnection::OnHeadersAvailable(nsAHttpTransaction*, nsHttpRequestHead*, nsHttpResponseHead* aHead, bool* aReset) {
  ++mHeadsGiven;
  mStatusGiven = aHead->Status();
  *aReset = mResetOn200 && mStatusGiven == 200;
  return NS_OK;
}
void FakeConnection::CloseTransaction(nsAHttpTransaction*, nsresult) {}
nsresult FakeConnection::TakeTransport(nsISocketTransport**, nsIAsyncInputStream**, nsIAsyncOutputStream**) {
  return NS_ERROR_NOT_IMPLEMENTED;
}
WebTransportSessionBase* FakeConnection::GetWebTransportSession(nsAHttpTransaction*) { return nullptr; }
bool FakeConnection::IsPersistent() { return true; }
bool FakeConnection::IsReused() { return false; }
void FakeConnection::DontReuse() { ++mDontReuseCalls; }
nsresult FakeConnection::PushBack(const char* aData, uint32_t aLength) {
  mPushedBack.Assign(aData, aLength);
  return NS_OK;
}
already_AddRefed<HttpConnectionBase> FakeConnection::TakeHttpConnection() { return nullptr; }
already_AddRefed<HttpConnectionBase> FakeConnection::HttpConnection() { return nullptr; }
void FakeConnection::CurrentBrowserIdChanged(uint64_t) {}
PRIntervalTime FakeConnection::LastWriteTime() { return 0; }

// The socket: what the proxy sent, one read at a time, and what it says when there is nothing more (the connection keeps that condition).
class FakeWriter final : public nsAHttpSegmentWriter {
 public:
  nsresult OnWriteSegment(char* aSegment, uint32_t aCount, uint32_t* aWritten) override {
    ++mCalls;
    if (mNext >= mReads.Length()) {
      *aWritten = 0;
      return mWhenEmpty;
    }
    const nsCString& read = mReads[mNext++];
    uint32_t n = std::min<uint32_t>(aCount, read.Length());
    memcpy(aSegment, read.get(), n);
    *aWritten = n;
    return NS_OK;
  }

  nsTArray<nsCString> mReads;
  size_t mNext = 0;
  uint32_t mCalls = 0;
  nsresult mWhenEmpty = NS_BASE_STREAM_WOULD_BLOCK;
};

struct Written {
  nsresult mRv;
  uint32_t mCount;
};

Written WriteOnce(nsAHttpTransaction* aTrans, FakeWriter& aWriter) {
  uint32_t count = 99;
  nsresult rv = aTrans->WriteSegments(&aWriter, 4096, &count);
  return {rv, count};
}

const char kAnswer200[] = "HTTP/1.1 200 Connection established\r\n\r\n";

nsCString Answer(uint32_t aStatus, const char* aReason) {
  nsCString head;
  head.AppendPrintf("HTTP/1.1 %u %s\r\nProxy-Authenticate: Basic realm=\"x\"\r\nContent-Length: 0\r\n\r\n", aStatus, aReason);
  return head;
}

// A proxy that is a socket on this host: it accepts the connection the browser opens, reads the CONNECT, and answers what the test says.
// The bound only turns a connection that never comes (or a request that is never written) into a failure: a green run never waits for it.
const PRIntervalTime kBound = PR_SecondsToInterval(30);
const int32_t kTimedOut = -2;

class LoopbackProxy {
 public:
  ~LoopbackProxy() {
    if (mClient) {
      PR_Close(mClient);
    }
    if (mListen) {
      PR_Close(mListen);
    }
  }

  bool Listen() {
    mListen = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (!mListen || PR_InitializeNetAddr(PR_IpAddrLoopback, 0, &addr) != PR_SUCCESS || PR_Bind(mListen, &addr) != PR_SUCCESS ||
        PR_Listen(mListen, 1) != PR_SUCCESS || PR_GetSockName(mListen, &addr) != PR_SUCCESS) {
      return false;
    }
    mPort = PR_ntohs(addr.inet.port);
    return true;
  }
  int32_t Port() const { return mPort; }

  bool Accept() {
    PRNetAddr peer;
    mClient = PR_Accept(mListen, &peer, kBound);
    return mClient != nullptr;
  }

  // The request line and the headers, up to the empty line.
  nsCString ReadRequest() {
    nsCString text;
    char buffer[1024];
    while (text.Find("\r\n\r\n") == kNotFound) {
      int32_t n = Recv(buffer, sizeof(buffer));
      if (n <= 0) {
        break;
      }
      text.Append(buffer, n);
    }
    return text;
  }

  // 0 or less than 0: the other side closed (or kTimedOut: it did not).
  int32_t Recv(char* aBuffer, size_t aSize) {
    int32_t n = PR_Recv(mClient, aBuffer, aSize, 0, kBound);
    if (n < 0 && PR_GetError() == PR_IO_TIMEOUT_ERROR) {
      return kTimedOut;
    }
    return n;
  }

  void Send(const nsCString& aText) { EXPECT_EQ(PR_Send(mClient, aText.get(), aText.Length(), 0, kBound), (int32_t)aText.Length()); }

 private:
  PRFileDesc* mListen = nullptr;
  PRFileDesc* mClient = nullptr;
  int32_t mPort = 0;
};

struct Exchange {
  nsCString mRequest;
  int32_t mAfter = -1;  // how many bytes the browser wrote after the answer (kTimedOut: it waited, and neither wrote nor closed)
  unsigned char mFirstBytes[6] = {};
};

// A speculative connection to origin.test through an HTTP proxy that is a socket here, with the proxy answering aAnswer to the CONNECT. The
// name resolves to 203.0.113.7 (network.dns.forceResolve stands for the DoH answer), which the CONNECT names. The proxy is at 127.0.0.1,
// which forceResolve leaves alone. Context 0 has an HTTP road that takes addresses (network.trr.stealth.roads): with no road the connection is
// the direct line, and Mozilla's CONNECT names the origin.
Exchange SpeculateThroughALoopbackProxy(const nsACString& aAuthorization, const nsCString& aAnswer) {
  Exchange out;
  InitHttp();
  PrefGuard force("network.dns.forceResolve", "203.0.113.7"_ns);
  PrefGuard roads("network.trr.stealth.roads", "0=http,name,address,v4"_ns);
  // The browser has the DNS service, created on the main thread before any speculative connection. Off the main thread
  // nsDNSService::GetSingleton does not create it and gives null (nsDNSService2.cpp:823-825), and the lookup of the origin
  // (StealthConnectLookup::Start, StealthConnectTarget.cpp) asks for it on the socket thread, as Mozilla does in
  // DnsAndConnectSocket.cpp: here nothing has created it yet, so it is created first, as the browser does.
  nsCOMPtr<nsIDNSService> dns = mozilla::components::DNS::Service();
  if (!dns) {
    ADD_FAILURE() << "the DNS service was not created on the main thread";
    return out;
  }
  LoopbackProxy proxy;
  if (!proxy.Listen()) {
    ADD_FAILURE() << "no socket to listen on";
    return out;
  }
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http", "127.0.0.1", proxy.Port(), aAuthorization), "origin.test");
  EXPECT_TRUE(ci);
  if (!ci || !gHttpHandler) {
    return out;
  }
  // The call of the preconnect of a page (StealthSpeculativeThroughProxy): the manager of the handler, with the connection info of the
  // request that follows.
  EXPECT_TRUE(NS_SUCCEEDED(gHttpHandler->MaybeSpeculativeConnectWithHTTPSRR(ci, nullptr, 0, false)));
  if (!proxy.Accept()) {
    ADD_FAILURE() << "the browser opened no connection to the proxy";
    return out;
  }
  out.mRequest = proxy.ReadRequest();
  proxy.Send(aAnswer);
  out.mAfter = proxy.Recv(reinterpret_cast<char*>(out.mFirstBytes), sizeof(out.mFirstBytes));
  return out;
}

// Runs aFn on the socket thread, where the transactions and the connections work, and waits for it. The thread takes its events one after
// the other, and the status of the socket (SENDING_TO) is given inside the event that wrote the bytes: what is run here after the proxy has
// read them runs after the transaction was given that status or was not.
void OnSts(std::function<void()>&& aFn) {
  nsCOMPtr<nsIEventTarget> sts = gSocketTransportService;
  ASSERT_TRUE(sts);
  NS_DispatchAndSpinEventLoopUntilComplete("TestStealthTunnelSpeculation"_ns, sts,
                                           NS_NewRunnableFunction("TestStealthTunnelSpeculation", std::move(aFn)));
}

// Takes what a response gives and says when it is over: the request that reads it is done.
class DrainListener final : public nsIStreamListener {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

  bool mStopped = false;  // main thread

 private:
  ~DrainListener() = default;
};

NS_IMPL_ISUPPORTS(DrainListener, nsIStreamListener, nsIRequestObserver)

NS_IMETHODIMP DrainListener::OnStartRequest(nsIRequest*) { return NS_OK; }
NS_IMETHODIMP DrainListener::OnStopRequest(nsIRequest*, nsresult) {
  mStopped = true;
  return NS_OK;
}
NS_IMETHODIMP DrainListener::OnDataAvailable(nsIRequest*, nsIInputStream* aStream, uint64_t, uint32_t aCount) {
  uint32_t read = 0;
  return aStream->ReadSegments(NS_DiscardSegment, nullptr, aCount, &read);
}

// Asks the connection manager, on the socket thread and turn after turn, whether it holds an idle connection: the one a speculative
// transaction brought up and put in the pool. The deadline only turns a connection that never comes into a failure.
class IdleConnectionPoll final : public Runnable {
 public:
  IdleConnectionPoll() : Runnable("IdleConnectionPoll"), mDeadline(TimeStamp::Now() + TimeDuration::FromSeconds(30)) {}

  NS_IMETHOD Run() override {
    nsTArray<HttpRetParams> data;
    gHttpHandler->ConnMgr()->GetConnectionData(&data);
    for (const HttpRetParams& entry : data) {
      if (!entry.idle.IsEmpty()) {
        mState = 1;
        return NS_OK;
      }
    }
    if (TimeStamp::Now() > mDeadline) {
      mState = 2;
      return NS_OK;
    }
    nsCOMPtr<nsIRunnable> self(this);
    return gSocketTransportService->Dispatch(self.forget(), NS_DISPATCH_NORMAL);
  }

  std::atomic<int> mState{0};  // 0 asking, 1 an idle connection, 2 none by the deadline

 private:
  ~IdleConnectionPoll() = default;
  const TimeStamp mDeadline;
};

// A request of a page through an HTTP proxy that is a socket on this host: the transaction is the browser's own, given to the connection
// manager as a channel gives it, and the connection is the one the manager makes to the proxy. The name resolves to 203.0.113.7 as in
// SpeculateThroughALoopbackProxy, which the CONNECT names; the proxy is at 127.0.0.1, which forceResolve leaves alone. aTunnel: the proxy
// carries the flag the browser gives the proxy of a session (ALWAYS_TUNNEL_VIA_PROXY), so every origin is a CONNECT; false: the proxy of
// Mozilla's own request, a plain-text origin through it is the absolute URI and no CONNECT.
class RequestThroughALoopbackProxy {
 public:
  RequestThroughALoopbackProxy() {
    InitHttp();
    // The DNS service is created on the main thread, as the browser does, before the lookup of the origin asks for it on the socket thread.
    mDns = mozilla::components::DNS::Service();
  }

  ~RequestThroughALoopbackProxy() {
    for (const RefPtr<nsHttpTransaction>& trans : {mTrans, mSecond}) {
      if (trans) {
        (void)gHttpHandler->CancelTransaction(trans, NS_ERROR_ABORT);
      }
    }
    OnSts([] {});
    // Before the request heads they point to.
    mTrans = nullptr;
    mSecond = nullptr;
  }

  // The proxy listens and the connection info of the requests is made. False (and a failure) when it cannot be.
  bool Listen(bool aTls, bool aTunnel) {
    if (!mDns || !gHttpHandler || !mProxy.Listen()) {
      ADD_FAILURE() << "no DNS service, no handler or no socket to listen on";
      return false;
    }
    nsProxyInfo* proxy = mKit.Proxy("http", "127.0.0.1", mProxy.Port(), ""_ns, aTunnel ? nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY : 0);
    mCi = mKit.Conn(proxy, "origin.test", aTls);
    if (!mCi) {
      ADD_FAILURE() << "no connection info";
      return false;
    }
    return true;
  }

  // The first request is initiated, and the proxy has the connection of the browser.
  bool Start() {
    if (!Initiate(mHead, mTrans, mFirstListener)) {
      return false;
    }
    if (!mProxy.Accept()) {
      ADD_FAILURE() << "the browser opened no connection to the proxy";
      return false;
    }
    return true;
  }

  // A second request with the connection info of the first, to find the connection of the first where it left it.
  bool StartSecond() { return Initiate(mSecondHead, mSecond, mSecondListener); }

  // The speculative connection of a page's preconnect (StealthSpeculativeThroughProxy): the manager of the handler, with the connection
  // info of the request that follows. The proxy has the connection of the browser.
  bool Preconnect() {
    if (!NS_SUCCEEDED(gHttpHandler->MaybeSpeculativeConnectWithHTTPSRR(mCi, nullptr, 0, false))) {
      ADD_FAILURE() << "the speculative connection was not made";
      return false;
    }
    if (!mProxy.Accept()) {
      ADD_FAILURE() << "the browser opened no connection to the proxy";
      return false;
    }
    return true;
  }

  // The first request is initiated where a connection already waits for it: the proxy has none to accept.
  bool StartWithoutAccept() { return Initiate(mHead, mTrans, mFirstListener); }

  bool Open(bool aTls, bool aTunnel) { return Listen(aTls, aTunnel) && Start(); }

  // After this the socket thread has finished what the bytes the proxy has read began.
  void Settle() {
    OnSts([] {});
  }

  // The pool holds a connection: the one the speculative transaction brought up.
  bool WaitForAnIdleConnection() {
    RefPtr<IdleConnectionPoll> poll = new IdleConnectionPoll();
    nsCOMPtr<nsIRunnable> first(poll);
    if (NS_FAILED(gSocketTransportService->Dispatch(first.forget(), NS_DISPATCH_NORMAL))) {
      return false;
    }
    return SpinEventLoopUntil("TestStealthTunnelSpeculation"_ns, [&] { return poll->mState != 0; }) && poll->mState == 1;
  }

  // The first request has its whole response.
  bool WaitForTheFirstResponse() {
    return SpinEventLoopUntil("TestStealthTunnelSpeculation"_ns, [&] { return mFirstListener->mStopped; });
  }

  LoopbackProxy mProxy;
  RefPtr<nsHttpTransaction> mTrans;
  RefPtr<nsHttpTransaction> mSecond;
  nsHttpConnectionInfo* mCi = nullptr;

 private:
  bool Initiate(nsHttpRequestHead& aHead, RefPtr<nsHttpTransaction>& aTrans, RefPtr<DrainListener>& aListener) {
    if (!mCi) {
      return false;
    }
    aTrans = stealth_connect_test::MakeRequestAsTheChannelDoes(mCi, &aHead);
    aListener = new DrainListener();
    nsCOMPtr<nsIRequest> pump;
    if (NS_FAILED(aTrans->AsyncRead(aListener, getter_AddRefs(pump)))) {
      ADD_FAILURE() << "no one to read the response";
      return false;
    }
    mPumps.AppendElement(pump);
    if (NS_FAILED(gHttpHandler->InitiateTransaction(aTrans, nsISupportsPriority::PRIORITY_NORMAL))) {
      ADD_FAILURE() << "the manager did not take the transaction";
      return false;
    }
    return true;
  }

  PrefGuard mForce{"network.dns.forceResolve", "203.0.113.7"_ns};
  PrefGuard mRoads{"network.trr.stealth.roads", "0=http,name,address,v4"_ns};
  nsCOMPtr<nsIDNSService> mDns;
  Kit mKit;
  nsHttpRequestHead mHead;
  nsHttpRequestHead mSecondHead;
  RefPtr<DrainListener> mFirstListener;
  RefPtr<DrainListener> mSecondListener;
  nsTArray<nsCOMPtr<nsIRequest>> mPumps;
};

const char kEmptyResponse[] = "HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n";

}  // namespace

// The head of the answer: the status line and the headers up to the empty line, in whatever pieces the socket gives it, and what comes
// after the head is not taken.
TEST(StealthTunnelSpeculation, TheHeadReaderTakesTheHeadOfTheAnswerAndNothingAfterIt)
{
  InitHttp();
  const nsCString head = "HTTP/1.1 200 Connection established\r\nProxy-Agent: test\r\n\r\n"_ns;
  const nsCString after = "\x16\x03\x01"_ns;

  StealthTunnelHeadReader whole(4096);
  uint32_t consumed = 0;
  nsCString all = head + after;
  EXPECT_TRUE(NS_SUCCEEDED(whole.Feed(all.get(), all.Length(), &consumed)));
  EXPECT_TRUE(whole.Done());
  EXPECT_EQ(consumed, head.Length()) << "the three bytes of what follows are not the head's";
  ASSERT_TRUE(whole.Head());
  EXPECT_EQ(whole.Head()->Status(), 200);

  StealthTunnelHeadReader pieces(4096);
  for (uint32_t i = 0; i < head.Length(); ++i) {
    EXPECT_FALSE(pieces.Done());
    EXPECT_TRUE(NS_SUCCEEDED(pieces.Feed(head.get() + i, 1, &consumed)));
    EXPECT_EQ(consumed, 1u);
  }
  EXPECT_TRUE(pieces.Done()) << "a head in pieces of one byte is the head";
  EXPECT_EQ(pieces.Head()->Status(), 200);

  // The empty line is not the end while it is not there; an interim answer is dropped and the final one is read; a bare LF ends a line.
  StealthTunnelHeadReader open(4096);
  const nsCString notYet = "HTTP/1.1 200 OK\r\nX: y\r\n"_ns;
  EXPECT_TRUE(NS_SUCCEEDED(open.Feed(notYet.get(), notYet.Length(), &consumed)));
  EXPECT_FALSE(open.Done());
  StealthTunnelHeadReader interim(4096);
  const nsCString two = "HTTP/1.1 100 Continue\r\n\r\nHTTP/1.1 407 Proxy Authentication Required\r\n\r\n"_ns;
  EXPECT_TRUE(NS_SUCCEEDED(interim.Feed(two.get(), two.Length(), &consumed)));
  EXPECT_TRUE(interim.Done());
  EXPECT_EQ(interim.Head()->Status(), 407);
  StealthTunnelHeadReader lf(4096);
  const nsCString bare = "HTTP/1.0 200 OK\n\n"_ns;
  EXPECT_TRUE(NS_SUCCEEDED(lf.Feed(bare.get(), bare.Length(), &consumed)));
  EXPECT_TRUE(lf.Done());
  EXPECT_EQ(consumed, bare.Length());
}

// Control: what is no HTTP head is no answer, and ParseStatusLine alone would read it as a 0.9 answer with status 200.
TEST(StealthTunnelSpeculation, WhatIsNotAnHttpHeadIsRefusedAndALongHeadIsToo)
{
  InitHttp();
  uint32_t consumed = 0;
  for (const char* junk : {"garbage\r\n\r\n", "\r\n", "SSH-2.0-OpenSSH\r\n\r\n", "<html>200</html>\r\n\r\n"}) {
    StealthTunnelHeadReader reader(4096);
    EXPECT_TRUE(NS_FAILED(reader.Feed(junk, strlen(junk), &consumed))) << junk;
    EXPECT_FALSE(reader.Done()) << junk;
  }
  StealthTunnelHeadReader tooLong(16);
  const nsCString longHead = "HTTP/1.1 200 Connection established\r\n\r\n"_ns;
  EXPECT_EQ(tooLong.Feed(longHead.get(), longHead.Length(), &consumed), NS_ERROR_FILE_TOO_BIG);
  // A reader that is reset reads the next answer.
  StealthTunnelHeadReader again(4096);
  EXPECT_TRUE(NS_SUCCEEDED(again.Feed(longHead.get(), longHead.Length(), &consumed)));
  EXPECT_TRUE(again.Done());
  again.Reset();
  EXPECT_FALSE(again.Done());
  EXPECT_TRUE(NS_SUCCEEDED(again.Feed(longHead.get(), longHead.Length(), &consumed)));
  EXPECT_TRUE(again.Done());
}

// The hook of DnsAndConnectSocket::SetupConn: true for the transaction of the tunnel; Mozilla's value for the plain speculative
// transaction, for the null one and for none.
TEST(StealthTunnelSpeculation, TheHookSaysATunnelSpeculationDrivesTheConnectAndGivesMozillasValueForEveryOtherTransaction)
{
  InitHttp();
  Kit k;
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("http"), "origin.test");
  RefPtr<StealthTunnelSpeculation> ours = new StealthTunnelSpeculation(ci, nullptr, 0);
  RefPtr<SpeculativeTransaction> plain = new SpeculativeTransaction(ci, nullptr, 0, nullptr, false);
  RefPtr<NullHttpTransaction> null = new NullHttpTransaction(ci, nullptr, 0, false);
  for (bool mozilla : {false, true}) {
    EXPECT_TRUE(StealthTunnelDrivesConnect(ours.get(), mozilla)) << "Mozilla says " << mozilla;
    for (nsAHttpTransaction* other : std::initializer_list<nsAHttpTransaction*>{plain.get(), null.get(), nullptr}) {
      EXPECT_EQ(StealthTunnelDrivesConnect(other, mozilla), mozilla) << "Mozilla says " << mozilla;
    }
  }

  // The argument of the hook is Mozilla's expression of the branch of the idle connections, `FirstHopSSL() && !UsingConnect()`. For a
  // tunnel to a plain-text origin behind an HTTP proxy FirstHopSSL is false, so Mozilla's value is false and nothing but the hook can say
  // that the transaction drives the CONNECT; for every transaction of Mozilla it stays false. The proxy carries the nsIProxyInfo flag
  // ALWAYS_TUNNEL_VIA_PROXY, as the browser gives it to every http/https proxy of the session (juggler/SessionRoute.js, tunnelFlagFor);
  // necko turns it into the resolve flag RESOLVE_ALWAYS_TUNNEL (nsProtocolProxyService.cpp, NewProxyInfo_Internal), which makes
  // UsingConnect() true (nsHttpConnectionInfo.cpp).
  nsProxyInfo* alwaysTunnel = k.Proxy("http", "gw.test", 8080, ""_ns, nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY);
  nsHttpConnectionInfo* plainTunnel = k.Conn(alwaysTunnel, "origin.test", false);
  ASSERT_TRUE(plainTunnel->UsingConnect());
  ASSERT_FALSE(plainTunnel->FirstHopSSL());
  const bool mozillaDrivesPlainTunnel = plainTunnel->FirstHopSSL() && !plainTunnel->UsingConnect();
  EXPECT_FALSE(mozillaDrivesPlainTunnel);
  RefPtr<StealthTunnelSpeculation> oursPlain = new StealthTunnelSpeculation(plainTunnel, nullptr, 0);
  RefPtr<SpeculativeTransaction> plainPlain = new SpeculativeTransaction(plainTunnel, nullptr, 0, nullptr, false);
  RefPtr<NullHttpTransaction> nullPlain = new NullHttpTransaction(plainTunnel, nullptr, 0, false);
  EXPECT_TRUE(StealthTunnelDrivesConnect(oursPlain.get(), mozillaDrivesPlainTunnel));
  for (nsAHttpTransaction* other : std::initializer_list<nsAHttpTransaction*>{plainPlain.get(), nullPlain.get(), nullptr}) {
    EXPECT_FALSE(StealthTunnelDrivesConnect(other, mozillaDrivesPlainTunnel));
  }
  // And for a tunnel to an https origin FirstHopSSL is true and UsingConnect is true: Mozilla's value is false there too.
  nsHttpConnectionInfo* tlsTunnel = k.Conn(k.Proxy("http"), "origin.test");
  ASSERT_TRUE(tlsTunnel->UsingConnect());
  ASSERT_TRUE(tlsTunnel->FirstHopSSL());
  EXPECT_FALSE(tlsTunnel->FirstHopSSL() && !tlsTunnel->UsingConnect());
  RefPtr<StealthTunnelSpeculation> oursTls = new StealthTunnelSpeculation(tlsTunnel, nullptr, 0);
  EXPECT_TRUE(StealthTunnelDrivesConnect(oursTls.get(), false));
}

// The guard makes the transaction only for the tunnel of an HTTP or HTTPS proxy, once, and gives it what the speculative one had.
TEST(StealthTunnelSpeculation, TheGuardMakesTheTransactionOnlyForTheTunnelOfAnHttpOrHttpsProxy)
{
  InitHttp();
  Kit k;
  auto made = [](nsHttpConnectionInfo* aCi) {
    RefPtr<SpeculativeTransaction> trans = new SpeculativeTransaction(aCi, nullptr, 0, nullptr, false);
    RefPtr<SpeculativeTransaction> got = StealthTunnelSpeculationFor(trans.get());
    return got;
  };
  auto isOurs = [](SpeculativeTransaction* aTrans) {
    RefPtr<StealthTunnelSpeculation> ours = do_QueryObject(aTrans);
    return !!ours;
  };
  for (const char* type : {"http", "https"}) {
    RefPtr<SpeculativeTransaction> got = made(k.Conn(k.Proxy(type), "origin.test"));
    ASSERT_TRUE(got) << type;
    EXPECT_TRUE(isOurs(got)) << type;
    // The tunnel is the request of an https origin; a plain-text one through an HTTP proxy is the absolute URI, no tunnel.
    EXPECT_FALSE(made(k.Conn(k.Proxy(type), "origin.test", false))) << type;
  }
  // An HTTP proxy that carries the nsIProxyInfo flag ALWAYS_TUNNEL_VIA_PROXY (necko turns it into the resolve flag RESOLVE_ALWAYS_TUNNEL)
  // tunnels whatever the scheme of the origin: it is one.
  nsProxyInfo* alwaysTunnel = k.Proxy("http", "gw.test", 8080, ""_ns, nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY);
  EXPECT_TRUE(made(k.Conn(alwaysTunnel, "origin.test", false)));
  // No proxy, SOCKS, a MASQUE proxy, and the origin with a plain-text request: Mozilla's transaction stays.
  EXPECT_FALSE(made(k.Conn(nullptr, "origin.test")));
  EXPECT_FALSE(made(k.Conn(k.Proxy("socks"), "origin.test")));
  EXPECT_FALSE(made(k.Conn(k.Proxy("socks4"), "origin.test")));
  EXPECT_FALSE(made(k.Conn(k.Proxy("socks"), "origin.test", false)));
  EXPECT_FALSE(made(k.Conn(k.Proxy("http"), "origin.test", false)));
  nsProxyInfo* masque = k.Masque();
  ASSERT_TRUE(masque);
  EXPECT_FALSE(made(k.Conn(masque, "origin.test")));

  // Once: what the guard is given again is the transaction it made, and the transaction of a fallback is not made over.
  nsHttpConnectionInfo* ci = k.Conn(k.Proxy("https"), "origin.test");
  RefPtr<SpeculativeTransaction> first = made(ci);
  ASSERT_TRUE(first);
  RefPtr<SpeculativeTransaction> madeOverFirst = StealthTunnelSpeculationFor(first.get());
  EXPECT_FALSE(madeOverFirst);
  RefPtr<FallbackTransaction> fallback = new FallbackTransaction(ci, nullptr, 0, nullptr);
  RefPtr<SpeculativeTransaction> madeOverFallback = StealthTunnelSpeculationFor(fallback.get());
  EXPECT_FALSE(madeOverFallback);

  // It stands for the transaction it replaces: the connection info, the caps, and the limits that came with it.
  RefPtr<SpeculativeTransaction> source =
      new SpeculativeTransaction(ci, nullptr, NS_HTTP_LOAD_ANONYMOUS | NS_HTTP_ERROR_SOFTLY, nullptr, false);
  RefPtr<SpeculativeTransaction> bare = StealthTunnelSpeculationFor(source.get());
  ASSERT_TRUE(bare);
  EXPECT_EQ(bare->ConnectionInfo(), ci);
  EXPECT_EQ(bare->Caps(), source->Caps());
  EXPECT_TRUE(bare->ParallelSpeculativeConnectLimit().isNothing());
  EXPECT_TRUE(bare->IgnoreIdle().isNothing());
  EXPECT_TRUE(bare->Allow1918().isNothing());
  source->SetParallelSpeculativeConnectLimit(3);
  source->SetIgnoreIdle(true);
  source->SetAllow1918(true);
  RefPtr<SpeculativeTransaction> full = StealthTunnelSpeculationFor(source.get());
  ASSERT_TRUE(full);
  EXPECT_EQ(full->Caps(), source->Caps());
  EXPECT_EQ(full->ParallelSpeculativeConnectLimit().valueOr(0), 3u);
  EXPECT_EQ(full->IgnoreIdle().valueOr(false), true);
  EXPECT_EQ(full->Allow1918().valueOr(false), true);
}

// The CONNECT of the transaction is what the CONNECT of a speculative transaction of Mozilla is for the same connection info where Mozilla's
// first CONNECT has no Proxy-Authorization (a connection that is not the DoH server's, whatever its proxy info holds): a proxy with no
// credentials, and an http or https proxy with them (the transaction is made directly here; the guard makes none for a proxy with
// credentials, see AnHttpProxyWithCredentialsGetsNoDriverUnlessTheConnectionIsTheDoHServers). The control: Mozilla's plain
// speculative transaction and null transaction, and the request head is the same.
TEST(StealthTunnelSpeculation, TheConnectCarriesNoProxyAuthorizationWhereMozillasFirstConnectCarriesNoneAndIsThatOfMozillasTransaction)
{
  InitHttp();
  Kit k;
  struct Case {
    const char* mType;
    bool mHasAuth;
  };
  for (const Case& c : {Case{"http", true}, Case{"http", false}, Case{"https", true}, Case{"https", false}}) {
    nsProxyInfo* proxy = c.mHasAuth ? k.Proxy(c.mType, "gw.test", 8080, "Basic dTpw"_ns) : k.Proxy(c.mType);
    nsHttpConnectionInfo* ci = k.Conn(proxy, "origin.test");
    ASSERT_TRUE(ci->ProxyAuthorizationHeader().IsEmpty() != c.mHasAuth) << "the connection info holds the header of its proxy: " << c.mType;
    RefPtr<StealthTunnelSpeculation> ours = new StealthTunnelSpeculation(ci, nullptr, 0);
    RefPtr<SpeculativeTransaction> plain = new SpeculativeTransaction(ci, nullptr, 0, nullptr, false);
    RefPtr<NullHttpTransaction> null = new NullHttpTransaction(ci, nullptr, 0, false);

    nsAutoCString value;
    ASSERT_TRUE(ours->RequestHead());
    EXPECT_TRUE(NS_FAILED(ours->RequestHead()->GetHeader(nsHttp::Proxy_Authorization, value))) << c.mType << " auth " << c.mHasAuth;
    EXPECT_FALSE(Has(ConnectTextOf(ours.get()), "Proxy-Authorization")) << c.mType << " auth " << c.mHasAuth;

    // The same CONNECT as the transaction of Mozilla for the same connection info, byte for byte.
    EXPECT_EQ(ConnectTextOf(ours.get()), ConnectTextOf(plain.get())) << c.mType << " auth " << c.mHasAuth;
    EXPECT_EQ(ConnectTextOf(ours.get()), ConnectTextOf(null.get())) << c.mType << " auth " << c.mHasAuth;
    nsAutoCString oursHead, plainHead;
    ours->RequestHead()->Flatten(oursHead, false);
    plain->RequestHead()->Flatten(plainHead, false);
    EXPECT_EQ(oursHead, plainHead) << c.mType << " auth " << c.mHasAuth;
  }
}

// The driver of a session whose proxy holds no credentials is made, and its CONNECT carries no Proxy-Authorization: the control of the two cases
// that follow (the same guard, the same connection info but for the credentials of the proxy).
TEST(StealthTunnelSpeculation, AProxyWithoutCredentialsGetsTheDriverAndItsConnectCarriesNoProxyAuthorization)
{
  InitHttp();
  Kit k;
  for (const char* type : {"http", "https"}) {
    nsHttpConnectionInfo* ci = k.Conn(k.Proxy(type), "origin.test");
    ASSERT_TRUE(ci->ProxyAuthorizationHeader().IsEmpty()) << type;
    RefPtr<SpeculativeTransaction> trans = new SpeculativeTransaction(ci, nullptr, 0, nullptr, false);
    RefPtr<SpeculativeTransaction> got = StealthTunnelSpeculationFor(trans.get());
    ASSERT_TRUE(got) << type;
    RefPtr<StealthTunnelSpeculation> ours = do_QueryObject(got.get());
    EXPECT_TRUE(ours) << type;
    nsAutoCString value;
    EXPECT_TRUE(NS_FAILED(got->RequestHead()->GetHeader(nsHttp::Proxy_Authorization, value))) << type;
    EXPECT_FALSE(Has(ConnectTextOf(got.get()), "Proxy-Authorization")) << type;
  }
}

// A proxy with credentials, of the type aType, for a page and for the DoH server. The engine gives the proxy info of a page no
// Proxy-Authorization (SessionRoute.js proxyAuthorizationHeaderFor: only the DoH server's has it) and the isolation key, the digest of the
// credentials, which is how this code knows the proxy asks for them. Mozilla's first CONNECT of a request goes out without the header for a
// proxy of any type and is answered 407 (nsHttpChannelAuthProvider adds the header after it, from the auth cache; it takes it from the proxy
// info only when the engine put one there), and its speculative connection behind a CONNECT sends none (DnsAndConnectSocket.cpp:695-697): a
// CONNECT from the driver would go out without the header and be answered 407. The connection to the DoH server is the exception: its request
// sends the header of its proxy info up front for a proxy of any type (TRRServiceChannel.cpp:470-476), and so does the CONNECT of the driver
// ahead of it (StealthDohConnectAuthorization writes it, as for every transaction).
void ExpectNoDriverForAPageAndOneForTheDoHServer(const char* aType) {
  InitHttp();
  Kit k;
  auto made = [](nsHttpConnectionInfo* aCi) {
    RefPtr<SpeculativeTransaction> trans = new SpeculativeTransaction(aCi, nullptr, 0, nullptr, false);
    RefPtr<SpeculativeTransaction> got = StealthTunnelSpeculationFor(trans.get());
    return got;
  };
  const nsCString key = "6b86b273ff34fce19d6b804eff5a3f5747ada4eaa22f1d49c01e52ddb7875b4b"_ns;
  nsProxyInfo* page = k.Proxy(aType, "gw.test", 8080, ""_ns, 0, key);
  nsHttpConnectionInfo* ci = k.Conn(page, "origin.test");
  ASSERT_TRUE(ci->ProxyAuthorizationHeader().IsEmpty()) << aType;
  ASSERT_FALSE(ci->ConnectionIsolationKey().IsEmpty()) << aType;
  EXPECT_FALSE(made(ci)) << aType << " proxy with credentials, a tunnel to an https origin";
  // The session's http proxy tunnels a plain-text origin too (ALWAYS_TUNNEL_VIA_PROXY): the same.
  nsProxyInfo* alwaysTunnel = k.Proxy(aType, "gw.test", 8080, ""_ns, nsIProxyInfo::ALWAYS_TUNNEL_VIA_PROXY, key);
  EXPECT_FALSE(made(k.Conn(alwaysTunnel, "origin.test", false))) << aType << " proxy with credentials, a tunnel to a plain-text origin";

  // Controls: the same proxy with no credentials gets the driver; so does the connection to the DoH server through the proxy with them
  // (the proxy info of the DoH server holds the header), and it carries the header.
  EXPECT_TRUE(made(k.Conn(k.Proxy(aType), "origin.test"))) << aType;
  nsProxyInfo* doh = k.Proxy(aType, "gw.test", 8080, "Basic dTpw"_ns, 0, key);
  RefPtr<nsHttpConnectionInfo> dohCi = k.Conn(doh, "origin.test")->Mutate().SetIsTrrServiceChannel(true).Finalize();
  RefPtr<SpeculativeTransaction> dohDriver = made(dohCi);
  ASSERT_TRUE(dohDriver) << aType;
  EXPECT_TRUE(Has(ConnectTextOf(dohDriver.get()), "Proxy-Authorization: Basic dTpw\r\n")) << aType << ": the CONNECT of the driver of the DoH server";
}

// An http proxy with credentials: there is no driver for a page.
// Red on the old code: the guard made the driver when the header of the proxy info was empty and the key was not.
TEST(StealthTunnelSpeculation, AnHttpProxyWithCredentialsGetsNoDriverUnlessTheConnectionIsTheDoHServers)
{
  ExpectNoDriverForAPageAndOneForTheDoHServer("http");
}

// An https proxy with credentials: the same, and the CONNECT of the driver does not carry the Proxy-Authorization of a proxy info either.
// Red on the old code: the driver was made for it.
TEST(StealthTunnelSpeculation, AnHttpsProxyWithCredentialsGetsNoDriverUnlessTheConnectionIsTheDoHServers)
{
  ExpectNoDriverForAPageAndOneForTheDoHServer("https");
}

// The CONNECT to the DoH server through a proxy with credentials carries the Proxy-Authorization of its proxy info once, whatever transaction
// writes it (nsHttpConnection::MakeConnectString): the request of the DoH server whose head holds none (the one of the main thread, an
// nsHttpChannel behind an http proxy), a null transaction (DnsAndConnectSocket.cpp:730-741 makes one for the connection it took from the idle
// queue), a speculative transaction and the one of the tunnel; and the head that already holds the header (TRRServiceChannel's) gives one
// header, not two. The controls: a connection info that is not the DoH server's, with the same proxy info, and the DoH server's with a proxy
// info that holds none, get no header; the request inside the tunnel never holds it (the head of the request is not the CONNECT's).
// Red on the old code: only a transaction whose head held the header carried it, and a CONNECT written for a null transaction went out
// without it and was answered 407, over and over.
TEST(StealthTunnelSpeculation, TheConnectToTheDoHServerCarriesTheProxyAuthorizationOfItsProxyInfoWhateverTransactionWritesIt)
{
  InitHttp();
  Kit k;
  const nsCString header = "Basic dTpw"_ns;
  for (const char* type : {"http", "https"}) {
    nsProxyInfo* withHeader = k.Proxy(type, "gw.test", 8080, header);
    nsProxyInfo* without = k.Proxy(type);
    RefPtr<nsHttpConnectionInfo> dohCi = k.Conn(withHeader, "origin.test")->Mutate().SetIsTrrServiceChannel(true).Finalize();
    RefPtr<nsHttpConnectionInfo> dohWithoutCi = k.Conn(without, "origin.test")->Mutate().SetIsTrrServiceChannel(true).Finalize();
    nsHttpConnectionInfo* pageCi = k.Conn(withHeader, "origin.test");
    const char* line = "Proxy-Authorization: Basic dTpw\r\n";

    // Every transaction that writes the CONNECT of the DoH server.
    nsHttpRequestHead plainHead;
    RefPtr<nsHttpTransaction> real = stealth_connect_test::MakeRequestAsTheChannelDoes(dohCi, &plainHead);
    EXPECT_TRUE(Has(ConnectTextOf(real.get()), line)) << type << ": the request of the DoH server, its head holds none";
    RefPtr<NullHttpTransaction> null = new NullHttpTransaction(dohCi, nullptr, 0, false);
    EXPECT_TRUE(Has(ConnectTextOf(null.get()), line)) << type << ": a null transaction";
    RefPtr<SpeculativeTransaction> speculative = new SpeculativeTransaction(dohCi, nullptr, 0, nullptr, false);
    EXPECT_TRUE(Has(ConnectTextOf(speculative.get()), line)) << type << ": a speculative transaction";
    RefPtr<StealthTunnelSpeculation> tunnel = new StealthTunnelSpeculation(dohCi, nullptr, 0);
    EXPECT_TRUE(Has(ConnectTextOf(tunnel.get()), line)) << type << ": the transaction of the tunnel";
    EXPECT_EQ(ConnectTextOf(null.get()), ConnectTextOf(real.get())) << type << ": the same CONNECT, byte for byte";

    // A head that holds the header gives one header, in the same place (TRRServiceChannel's).
    nsHttpRequestHead holding;
    ASSERT_EQ(holding.SetHeader(nsHttp::Proxy_Authorization, header), NS_OK);
    RefPtr<nsHttpTransaction> trr = stealth_connect_test::MakeRequestAsTheChannelDoes(dohCi, &holding);
    EXPECT_EQ(ConnectTextOf(trr.get()), ConnectTextOf(real.get())) << type << ": the header of the head and the one of the proxy info are one";
    nsCString once = ConnectTextOf(trr.get());
    std::string text(once.get(), once.Length());
    size_t first = text.find("Proxy-Authorization");
    ASSERT_NE(first, std::string::npos) << type;
    EXPECT_EQ(text.find("Proxy-Authorization", first + 1), std::string::npos) << type << ": the header is there once";

    // Controls: no header for a connection that is not the DoH server's, nor for a proxy info that holds none.
    RefPtr<NullHttpTransaction> page = new NullHttpTransaction(pageCi, nullptr, 0, false);
    EXPECT_FALSE(Has(ConnectTextOf(page.get()), "Proxy-Authorization")) << type << ": a page's connection";
    RefPtr<NullHttpTransaction> noHeader = new NullHttpTransaction(dohWithoutCi, nullptr, 0, false);
    EXPECT_FALSE(Has(ConnectTextOf(noHeader.get()), "Proxy-Authorization")) << type << ": the DoH server's, with a proxy info that holds none";

    // The credential of the proxy does not go on to the DoH server inside the tunnel: the transaction renders the head of its request with
    // pruneProxyHeaders = cinfo->UsingConnect() (nsHttpTransaction.cpp:271, nsHttp::ConvertRequestHeadToString), and Flatten drops
    // Proxy-Authorization and Proxy-Connection from it (nsHttpRequestHead.cpp:362-384, nsHttpHeaderArray.cpp:408-413). The same head, whose
    // header is the one TRRServiceChannel puts there, rendered as the CONNECT (above) carries it; rendered as the request of the tunnel it
    // does not.
    nsHttpRequestHead inside;
    inside.SetMethod("GET"_ns);
    inside.SetVersion(HttpVersion::v1_1);
    inside.SetRequestURI("/dns-query"_ns);
    ASSERT_EQ(inside.SetHeader(nsHttp::Proxy_Authorization, header), NS_OK);
    nsCString withProxyHeaders;
    inside.Flatten(withProxyHeaders, /*pruneProxyHeaders*/ false);
    EXPECT_TRUE(Has(withProxyHeaders, "Proxy-Authorization: Basic dTpw")) << type << ": control, the head holds the header";
    ASSERT_TRUE(dohCi->UsingConnect()) << type << ": the request of the DoH server is tunnelled";
    EXPECT_FALSE(Has(nsHttp::ConvertRequestHeadToString(inside, false, false, dohCi->UsingConnect()), "Proxy-Authorization"))
        << type << ": the request of the DoH server inside the tunnel carries the proxy credential";
    nsAutoCString value;
    EXPECT_TRUE(NS_FAILED(plainHead.GetHeader(nsHttp::Proxy_Authorization, value))) << type << ": the CONNECT's head is a copy, the request's is not given the header";
  }
}

// The connections to the DoH server of a session whose proxy has credentials sit in one entry only if their hash keys are equal, and the
// hash key of a connection info holds the isolation key of its proxy info (nsHttpConnectionInfo.cpp:272-279) but neither its
// Proxy-Authorization header nor the flag of the DoH server. Two connection infos of the DoH server, one whose proxy info holds no header and
// one whose proxy info holds it, with the same isolation key, sit in one entry, and the CONNECT that DnsAndConnectSocket writes for the entry
// is the one of the connection info the entry has (DnsAndConnectSocket.cpp:709 and :739: NullHttpTransaction(ent->mConnInfo)): without the
// header when that is the first. The engine gives the proxy info of the DoH server an isolation key of its own (SessionRoute.js
// connectionIsolationKeyFor: the SHA-256 of the digest of the credentials, NUL and "doh"), so that no connection info without the header
// sits in its entry. The key is born in JS: the juggler test doh_tunnel_is_not_shared_between_credentials is the one that is red where the
// engine gives the key of the page; this one pins the effect in the connection. The control: with one key the hash keys are one and the
// CONNECT of the first connection info has no header; with the two keys of the engine they are two entries and every CONNECT of the
// entry of the DoH server carries the header.
TEST(StealthTunnelSpeculation, TheDoHServerHasAnEntryOfItsOwnWhoseConnectCarriesTheHeader)
{
  InitHttp();
  Kit k;
  const nsCString pageKey = "2223b0ff14e8b3669bdb5a7c2b17cfba3c6a895d7ce1034971b2ce3ac098f619"_ns;
  const nsCString dohKey = "a578cd4a5c1b40b5fe7ae9290ec7329216a0871d1b8d3c874e95f619ba7d5fc9"_ns;
  const nsCString header = "Basic dTpw"_ns;
  const char* line = "Proxy-Authorization: Basic dTpw\r\n";
  for (const char* type : {"http", "https"}) {
    auto doh = [&](nsProxyInfo* aProxy) {
      RefPtr<nsHttpConnectionInfo> ci = k.Conn(aProxy, "192.0.2.53");
      return ci->Mutate().SetIsTrrServiceChannel(true).SetTRRMode(nsIRequest::TRR_DISABLED_MODE).Finalize();
    };
    // One key for the page's proxy info and the DoH server's: one entry, whichever connection info made it.
    RefPtr<nsHttpConnectionInfo> noHeaderOneKey = doh(k.Proxy(type, "gw.test", 8080, ""_ns, 0, pageKey));
    RefPtr<nsHttpConnectionInfo> headerOneKey = doh(k.Proxy(type, "gw.test", 8080, header, 0, pageKey));
    EXPECT_EQ(noHeaderOneKey->HashKey(), headerOneKey->HashKey()) << type << ": one entry";
    RefPtr<NullHttpTransaction> first = new NullHttpTransaction(noHeaderOneKey, nullptr, 0, false);
    EXPECT_FALSE(Has(ConnectTextOf(first.get()), "Proxy-Authorization")) << type << ": the CONNECT of that entry, from the first connection info, has none";

    // The keys of the engine: two entries, and the CONNECT of the entry of the DoH server carries the header.
    RefPtr<nsHttpConnectionInfo> page = doh(k.Proxy(type, "gw.test", 8080, ""_ns, 0, pageKey));
    RefPtr<nsHttpConnectionInfo> withHeader = doh(k.Proxy(type, "gw.test", 8080, header, 0, dohKey));
    EXPECT_NE(page->HashKey(), withHeader->HashKey()) << type << ": two entries";
    RefPtr<NullHttpTransaction> entry = new NullHttpTransaction(withHeader, nullptr, 0, false);
    EXPECT_TRUE(Has(ConnectTextOf(entry.get()), line)) << type << ": the CONNECT of the entry of the DoH server carries the header";
    // Another credential is another entry for the DoH server too.
    RefPtr<nsHttpConnectionInfo> other = doh(k.Proxy(type, "gw.test", 8080, "Basic eDp5"_ns, 0, "0000000000000000000000000000000000000000000000000000000000000001"_ns));
    EXPECT_NE(other->HashKey(), withHeader->HashKey()) << type;
  }
}

// The 200: the head goes to the connection (which asks for the reset of HandleTunnelResponse), what followed it goes back to the
// connection, and the transaction is a null one from then on: it reads nothing and closes.
TEST(StealthTunnelSpeculation, TheAnswer200IsGivenToTheConnectionAndTheTransactionIsANullOneAfter)
{
  InitHttp();
  Kit k;
  RefPtr<StealthTunnelSpeculation> trans = new StealthTunnelSpeculation(k.Conn(k.Proxy("http"), "origin.test"), nullptr, 0);
  RefPtr<FakeConnection> conn = new FakeConnection();
  trans->SetConnection(conn);
  FakeWriter writer;
  writer.mReads.AppendElement(nsCString(kAnswer200) + "\x16\x03"_ns);

  Written first = WriteOnce(trans.get(), writer);
  EXPECT_EQ(first.mRv, NS_OK);
  EXPECT_EQ(first.mCount, 0u);
  EXPECT_EQ(conn->mHeadsGiven, 1u);
  EXPECT_EQ(conn->mStatusGiven, 200);
  EXPECT_EQ(conn->mPushedBack, "\x16\x03"_ns) << "the two bytes after the head are the connection's";
  EXPECT_EQ(conn->mDontReuseCalls, 0u);
  EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kUp);

  uint32_t callsBefore = writer.mCalls;
  Written second = WriteOnce(trans.get(), writer);
  EXPECT_EQ(second.mRv, NS_BASE_STREAM_CLOSED) << "a null transaction takes nothing";
  EXPECT_EQ(second.mCount, 0u);
  EXPECT_EQ(writer.mCalls, callsBefore) << "and does not read the socket";
  EXPECT_EQ(conn->mHeadsGiven, 1u);
}

// The head in two reads, and no data yet: nothing is given to the connection before the head is whole, the transaction waits.
TEST(StealthTunnelSpeculation, AHeadInTwoReadsIsGivenOnceItIsWholeAndNoDataIsWaitedFor)
{
  InitHttp();
  Kit k;
  RefPtr<StealthTunnelSpeculation> trans = new StealthTunnelSpeculation(k.Conn(k.Proxy("https"), "origin.test"), nullptr, 0);
  RefPtr<FakeConnection> conn = new FakeConnection();
  trans->SetConnection(conn);
  FakeWriter writer;

  // Nothing to read: the socket would block (the connection keeps the condition and arms the next read), or it is closed (the
  // connection reads the condition and closes the transaction): the transaction returns neither and waits.
  EXPECT_EQ(WriteOnce(trans.get(), writer).mRv, NS_OK);
  writer.mWhenEmpty = NS_BASE_STREAM_CLOSED;
  EXPECT_EQ(WriteOnce(trans.get(), writer).mRv, NS_OK);
  EXPECT_EQ(conn->mHeadsGiven, 0u);
  EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kAwaitingHead);

  nsCString answer(kAnswer200);
  writer.mReads.AppendElement(Substring(answer, 0, 12));
  writer.mReads.AppendElement(Substring(answer, 12));
  EXPECT_EQ(WriteOnce(trans.get(), writer).mRv, NS_OK);
  EXPECT_EQ(conn->mHeadsGiven, 0u) << "half a status line is no head";
  EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kAwaitingHead);
  EXPECT_EQ(WriteOnce(trans.get(), writer).mRv, NS_OK);
  EXPECT_EQ(conn->mHeadsGiven, 1u);
  EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kUp);
}

// An answer that is not 200 (the proxy asks for credentials, or fails): the connection is given the head, as for any transaction (its
// HandleTunnelResponse marks the CONNECT failed), and the transaction ends with the error Mozilla gives a CONNECT that did not
// succeed, the connection is not used again, and the transaction is closed from then on.
TEST(StealthTunnelSpeculation, AnAnswerOtherThan200ClosesTheTransactionWithTheErrorOfTheStatus)
{
  InitHttp();
  Kit k;
  struct Case {
    uint32_t mStatus;
    const char* mReason;
  };
  for (const Case& c : {Case{407, "Proxy Authentication Required"}, Case{502, "Bad Gateway"}, Case{403, "Forbidden"}}) {
    RefPtr<StealthTunnelSpeculation> trans = new StealthTunnelSpeculation(k.Conn(k.Proxy("http"), "origin.test"), nullptr, 0);
    RefPtr<FakeConnection> conn = new FakeConnection();
    trans->SetConnection(conn);
    FakeWriter writer;
    writer.mReads.AppendElement(Answer(c.mStatus, c.mReason));

    Written written = WriteOnce(trans.get(), writer);
    EXPECT_TRUE(NS_FAILED(written.mRv)) << c.mStatus;
    EXPECT_EQ(written.mRv, HttpProxyResponseToErrorCode(c.mStatus)) << c.mStatus;
    EXPECT_EQ(conn->mHeadsGiven, 1u) << c.mStatus;
    EXPECT_EQ(conn->mStatusGiven, c.mStatus);
    EXPECT_EQ(conn->mDontReuseCalls, 1u) << c.mStatus;
    EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kRefused) << c.mStatus;
    EXPECT_EQ(WriteOnce(trans.get(), writer).mRv, NS_BASE_STREAM_CLOSED) << c.mStatus;
  }
}

// What is no answer at all ends the transaction too, and the connection is never asked about it.
TEST(StealthTunnelSpeculation, ABytesStreamThatIsNoHttpAnswerClosesTheTransactionAndTheConnectionIsNotUsedAgain)
{
  InitHttp();
  Kit k;
  RefPtr<StealthTunnelSpeculation> trans = new StealthTunnelSpeculation(k.Conn(k.Proxy("http"), "origin.test"), nullptr, 0);
  RefPtr<FakeConnection> conn = new FakeConnection();
  trans->SetConnection(conn);
  FakeWriter writer;
  writer.mReads.AppendElement("SSH-2.0-OpenSSH_9.0\r\n\r\n"_ns);
  EXPECT_TRUE(NS_FAILED(WriteOnce(trans.get(), writer).mRv));
  EXPECT_EQ(conn->mHeadsGiven, 0u);
  EXPECT_EQ(conn->mDontReuseCalls, 1u);
  EXPECT_EQ(trans->Phase(), StealthTunnelPhase::kRefused);
}

// Control: the transaction of Mozilla never read the answer, which is why the tunnel was never made: the same bytes, nothing read,
// nothing given to the connection, the transaction closed.
TEST(StealthTunnelSpeculation, TheSpeculativeTransactionOfMozillaReadsNoAnswer)
{
  InitHttp();
  Kit k;
  RefPtr<SpeculativeTransaction> plain = new SpeculativeTransaction(k.Conn(k.Proxy("http"), "origin.test"), nullptr, 0, nullptr, false);
  RefPtr<FakeConnection> conn = new FakeConnection();
  plain->SetConnection(conn);
  FakeWriter writer;
  writer.mReads.AppendElement(nsCString(kAnswer200));
  Written written = WriteOnce(plain.get(), writer);
  EXPECT_EQ(written.mRv, NS_BASE_STREAM_CLOSED);
  EXPECT_EQ(writer.mCalls, 0u);
  EXPECT_EQ(conn->mHeadsGiven, 0u);
}

// The whole path, with a proxy that is a socket: the speculative connection to a name through an HTTP proxy writes the CONNECT of the
// address the name resolved to, and the ClientHello of the site follows the 200 on the same socket. Without the transaction of the tunnel
// the browser writes nothing after it opens the connection: the proxy waits for a request that never comes.
TEST(StealthTunnelSpeculation, ASpeculativeConnectionThroughAnHttpProxyWritesTheConnectAndTheClientHelloFollowsThe200)
{
  Exchange seen = SpeculateThroughALoopbackProxy(""_ns, nsCString(kAnswer200));
  EXPECT_TRUE(StringBeginsWith(seen.mRequest, "CONNECT 203.0.113.7:443 HTTP/1.1\r\n"_ns)) << seen.mRequest.get();
  EXPECT_FALSE(Has(seen.mRequest, "Proxy-Authorization")) << seen.mRequest.get();
  ASSERT_EQ(seen.mAfter, 6) << "the first bytes the browser wrote after the 200";
  EXPECT_EQ(seen.mFirstBytes[0], 0x16) << "a TLS handshake record";
  EXPECT_EQ(seen.mFirstBytes[1], 0x03);
  EXPECT_EQ(seen.mFirstBytes[5], 0x01) << "a ClientHello";
}

// A proxy that refuses: the browser writes nothing more and closes the connection, in silence (the speculative connection fails as one does).
TEST(StealthTunnelSpeculation, AProxyThatRefusesTheTunnelIsLeftInSilence)
{
  Exchange seen = SpeculateThroughALoopbackProxy(""_ns, Answer(407, "Proxy Authentication Required"));
  EXPECT_TRUE(StringBeginsWith(seen.mRequest, "CONNECT 203.0.113.7:443 HTTP/1.1\r\n"_ns)) << seen.mRequest.get();
  EXPECT_NE(seen.mAfter, kTimedOut) << "the connection was not closed";
  EXPECT_LE(seen.mAfter, 0) << "nothing was written after the refusal";
}

// ---------------------------------------------------------------------------------------------------------------------------------
// The timings of the request that opens a tunnel of the session, as a user with no proxy has them: connectEnd of a plain-text origin is the
// 200 of the proxy, secureConnectionStart of an https origin is the start of the handshake with the site, which follows the 200, and
// requestStart is after connectEnd. A page reads them as connectEnd, secureConnectionStart and requestStart of the resource timing.
//
// The tests of this part run the real path: the transaction is the browser's own, given to the connection manager, the connection is the
// one the manager makes to a proxy that is a socket on this host, and what is read is what the transaction holds when the proxy has seen the
// bytes, after the socket thread has finished with them. They use no function of the correction, so they compile and run on the code
// without it, and fail on it by their assertions. What no loopback socket can make (the TLS handshake with a site, and with an HTTPS proxy)
// is the xpcshell test of the tunnel timings (test_stealth_tunnel_timings.js) and TestStealthTunnelTimings.cpp, which gives a real transaction the
// statuses a connection gives it.

// A plain-text origin through the HTTP proxy of a session, all three values: the CONNECT is written and the request has not begun; the 200 is
// the end of the connection (a plain-text origin has no TLS handshake, so no secureConnectionStart); the request begins when it is written
// after it.
TEST(StealthTunnelSpeculation, ARequestToAPlainTextOriginThroughAnHttpProxyConnectsAtThe200AndBeginsAfterIt)
{
  RequestThroughALoopbackProxy r;
  ASSERT_TRUE(r.Open(/*aTls*/ false, /*aTunnel*/ true));
  nsCString connect = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(connect, "CONNECT "_ns)) << connect.get();
  r.Settle();
  EXPECT_TRUE(r.mTrans->GetRequestStart().IsNull()) << "the CONNECT is written and unanswered: the request has not begun";

  const TimeStamp beforeTheAnswer = TimeStamp::Now();
  r.mProxy.Send(nsCString(kAnswer200));
  nsCString request = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(request, "GET / HTTP/1.1\r\n"_ns)) << request.get();
  r.Settle();
  const TimeStamp connectStart = r.mTrans->GetConnectStart();
  const TimeStamp connectEnd = r.mTrans->GetConnectEnd();
  const TimeStamp start = r.mTrans->GetRequestStart();
  ASSERT_FALSE(connectStart.IsNull());
  ASSERT_FALSE(connectEnd.IsNull());
  ASSERT_FALSE(start.IsNull()) << "the request is written";
  EXPECT_TRUE(connectStart < beforeTheAnswer) << "the connection began before the proxy answered";
  EXPECT_TRUE(connectEnd >= beforeTheAnswer) << "the connection ends with the answer of the proxy, not with the TCP connection to it";
  EXPECT_TRUE(start >= connectEnd) << "and the request begins after it";
  EXPECT_TRUE(r.mTrans->GetSecureConnectionStart().IsNull()) << "a plain-text origin has no handshake";
}

// An https origin through the HTTP proxy of a session: the handshake with the site begins after the 200 (the browser has no handshake before
// it) and the site never answers it here, so the connection is not done and the request has not begun.
TEST(StealthTunnelSpeculation, ARequestToAnHttpsOriginThroughAnHttpProxyStartsItsHandshakeAfterThe200AndHasNotBegunWhileItIsNotDone)
{
  RequestThroughALoopbackProxy r;
  ASSERT_TRUE(r.Open(/*aTls*/ true, /*aTunnel*/ true));
  nsCString connect = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(connect, "CONNECT "_ns)) << connect.get();
  r.Settle();
  EXPECT_TRUE(r.mTrans->GetRequestStart().IsNull()) << "the CONNECT is written and unanswered: the request has not begun";
  EXPECT_TRUE(r.mTrans->GetSecureConnectionStart().IsNull()) << "the handshake with the site has not begun";

  const TimeStamp beforeTheAnswer = TimeStamp::Now();
  r.mProxy.Send(nsCString(kAnswer200));
  unsigned char hello[6] = {};
  ASSERT_EQ(r.mProxy.Recv(reinterpret_cast<char*>(hello), sizeof(hello)), 6) << "the first bytes the browser wrote after the 200";
  EXPECT_EQ(hello[0], 0x16) << "a TLS handshake record";
  EXPECT_EQ(hello[5], 0x01) << "a ClientHello";
  r.Settle();
  const TimeStamp secureStart = r.mTrans->GetSecureConnectionStart();
  ASSERT_FALSE(secureStart.IsNull()) << "the handshake with the site has begun";
  EXPECT_TRUE(secureStart >= beforeTheAnswer) << "after the answer of the proxy, not at the setting up of the connection";
  EXPECT_TRUE(r.mTrans->GetRequestStart().IsNull()) << "the ClientHello is written and the site has not answered: the request has not begun";
}

// The control: the proxy of Mozilla's own request, a plain-text origin through it is the absolute URI and no CONNECT. Nothing is held, and the
// request begins when it is written.
TEST(StealthTunnelSpeculation, TheRequestThroughAnHttpProxyThatIsNoTunnelBeginsWhenItIsWritten)
{
  RequestThroughALoopbackProxy r;
  ASSERT_TRUE(r.Open(/*aTls*/ false, /*aTunnel*/ false));
  nsCString request = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(request, "GET "_ns)) << request.get();
  r.Settle();
  EXPECT_FALSE(r.mTrans->GetRequestStart().IsNull());
}

// A second request on a tunnel that is up has no CONNECT of its own: its request begins when it is written, as the first one's did. The
// control of the state the correction reads: the connection's, not the transaction's.
TEST(StealthTunnelSpeculation, TheSecondRequestOnATunnelThatIsUpBeginsWhenItIsWritten)
{
  RequestThroughALoopbackProxy r;
  ASSERT_TRUE(r.Open(/*aTls*/ false, /*aTunnel*/ true));
  nsCString connect = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(connect, "CONNECT "_ns)) << connect.get();
  r.mProxy.Send(nsCString(kAnswer200));
  nsCString first = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(first, "GET "_ns)) << first.get();
  r.mProxy.Send(nsCString(kEmptyResponse));
  ASSERT_TRUE(r.WaitForTheFirstResponse());

  ASSERT_TRUE(r.StartSecond());
  nsCString second = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(second, "GET "_ns)) << "the second request is written on the connection of the first: " << second.get();
  r.Settle();
  EXPECT_FALSE(r.mSecond->GetRequestStart().IsNull()) << "the second request has begun";
}

// A request that takes the connection a speculative transaction brought up has no CONNECT of its own either: the tunnel was made for it
// before it asked, its connection ends with the 200 of the proxy as the one of a request that made the tunnel does, and its request begins
// when it is written.
TEST(StealthTunnelSpeculation, ARequestThatTakesATunnelTheSpeculativeConnectionBroughtUpConnectsAtThe200AndBeginsWhenItIsWritten)
{
  RequestThroughALoopbackProxy r;
  ASSERT_TRUE(r.Listen(/*aTls*/ false, /*aTunnel*/ true));
  ASSERT_TRUE(r.Preconnect());
  nsCString connect = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(connect, "CONNECT "_ns)) << connect.get();
  const TimeStamp beforeTheAnswer = TimeStamp::Now();
  r.mProxy.Send(nsCString(kAnswer200));
  ASSERT_TRUE(r.WaitForAnIdleConnection()) << "the tunnel is up and in the pool";

  // The request is made once the tunnel is up: it takes the connection and writes its request on it.
  ASSERT_TRUE(r.StartWithoutAccept());
  nsCString request = r.mProxy.ReadRequest();
  EXPECT_TRUE(StringBeginsWith(request, "GET / HTTP/1.1\r\n"_ns)) << "written on the connection of the speculative one: " << request.get();
  r.Settle();
  const TimeStamp connectEnd = r.mTrans->GetConnectEnd();
  const TimeStamp start = r.mTrans->GetRequestStart();
  ASSERT_FALSE(start.IsNull()) << "the request is written";
  ASSERT_FALSE(connectEnd.IsNull());
  EXPECT_TRUE(connectEnd >= beforeTheAnswer) << "the connection ends with the answer of the proxy, not with the TCP connection to it";
  EXPECT_TRUE(start >= connectEnd);
  EXPECT_TRUE(r.mTrans->GetSecureConnectionStart().IsNull());
}

