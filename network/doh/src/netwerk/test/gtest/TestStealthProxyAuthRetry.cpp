/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// A proxy that starts refusing the credentials of a session while it is open: every CONNECT to the DoH server gets a 407. Mozilla's own
// retry of a lookup after a 407 (nsHostResolver::MaybeRetryTRRLookup) has no limit, so the lookup of a session would go on for ever, and it
// moves the lookups of the whole browser to the main thread for good. The hook answers for a lookup of the session: one new attempt on the
// same thread, then the lookup is over.
//
// What runs here is the real code: the host resolver, the TRR request and its service channel, the connection manager and the socket,
// against a proxy that is a socket on this host and answers the CONNECT. The lookups ask for A (PR_AF_INET), and one attempt is one A question:
// when the A question fails and not for a name the server answered for, Mozilla's code (netwerk/dns/TRRQuery.cpp:280-292) then asks AAAA too, on a
// channel of its own. So the test counts, where each channel is given its proxy, the channels of each type, read from the dns= of its URI (a GET:
// the lab turns network.trr.useGET on). The connections are not counted: the number of connections of one channel depends on the order of things (a
// speculative connection, a restart of the transaction after a tunnel that closes). Every wait is an event (the answer of the lookup, or more
// attempts than the engine may make); the 30 seconds of the sockets only turn a connection that never comes into a failure.
//
// Red on the old code: ALookupTheProxyKeepsRefusingIsTriedTwiceAndIsOver (the attempts go on until the test stops waiting, and the lookup
// is not answered), ARefusedLookupLeavesTheLookupsOnTheirThread (they run on the main thread after it) and
// ALookupOfARemovedContainerIsNotTriedAgain (Mozilla tries it again). ALookupRefusedOnce... is the control; the table test names a function that the old code does not have.

#include "StealthSessionResolver.h"
#include "StealthTRRWarm.h"
#include "TRRService.h"
#include "gtest/gtest.h"
#include "jsapi.h"
#include "js/PropertyAndElement.h"
#include "js/RootingAPI.h"
#include "js/Value.h"
#include "mozilla/Atomics.h"
#include "mozilla/Base64.h"
#include "mozilla/DataMutex.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/Services.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/dom/ScriptSettings.h"
#include "mozilla/net/DNS.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsHostRecord.h"
#include "nsHostResolver.h"
#include "nsIChannel.h"
#include "nsIDNSService.h"
#include "nsIEventTarget.h"
#include "nsIObserverService.h"
#include "nsIProtocolProxyFilter.h"
#include "nsIProtocolProxyService.h"
#include "nsIProxyInfo.h"
#include "nsIRequest.h"
#include "nsIThread.h"
#include "nsIURI.h"
#include "nsIXPConnect.h"
#include "nsNetCID.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "prinrval.h"
#include "prio.h"
#include "prnetdb.h"
#include "xpcpublic.h"

using namespace mozilla;
using namespace mozilla::net;

namespace {

const char kAnswer407[] =
    "HTTP/1.1 407 Proxy Authentication Required\r\nProxy-Authenticate: Basic realm=\"proxy\"\r\n"
    "Content-Length: 0\r\nConnection: close\r\n\r\n";
const char kAnswer200[] = "HTTP/1.1 200 Connection established\r\n\r\n";
const PRIntervalTime kBound = PR_SecondsToInterval(30);
// Far above what a lookup with one new attempt makes (in A questions): the test stops waiting here, so that a lookup that goes on for ever ends the wait.
constexpr uint32_t kStopWaitingAtAttempts = 6;

// The channels towards the DoH server so far that ask for A, one per attempt of the lookup, and those that ask for AAAA (counted by
// AuthFilter, read by the proxy's thread).
Atomic<uint32_t> gAttempts{0};
Atomic<uint32_t> gAAAAQuestions{0};

// The type of the question in the dns= of a DoH GET: after the 12 bytes of the header, the labels of the name up to the empty one, then two
// bytes of type. 0 if the URI holds no such question.
uint16_t QuestionType(nsIURI* aUri) {
  nsAutoCString query;
  if (NS_FAILED(aUri->GetQuery(query))) {
    return 0;
  }
  const int32_t start = query.Find("dns=");
  FallibleTArray<uint8_t> packet;
  if (start == kNotFound ||
      NS_FAILED(Base64URLDecode(Substring(query, start + 4), Base64URLDecodePaddingPolicy::Ignore, packet))) {
    return 0;
  }
  size_t at = 12;
  while (at < packet.Length() && packet[at] != 0) {
    at += 1 + packet[at];
  }
  return at + 2 < packet.Length() ? static_cast<uint16_t>((packet[at + 1] << 8) | packet[at + 2]) : 0;
}

void Wake() { NS_DispatchToMainThread(NS_NewRunnableFunction("TestStealthProxyAuthRetry::Wake", [] {})); }

// The proxy of the session: refuses every CONNECT with a 407 (aLetTheNewAttemptThrough false), or only those of the first attempt, and then
// lets the tunnel through (from the second A question on) and reads the first byte of what the browser sends into it (the TLS handshake) before it closes. Every connection
// leaves a line: its number, the attempt in progress, the first line of its request and the answer.
class CredentialsProxy final : public Runnable {
 public:
  explicit CredentialsProxy(bool aLetTheNewAttemptThrough)
      : Runnable("TestStealthProxyAuthRetry::CredentialsProxy"), mLetTheNewAttemptThrough(aLetTheNewAttemptThrough) {}

  bool Listen() {
    mListen = PR_OpenTCPSocket(PR_AF_INET);
    PRNetAddr addr;
    if (!mListen || PR_InitializeNetAddr(PR_IpAddrLoopback, 0, &addr) != PR_SUCCESS || PR_Bind(mListen, &addr) != PR_SUCCESS ||
        PR_Listen(mListen, 64) != PR_SUCCESS || PR_GetSockName(mListen, &addr) != PR_SUCCESS) {
      return false;
    }
    mPort = PR_ntohs(addr.inet.port);
    return true;
  }
  int32_t Port() const { return mPort; }
  nsCString Lines() {
    auto lines = mLines.Lock();
    return *lines;
  }
  // The first byte the browser wrote into a tunnel it was given, or -1.
  int32_t FirstByteInTheTunnel() const { return mFirstByte; }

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
      const uint32_t number = ++mAccepted;
      nsCString head;
      char buffer[1024];
      while (head.Find("\r\n\r\n") == kNotFound) {
        int32_t n = PR_Recv(client, buffer, sizeof(buffer), 0, kBound);
        if (n <= 0) {
          break;
        }
        head.Append(buffer, n);
      }
      const uint32_t attempt = gAttempts;
      const bool through = mLetTheNewAttemptThrough && attempt >= 2;
      {
        const int32_t end = head.Find("\r\n");
        auto lines = mLines.Lock();
        lines->AppendPrintf("\n  connection %u, attempt %u, \"%s\", answered %s", number, attempt,
                            nsCString(Substring(head, 0, end == kNotFound ? head.Length() : end)).get(), through ? "200" : "407");
      }
      if (through) {
        (void)PR_Send(client, kAnswer200, sizeof(kAnswer200) - 1, 0, kBound);
        unsigned char byte = 0;
        if (PR_Recv(client, &byte, 1, 0, kBound) == 1 && mFirstByte < 0) {
          mFirstByte = byte;
        }
      } else {
        (void)PR_Send(client, kAnswer407, sizeof(kAnswer407) - 1, 0, kBound);
      }
      PR_Close(client);
      Wake();
    }
    PR_Close(mListen);
    mListen = nullptr;
    return NS_OK;
  }

  // Ends the proxy: the accept that waits is woken by a connection of the test's own. Main thread.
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
  ~CredentialsProxy() override {
    if (mListen) {
      PR_Close(mListen);
    }
  }

  const bool mLetTheNewAttemptThrough;
  DataMutex<nsCString> mLines{"TestStealthProxyAuthRetry::lines"};
  PRFileDesc* mListen = nullptr;
  int32_t mPort = 0;
  uint32_t mAccepted = 0;
  Atomic<int32_t> mFirstByte{-1};
  Atomic<bool> mStopping{false};
  bool mStopped = false;
};

// Gives the channel of the DoH server of the lab (the host aServer) the proxy of the lab and counts it by the type it asks for; any other
// channel keeps the answer it had.
class AuthFilter final : public nsIProtocolProxyChannelFilter {
 public:
  NS_DECL_ISUPPORTS
  AuthFilter(nsIProxyInfo* aProxy, const nsACString& aServer) : mProxy(aProxy), mServer(aServer) {}
  NS_IMETHOD ApplyFilter(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo, nsIProxyProtocolFilterResult* aCallback) override {
    nsCOMPtr<nsIURI> uri;
    nsAutoCString host;
    if (NS_SUCCEEDED(aChannel->GetURI(getter_AddRefs(uri))) && NS_SUCCEEDED(uri->GetAsciiHost(host)) && host.Equals(mServer)) {
      const uint16_t type = QuestionType(uri);
      if (type == 1) {  // A
        ++gAttempts;
      } else if (type == 28) {  // AAAA
        ++gAAAAQuestions;
      }
      return aCallback->OnProxyFilterResult(mProxy);
    }
    return aCallback->OnProxyFilterResult(aProxyInfo);
  }

 private:
  ~AuthFilter() = default;
  nsCOMPtr<nsIProxyInfo> mProxy;
  const nsCString mServer;
};
NS_IMPL_ISUPPORTS(AuthFilter, nsIProtocolProxyChannelFilter)

class Answered final : public nsResolveHostCallback {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  void OnResolveHostComplete(nsHostResolver*, nsHostRecord*, nsresult aStatus, bool) override {
    mStatus = static_cast<uint32_t>(aStatus);
    ++mCount;
    Wake();
  }
  bool EqualsAsyncListener(nsIDNSListener*) override { return false; }
  size_t SizeOfIncludingThis(mozilla::MallocSizeOf aMallocSizeOf) const override { return aMallocSizeOf(this); }
  uint32_t Count() const { return mCount; }
  nsresult Status() const { return static_cast<nsresult>(static_cast<uint32_t>(mStatus)); }

 private:
  ~Answered() = default;
  Atomic<uint32_t> mCount{0};
  Atomic<uint32_t> mStatus{0};
};
NS_IMPL_ISUPPORTS0(Answered)

// The lab of one lookup: the context of the browser has an HTTP proxy (the registry of the roads), the DoH server of the TRR service is a
// name of this lab's own, its channel goes through the proxy of the test, and the lookup is the session's. Everything is put back when it
// goes, and no lookup of it is alive after it: a lookup that goes on would ask the DoH server of the next lab.
class AuthLab {
 public:
  explicit AuthLab(bool aLetTheNewAttemptThrough) {
    gAttempts = 0;
    gAAAAQuestions = 0;
    // The type of a question is read from the URI of its channel, which holds it only for a GET.
    mHadGet = Preferences::HasUserValue("network.trr.useGET");
    mOldGet = Preferences::GetBool("network.trr.useGET");
    Preferences::SetBool("network.trr.useGET", true);
    mHadRoads = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", mOldRoads));
    mHadMode = Preferences::HasUserValue("network.trr.mode");
    mOldMode = Preferences::GetUint("network.trr.mode");
    Preferences::SetCString("network.trr.stealth.roads", "*=http,name,v4"_ns);
    Preferences::SetUint("network.trr.mode", static_cast<uint32_t>(nsIDNSService::MODE_TRRONLY));
    mDns = do_GetService(NS_DNSSERVICE_CONTRACTID);
    mPps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
    mProxy = new CredentialsProxy(aLetTheNewAttemptThrough);
    if (!mDns || !mPps || !mProxy->Listen() || NS_FAILED(NS_NewNamedThread("AuthProxy", getter_AddRefs(mThread), mProxy))) {
      ADD_FAILURE() << "the lab could not start";
      return;
    }
    nsCOMPtr<nsIProxyInfo> info;
    EXPECT_EQ(mPps->NewProxyInfoWithAuth("http"_ns, "127.0.0.1"_ns, mProxy->Port(), ""_ns, ""_ns, ""_ns, ""_ns, 0, UINT32_MAX, nullptr,
                                         getter_AddRefs(info)),
              NS_OK);
    static uint32_t sLabs = 0;
    nsAutoCString server;
    server.AppendPrintf("doh%u.auth-test", ++sLabs);
    mFilter = new AuthFilter(info, server);
    EXPECT_EQ(mPps->RegisterChannelFilter(mFilter, 0), NS_OK);
    mDns->GetCurrentTrrURI(mOldUri);
    nsAutoCString uri;
    uri.AppendPrintf("https://%s/dns-query", server.get());
    EXPECT_EQ(mDns->SetDetectedTrrURI(uri), NS_OK);
    nsAutoCString current;
    EXPECT_EQ(mDns->GetCurrentTrrURI(current), NS_OK);
    if (!current.Equals(uri) || NS_FAILED(nsHostResolver::Create(getter_AddRefs(mResolver)))) {
      ADD_FAILURE() << "no resolver, or the DoH server was not set: " << current.get();
      return;
    }
    mReady = true;
  }

  ~AuthLab() {
    // The proxy first: a lookup that goes on ends when it finds nothing to connect to.
    if (mProxy) {
      mProxy->Stop();
    }
    if (mThread) {
      mThread->Shutdown();
    }
    // With the proxy gone the next attempt of a lookup that goes on finds nothing to connect to, and the lookup is over: waited for here,
    // while the filter and the server are still this lab's.
    SpinEventLoopUntil("TestStealthProxyAuthRetry::End"_ns, [&]() {
      for (const RefPtr<Answered>& answered : mAnswered) {
        if (answered->Count() == 0) {
          return false;
        }
      }
      return true;
    });
    if (mResolver) {
      mResolver->Shutdown();
    }
    if (mPps && mFilter) {
      mPps->UnregisterChannelFilter(mFilter);
    }
    if (mDns) {
      mDns->SetDetectedTrrURI(mOldUri);
    }
    if (mHadRoads) {
      Preferences::SetCString("network.trr.stealth.roads", mOldRoads);
    } else {
      Preferences::ClearUser("network.trr.stealth.roads");
    }
    if (mHadMode) {
      Preferences::SetUint("network.trr.mode", mOldMode);
    } else {
      Preferences::ClearUser("network.trr.mode");
    }
    if (mHadGet) {
      Preferences::SetBool("network.trr.useGET", mOldGet);
    } else {
      Preferences::ClearUser("network.trr.useGET");
    }
  }

  bool Ready() const { return mReady; }
  CredentialsProxy* Proxy() const { return mProxy; }

  uint32_t Attempts() const { return gAttempts; }
  uint32_t AAAAQuestions() const { return gAAAAQuestions; }

  // Looks aHost up (PR_AF_INET) in the context aUserContextId (0: the default one) and waits for the answer, or for the attempts to pass any
  // bound of one new attempt.
  RefPtr<Answered> Lookup(const nsACString& aHost, uint32_t aUserContextId = 0) {
    RefPtr<Answered> answered = new Answered();
    OriginAttributes attrs;
    attrs.mUserContextId = aUserContextId;
    const nsresult asked = mResolver->ResolveHost(aHost, ""_ns, -1, nsIDNSService::RESOLVE_TYPE_DEFAULT, attrs,
                                                  nsIDNSService::RESOLVE_BYPASS_CACHE, PR_AF_INET, answered);
    EXPECT_EQ(asked, NS_OK);
    if (NS_SUCCEEDED(asked)) {
      mAnswered.AppendElement(answered);
    }
    SpinEventLoopUntil("TestStealthProxyAuthRetry::Lookup"_ns,
                       [&]() { return answered->Count() > 0 || Attempts() >= kStopWaitingAtAttempts; });
    return answered;
  }

 private:
  nsAutoCString mOldRoads;
  bool mHadRoads = false;
  bool mHadMode = false;
  bool mHadGet = false;
  bool mOldGet = false;
  uint32_t mOldMode = 0;
  nsAutoCString mOldUri;
  nsCOMPtr<nsIDNSService> mDns;
  nsCOMPtr<nsIProtocolProxyService> mPps;
  RefPtr<AuthFilter> mFilter;
  RefPtr<CredentialsProxy> mProxy;
  nsCOMPtr<nsIThread> mThread;
  RefPtr<nsHostResolver> mResolver;
  nsTArray<RefPtr<Answered>> mAnswered;
  bool mReady = false;
};

// The event of ContextualIdentityService.remove (getIdentityObserverOutput and the notification after it), made in a privileged scope as
// the service makes it.
bool ContainerRemoved(uint32_t aUserContextId) {
  dom::AutoJSAPI jsapi;
  if (!jsapi.Init(xpc::PrivilegedJunkScope())) {
    ADD_FAILURE() << "no privileged scope";
    return false;
  }
  JSContext* cx = jsapi.cx();
  JS::Rooted<JSObject*> identity(cx, JS_NewPlainObject(cx));
  JS::Rooted<JSObject*> output(cx, JS_NewPlainObject(cx));
  if (!identity || !output) {
    ADD_FAILURE() << "no object";
    return false;
  }
  JS::Rooted<JS::Value> id(cx, JS::NumberValue(aUserContextId));
  JS::Rooted<JS::Value> inner(cx, JS::ObjectValue(*identity));
  if (!JS_SetProperty(cx, identity, "userContextId", id) || !JS_SetProperty(cx, output, "wrappedJSObject", inner)) {
    ADD_FAILURE() << "no property";
    return false;
  }
  nsCOMPtr<nsISupports> subject;
  if (NS_FAILED(nsContentUtils::XPConnect()->WrapJS(cx, output, NS_GET_IID(nsISupports), getter_AddRefs(subject)))) {
    ADD_FAILURE() << "the object cannot be wrapped";
    return false;
  }
  nsCOMPtr<nsIObserverService> service = services::GetObserverService();
  if (!service || NS_FAILED(service->NotifyObservers(subject, "contextual-identity-deleted", nullptr))) {
    ADD_FAILURE() << "the event cannot be emitted";
    return false;
  }
  return true;
}

// Where the lookups of the DoH service run now (TRRService::MainThreadOrTRRTarget, the target TRR::DefaultTarget gives).
nsCOMPtr<nsIEventTarget> LookupsRunOn() {
  TRRService* service = TRRService::Get();
  if (!service) {
    ADD_FAILURE() << "no TRR service";
    return nullptr;
  }
  return StealthTRRWarmAccess::LookupTarget(service);
}

}  // namespace

// The proxy refuses every CONNECT: the lookup is tried, tried once more, and is over with a failure.
TEST(StealthProxyAuthRetry, ALookupTheProxyKeepsRefusingIsTriedTwiceAndIsOver)
{
  AuthLab lab(false);
  ASSERT_TRUE(lab.Ready());
  RefPtr<Answered> answered = lab.Lookup("refused.auth-test.example"_ns);
  EXPECT_EQ(answered->Count(), 1u) << "the lookup went on: attempts " << lab.Attempts() << lab.Proxy()->Lines().get();
  EXPECT_TRUE(NS_FAILED(answered->Status())) << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.Attempts(), 2u) << "the first attempt and one new one, never a third" << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.AAAAQuestions(), 2u) << "one AAAA question for each attempt" << lab.Proxy()->Lines().get();
}

// The 407 of one lookup changes nothing for the lookups of the whole browser: they still run on the thread of the DoH service, not on the
// main thread this test runs on.
TEST(StealthProxyAuthRetry, ARefusedLookupLeavesTheLookupsOnTheirThread)
{
  AuthLab lab(false);
  ASSERT_TRUE(lab.Ready());
  RefPtr<Answered> answered = lab.Lookup("refused-thread.auth-test.example"_ns);
  EXPECT_EQ(answered->Count(), 1u) << "attempts " << lab.Attempts() << lab.Proxy()->Lines().get();
  nsCOMPtr<nsIEventTarget> target = LookupsRunOn();
  ASSERT_TRUE(target);
  bool onTheMainThread = true;
  EXPECT_EQ(target->IsOnCurrentThread(&onTheMainThread), NS_OK);
  EXPECT_FALSE(onTheMainThread) << "the lookups of every context moved to the main thread" << lab.Proxy()->Lines().get();
}

// A removed container has no lookup to try again: its first attempt is the only one, also after a 407.
TEST(StealthProxyAuthRetry, ALookupOfARemovedContainerIsNotTriedAgain)
{
  constexpr uint32_t kRemoved = 40701;
  AuthLab lab(false);
  ASSERT_TRUE(lab.Ready());
  ASSERT_TRUE(ContainerRemoved(kRemoved));
  RefPtr<Answered> answered = lab.Lookup("refused-removed.auth-test.example"_ns, kRemoved);
  EXPECT_EQ(answered->Count(), 1u) << "attempts " << lab.Attempts() << lab.Proxy()->Lines().get();
  EXPECT_TRUE(NS_FAILED(answered->Status())) << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.Attempts(), 1u) << "no new attempt for a removed container" << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.AAAAQuestions(), 1u) << "the one AAAA question of that attempt" << lab.Proxy()->Lines().get();
}

// The control: the proxy refuses the first attempt, the new attempt is let through, and the browser starts the TLS handshake with the DoH server in the
// tunnel. No DoH server answers in a gtest, so the lookup then fails; what matters is that the new attempt reached the server.
TEST(StealthProxyAuthRetry, ALookupRefusedOnceReachesTheDoHServerOnTheNewAttempt)
{
  AuthLab lab(true);
  ASSERT_TRUE(lab.Ready());
  RefPtr<Answered> answered = lab.Lookup("refused-once.auth-test.example"_ns);
  EXPECT_EQ(answered->Count(), 1u) << "attempts " << lab.Attempts() << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.Attempts(), 2u) << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.AAAAQuestions(), 2u) << lab.Proxy()->Lines().get();
  EXPECT_EQ(lab.Proxy()->FirstByteInTheTunnel(), 0x16) << "the handshake of the new attempt" << lab.Proxy()->Lines().get();
}


// What a 407 does: nothing for another error or for a lookup that is not the session's (a TRR server of its own, another mode), one new
// attempt for the first failure, the end after it, for a removed container and for a lookup that did not fail.
TEST(StealthProxyAuthRetry, OnlyALookupOfTheSessionThatHadItsNewAttemptGivesUp)
{
  constexpr uint32_t kRemoved = 40702;
  // The DNS service starts the observer of the removed containers.
  nsCOMPtr<nsIDNSService> dns = do_GetService(NS_DNSSERVICE_CONTRACTID);
  ASSERT_TRUE(dns);
  ASSERT_TRUE(ContainerRemoved(kRemoved));
  nsAutoCString old;
  const bool had = NS_SUCCEEDED(Preferences::GetCString("network.trr.stealth.roads", old));
  ASSERT_EQ(Preferences::SetCString("network.trr.stealth.roads", "*=http,name,v4"_ns), NS_OK);
  const auto again = [](nsIRequest::TRRMode aMode, const char* aServer, const char* aSuffix, int32_t aAttempts, nsresult aFirst,
                        nsresult aChannel) {
    return StealthSessionRetriesAfterProxyAuth(aMode, nsDependentCString(aServer), nsDependentCString(aSuffix), aAttempts, aFirst, aChannel);
  };
  const nsIRequest::TRRMode only = nsIRequest::TRR_ONLY_MODE;
  const nsresult failed = NS_ERROR_UNKNOWN_HOST;
  for (nsresult error : {NS_ERROR_PROXY_AUTHENTICATION_FAILED, NS_ERROR_PROXY_UNAUTHORIZED}) {
    EXPECT_EQ(again(only, "", "", 1, failed, error), Some(true)) << "the one new attempt";
    EXPECT_EQ(again(only, "", "", 2, failed, error), Some(false));
    EXPECT_EQ(again(only, "", "", 3, failed, error), Some(false));
    EXPECT_EQ(again(only, "", "^userContextId=40702", 1, failed, error), Some(false)) << "a removed container";
    EXPECT_EQ(again(only, "", "", 1, NS_OK, error), Some(false)) << "the lookup did not fail";
    EXPECT_EQ(again(only, "https://other.example/dns-query", "", 2, failed, error), Nothing()) << "a TRR server of its own";
    EXPECT_EQ(again(nsIRequest::TRR_FIRST_MODE, "", "", 2, failed, error), Nothing()) << "not the session's mode";
  }
  EXPECT_EQ(again(only, "", "", 2, failed, NS_ERROR_PROXY_CONNECTION_REFUSED), Nothing()) << "not an authentication error";
  if (had) {
    Preferences::SetCString("network.trr.stealth.roads", old);
  } else {
    Preferences::ClearUser("network.trr.stealth.roads");
  }
}

