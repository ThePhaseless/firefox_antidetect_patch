/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp)
//
// The config of a PeerConnection always exists. PeerConnectionImpl::GetProxyConfig returns nullptr for a window that was torn down (a
// removed iframe, a closed popup: no BrowserChild, and no ClientInfo so LoadInfo::Create refuses the document); with no config every
// socket of the PeerConnection is plain. StealthProxyConfigOf gives such a PeerConnection the config of the principal of its window:
// its user context (so the proxy of its context), no tab id, a load info with no node. With no principal at all the config forces the
// proxy (no UDP socket, TCP only through a proxy). A config upstream made is returned as it is, and upstream's opt-out stays.
// Red on the old code: the functions do not exist, and the call site used GetProxyConfig() alone.
//
// Not covered here, needs a window and a browser: the whole PeerConnection of a detached iframe, described as a test of the wrapper's
// fake web (a PeerConnection of a removed iframe and of a closed popup sends nothing but through the proxy of its context).

#include "gtest/gtest.h"

#include <memory>

#include "StealthIceResolverContext.h"
#include "StealthTestProxyKit.h"
#include "WebrtcTCPSocket.h"
#include "WebrtcTCPSocketCallback.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/net/WebrtcProxyConfig.h"
#include "nr_socket_proxy_config.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsIChannel.h"
#include "nsILoadInfo.h"
#include "nsIPrincipal.h"
#include "nsIProtocolProxyFilter.h"
#include "nsIProtocolProxyService.h"
#include "nsIURI.h"
#include "nsNetCID.h"
#include "nsNetUtil.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace mozilla {
namespace {

// A principal of a page of the user context aContext: what the window of a torn-down iframe still has.
nsCOMPtr<nsIPrincipal> PagePrincipalOfContext(uint32_t aContext) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_EQ(NS_OK, NS_NewURI(getter_AddRefs(uri), "https://page.example.test/"_ns));
  OriginAttributes attrs;
  attrs.mUserContextId = aContext;
  RefPtr<BasePrincipal> principal = BasePrincipal::CreateContentPrincipal(uri.get(), attrs);
  return nsCOMPtr<nsIPrincipal>(principal.get());
}

const net::WebrtcProxyConfig& Of(const std::unique_ptr<NrSocketProxyConfig>& aConfig) { return aConfig->GetConfig(); }

// The lookups the configs start (they run in this process) answer "no proxy" for the length of the test and are drained before it ends.
class Scope {
 public:
  Scope() : mProxy(stealthtest::ProxyOfTheSession::None) {}
  ~Scope() { NS_ProcessPendingEvents(NS_GetCurrentThread()); }

 private:
  stealthtest::SessionProxyScope mProxy;
};

// The user context of each proxy lookup of the host of the TCP socket; every lookup is answered "no proxy".
class ContextsOfTheTcpLookup final : public nsIProtocolProxyChannelFilter {
 public:
  NS_DECL_ISUPPORTS
  NS_IMETHOD ApplyFilter(nsIChannel* aChannel, nsIProxyInfo* aProxyInfo,
                         nsIProxyProtocolFilterResult* aCallback) override {
    nsCOMPtr<nsIURI> uri;
    nsAutoCString host;
    if (NS_SUCCEEDED(aChannel->GetURI(getter_AddRefs(uri))) && uri && NS_SUCCEEDED(uri->GetHost(host)) &&
        host.EqualsLiteral("tcp-lookup.example.test")) {
      nsCOMPtr<nsILoadInfo> loadInfo = aChannel->LoadInfo();
      mContexts.AppendElement(loadInfo->GetOriginAttributes().mUserContextId);
    }
    return aCallback->OnProxyFilterResult(aProxyInfo);
  }
  nsTArray<uint32_t> mContexts;

 private:
  ~ContextsOfTheTcpLookup() = default;
};
NS_IMPL_ISUPPORTS(ContextsOfTheTcpLookup, nsIProtocolProxyChannelFilter)

class ClosedTcpSocket final : public net::WebrtcTCPSocketCallback {
 public:
  NS_INLINE_DECL_REFCOUNTING(ClosedTcpSocket, override)
  void OnClose(nsresult aReason) override { mClosed = true; }
  void OnConnected(const nsACString& aProxyType) override {}
  void OnRead(nsTArray<uint8_t>&& aReadData) override {}
  bool mClosed = false;

 private:
  ~ClosedTcpSocket() override = default;
};

// The user contexts the proxy filters see when the TCP socket of a PeerConnection of the context aContext looks its proxy up. The
// config forces the proxy and the filter gives none, so the socket closes itself and nothing is sent.
nsTArray<uint32_t> ContextsSeenByTheTcpLookup(uint32_t aContext) {
  std::unique_ptr<NrSocketProxyConfig> config =
      StealthProxyConfigOfPrincipal(PagePrincipalOfContext(aContext).get(), 0, true);
  nsCOMPtr<nsIProtocolProxyService> ps = do_GetService(NS_PROTOCOLPROXYSERVICE_CONTRACTID);
  RefPtr<ContextsOfTheTcpLookup> filter = new ContextsOfTheTcpLookup();
  if (!config || !ps || NS_FAILED(ps->RegisterChannelFilter(filter, 0))) {
    ADD_FAILURE() << "no config or no proxy service";
    return {};
  }
  RefPtr<ClosedTcpSocket> callbacks = new ClosedTcpSocket();
  RefPtr<net::WebrtcTCPSocket> socket = new net::WebrtcTCPSocket(callbacks);
  const int port = 443;
  const int localPort = 0;
  EXPECT_EQ(NS_OK, socket->Open("tcp-lookup.example.test"_ns, port, "0.0.0.0"_ns, localPort, false,
                                Some(config->GetConfig())));
  const TimeStamp deadline = TimeStamp::Now() + TimeDuration::FromSeconds(10);
  (void)NS_DelayedDispatchToCurrentThread(NS_NewRunnableFunction("StealthTcpLookupDeadline", [] {}), 10000);
  SpinEventLoopUntil("StealthTcpLookup"_ns, [&] { return callbacks->mClosed || TimeStamp::Now() > deadline; });
  EXPECT_TRUE(callbacks->mClosed) << "a forced proxy that is not there left the socket open";
  (void)ps->UnregisterChannelFilter(filter);
  return std::move(filter->mContexts);
}

}  // namespace

TEST(StealthPcProxyConfig, AConfigUpstreamMadeIsReturnedAsItIs)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> upstream =
      StealthProxyConfigOfPrincipal(nsContentUtils::GetSystemPrincipal(), 5, false);
  ASSERT_NE(nullptr, upstream.get());
  NrSocketProxyConfig* raw = upstream.get();
  std::unique_ptr<NrSocketProxyConfig> given = StealthProxyConfigOf(nullptr, false, std::move(upstream));
  EXPECT_EQ(raw, given.get()) << "a live window got another config than upstream's";
  EXPECT_EQ(5u, static_cast<uint64_t>(Of(given).tabId()));
}

TEST(StealthPcProxyConfig, AWindowWithoutAConfigGetsTheConfigOfItsPrincipalAndItsContext)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> config = StealthProxyConfigOfPrincipal(PagePrincipalOfContext(6).get(), 0, false);
  ASSERT_NE(nullptr, config.get()) << "a torn-down window is left with no config: every socket of its PeerConnection is plain";
  EXPECT_EQ(6u, Of(config).loadInfoArgs().originAttributes().mUserContextId) << "the proxy of the context is not the page's";
  EXPECT_EQ(0u, static_cast<uint64_t>(Of(config).tabId()));
  EXPECT_FALSE(Of(config).forceProxy());
  EXPECT_FALSE(config->GetForceProxy());
}

TEST(StealthPcProxyConfig, TheTabIdIsKeptWhenThereIsOne)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> config = StealthProxyConfigOfPrincipal(PagePrincipalOfContext(0).get(), 9, false);
  ASSERT_NE(nullptr, config.get());
  EXPECT_EQ(9u, static_cast<uint64_t>(Of(config).tabId()));
  EXPECT_EQ(0u, Of(config).loadInfoArgs().originAttributes().mUserContextId);
}

TEST(StealthPcProxyConfig, AForcedProxyStaysForced)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> config = StealthProxyConfigOfPrincipal(PagePrincipalOfContext(6).get(), 0, true);
  ASSERT_NE(nullptr, config.get());
  EXPECT_TRUE(config->GetForceProxy());
}

TEST(StealthPcProxyConfig, NoPrincipalAtAllForcesTheProxy)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> config = StealthProxyConfigOfPrincipal(nullptr, 0, false);
  ASSERT_NE(nullptr, config.get()) << "no principal left the PeerConnection with no config";
  EXPECT_TRUE(config->GetForceProxy()) << "no principal: UDP must not be made and TCP only through a proxy";
}

TEST(StealthPcProxyConfig, NoWindowAndNoUpstreamConfigIsAForcedOne)
{
  Scope scope;
  std::unique_ptr<NrSocketProxyConfig> config = StealthProxyConfigOf(nullptr, false, nullptr);
  ASSERT_NE(nullptr, config.get());
  EXPECT_TRUE(config->GetForceProxy());
}

TEST(StealthPcProxyConfig, UpstreamsOptOutStaysWhereItAppliesAndOnlyThere)
{
  Scope scope;
  const bool hadValue = Preferences::HasUserValue("media.peerconnection.disable_http_proxy");
  const bool old = Preferences::GetBool("media.peerconnection.disable_http_proxy", false);
  ASSERT_EQ(NS_OK, Preferences::SetBool("media.peerconnection.disable_http_proxy", true));
  EXPECT_EQ(nullptr, StealthProxyConfigOf(nullptr, false, nullptr).get()) << "the pref of upstream no longer disables the proxy config";
  EXPECT_NE(nullptr, StealthProxyConfigOf(nullptr, true, nullptr).get()) << "a forced proxy ignores the opt-out, as upstream";
  if (hadValue) {
    Preferences::SetBool("media.peerconnection.disable_http_proxy", old);
  } else {
    Preferences::ClearUser("media.peerconnection.disable_http_proxy");
  }
}

// WebrtcTCPSocket::DoProxyConfigLookup asks the proxy about the channel of the load info of the PeerConnection, not about
// the channel of the system principal that upstream makes. Red without the hook: the filters see the context 0.
TEST(StealthTcpProxyRoad, TheProxyLookupOfTheSocketIsTheOneOfItsContext)
{
  Scope scope;
  const nsTArray<uint32_t> seen = ContextsSeenByTheTcpLookup(7);
  ASSERT_EQ(1u, seen.Length()) << "the socket looked its proxy up another number of times";
  EXPECT_EQ(7u, seen[0]);
}

// The control: the same socket in the default context is seen in the default context.
TEST(StealthTcpProxyRoad, TheControlASocketOfTheDefaultContextIsLookedUpThere)
{
  Scope scope;
  const nsTArray<uint32_t> seen = ContextsSeenByTheTcpLookup(0);
  ASSERT_EQ(1u, seen.Length());
  EXPECT_EQ(0u, seen[0]);
}

}  // namespace mozilla
