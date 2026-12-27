/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp)
//
// The road of the UDP of a PeerConnection is known when the PeerConnection is born (netwerk/socket/StealthPcUdpRoad.h). A lookup that is
// asked when the PeerConnection is configured is still Resolving when the ICE gather starts, and the guard of the host addresses
// (nr_stealth_exit_addrs_guard) then cannot say which exit the PeerConnection leaves by: it leaves the IPv6 host address out. Here: Juggler
// declares the road (the nsIProxyInfo its filter gives a channel of that road, StealthPcUdpRoadDeclare); the PeerConnection made after it
// has the kind AT ONCE, with no turn of the event loop, equal to what the old lookup gave for the same nsIProxyInfo (PcUdpProxy::KindFor);
// and a road
// that was not declared is asked as it always was, with the gather waiting for the event that the kind is known (StealthIceGatherWait.h).
//
// Each case is red without the correction. The call that declares (StealthPcUdpRoadDeclare) does not exist in the old code, so none of them
// builds there; with the table but without the line of StealthPcUdpProxyLookup that reads it, the line that fails is the EXPECT_NE(Resolving)
// of ExpectKnownAtOnce (every case that declares), and with the lookup but without the wait, AGatherThatStartsBeforeTheKindIsKnown...
// fails at its first EXPECT_TRUE (the gather was not put off, so it would start with the kind Resolving).

#include "gtest/gtest.h"

#include <memory>

#include "StealthIceGatherWait.h"
#include "StealthPcUdpProxy.h"
#include "StealthPcUdpRoad.h"
#include "StealthTestProxyKit.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/dom/ipc/IdType.h"
#include "mozilla/ipc/BackgroundUtils.h"
#include "mozilla/net/NeckoChannelParams.h"
#include "mozilla/net/WebrtcProxyConfig.h"
#include "nr_socket_proxy_config.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsILoadInfo.h"
#include "nsIProtocolProxyService.h"
#include "nsIPrincipal.h"
#include "nsIProxyInfo.h"
#include "nsIURI.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla {
namespace {

using net::PcUdpProxy;

// The nsIProxyInfo Firefox itself makes for a proxy: what the filter of Juggler hands a channel (SessionRoute.js, buildProxyInfo).
nsCOMPtr<nsIProxyInfo> InfoOf(const char* aType, uint32_t aFlags, const char* aUser = "", const char* aPass = "") {
  nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  nsCOMPtr<nsIProxyInfo> info;
  if (ps) {
    EXPECT_EQ(NS_OK, ps->NewProxyInfoWithAuth(nsDependentCString(aType), "192.0.2.7"_ns, 1080, nsDependentCString(aUser),
                                              nsDependentCString(aPass), ""_ns, ""_ns, aFlags, UINT32_MAX, nullptr,
                                              getter_AddRefs(info)));
  }
  return info;
}

// The load info of a document of the browser context aUserContextId, as the PeerConnection of that document gives its config. The default
// context (0) is a document of the system principal, the one a lookup of the kit of these tests is proven with (StealthTestProxyKit.cpp):
// the tests that let a lookup run use it; the others never reach a lookup, so their documents are pages of their contexts.
net::LoadInfoArgs ArgsOfTheDocument(uint32_t aUserContextId) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_EQ(NS_OK, NS_NewURI(getter_AddRefs(uri), "https://example.net/"_ns));
  OriginAttributes attrs;
  attrs.mUserContextId = aUserContextId;
  RefPtr<BasePrincipal> page = BasePrincipal::CreateContentPrincipal(uri, attrs);
  nsCOMPtr<nsIPrincipal> principal = aUserContextId == 0 ? nsCOMPtr<nsIPrincipal>(nsContentUtils::GetSystemPrincipal())
                                                         : nsCOMPtr<nsIPrincipal>(page.get());
  nsCOMPtr<nsIChannel> channel;
  EXPECT_EQ(NS_OK, NS_NewChannel(getter_AddRefs(channel), uri, principal,
                                 nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL, nsIContentPolicy::TYPE_OTHER));
  net::LoadInfoArgs args;
  nsCOMPtr<nsILoadInfo> loadInfo = channel->LoadInfo();
  EXPECT_EQ(NS_OK, ipc::LoadInfoToLoadInfoArgs(loadInfo, &args));
  return args;
}

net::WebrtcProxyConfig ConfigOfContext(uint32_t aUserContextId) {
  return net::WebrtcProxyConfig(dom::TabId(), ArgsOfTheDocument(aUserContextId), false);
}

// The proxy of a PeerConnection of the browser context aUserContextId, as NrSocketProxyConfig makes it when the PeerConnection is configured.
RefPtr<PcUdpProxy> ProxyOfAPeerConnection(uint32_t aUserContextId) {
  RefPtr<PcUdpProxy> proxy;
  net::StealthPcUdpProxyLookup(proxy, ConfigOfContext(aUserContextId));
  return proxy;
}

// Declares one road and waits for the answer of the declaration (the kept road), which is the answer the command of Juggler waits for. The
// PeerConnections of this process make their own sockets: the road is kept here. aHasOwn false is a context with no proxy of its own. The
// loop is spun for the declaration only, before any PeerConnection of a test exists.
void Declare(bool aForContext, uint32_t aUserContextId, bool aHasOwn, nsIProxyInfo* aInfo) {
  bool done = false;
  bool kept = false;
  net::StealthPcUdpRoadDeclare(aForContext, aUserContextId, aHasOwn, aInfo, 10000)
      ->Then(
          GetCurrentSerialEventTarget(), __func__,
          [&](bool aKept) {
            done = true;
            kept = aKept;
          },
          [&](nsresult) { done = true; });
  ASSERT_TRUE(SpinEventLoopUntil("StealthPcUdpRoadDeclared"_ns, [&] { return done; }));
  EXPECT_TRUE(kept) << "the process that makes the sockets did not keep the road";
}

// A road that no record applies to (no nsIProxyInfo) while the proxy type of the session is not the engine's own: the system's settings, a
// PAC, a manual list or WPAD may give a proxy that is no record of Juggler's, so nothing is declared. The type is the engine's own again
// when this returns, so that the lookups of the test (they run when the loop is spun) read nothing of the host.
void DeclareNoRecordUnderAnotherProxyType(bool aForContext, uint32_t aUserContextId) {
  const int32_t old = Preferences::GetInt("network.proxy.type", 0);
  for (int32_t type : {1, 2, 4, 5}) {
    ASSERT_EQ(NS_OK, Preferences::SetInt("network.proxy.type", type));
    Declare(aForContext, aUserContextId, true, nullptr);
  }
  ASSERT_EQ(NS_OK, Preferences::SetInt("network.proxy.type", old));
}

// The kind the old lookup gave for the same nsIProxyInfo, and what it said about the proxy.
PcUdpProxy::Kind OldKindOf(nsIProxyInfo* aInfo, PcUdpProxy::Socks5Info* aSocks = nullptr) {
  return PcUdpProxy::KindFor(NS_OK, aInfo, aSocks);
}

// The PeerConnection of aUserContextId has, with no turn of the event loop, the kind the old lookup gave (and the proxy it named).
void ExpectKnownAtOnce(uint32_t aUserContextId, nsIProxyInfo* aInfo) {
  PcUdpProxy::Socks5Info want;
  const PcUdpProxy::Kind wantKind = OldKindOf(aInfo, &want);
  RefPtr<PcUdpProxy> proxy = ProxyOfAPeerConnection(aUserContextId);
  ASSERT_TRUE(proxy);
  PcUdpProxy::Socks5Info got;
  const PcUdpProxy::Kind kind = proxy->GetKind(&got);
  EXPECT_NE(PcUdpProxy::Kind::Resolving, kind) << "the PeerConnection of context " << aUserContextId << " is born with its kind unknown";
  EXPECT_EQ(wantKind, kind) << "context " << aUserContextId;
  EXPECT_EQ(want.mHost, got.mHost);
  EXPECT_EQ(want.mPort, got.mPort);
  EXPECT_EQ(want.mUser, got.mUser);
  EXPECT_EQ(want.mPass, got.mPass);
}

// No proxy filter and network.proxy.type 0 (the lookup of a PeerConnection answers "no proxy"), the sockets made in this process, and no
// road kept from another test; the lookups the tests start are drained before the scope ends.
class Scope {
 public:
  Scope() : mProxy(stealthtest::ProxyOfTheSession::None) {
    mHadSocketProcess = Preferences::HasUserValue("media.peerconnection.mtransport_process");
    mSocketProcess = Preferences::GetBool("media.peerconnection.mtransport_process", false);
    Preferences::SetBool("media.peerconnection.mtransport_process", false);
    net::StealthPcUdpRoadForgetAllForTests();
  }
  ~Scope() {
    net::StealthPcUdpRoadForgetAllForTests();
    NS_ProcessPendingEvents(NS_GetCurrentThread());
    if (mHadSocketProcess) {
      Preferences::SetBool("media.peerconnection.mtransport_process", mSocketProcess);
    } else {
      Preferences::ClearUser("media.peerconnection.mtransport_process");
    }
  }

 private:
  stealthtest::SessionProxyScope mProxy;
  bool mHadSocketProcess = false;
  bool mSocketProcess = false;
};

// An ICE context as far as the gather wait asks of it: its config, its thread, and the gather.
class FakeIceCtx {
 public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(FakeIceCtx)
  explicit FakeIceCtx(uint32_t aUserContextId)
      : mConfig(std::make_shared<NrSocketProxyConfig>(ConfigOfContext(aUserContextId))) {}
  const std::shared_ptr<NrSocketProxyConfig>& GetProxyConfig() { return mConfig; }
  nsCOMPtr<nsIEventTarget> thread() { return GetCurrentSerialEventTarget(); }
  nsresult StartGathering(bool aDefaultRouteOnly, bool aObfuscate) {
    mGathers++;
    mLastDefaultRouteOnly = aDefaultRouteOnly;
    mLastObfuscate = aObfuscate;
    mKindAtTheGather = mConfig->UdpProxy()->GetKind();
    return NS_OK;
  }
  std::shared_ptr<NrSocketProxyConfig> mConfig;
  int mGathers = 0;
  bool mLastDefaultRouteOnly = false;
  bool mLastObfuscate = false;
  PcUdpProxy::Kind mKindAtTheGather = PcUdpProxy::Kind::Resolving;

 private:
  ~FakeIceCtx() = default;
};

// Spins the loop until the kind of aProxy is known (bounded: a lookup that never answers fails the test, it does not hang the job).
bool SpinUntilKnown(PcUdpProxy* aProxy) {
  (void)NS_DelayedDispatchToCurrentThread(NS_NewRunnableFunction("StealthPcUdpRoadDeclaredDeadline", [] {}), 10000);
  const TimeStamp deadline = TimeStamp::Now() + TimeDuration::FromSeconds(10);
  return SpinEventLoopUntil("StealthPcUdpRoadDeclaredKnown"_ns, [&] {
           return aProxy->GetKind() != PcUdpProxy::Kind::Resolving || TimeStamp::Now() > deadline;
         }) &&
         aProxy->GetKind() != PcUdpProxy::Kind::Resolving;
}

}  // namespace

TEST(StealthPcUdpRoadDeclared, NoProxyIsDirectAtOnce)
{
  Scope scope;
  Declare(false, 0, true, nullptr);
  ExpectKnownAtOnce(0, nullptr);
  EXPECT_EQ(PcUdpProxy::Kind::Direct, ProxyOfAPeerConnection(0)->GetKind());
}

TEST(StealthPcUdpRoadDeclared, ASocks5ProxyMeasuredCoherentIsSocks5WithItsEndpointAndCredentialsAtOnce)
{
  Scope scope;
  nsCOMPtr<nsIProxyInfo> info = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP, "alice", "s3cret");
  ASSERT_TRUE(info);
  Declare(false, 0, true, info);
  ExpectKnownAtOnce(0, info);
  PcUdpProxy::Socks5Info got;
  EXPECT_EQ(PcUdpProxy::Kind::Socks5, ProxyOfAPeerConnection(0)->GetKind(&got));
  EXPECT_EQ("192.0.2.7"_ns, got.mHost);
  EXPECT_EQ(1080, got.mPort);
  EXPECT_EQ("alice"_ns, got.mUser);
  EXPECT_EQ("s3cret"_ns, got.mPass);
}

TEST(StealthPcUdpRoadDeclared, ASocks5ProxyWithoutTheCoherentFlagIsBlockedAtOnce)
{
  Scope scope;
  nsCOMPtr<nsIProxyInfo> info = InfoOf("socks", 0, "alice", "s3cret");
  ASSERT_TRUE(info);
  Declare(false, 0, true, info);
  ExpectKnownAtOnce(0, info);
  EXPECT_EQ(PcUdpProxy::Kind::Blocked, ProxyOfAPeerConnection(0)->GetKind());
}

TEST(StealthPcUdpRoadDeclared, AnHttpProxyAndAnHttpsProxyAreBlockedAtOnce)
{
  Scope scope;
  for (const char* type : {"http", "https"}) {
    nsCOMPtr<nsIProxyInfo> info = InfoOf(type, nsIProxyInfo::CARRIES_COHERENT_UDP);
    ASSERT_TRUE(info) << type;
    Declare(false, 0, true, info);
    ExpectKnownAtOnce(0, info);
    EXPECT_EQ(PcUdpProxy::Kind::Blocked, ProxyOfAPeerConnection(0)->GetKind()) << type << " carries no UDP, the flag or not";
  }
}

TEST(StealthPcUdpRoadDeclared, TheDefaultContextAndAContextWithNoProxyOfItsOwnTakeTheRoadOfTheLaunch)
{
  Scope scope;
  nsCOMPtr<nsIProxyInfo> launch = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP, "launch", "pw");
  ASSERT_TRUE(launch);
  Declare(false, 0, true, launch);
  ExpectKnownAtOnce(0, launch);
  ExpectKnownAtOnce(41, launch);
  // A context that took a proxy of its own and gave it back (the road of the launch again): its entry is gone.
  nsCOMPtr<nsIProxyInfo> own = InfoOf("http", 0);
  Declare(true, 41, true, own);
  ExpectKnownAtOnce(41, own);
  Declare(true, 41, false, nullptr);
  ExpectKnownAtOnce(41, launch);
}

TEST(StealthPcUdpRoadDeclared, AContextWithAProxyOfItsOwnHasItAndAnotherTakesTheLaunch)
{
  Scope scope;
  nsCOMPtr<nsIProxyInfo> launch = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP, "launch", "pw");
  nsCOMPtr<nsIProxyInfo> own = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP, "context", "other");
  ASSERT_TRUE(launch && own);
  Declare(false, 0, true, launch);
  Declare(true, 7, true, own);
  ExpectKnownAtOnce(7, own);
  ExpectKnownAtOnce(8, launch);
  ExpectKnownAtOnce(0, launch);
  PcUdpProxy::Socks5Info mine;
  PcUdpProxy::Socks5Info theirs;
  ProxyOfAPeerConnection(7)->GetKind(&mine);
  ProxyOfAPeerConnection(8)->GetKind(&theirs);
  EXPECT_EQ("context"_ns, mine.mUser) << "the context took the credentials of the launch";
  EXPECT_EQ("launch"_ns, theirs.mUser) << "the context with no proxy of its own took another context's";
}

TEST(StealthPcUdpRoadDeclared, AContextThatHasNoProxyOfItsOwnAndALaunchWithNoneIsDirect)
{
  Scope scope;
  Declare(false, 0, true, nullptr);
  nsCOMPtr<nsIProxyInfo> own = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP);
  Declare(true, 3, true, own);
  ExpectKnownAtOnce(3, own);
  ExpectKnownAtOnce(4, nullptr);
}

TEST(StealthPcUdpRoadDeclared, ARoadThatIsNotDeclaredIsAskedAsBeforeAndStaysResolvingUntilTheLookupAnswers)
{
  Scope scope;
  // The control: nothing declared (a proxy that does not come as a record), so nothing is known when the PeerConnection is born.
  RefPtr<PcUdpProxy> proxy = ProxyOfAPeerConnection(0);
  ASSERT_TRUE(proxy);
  EXPECT_EQ(PcUdpProxy::Kind::Resolving, proxy->GetKind()) << "a kind that nobody declared is known before any lookup answered";
  ASSERT_TRUE(SpinUntilKnown(proxy)) << "the lookup of a road that was not declared never answered";
  EXPECT_EQ(PcUdpProxy::Kind::Direct, proxy->GetKind()) << "no filter and proxy type 0: no proxy";
}

TEST(StealthPcUdpRoadDeclared, AContextWhoseProxyIsNotARecordDoesNotTakeTheRoadOfTheLaunch)
{
  Scope scope;
  nsCOMPtr<nsIProxyInfo> launch = InfoOf("socks", nsIProxyInfo::CARRIES_COHERENT_UDP);
  Declare(false, 0, true, launch);
  // A context with a proxy of its own that does not come as a record: Lookup. Its entry answers nothing, and the launch's is not its (the
  // default context, whose documents the lookup is proven with, stands for it).
  DeclareNoRecordUnderAnotherProxyType(true, 0);
  RefPtr<PcUdpProxy> proxy = ProxyOfAPeerConnection(0);
  ASSERT_TRUE(proxy);
  EXPECT_EQ(PcUdpProxy::Kind::Resolving, proxy->GetKind()) << "the context took the road of the launch";
  ASSERT_TRUE(SpinUntilKnown(proxy));
  ExpectKnownAtOnce(5, launch);  // a context with no entry still takes the launch
  // The launch itself is Lookup: nothing is declared for it, and a context that has no entry takes the lookup.
  Declare(true, 0, false, nullptr);
  DeclareNoRecordUnderAnotherProxyType(false, 0);
  RefPtr<PcUdpProxy> again = ProxyOfAPeerConnection(0);
  ASSERT_TRUE(again);
  EXPECT_EQ(PcUdpProxy::Kind::Resolving, again->GetKind()) << "a launch whose proxy is not a record kept the road it had";
  ASSERT_TRUE(SpinUntilKnown(again));
}

TEST(StealthPcUdpRoadDeclared, NoRecordIsNoProxyOnlyWhileTheProxyTypeIsTheEnginesOwn)
{
  Scope scope;
  // network.proxy.type is 0 (Scope): no record is no proxy, and it is known at once.
  Declare(false, 0, true, nullptr);
  ExpectKnownAtOnce(0, nullptr);
  // Any other type: a proxy that is no record may apply, so the declaration is the lookup (the table keeps nothing of the launch).
  DeclareNoRecordUnderAnotherProxyType(false, 0);
  RefPtr<PcUdpProxy> proxy = ProxyOfAPeerConnection(0);
  ASSERT_TRUE(proxy);
  EXPECT_EQ(PcUdpProxy::Kind::Resolving, proxy->GetKind()) << "no record under another proxy type was declared as no proxy";
  ASSERT_TRUE(SpinUntilKnown(proxy));
}

TEST(StealthPcUdpRoadDeclared, AGatherThatStartsBeforeTheKindIsKnownWaitsForTheEventAndStartsOnceAfterIt)
{
  Scope scope;
  // Nothing declared: the kind is Resolving when the gather is asked.
  RefPtr<FakeIceCtx> ctx = new FakeIceCtx(0);
  ASSERT_EQ(PcUdpProxy::Kind::Resolving, ctx->mConfig->UdpProxy()->GetKind());
  EXPECT_TRUE(StealthIceGatherWaitsForProxy(ctx.get(), true, false)) << "the gather was not put off while the kind was Resolving";
  EXPECT_EQ(0, ctx->mGathers) << "the gather started with the kind Resolving";
  ASSERT_TRUE(SpinEventLoopUntil("StealthPcUdpRoadDeclaredGather"_ns, [&] { return ctx->mGathers > 0; }));
  NS_ProcessPendingEvents(NS_GetCurrentThread());
  EXPECT_EQ(1, ctx->mGathers) << "the gather started more than once";
  EXPECT_NE(PcUdpProxy::Kind::Resolving, ctx->mKindAtTheGather) << "the gather started before the kind was known";
  EXPECT_TRUE(ctx->mLastDefaultRouteOnly);
  EXPECT_FALSE(ctx->mLastObfuscate);
}

TEST(StealthPcUdpRoadDeclared, AGatherOfAPeerConnectionWhoseKindIsKnownIsNotPutOff)
{
  Scope scope;
  Declare(false, 0, true, nullptr);
  RefPtr<FakeIceCtx> ctx = new FakeIceCtx(0);
  EXPECT_FALSE(StealthIceGatherWaitsForProxy(ctx.get(), false, false)) << "a gather of a PeerConnection that knows its road was put off";
  EXPECT_EQ(0, ctx->mGathers) << "the guard gathers by itself: the body of Mozilla's function does";
}

TEST(StealthPcUdpRoadDeclared, AContextDestroyedWhileItWaitedDoesNotGather)
{
  Scope scope;
  RefPtr<FakeIceCtx> ctx = new FakeIceCtx(0);
  RefPtr<PcUdpProxy> proxy = ctx->mConfig->UdpProxy();
  ASSERT_EQ(PcUdpProxy::Kind::Resolving, proxy->GetKind());
  EXPECT_TRUE(StealthIceGatherWaitsForProxy(ctx.get(), false, false));
  ctx->mConfig = nullptr;  // NrIceCtx::Destroy
  ASSERT_TRUE(SpinUntilKnown(proxy));
  NS_ProcessPendingEvents(NS_GetCurrentThread());
  EXPECT_EQ(0, ctx->mGathers) << "a destroyed ICE context gathered";
}

}  // namespace mozilla
