/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The connection to the DoH server of a context behind a proxy, opened when the road of the context is born (StealthTRRWarm.h): a
// channel of the DoH server marked as a warm (a property of the channel) does not send a request. Where it would start its transaction
// (TRRServiceChannel::Connect) the guard of ours asks the connection manager for a speculative connection with the connection info the
// channel has finished, and the channel ends with no transaction: the proxy is sent the CONNECT to the server and then the ClientHello, as
// for any speculative connection through an HTTP proxy, and the channel is over with NS_BINDING_ABORTED (the status the guard gives
// AsyncAbort) before the proxy has answered.
//
// What runs here is the real code: the TRR service channel (made by DNSUtils::CreateChannelHelper off the main thread, as TRR makes it, on the
// socket thread, where the lookups of the DoH service run), the guard, the connection manager, the transaction of the tunnel and the
// socket, against a proxy that is a socket on this host. The proxy answers the CONNECT with a 200, reads the first bytes of the TLS
// handshake that follows, and closes.
//
// Red on the old code (TheMarkedChannelOnlyWarmsItsConnectionAndMakesNoTransaction): the mark is a property nothing reads, so the channel
// makes its transaction. The proxy sees the same CONNECT and the same ClientHello, and when it closes the transaction fails with the error of
// a connection that was reset: the status of the channel is not NS_BINDING_ABORTED, which is the assertion on `status` marked below. The
// test of the unmarked channel is its control, green with and without the guard: the channel of a lookup makes its transaction. The test of
// the Proxy-Authorization is red on the old code at its first assertion: the CONNECT of the connection ahead to the DoH server of a proxy
// that has credentials carried none, and the proxy would have answered 407.
//
// Every wait is an event: the end of the channel, or the end of the thread that plays the proxy. The 30 seconds of the sockets of the proxy
// only turn a connection that never comes into a failure; a green run never waits for them.

#include <cstring>
#include <memory>

#include "StealthTRRWarm.h"
#include "StealthTRRRequest.h"
#include "StealthTunnelSpeculation.h"
#include "TRRService.h"
#include "gtest/gtest.h"
#include "mozilla/Atomics.h"
#include "mozilla/net/DashboardTypes.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/TimeStamp.h"
#include "nsCOMPtr.h"
#include "nsHttp.h"
#include "nsHttpConnection.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpConnectionMgr.h"
#include "nsHttpHandler.h"
#include "nsHttpRequestHead.h"
#include "nsIChannel.h"
#include "nsIDNSService.h"
#include "nsIEventTarget.h"
#include "nsIHttpChannel.h"
#include "nsIHttpChannelInternal.h"
#include "nsIInputStream.h"
#include "nsIInterfaceRequestor.h"
#include "nsIProtocolHandler.h"
#include "nsIProtocolProxyFilter.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsISocketTransportService.h"
#include "nsIStreamListener.h"
#include "nsIThread.h"
#include "nsITimer.h"
#include "nsIURI.h"
#include "nsIWritablePropertyBag2.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsProxyInfo.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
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

// The name of the mark, as the guard reads it (StealthTRRWarm.cpp). The test says it in its own words: a name that changes is a test that
// turns red.
constexpr nsLiteralString kWarmOnly = u"trr.warm-connection-only"_ns;

constexpr uint32_t kContext = 7;
const char kServer[] = "doh.warm-test";
const char kAnswer200[] = "HTTP/1.1 200 Connection established\r\n\r\n";

void InitHttp() {
  nsresult rv;
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  EXPECT_TRUE(NS_SUCCEEDED(rv) && http);
  // The TLS of a connection asked for off the main thread needs the security service, as the connection manager makes sure when it is asked
  // on the main thread.
  net_EnsurePSMInit();
}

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

const PRIntervalTime kBound = PR_SecondsToInterval(30);

// What the proxy saw, written by the thread that plays it and read after the thread is over.
struct Seen {
  bool mAccepted = false;
  nsCString mRequest;
  int32_t mAfter = -1;  // the bytes the browser wrote after the 200
  unsigned char mFirstBytes[6] = {};
};

// A proxy that is a socket on this host: it accepts the one connection the browser opens, reads the CONNECT, answers a 200, reads the first
// bytes of the TLS handshake that follows, and closes both sockets (a retry of the browser finds nothing to connect to, and ends at once).
class ProxyThread final : public Runnable {
 public:
  explicit ProxyThread(Seen* aSeen) : Runnable("TestStealthTRRWarm::ProxyThread"), mSeen(aSeen) {}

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

  NS_IMETHOD Run() override {
    PRNetAddr peer;
    PRFileDesc* client = PR_Accept(mListen, &peer, kBound);
    PR_Close(mListen);
    mListen = nullptr;
    if (client) {
      mSeen->mAccepted = true;
      char buffer[1024];
      while (mSeen->mRequest.Find("\r\n\r\n") == kNotFound) {
        int32_t n = PR_Recv(client, buffer, sizeof(buffer), 0, kBound);
        if (n <= 0) {
          break;
        }
        mSeen->mRequest.Append(buffer, n);
      }
      if (PR_Send(client, kAnswer200, sizeof(kAnswer200) - 1, 0, kBound) == int32_t(sizeof(kAnswer200) - 1)) {
        mSeen->mAfter = PR_Recv(client, reinterpret_cast<char*>(mSeen->mFirstBytes), sizeof(mSeen->mFirstBytes), 0, kBound);
      }
      PR_Close(client);
    }
    return NS_OK;
  }

 private:
  ~ProxyThread() override {
    if (mListen) {
      PR_Close(mListen);
    }
  }

  Seen* mSeen;
  PRFileDesc* mListen = nullptr;
  int32_t mPort = 0;
};

// The listener of the channel: it keeps how the channel ended, and wakes the main thread, which spins its loop until then.
class EndListener final : public nsIStreamListener {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

  bool Done() const { return mDone; }
  nsresult Status() const { return static_cast<nsresult>(static_cast<uint32_t>(mStatus)); }
  void Finish(nsresult aStatus) {
    mStatus = static_cast<uint32_t>(aStatus);
    mDone = true;
    NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthTRRWarm::Wake", [] {}));
  }

 private:
  ~EndListener() = default;

  Atomic<uint32_t> mStatus{0};
  Atomic<bool> mDone{false};
};

NS_IMPL_ISUPPORTS(EndListener, nsIStreamListener, nsIRequestObserver)

NS_IMETHODIMP EndListener::OnStartRequest(nsIRequest*) { return NS_OK; }
NS_IMETHODIMP EndListener::OnDataAvailable(nsIRequest*, nsIInputStream*, uint64_t, uint32_t) { return NS_OK; }
NS_IMETHODIMP EndListener::OnStopRequest(nsIRequest*, nsresult aStatus) {
  Finish(aStatus);
  return NS_OK;
}

nsProxyInfo* NewHttpProxy(int32_t aPort, const nsACString& aAuthorization, nsCOMPtr<nsIProxyInfo>& aKeep) {
  nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  if (!ps || NS_FAILED(ps->NewProxyInfoWithAuth("http"_ns, "127.0.0.1"_ns, aPort, ""_ns, ""_ns, aAuthorization, ""_ns, 0, UINT32_MAX,
                                                nullptr, getter_AddRefs(aKeep)))) {
    return nullptr;
  }
  return static_cast<nsProxyInfo*>(aKeep.get());
}

// The channel of the DoH server of the context kContext, made on the socket thread as TRR makes it and given what TRR::SendHTTPRequest gives
// the channel of a lookup that its connection depends on (TRR.cpp:310-353); marked as a warm or not. Its connection info is the one of a
// tunnel to the server through aProxy, in the context: the proxy of a lookup comes from the filter of the session, and none is installed
// here. The listener is told how the channel ended, or why it could not be opened.
void StartTheChannel(nsProxyInfo* aProxy, bool aMarked, EndListener* aListener, const char* aServer = kServer) {
  nsCOMPtr<nsISocketTransportService> service = do_GetService(NS_SOCKETTRANSPORTSERVICE_CONTRACTID);
  ASSERT_TRUE(service);
  nsCOMPtr<nsIEventTarget> sts = do_QueryInterface(service);
  ASSERT_TRUE(sts);
  RefPtr<EndListener> listener(aListener);
  RefPtr<nsProxyInfo> proxy(aProxy);
  nsCString server(aServer);
  nsresult dispatched = sts->Dispatch(NS_NewRunnableFunction("TestStealthTRRWarm::Start", [listener, proxy, aMarked, server]() {
    nsCOMPtr<nsIURI> uri;
    nsCOMPtr<nsIChannel> channel;
    if (NS_FAILED(NS_NewURI(getter_AddRefs(uri), nsPrintfCString("https://%s/dns-query", server.get()))) ||
        NS_FAILED(StealthTRRWarmAccess::CreateDoHChannel(uri, getter_AddRefs(channel))) || !channel) {
      listener->Finish(NS_ERROR_FAILURE);
      return;
    }
    nsCOMPtr<nsIHttpChannel> httpChannel = do_QueryInterface(channel);
    nsCOMPtr<nsIHttpChannelInternal> internalChannel = do_QueryInterface(channel);
    nsCOMPtr<nsIWritablePropertyBag2> bag = do_QueryInterface(channel);
    OriginAttributes attributes;
    attributes.mUserContextId = kContext;
    nsAutoCString suffix;
    attributes.CreateSuffix(suffix);
    nsresult rv = NS_OK;
    if (!httpChannel || !internalChannel || !bag || StealthTRRApplyContext(suffix, channel, &rv) ||
        NS_FAILED(channel->SetLoadFlags(nsIRequest::LOAD_ANONYMOUS)) || NS_FAILED(httpChannel->SetTRRMode(nsIRequest::TRR_DISABLED_MODE)) ||
        NS_FAILED(internalChannel->SetIsTRRServiceChannel(true))) {
      listener->Finish(NS_ERROR_FAILURE);
      return;
    }
    RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(server, 443, ""_ns, ""_ns, proxy, attributes, true, false);
    internalChannel->SetConnectionInfo(ci);
    if (aMarked && NS_FAILED(bag->SetPropertyAsBool(kWarmOnly, true))) {
      listener->Finish(NS_ERROR_FAILURE);
      return;
    }
    rv = channel->AsyncOpen(listener);
    if (NS_FAILED(rv)) {
      listener->Finish(rv);
    }
  }), NS_DISPATCH_NORMAL);
  ASSERT_TRUE(NS_SUCCEEDED(dispatched));
}

struct Outcome {
  Seen mSeen;
  nsresult mStatus = NS_OK;
  bool mEnded = false;
};

// The channel of the DoH server of a context, marked or not, through an HTTP proxy that answers a 200 and closes after the first bytes of the
// TLS handshake.
Outcome RunTheChannel(bool aMarked) {
  Outcome out;
  InitHttp();
  PrefGuard roads("network.trr.stealth.roads", "7=http,name,address,v4"_ns);
  RefPtr<ProxyThread> proxyThread = new ProxyThread(&out.mSeen);
  if (!proxyThread->Listen()) {
    ADD_FAILURE() << "no socket to listen on";
    return out;
  }
  nsCOMPtr<nsIThread> thread;
  if (NS_FAILED(NS_NewNamedThread("WarmProxy", getter_AddRefs(thread), proxyThread))) {
    ADD_FAILURE() << "no thread for the proxy";
    return out;
  }
  nsCOMPtr<nsIProxyInfo> keep;
  nsProxyInfo* proxy = NewHttpProxy(proxyThread->Port(), ""_ns, keep);
  if (!proxy) {
    ADD_FAILURE() << "no proxy info";
    thread->Shutdown();
    return out;
  }
  RefPtr<EndListener> listener = new EndListener();
  StartTheChannel(proxy, aMarked, listener);
  // The channel ends when the guard ends it (at once) or when its transaction does (after the proxy closed).
  SpinEventLoopUntil("TestStealthTRRWarm: the channel of the DoH server ends"_ns, [&]() { return listener->Done(); });
  out.mEnded = listener->Done();
  out.mStatus = listener->Status();
  // The proxy is over when it has read the first bytes of the handshake, or when its sockets gave up.
  thread->Shutdown();
  return out;
}

// A proxy that accepts every connection the browser opens and holds it: it reads nothing and answers nothing, so a connection to it stays being
// made (the CONNECT is written and no answer comes) for as long as the test needs it, and the test counts what the proxy accepted. Each accept
// wakes the main thread, which waits for it as for any event.
class HoldingProxy final : public Runnable {
 public:
  HoldingProxy() : Runnable("TestStealthTRRWarm::HoldingProxy") {}

  bool Listen() {
    mListen = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (!mListen || PR_InitializeNetAddr(PR_IpAddrLoopback, 0, &addr) != PR_SUCCESS || PR_Bind(mListen, &addr) != PR_SUCCESS ||
        PR_Listen(mListen, 8) != PR_SUCCESS || PR_GetSockName(mListen, &addr) != PR_SUCCESS) {
      return false;
    }
    mPort = PR_ntohs(addr.inet.port);
    return true;
  }
  int32_t Port() const { return mPort; }
  uint32_t Accepted() const { return mAccepted; }

  NS_IMETHOD Run() override {
    for (;;) {
      PRNetAddr peer;
      PRFileDesc* client = PR_Accept(mListen, &peer, kBound);
      if (!client) {
        break;
      }
      if (mStopping) {
        PR_Close(client);
        break;
      }
      mHeld.AppendElement(client);
      ++mAccepted;
      NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthTRRWarm::Accepted", [] {}));
    }
    // The connections of the browser end with the ones the proxy held, and a retry of the browser finds nothing to connect to.
    for (PRFileDesc* client : mHeld) {
      PR_Close(client);
    }
    mHeld.Clear();
    PR_Close(mListen);
    mListen = nullptr;
    return NS_OK;
  }

  // Ends the proxy: the accept that waits is woken by a connection of the test's own, and what the proxy holds is closed. Main thread.
  void Stop() {
    if (mStopped) {
      return;
    }
    mStopped = true;
    mStopping = true;
    PRFileDesc* wake = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (wake) {
      if (PR_InitializeNetAddr(PR_IpAddrLoopback, mPort, &addr) == PR_SUCCESS) {
        (void)PR_Connect(wake, &addr, kBound);
      }
      PR_Close(wake);
    }
  }

 private:
  ~HoldingProxy() override {
    if (mListen) {
      PR_Close(mListen);
    }
  }

  PRFileDesc* mListen = nullptr;
  int32_t mPort = 0;
  Atomic<uint32_t> mAccepted{0};
  Atomic<bool> mStopping{false};
  bool mStopped = false;
  nsTArray<PRFileDesc*> mHeld;  // only the thread of the proxy touches it
};

// The holding proxy on its own thread, and the proxy info of the browser that points at it. Ended, and its thread joined, when it goes out of
// scope: a test that fails an assertion leaves nothing behind.
class HeldProxy {
 public:
  bool Start() {
    mProxy = new HoldingProxy();
    if (!mProxy->Listen()) {
      ADD_FAILURE() << "no socket to listen on";
      return false;
    }
    if (NS_FAILED(NS_NewNamedThread("HeldProxy", getter_AddRefs(mThread), mProxy))) {
      ADD_FAILURE() << "no thread for the proxy";
      return false;
    }
    mInfo = NewHttpProxy(mProxy->Port(), ""_ns, mKeep);
    if (!mInfo) {
      ADD_FAILURE() << "no proxy info";
      return false;
    }
    return true;
  }
  ~HeldProxy() {
    Stop();
    if (mThread) {
      mThread->Shutdown();
    }
  }
  void Stop() {
    if (mProxy) {
      mProxy->Stop();
    }
  }
  nsProxyInfo* Info() const { return mInfo; }
  uint32_t Accepted() const { return mProxy->Accepted(); }

 private:
  RefPtr<HoldingProxy> mProxy;
  nsCOMPtr<nsIThread> mThread;
  nsCOMPtr<nsIProxyInfo> mKeep;
  nsProxyInfo* mInfo = nullptr;
};

// How many connections, and attempts at one, the connection manager has for the DoH server aServer of the context kContext: idle and active
// connections and the sockets being made (DnsAndConnectSocket). Read on the socket thread, where the manager runs, and after everything the test
// dispatched to that thread before (the speculative connections the channels asked for are posted there, in order), so what it counts is what
// the manager decided, not a guess at what has reached the proxy by now.
uint32_t ConnectionsOf(const char* aServer) {
  nsCOMPtr<nsISocketTransportService> service = do_GetService(NS_SOCKETTRANSPORTSERVICE_CONTRACTID);
  nsCOMPtr<nsIEventTarget> sts = do_QueryInterface(service);
  EXPECT_TRUE(sts);
  if (!sts) {
    return 0;
  }
  OriginAttributes attributes;
  attributes.mUserContextId = kContext;
  nsAutoCString suffix;
  attributes.CreateSuffix(suffix);
  nsCString server(aServer);
  Atomic<uint32_t> total{0};
  Atomic<bool> done{false};
  nsresult dispatched = sts->Dispatch(NS_NewRunnableFunction("TestStealthTRRWarm::Count", [&]() {
    nsTArray<HttpRetParams> entries;
    if (gHttpHandler && gHttpHandler->ConnMgr()) {
      gHttpHandler->ConnMgr()->GetConnectionData(&entries);
    }
    uint32_t sum = 0;
    for (const HttpRetParams& entry : entries) {
      if (entry.host.Equals(server) && entry.port == 443 && entry.originAttributesSuffix.Equals(suffix)) {
        sum += static_cast<uint32_t>(entry.active.Length() + entry.idle.Length() + entry.dnsAndSocks.Length());
      }
    }
    total = sum;
    done = true;
    NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthTRRWarm::Counted", [] {}));
  }), NS_DISPATCH_NORMAL);
  EXPECT_TRUE(NS_SUCCEEDED(dispatched));
  if (NS_FAILED(dispatched)) {
    return 0;
  }
  SpinEventLoopUntil("TestStealthTRRWarm: the socket thread counts the connections of the manager"_ns, [&]() -> bool { return done; });
  return total;
}

// The callbacks of a speculative connection of Mozilla's (a page's, or a service's): thread-safe, and every GetInterface asked of them on the
// socket thread is counted. They have no interface to give, so the answer is always NS_ERROR_NO_INTERFACE; what the test reads is who asked and
// where. The aggregation the connection manager wraps them in passes every GetInterface on to them.
class CountingCallbacks final : public nsIInterfaceRequestor {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIINTERFACEREQUESTOR

  uint32_t AskedOnTheSocketThread() const { return mOnTheSocketThread; }
  uint32_t FirstIidAsked() const { return mFirstIid; }

 private:
  ~CountingCallbacks() = default;

  Atomic<uint32_t> mOnTheSocketThread{0};
  Atomic<uint32_t> mFirstIid{0};
};

NS_IMPL_ISUPPORTS(CountingCallbacks, nsIInterfaceRequestor)

NS_IMETHODIMP CountingCallbacks::GetInterface(const nsIID& aIid, void** aResult) {
  *aResult = nullptr;
  if (OnSocketThread()) {
    if (mOnTheSocketThread++ == 0) {
      mFirstIid = aIid.m0;
    }
  }
  return NS_ERROR_NO_INTERFACE;
}

bool Has(const nsCString& aText, const char* aPart) { return aText.Find(aPart) != kNotFound; }

}  // namespace

// A channel of the DoH server marked as a warm ends with no transaction, and the connection the transaction would have made is made ahead: the
// proxy is sent the CONNECT to the server and the ClientHello that follows the 200.
TEST(StealthTRRWarm, TheMarkedChannelOnlyWarmsItsConnectionAndMakesNoTransaction)
{
  Outcome out = RunTheChannel(true);
  ASSERT_TRUE(out.mEnded);
  // Red on the old code: the mark is ignored, the channel makes its transaction, and it ends with the error of the connection the proxy closed.
  EXPECT_EQ(out.mStatus, NS_BINDING_ABORTED) << "a warm ends with the status of the guard, not with an error of a transaction";
  ASSERT_TRUE(out.mSeen.mAccepted) << "the browser opened no connection to the proxy";
  EXPECT_TRUE(StringBeginsWith(out.mSeen.mRequest, nsPrintfCString("CONNECT %s:443 HTTP/1.1\r\n", kServer))) << out.mSeen.mRequest.get();
  ASSERT_EQ(out.mSeen.mAfter, 6) << "the first bytes the browser wrote after the 200";
  EXPECT_EQ(out.mSeen.mFirstBytes[0], 0x16) << "a TLS handshake record";
  EXPECT_EQ(out.mSeen.mFirstBytes[1], 0x03);
  EXPECT_EQ(out.mSeen.mFirstBytes[5], 0x01) << "a ClientHello";
}

// The control: the same channel with no mark is the channel of a lookup. It makes its transaction, which opens the same connection, and it
// ends with the error of a connection the proxy closed: never the status of a warm.
TEST(StealthTRRWarm, TheChannelOfALookupHasNoMarkAndMakesItsTransaction)
{
  Outcome out = RunTheChannel(false);
  ASSERT_TRUE(out.mEnded);
  EXPECT_NE(out.mStatus, NS_BINDING_ABORTED) << "an unmarked channel is not a warm";
  EXPECT_TRUE(NS_FAILED(out.mStatus)) << "the proxy closed the connection after the first bytes of the handshake";
  ASSERT_TRUE(out.mSeen.mAccepted) << "the browser opened no connection to the proxy";
  EXPECT_TRUE(StringBeginsWith(out.mSeen.mRequest, nsPrintfCString("CONNECT %s:443 HTTP/1.1\r\n", kServer))) << out.mSeen.mRequest.get();
  EXPECT_EQ(out.mSeen.mAfter, 6);
  EXPECT_EQ(out.mSeen.mFirstBytes[0], 0x16);
}

// The CONNECT of the connection ahead to the DoH server carries the Proxy-Authorization of the proxy info, as the CONNECT of the request of
// the DoH server does (TRRServiceChannel::BeginConnect seeds it, the request has no provider to answer a 407); the CONNECT of a connection that
// is not the DoH server's is that of Mozilla's transactions, with none (TestStealthTunnelSpeculation.cpp). The test reads the CONNECT that goes
// out, the text MakeConnectString writes, not the head of the transaction: the header is born in MakeConnectString and the head holds none.
// Source of the change of this assertion: the design of proxy-auth-cs (PM-16), which took out the seeding in StealthTunnelSpeculation::RequestHead
// where the old design kept the value; the old assertion read where the old implementation held it, not what goes out.
TEST(StealthTRRWarm, TheConnectToTheDoHServerCarriesTheProxyAuthorizationOfItsProxyInfoAndNoOtherDoes)
{
  InitHttp();
  nsCOMPtr<nsIProxyInfo> withAuth;
  nsCOMPtr<nsIProxyInfo> withoutAuth;
  nsProxyInfo* credentials = NewHttpProxy(8080, "Basic dTpw"_ns, withAuth);
  nsProxyInfo* plain = NewHttpProxy(8080, ""_ns, withoutAuth);
  ASSERT_TRUE(credentials && plain);
  OriginAttributes attributes;
  attributes.mUserContextId = kContext;

  auto connectOf = [&](nsProxyInfo* aProxy, bool aDoHServer, nsCString& aText) {
    RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(nsDependentCString(kServer), 443, ""_ns, ""_ns, aProxy, attributes, true, false);
    if (aDoHServer) {
      ci = ci->Mutate().SetIsTrrServiceChannel(true).Finalize();
    }
    RefPtr<StealthTunnelSpeculation> trans = new StealthTunnelSpeculation(ci, nullptr, 0);
    nsHttpRequestHead head;
    nsAutoCString text;
    EXPECT_TRUE(NS_SUCCEEDED(nsHttpConnection::MakeConnectString(trans.get(), &head, text, false)));
    aText = text;
    // What goes out is the CONNECT: the header is born in nsHttpConnection::MakeConnectString for every transaction, once; the head of the
    // transaction is not where it lives (the seeding in StealthTunnelSpeculation::RequestHead is gone, PM-16 of the design of proxy-auth).
    return Has(aText, "Proxy-Authorization: Basic dTpw");
  };

  nsCString text;
  // Red on the old code: no header.
  EXPECT_TRUE(connectOf(credentials, true, text)) << "the CONNECT to the DoH server carries the header of its proxy info: " << text.get();
  EXPECT_TRUE(Has(text, "Proxy-Authorization: Basic dTpw")) << text.get();
  // Controls: the connection of a page, whatever its proxy info holds, and the DoH server through a proxy that holds nothing.
  EXPECT_FALSE(connectOf(credentials, false, text));
  EXPECT_FALSE(Has(text, "Proxy-Authorization")) << text.get();
  EXPECT_FALSE(connectOf(plain, true, text));
  EXPECT_FALSE(Has(text, "Proxy-Authorization")) << text.get();
}

// Two warms of the same context, one after the other, open one connection to the proxy: the second finds the entry of its connection info
// with the attempt of the first and is dropped (StealthConnectSpeculationPending). The count is the manager's own, read on the socket thread
// after both speculative connections were posted to it.
// Red on the old code: Mozilla's condition for a speculative connection (nsHttpConnectionMgr.cpp:3828-3833) looks at the idle connections and
// at RestrictConnections(), false for an entry that has not seen HTTP/2, so the second warm makes a second socket: the count is 2, and the
// proxy accepts a second connection.
TEST(StealthTRRWarm, TwoWarmsOfTheSameContextOpenOneConnectionToTheProxy)
{
  InitHttp();
  PrefGuard roads("network.trr.stealth.roads", "7=http,name,address,v4"_ns);
  const char* server = "doh.warm-twice";
  HeldProxy proxy;
  ASSERT_TRUE(proxy.Start());

  RefPtr<EndListener> first = new EndListener();
  StartTheChannel(proxy.Info(), true, first, server);
  SpinEventLoopUntil("TestStealthTRRWarm: the first warm ends"_ns, [&]() { return first->Done(); });
  RefPtr<EndListener> second = new EndListener();
  StartTheChannel(proxy.Info(), true, second, server);
  SpinEventLoopUntil("TestStealthTRRWarm: the second warm ends"_ns, [&]() { return second->Done(); });
  EXPECT_EQ(first->Status(), NS_BINDING_ABORTED);
  EXPECT_EQ(second->Status(), NS_BINDING_ABORTED);

  EXPECT_EQ(ConnectionsOf(server), 1u) << "the manager has one connection, or one attempt at one, for the key of the two warms";
  // The one connection is a socket that reaches the proxy.
  SpinEventLoopUntil("TestStealthTRRWarm: the proxy accepts the connection of the warm"_ns, [&]() { return proxy.Accepted() >= 1; });
  EXPECT_EQ(proxy.Accepted(), 1u) << "one socket to the proxy for the two warms";
}

// A warm that comes while a lookup of the same context is opening its connection adds no attempt: the connection the lookup is making is the
// one the warm would make, and the entry has it. The lookup is the channel with no mark, which makes its transaction; the proxy holds its
// connection without an answer, so it is still being opened when the warm comes.
// Red on the old code: the warm is not dropped, and the manager has a second socket for the key (the count is 2).
TEST(StealthTRRWarm, AWarmWhileALookupOfTheSameContextOpensItsConnectionAddsNoAttempt)
{
  InitHttp();
  PrefGuard roads("network.trr.stealth.roads", "7=http,name,address,v4"_ns);
  const char* server = "doh.warm-lookup";
  HeldProxy proxy;
  ASSERT_TRUE(proxy.Start());

  RefPtr<EndListener> lookup = new EndListener();
  StartTheChannel(proxy.Info(), false, lookup, server);
  SpinEventLoopUntil("TestStealthTRRWarm: the connection of the lookup reaches the proxy"_ns, [&]() { return proxy.Accepted() >= 1; });
  ASSERT_FALSE(lookup->Done()) << "the proxy answers nothing: the lookup is still opening its connection";
  EXPECT_EQ(ConnectionsOf(server), 1u) << "the connection of the lookup";

  RefPtr<EndListener> warm = new EndListener();
  StartTheChannel(proxy.Info(), true, warm, server);
  SpinEventLoopUntil("TestStealthTRRWarm: the warm ends"_ns, [&]() { return warm->Done(); });
  EXPECT_EQ(warm->Status(), NS_BINDING_ABORTED);

  EXPECT_EQ(ConnectionsOf(server), 1u) << "the warm added no connection and no attempt to the one of the lookup";
  EXPECT_EQ(proxy.Accepted(), 1u) << "one socket to the proxy for the lookup and the warm";

  // The end of the lookup: the proxy closes what it holds, and the channel ends with the error of a connection that was reset.
  proxy.Stop();
  SpinEventLoopUntil("TestStealthTRRWarm: the lookup ends"_ns, [&]() { return lookup->Done(); });
}

// The guard of the connection manager (StealthConnectSpeculationPending) judges every speculative connection when the entry of its connection
// info has a connection or an attempt at one, on the socket thread. It tells the warm by its own transaction and never asks the callbacks of
// the others for an interface: those are a page's or a service's, and an interface asked of them there reaches objects of the main thread (the
// crash on the socket thread). The connection info is the DoH server's (the mark of its channel), whose speculative connections no lookup holds
// (StealthConnectHoldSpeculation): the one of a page's origin behind this proxy is held until the lookup of its origin ends, and the entry would
// have nothing to count. The entry has an attempt (a first speculative connection of Mozilla's to the held proxy); a second one of
// Mozilla's, with no transaction of its own, comes to the same entry with callbacks that count the GetInterface asked of them on the socket
// thread. The wait is an event: a runnable the test puts on the socket thread after the second speculative connection, which the manager posted
// there first (ConnectionsOf).
// Red on the old code: the guard asks the callbacks (through the aggregation the manager wraps them in) for the interface of the warm to know
// whether they are its own, so the count is not 0.
TEST(StealthTRRWarm, TheGuardNeverAsksTheCallbacksOfASpeculativeConnectionOnTheSocketThread)
{
  InitHttp();
  PrefGuard roads("network.trr.stealth.roads", "7=http,name,address,v4"_ns);
  const char* server = "doh.warm-callbacks";
  HeldProxy proxy;
  ASSERT_TRUE(proxy.Start());
  ASSERT_TRUE(gHttpHandler);
  OriginAttributes attributes;
  attributes.mUserContextId = kContext;
  RefPtr<nsHttpConnectionInfo> ci = new nsHttpConnectionInfo(nsDependentCString(server), 443, ""_ns, ""_ns, proxy.Info(), attributes, true, false);
  ci = ci->Mutate().SetIsTrrServiceChannel(true).Finalize();

  // The first connection: an attempt at one on the entry of the key. The entry is empty, so the guard has nothing to ask of anyone.
  ASSERT_TRUE(NS_SUCCEEDED(gHttpHandler->SpeculativeConnect(ci, nullptr, 0, nullptr)));
  ASSERT_EQ(ConnectionsOf(server), 1u) << "the first speculative connection has its attempt on the entry";

  // The second, of Mozilla's: no transaction of ours, callbacks that count.
  RefPtr<CountingCallbacks> callbacks = new CountingCallbacks();
  ASSERT_TRUE(NS_SUCCEEDED(gHttpHandler->SpeculativeConnect(ci, callbacks, 0, nullptr)));
  // The socket thread has handled it when it runs what the test puts after it.
  (void)ConnectionsOf(server);

  EXPECT_EQ(callbacks->AskedOnTheSocketThread(), 0u) << "GetInterface of the callbacks of a speculative connection of Mozilla's asked on the socket thread, first for the IID with m0 "
                                                     << callbacks->FirstIidAsked();
}


// ---------------------------------------------------------------------------------------------------------------------------------
// The confirmation of the DoH of a road (StealthTRRWarm.h): one NS request for network.trr.confirmationNS, as Mozilla's confirmation in mode 2,
// with the timeout of one request and one new attempt when the connection or the handshake fails.
//
// What the tests are made of. The decision after an attempt is a pure function (StealthConfirmationStepAfter) and the tests of it are tables: the
// server answered, the CONNECT of the proxy was refused once and accepted after, the time ran out, the server answered with an error. The two
// tests that run the real request (Mozilla's TRR class, on the thread of the lookups, through the channel and the connection manager) use a
// server that is a socket on this host: one that accepts and says nothing (the DoH is mute) and one that accepts and closes (the handshake
// breaks). The server that answers needs a TLS server, which a gtest has none of: the case where it answers is the table above, and the
// browser's own e2e (a DoH that answers behind a proxy) is the control of the whole.
//
// The engine as it was has none of it. The header defines STEALTH_DOH_CONFIRMATION where it declares the confirmation, so the tests compile
// against the engine as it was too and fail there with the message of the first line of each.
//
// Every wait is an event: the answer the confirmation gives on the main thread. The timeout of the request is an input of the confirmation
// (the test gives a short one, or lowers the pref), and the bound the test reads is derived from a pref of the browser, never a time of its own.

#ifdef STEALTH_DOH_CONFIRMATION

namespace {

// The DoH server of the lab, as the browser reaches it: a socket on this host that plays the HTTP proxy of the road. The request of the
// confirmation is the one of a TRR service channel, whose proxy is mandatory (StealthTRRServiceOnProxyAnswer: a lookup of its proxy that answers
// "none" or "direct" ends the request with NS_ERROR_PROXY_CONNECTION_REFUSED before any socket is made), so the server is the proxy the lab's
// filter gives the channel: it reads the CONNECT to the DoH server and answers a 200, and then plays the server behind it. kHold says nothing
// more (the connection stays open, so the handshake never ends and only the time can end the request); kClose closes at once (the handshake
// ends with the connection). Every accept wakes the main thread.
class FakeDoHServer final : public Runnable {
 public:
  enum class Mode { kHold, kClose };

  explicit FakeDoHServer(Mode aMode) : Runnable("TestStealthTRRWarm::FakeDoHServer"), mMode(aMode) {}

  bool Listen() {
    mListen = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (!mListen || PR_InitializeNetAddr(PR_IpAddrLoopback, 0, &addr) != PR_SUCCESS || PR_Bind(mListen, &addr) != PR_SUCCESS ||
        PR_Listen(mListen, 16) != PR_SUCCESS || PR_GetSockName(mListen, &addr) != PR_SUCCESS) {
      return false;
    }
    mPort = PR_ntohs(addr.inet.port);
    return true;
  }
  int32_t Port() const { return mPort; }
  uint32_t Accepted() const { return mAccepted; }

  NS_IMETHOD Run() override {
    for (;;) {
      PRNetAddr peer;
      PRFileDesc* client = PR_Accept(mListen, &peer, kBound);
      if (!client) {
        break;
      }
      if (mStopping) {
        PR_Close(client);
        break;
      }
      ++mAccepted;
      // The CONNECT of the road to the DoH server: read to the end of its head and answered with a 200, as a proxy that lets the tunnel through.
      nsCString head;
      char buffer[1024];
      while (head.Find("\r\n\r\n") == kNotFound) {
        int32_t n = PR_Recv(client, buffer, sizeof(buffer), 0, kBound);
        if (n <= 0) {
          break;
        }
        head.Append(buffer, n);
      }
      (void)PR_Send(client, kAnswer200, sizeof(kAnswer200) - 1, 0, kBound);
      if (mMode == Mode::kClose) {
        PR_Close(client);
      } else {
        mHeld.AppendElement(client);
      }
      NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthTRRWarm::FakeDoHAccepted", [] {}));
    }
    for (PRFileDesc* client : mHeld) {
      PR_Close(client);
    }
    mHeld.Clear();
    PR_Close(mListen);
    mListen = nullptr;
    return NS_OK;
  }

  // Ends the server: the accept that waits is woken by a connection of the test's own. Main thread.
  void Stop() {
    if (mStopped) {
      return;
    }
    mStopped = true;
    mStopping = true;
    PRFileDesc* wake = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (wake) {
      if (PR_InitializeNetAddr(PR_IpAddrLoopback, mPort, &addr) == PR_SUCCESS) {
        (void)PR_Connect(wake, &addr, kBound);
      }
      PR_Close(wake);
    }
  }

 private:
  ~FakeDoHServer() override {
    if (mListen) {
      PR_Close(mListen);
    }
  }

  const Mode mMode;
  PRFileDesc* mListen = nullptr;
  int32_t mPort = 0;
  Atomic<uint32_t> mAccepted{0};
  Atomic<bool> mStopping{false};
  bool mStopped = false;
  nsTArray<PRFileDesc*> mHeld;  // only the thread of the server touches it
};

// An unsigned pref set for the length of a test and given back to what it was.
class UintPrefGuard {
 public:
  UintPrefGuard(const char* aName, uint32_t aValue) : mName(aName), mHad(Preferences::HasUserValue(aName)), mOld(Preferences::GetUint(aName)) {
    EXPECT_EQ(Preferences::SetUint(aName, aValue), NS_OK);
  }
  ~UintPrefGuard() {
    if (mHad) {
      Preferences::SetUint(mName, mOld);
    } else {
      Preferences::ClearUser(mName);
    }
  }

 private:
  const char* mName;
  bool mHad;
  uint32_t mOld;
};

// The proxy filter of the road in the lab: the channel of the DoH server (the host kServer, which is no loopback address, so the proxy service
// does not drop the proxy: nsProtocolProxyService::CallOnProxyAvailableCallback) is given the HTTP proxy that is the fake server; any other
// channel keeps the answer it had.
class RoadFilter final : public nsIProtocolProxyChannelFilter {
 public:
  NS_DECL_ISUPPORTS
  RoadFilter(nsIProxyInfo* aProxy) : mProxy(aProxy) {}
  NS_IMETHOD ApplyFilter(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo, nsIProxyProtocolFilterResult* aCallback) override {
    nsCOMPtr<nsIURI> uri;
    nsAutoCString host;
    if (NS_SUCCEEDED(aChannel->GetURI(getter_AddRefs(uri))) && NS_SUCCEEDED(uri->GetAsciiHost(host)) && host.EqualsLiteral(kServer)) {
      return aCallback->OnProxyFilterResult(mProxy);
    }
    return aCallback->OnProxyFilterResult(aProxyInfo);
  }

 private:
  ~RoadFilter() = default;
  nsCOMPtr<nsIProxyInfo> mProxy;
};
NS_IMPL_ISUPPORTS(RoadFilter, nsIProtocolProxyChannelFilter)

// The lab of a confirmation: the DNS service with its TRR service (which the confirmation reads the server from), the server of the DoH of the
// service named kServer, reached through the proxy that is the fake server (the filter above: the request of a TRR service channel has a
// mandatory proxy, and the road is the caller's, so the lab gives it one), no road in the registry, and the global mode TRR-only, which is the
// one where TRRService::GetRequestTimeout answers the 30 s of the mode (TRR.cpp, SendHTTPRequest, asks it for a request that carries no timeout
// of its own): a confirmation that took it would wait for them.
class ConfirmationLab {
 public:
  explicit ConfirmationLab(FakeDoHServer::Mode aMode)
      : mRoads("network.trr.stealth.roads", ""_ns), mTrrMode("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY)) {
    InitHttp();
    mDns = do_GetService(NS_DNSSERVICE_CONTRACTID);
    EXPECT_TRUE(mDns) << "no DNS service";
    EXPECT_TRUE(TRRService::Get()) << "the DNS service did not create the TRR service";
    mServer = new FakeDoHServer(aMode);
    if (!mServer->Listen()) {
      ADD_FAILURE() << "no socket to listen on";
      return;
    }
    if (NS_FAILED(NS_NewNamedThread("FakeDoH", getter_AddRefs(mThread), mServer))) {
      ADD_FAILURE() << "no thread for the server";
      return;
    }
    nsCOMPtr<nsIProxyInfo> proxy;
    mPps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    if (!mPps || !NewHttpProxy(mServer->Port(), ""_ns, proxy)) {
      ADD_FAILURE() << "no proxy info for the road of the lab";
      return;
    }
    mFilter = new RoadFilter(proxy);
    EXPECT_EQ(mPps->RegisterChannelFilter(mFilter, 0), NS_OK);
    if (mDns) {
      mDns->GetCurrentTrrURI(mOldUri);
      nsAutoCString uri;
      uri.AppendPrintf("https://%s/dns-query", kServer);
      EXPECT_EQ(mDns->SetDetectedTrrURI(uri), NS_OK);
      nsAutoCString current;
      EXPECT_EQ(mDns->GetCurrentTrrURI(current), NS_OK);
      mReady = current.Equals(uri);
      EXPECT_TRUE(mReady) << "the DoH server was not set (network.trr.uri has a value?): " << current.get();
    }
  }
  ~ConfirmationLab() {
    if (mPps && mFilter) {
      mPps->UnregisterChannelFilter(mFilter);
    }
    if (mDns) {
      mDns->SetDetectedTrrURI(mOldUri);
    }
    if (mServer) {
      mServer->Stop();
    }
    if (mThread) {
      mThread->Shutdown();
    }
  }
  bool Ready() const { return mReady; }
  FakeDoHServer* Server() const { return mServer; }

 private:
  PrefGuard mRoads;
  UintPrefGuard mTrrMode;
  nsCOMPtr<nsIDNSService> mDns;
  nsCOMPtr<nsIProtocolProxyService> mPps;
  RefPtr<RoadFilter> mFilter;
  nsAutoCString mOldUri;
  RefPtr<FakeDoHServer> mServer;
  nsCOMPtr<nsIThread> mThread;
  bool mReady = false;
};

// The answer of a confirmation, given on the main thread, and how long it took.
struct Answer {
  bool mGiven = false;
  bool mConfirmed = false;
  // True when the answer came before the time of a request of the TRR-only mode had passed.
  bool mBeforeTrrOnly = false;
};

// Runs the confirmation of the default context against the lab with the timeout aTimeoutMs, and waits for its answer. No clock is read: a timer
// of the main thread with the time of the TRR-only mode, armed before the confirmation, fires before anything that waits that long or longer.
Answer ConfirmAndWait(uint32_t aTimeoutMs) {
  struct State {
    Answer mAnswer;
    bool mTrrOnlyPassed = false;
    bool mStuck = false;
  };
  auto state = std::make_shared<State>();
  const uint32_t trrOnly = StaticPrefs::network_trr_request_timeout_mode_trronly_ms();
  auto bound = NS_NewTimerWithCallback([state](nsITimer*) { state->mTrrOnlyPassed = true; }, trrOnly, nsITimer::TYPE_ONE_SHOT,
                                       "TestStealthTRRWarm trronly"_ns);
  auto net = NS_NewTimerWithCallback([state](nsITimer*) { state->mStuck = true; }, 2 * trrOnly, nsITimer::TYPE_ONE_SHOT,
                                     "TestStealthTRRWarm answer net"_ns);
  if (bound.isErr() || net.isErr()) {
    ADD_FAILURE() << "the timers of the test could not be armed";
    return state->mAnswer;
  }
  nsCOMPtr<nsITimer> boundTimer = bound.unwrap();
  nsCOMPtr<nsITimer> netTimer = net.unwrap();
  StealthRunTheDoHConfirmation(0, nullptr, aTimeoutMs, "example.com"_ns, [state](bool aConfirmed) {
    state->mAnswer.mConfirmed = aConfirmed;
    state->mAnswer.mBeforeTrrOnly = !state->mTrrOnlyPassed;
    state->mAnswer.mGiven = true;
  });
  SpinEventLoopUntil("TestStealthTRRWarm: the confirmation of the DoH answers"_ns,
                     [&]() { return state->mAnswer.mGiven || state->mStuck; });
  boundTimer->Cancel();
  netTimer->Cancel();
  EXPECT_TRUE(state->mAnswer.mGiven) << "stuck: waiting for the confirmation of the DoH to answer";
  return state->mAnswer;
}

}  // namespace

// The server answers: the confirmation is over at the first attempt and confirmed. The control of the others, where it is not.
TEST(StealthTRRWarm, TheConfirmationOfAContextWhoseDoHAnswersIsConfirmedAtTheFirstAttempt)
{
  for (uint32_t attempt : {1u, 2u}) {
    EXPECT_EQ(StealthConfirmationStepAfter(NS_OK, NS_OK, TRRSkippedReason::TRR_OK, kContext, attempt), StealthConfirmationStep::kConfirmed)
        << "attempt " << attempt;
  }
}

// A CONNECT the proxy refuses once is tried once more, and the confirmation is the second attempt's: accepted, confirmed; refused again, not
// confirmed (one new attempt, never two). What does not get another attempt: the time ran out (a mute server does not answer better the second
// time), the server answered with an error, the server had no answer for the name, a name the server answered for with certainty, the proxy that
// asks for credentials (Mozilla's own retry follows), and a container that was removed.
TEST(StealthTRRWarm, AConnectRefusedOnceAndAcceptedAfterConfirmsAndRefusedTwiceDoesNot)
{
  // What Mozilla's request reports when its channel failed: the status of the lookup is "unknown host" (TRR::OnStopRequest, a failed channel
  // with no error of its own), the status of the channel and the reason tell what happened (TRR::OnStopRequest).
  const nsresult kLookupFailed = NS_ERROR_UNKNOWN_HOST;
  EXPECT_EQ(StealthConfirmationStepAfter(kLookupFailed, NS_ERROR_PROXY_CONNECTION_REFUSED, TRRSkippedReason::TRR_NET_REFUSED, kContext, 1),
            StealthConfirmationStep::kTryAgain)
      << "the CONNECT was refused: one new attempt";
  EXPECT_EQ(StealthConfirmationStepAfter(NS_OK, NS_OK, TRRSkippedReason::TRR_OK, kContext, 2), StealthConfirmationStep::kConfirmed)
      << "the second attempt was accepted";
  EXPECT_EQ(StealthConfirmationStepAfter(kLookupFailed, NS_ERROR_PROXY_CONNECTION_REFUSED, TRRSkippedReason::TRR_NET_REFUSED, kContext, 2),
            StealthConfirmationStep::kNotConfirmed)
      << "refused again: never a third";
  // The handshake that breaks is a connection that failed too.
  EXPECT_EQ(StealthConfirmationStepAfter(kLookupFailed, NS_ERROR_NET_RESET, TRRSkippedReason::TRR_NET_RESET, kContext, 1),
            StealthConfirmationStep::kTryAgain);
  // The controls: nothing else is tried again.
  struct NoNewAttempt {
    const char* mWhat;
    nsresult mStatus;
    nsresult mChannel;
    TRRSkippedReason mReason;
  };
  for (const NoNewAttempt& c : {NoNewAttempt{"the time ran out", kLookupFailed, NS_ERROR_NET_TIMEOUT_EXTERNAL, TRRSkippedReason::TRR_TIMEOUT},
                                NoNewAttempt{"the network timed out", kLookupFailed, NS_ERROR_NET_TIMEOUT, TRRSkippedReason::TRR_NET_TIMEOUT},
                                NoNewAttempt{"the server answered with an error", kLookupFailed, NS_OK, TRRSkippedReason::TRR_SERVER_RESPONSE_ERR},
                                NoNewAttempt{"the server answered for the name with certainty", NS_ERROR_DEFINITIVE_UNKNOWN_HOST,
                                             NS_ERROR_PROXY_CONNECTION_REFUSED, TRRSkippedReason::TRR_NET_REFUSED},
                                NoNewAttempt{"the proxy asks for credentials", kLookupFailed, NS_ERROR_PROXY_AUTHENTICATION_FAILED,
                                             TRRSkippedReason::TRR_NET_REFUSED}}) {
    EXPECT_EQ(StealthConfirmationStepAfter(c.mStatus, c.mChannel, c.mReason, kContext, 1), StealthConfirmationStep::kNotConfirmed) << c.mWhat;
  }
}

// A DoH that answered is a DoH that answered, whatever the DNS message said about the name of the confirmation: the lab of the dual-stack cells
// has no zone for network.trr.confirmationNS (example.com) and answers NXDOMAIN to every name outside its zone, and the token doh-none (the DoH
// was mute) must not be written for it. Mozilla's request gives its resolver a failure with the reason of the rcode (TRR::HandleDecodeError:
// NXDOMAIN, another rcode, an answer with nothing in it) when the HTTP answer was a 200 with a DNS message that decoded whole; those are
// confirmed at the first attempt, with no new attempt. The control: what is not an answer of the server (the connection, the handshake, the
// time, an HTTP status that is not 200, a body that does not decode) is not confirmed.
TEST(StealthTRRWarm, TheConfirmationOfAContextWhoseDoHAnswersWithAnyRcodeIsConfirmed)
{
  const nsresult kLookupFailed = NS_ERROR_UNKNOWN_HOST;
  struct Answered {
    const char* mWhat;
    nsresult mStatus;
    TRRSkippedReason mReason;
  };
  for (const Answered& c : {Answered{"NXDOMAIN", kLookupFailed, TRRSkippedReason::TRR_NXDOMAIN},
                            Answered{"SERVFAIL or another rcode", kLookupFailed, TRRSkippedReason::TRR_RCODE_FAIL},
                            Answered{"NODATA", kLookupFailed, TRRSkippedReason::TRR_NO_ANSWERS},
                            Answered{"NXDOMAIN with the extended error of a hard failure", NS_ERROR_DEFINITIVE_UNKNOWN_HOST,
                                     TRRSkippedReason::TRR_NXDOMAIN}}) {
    for (uint32_t attempt : {1u, 2u}) {
      EXPECT_EQ(StealthConfirmationStepAfter(c.mStatus, NS_OK, c.mReason, kContext, attempt), StealthConfirmationStep::kConfirmed)
          << c.mWhat << ", attempt " << attempt;
    }
  }
  struct Mute {
    const char* mWhat;
    nsresult mChannel;
    TRRSkippedReason mReason;
  };
  for (const Mute& c : {Mute{"the time ran out", NS_ERROR_NET_TIMEOUT_EXTERNAL, TRRSkippedReason::TRR_TIMEOUT},
                        Mute{"the handshake broke", NS_ERROR_NET_RESET, TRRSkippedReason::TRR_NET_RESET},
                        Mute{"the proxy refused the CONNECT", NS_ERROR_PROXY_CONNECTION_REFUSED, TRRSkippedReason::TRR_NET_REFUSED},
                        Mute{"the HTTP status was not 200", NS_OK, TRRSkippedReason::TRR_SERVER_RESPONSE_ERR},
                        Mute{"the body did not decode", NS_OK, TRRSkippedReason::TRR_DECODE_FAILED}}) {
    EXPECT_NE(StealthConfirmationStepAfter(kLookupFailed, c.mChannel, c.mReason, kContext, 2), StealthConfirmationStep::kConfirmed)
        << c.mWhat;
  }
}

// A server that is mute: the connection is made, the handshake never ends, and the request ends at its own timeout, not at the 30 s of the TRR-only
// mode that the global mode of the lab would give a request with no timeout of its own. The confirmation is not confirmed, it ended well before the
// time of that mode, and it made one connection (no new attempt after a timeout). The lab is TRR-only and the server never answers: nothing but the
// timeout of the request can end it.
TEST(StealthTRRWarm, TheConfirmationOfAContextWhoseDoHIsMuteEndsAtTheConfirmationTimeout)
{
  ConfirmationLab lab(FakeDoHServer::Mode::kHold);
  ASSERT_TRUE(lab.Ready());
  const uint32_t trrOnly = StaticPrefs::network_trr_request_timeout_mode_trronly_ms();
  // The timeout the confirmation is given is the one of a request of the service, a fraction of the 30 s: the pref, never a time of the test's.
  const uint32_t timeout = StaticPrefs::network_trr_request_timeout_ms();
  ASSERT_LT(timeout, trrOnly) << "the premise: the timeout of a request is shorter than the one of the TRR-only mode";
  const Answer answer = ConfirmAndWait(timeout);
  EXPECT_FALSE(answer.mConfirmed) << "a DoH that never answers is not confirmed";
  EXPECT_TRUE(answer.mBeforeTrrOnly) << "the confirmation waited for the timeout of the TRR-only mode";
  EXPECT_GE(lab.Server()->Accepted(), 1u) << "the premise: the request reached the server";
  // The control, with a server that closes, is the test below: the same lab, and the answer comes with the handshake, not with the timeout.
}

// A server that closes the connection: the handshake fails at once, one new attempt is made, and the confirmation is not confirmed, long before
// the time of the request (the timeout given is the one of the TRR-only mode: only the handshake can have ended it). The server saw the attempt
// and the new one, at least: the connection manager may restart a transaction on a connection that was reset before that.
TEST(StealthTRRWarm, TheConfirmationOfAContextWhoseTLSBreaksFailsAtTheHandshake)
{
  ConfirmationLab lab(FakeDoHServer::Mode::kClose);
  ASSERT_TRUE(lab.Ready());
  const uint32_t trrOnly = StaticPrefs::network_trr_request_timeout_mode_trronly_ms();
  const Answer answer = ConfirmAndWait(trrOnly);
  EXPECT_FALSE(answer.mConfirmed) << "a handshake that breaks is not a DoH that answers";
  EXPECT_TRUE(answer.mBeforeTrrOnly) << "the confirmation ended at its timeout and not at the handshake";
  EXPECT_GE(lab.Server()->Accepted(), 2u) << "the first attempt and the new one reached the server";
}

// The confirmation of a context has one time, network.trr.confirmation_timeout_ms (lowered here, from the 6000 of Mozilla to 3000): the time
// of a lookup (network.trr.request_timeout_ms, lowered to 100) ends nothing, so an answer that takes longer than a lookup is still waited
// for, and no answer in the confirmation's time does not confirm. A gtest has no TLS server, so the answer that comes late and confirms is
// the browser's own e2e (a DoH that answers in three seconds); here the server is mute. The lookup's time taken for the confirmation, the
// engine as it was, ends it in a fraction of the bound.
TEST(StealthTRRWarm, TheConfirmationOfAContextWaitsItsOwnTimeAndNoAnswerInItDoesNotConfirm)
{
  ConfirmationLab lab(FakeDoHServer::Mode::kHold);
  ASSERT_TRUE(lab.Ready());
  const uint32_t lookup = 100;
  const uint32_t confirmation = 3000;
  UintPrefGuard lookupTime("network.trr.request_timeout_ms", lookup);
  UintPrefGuard confirmationTime("network.trr.confirmation_timeout_ms", confirmation);
  PrefGuard name("network.trr.confirmationNS", "example.com"_ns);
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", nsPrintfCString("%u=http,name,address,v4", kContext)), NS_OK);
  // No clock is read: two timers of the main thread, armed before the confirmation, fire in the order of their times. The answer must come
  // after the one of half the confirmation's time (a lookup's time ends long before it) and before the one of the TRR-only mode.
  struct Order {
    Answer mAnswer;
    bool mOwnTimeHalfPassed = false;
    bool mAfterHalf = false;
    bool mStuck = false;
  };
  auto order = std::make_shared<Order>();
  auto half = NS_NewTimerWithCallback([order](nsITimer*) { order->mOwnTimeHalfPassed = true; }, confirmation / 2, nsITimer::TYPE_ONE_SHOT,
                                      "TestStealthTRRWarm half"_ns);
  auto net = NS_NewTimerWithCallback([order](nsITimer*) { order->mStuck = true; },
                                     StaticPrefs::network_trr_request_timeout_mode_trronly_ms(), nsITimer::TYPE_ONE_SHOT,
                                     "TestStealthTRRWarm net"_ns);
  ASSERT_TRUE(half.isOk() && net.isOk());
  nsCOMPtr<nsITimer> halfTimer = half.unwrap();
  nsCOMPtr<nsITimer> netTimer = net.unwrap();
  StealthConfirmTheDoHOfAContext(kContext, [order](bool aConfirmed) {
    order->mAnswer.mConfirmed = aConfirmed;
    order->mAfterHalf = order->mOwnTimeHalfPassed;
    order->mAnswer.mGiven = true;
  });
  SpinEventLoopUntil("TestStealthTRRWarm: the confirmation of the context answers"_ns,
                     [&]() { return order->mAnswer.mGiven || order->mStuck; });
  halfTimer->Cancel();
  netTimer->Cancel();
  ASSERT_TRUE(order->mAnswer.mGiven) << "stuck: waiting for the confirmation of the context to answer";
  EXPECT_FALSE(order->mAnswer.mConfirmed) << "a DoH that never answers is not confirmed";
  EXPECT_GE(lab.Server()->Accepted(), 1u) << "the premise: the request reached the server";
  EXPECT_TRUE(order->mAfterHalf) << "the confirmation was not given its own time";
}

// Nothing to confirm is confirmed with no request: a context whose road has no proxy (the lookups of the context do not go to the DoH of the
// session) is given the answer that changes nothing at once, on the main thread, and the server sees no connection. The control is the lab
// itself: the confirmation that is asked (the test above) reaches it.
TEST(StealthTRRWarm, AContextWithNoProxyOnItsRoadHasNothingToConfirmAndNoRequestIsMade)
{
  ConfirmationLab lab(FakeDoHServer::Mode::kHold);
  ASSERT_TRUE(lab.Ready());
  bool given = false;
  bool confirmed = false;
  StealthConfirmTheDoHOfAContext(kContext, [&](bool aConfirmed) {
    confirmed = aConfirmed;
    given = true;
  });
  EXPECT_TRUE(given) << "the answer of a confirmation that is not applicable is given before the call returns";
  EXPECT_TRUE(confirmed);
  EXPECT_EQ(lab.Server()->Accepted(), 0u);
}

#else  // STEALTH_DOH_CONFIRMATION

// The engine as it was has no confirmation of the DoH of a road: each test fails with its own name, so that the run of the engine as it was is red
// for each of them.
#  define STEALTH_NO_CONFIRMATION_TEST(aName) \
    TEST(StealthTRRWarm, aName) { FAIL() << "this engine has no confirmation of the DoH of a road (STEALTH_DOH_CONFIRMATION, StealthTRRWarm.h)"; }

STEALTH_NO_CONFIRMATION_TEST(TheConfirmationOfAContextWhoseDoHAnswersIsConfirmedAtTheFirstAttempt)
STEALTH_NO_CONFIRMATION_TEST(AConnectRefusedOnceAndAcceptedAfterConfirmsAndRefusedTwiceDoesNot)
STEALTH_NO_CONFIRMATION_TEST(TheConfirmationOfAContextWhoseDoHAnswersWithAnyRcodeIsConfirmed)
STEALTH_NO_CONFIRMATION_TEST(TheConfirmationOfAContextWhoseDoHIsMuteEndsAtTheConfirmationTimeout)
STEALTH_NO_CONFIRMATION_TEST(TheConfirmationOfAContextWhoseTLSBreaksFailsAtTheHandshake)
STEALTH_NO_CONFIRMATION_TEST(AContextWithNoProxyOnItsRoadHasNothingToConfirmAndNoRequestIsMade)
STEALTH_NO_CONFIRMATION_TEST(TheConfirmationOfAContextWaitsItsOwnTimeAndNoAnswerInItDoesNotConfirm)

#endif  // STEALTH_DOH_CONFIRMATION
