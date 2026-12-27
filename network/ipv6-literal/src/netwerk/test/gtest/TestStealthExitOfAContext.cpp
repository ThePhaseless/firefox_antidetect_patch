/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Regression: a context that has a proxy of its own took the IPv6 fact of the launch. The connect of a socket transport is refused
// (no route, nothing sent) when the exit its connection goes out by has no IPv6; the exit of a context with a proxy of its own is the
// proxy's, whatever the launch declares. Here the launch declares no IPv6 (network.dns.disableIPv6, what the browser-wide
// declaration set), the context 7 has a proxy whose exit has IPv6 and the context 8 has a proxy whose exit has none.
//
// The boundary is the connect of nsSocketTransport (StealthConnect of a transport): its destination is a routable IPv6 address, and
// under the socket there is an NSPR layer that counts the connects that reach it and refuses each with an error of its own, so the
// system is never asked and nothing is sent. A connect that reaches the layer was not refused by the engine.
//
// The suite is StealthDeclaredNetwork, which the candidate's gtest filter runs.

#include "../../base/StealthIPv6Literal.h"
#include "../../base/nsSocketTransport2.h"
#include "../../base/nsSocketTransportService2.h"
#include "gtest/gtest.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/net/DNS.h"
#include "nsCOMPtr.h"
#include "nsISocketTransportService.h"
#include "nsServiceManagerUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "prerr.h"
#include "prio.h"
#include "prnetdb.h"

namespace mozilla::net {
namespace {

PRDescIdentity gRecorderIdentity = PR_INVALID_IO_LAYER;
PRIOMethods gRecorderMethods;
int gConnectsThatReached = 0;

PRStatus PR_CALLBACK RecorderConnect(PRFileDesc*, const PRNetAddr*,
                                     PRIntervalTime) {
  ++gConnectsThatReached;
  PR_SetError(PR_CONNECT_REFUSED_ERROR, 0);
  return PR_FAILURE;
}

PRStatus PR_CALLBACK RecorderClose(PRFileDesc* aFd) {
  PRFileDesc* layer = PR_PopIOLayer(aFd, gRecorderIdentity);
  if (layer) {
    layer->dtor(layer);
  }
  return aFd->methods->close(aFd);
}

// A TCP socket of IPv6 with the recording layer on top of it.
PRFileDesc* RecordingSocket() {
  static const bool sMade = [] {
    gRecorderIdentity = PR_GetUniqueIdentity("StealthExitOfAContext recorder");
    gRecorderMethods = *PR_GetDefaultIOMethods();
    gRecorderMethods.connect = RecorderConnect;
    gRecorderMethods.close = RecorderClose;
    return true;
  }();
  (void)sMade;
  PRFileDesc* fd = PR_OpenTCPSocket(PR_AF_INET6);
  if (!fd) {
    return nullptr;
  }
  PRFileDesc* layer =
      PR_CreateIOLayerStub(gRecorderIdentity, &gRecorderMethods);
  if (!layer) {
    PR_Close(fd);
    return nullptr;
  }
  if (PR_PushIOLayer(fd, PR_GetLayersIdentity(fd), layer) != PR_SUCCESS) {
    layer->dtor(layer);
    PR_Close(fd);
    return nullptr;
  }
  return fd;
}

// A pref put back as it was.
struct StringPrefRestore {
  explicit StringPrefRestore(const char* aName)
      : mName(aName), mHadUser(Preferences::HasUserValue(aName)) {
    if (mHadUser) {
      Preferences::GetCString(aName, mUser, PrefValueKind::User);
    }
  }
  ~StringPrefRestore() {
    if (mHadUser) {
      Preferences::SetCString(mName, mUser);
    } else {
      Preferences::ClearUser(mName);
    }
  }
  const char* mName;
  bool mHadUser;
  nsAutoCString mUser;
};

struct BoolPrefRestore {
  explicit BoolPrefRestore(const char* aName)
      : mName(aName),
        mHadUser(Preferences::HasUserValue(aName)),
        mUser(Preferences::GetBool(aName, false, PrefValueKind::User)) {}
  ~BoolPrefRestore() {
    if (mHadUser) {
      Preferences::SetBool(mName, mUser);
    } else {
      Preferences::ClearUser(mName);
    }
  }
  const char* mName;
  bool mHadUser;
  bool mUser;
};

struct ConnectOutcome {
  PRStatus mStatus = PR_SUCCESS;
  PRErrorCode mError = 0;
  int mReached = -1;
  bool mMade = false;
  // The condition of the transport read around its Close; the defaults fail the test of the close when nothing was recorded.
  bool mAliveBeforeClose = false;
  bool mAliveAfterClose = true;
};

// The connect of the transport of a user context to a routable IPv6 address, on the socket thread.
ConnectOutcome ConnectOfContext(uint32_t aUserContextId) {
  ConnectOutcome out;
  nsCOMPtr<nsISocketTransportService> service =
      do_GetService("@mozilla.org/network/socket-transport-service;1");
  if (!service || !gSocketTransportService) {
    return out;
  }
  NS_DispatchAndSpinEventLoopUntilComplete(
      "StealthExitOfAContext"_ns, gSocketTransportService,
      NS_NewRunnableFunction("StealthExitOfAContext", [&]() {
        NetAddr addr;
        if (NS_FAILED(addr.InitFromString("2001:db8::1"_ns, 443))) {
          return;
        }
        PRNetAddr prAddr;
        NetAddrToPRNetAddr(&addr, &prAddr);

        RefPtr<nsSocketTransport> transport = new nsSocketTransport();
        OriginAttributes attrs;
        attrs.mUserContextId = aUserContextId;
        if (NS_FAILED(transport->SetOriginAttributes(attrs))) {
          return;
        }
        // The transport that is already connected to the destination: its address is the one the connect is asked about. The
        // descriptor it holds is one end of a connected pair whose other end (peer) stays open until the checks below are done,
        // so nsSocketTransport::IsAlive finds the descriptor alive (a peek that would block) and a false answer can only come from
        // the transport's own condition.
        PRFileDesc* pair[2] = {nullptr, nullptr};
        if (PR_NewTCPSocketPair(pair) != PR_SUCCESS) {
          return;
        }
        PRFileDesc* held = pair[0];
        PRFileDesc* peer = pair[1];
        if (NS_FAILED(transport->InitWithConnectedSocket(held, &addr))) {
          PR_Close(held);
          PR_Close(peer);
          return;
        }

        PRFileDesc* fd = RecordingSocket();
        if (fd) {
          gConnectsThatReached = 0;
          PR_SetError(0, 0);
          out.mStatus = StealthConnect(transport.get(), fd, &prAddr,
                                       PR_INTERVAL_NO_WAIT);
          out.mError = PR_GetError();
          out.mReached = gConnectsThatReached;
          out.mMade = true;
          PR_Close(fd);
        }
        // InitWithConnectedSocket posted MSG_RETRY_INIT_SOCKET, which runs on this thread after this runnable and would attach
        // the transport's descriptor (held) to the poll list. The transport is closed first: its failed condition blocks that
        // event (nsSocketTransport::OnSocketEvent), so nothing reads held once it is closed here. The condition is recorded
        // before and after the Close, and the test of the close judges the two values. held is closed only when the transport
        // is no longer alive: a transport that stays alive leaves held open, so the event attaches a descriptor that is still
        // valid and that test fails on its assertion instead of crashing.
        (void)transport->IsAlive(&out.mAliveBeforeClose);
        (void)transport->Close(NS_ERROR_ABORT);
        (void)transport->IsAlive(&out.mAliveAfterClose);
        PR_Close(peer);
        if (!out.mAliveAfterClose) {
          PR_Close(held);
        }
      }));
  return out;
}

}  // namespace

TEST(StealthDeclaredNetwork, AContextWithAProxyOfItsOwnTakesTheExitOfItsProxyNotTheLaunchs)
{
  BoolPrefRestore launch("network.dns.disableIPv6");
  StringPrefRestore roads("network.trr.stealth.roads");
  // The launch declares no IPv6; the contexts 7 and 8 have a proxy of their own, and the exit of the proxy of 8 has none.
  ASSERT_TRUE(NS_SUCCEEDED(
      Preferences::SetBool("network.dns.disableIPv6", true)));
  ASSERT_TRUE(NS_SUCCEEDED(Preferences::SetCString(
      "network.trr.stealth.roads",
      "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v4"_ns)));

  // The exit of the context 7 has IPv6: the connect is not refused by the engine, it reaches the layer under the socket.
  ConnectOutcome seven = ConnectOfContext(7);
  ASSERT_TRUE(seven.mMade);
  EXPECT_EQ(seven.mReached, 1);
  EXPECT_EQ(seven.mStatus, PR_FAILURE);
  EXPECT_EQ(seven.mError, PR_CONNECT_REFUSED_ERROR);

  // The control: the exit of the context 8 has none, and its connect is refused before the system is asked.
  ConnectOutcome eight = ConnectOfContext(8);
  ASSERT_TRUE(eight.mMade);
  EXPECT_EQ(eight.mReached, 0);
  EXPECT_EQ(eight.mStatus, PR_FAILURE);
  EXPECT_EQ(eight.mError, PR_NETWORK_UNREACHABLE_ERROR);
}

TEST(StealthDeclaredNetwork, AContextsTransportIsClosedBeforeTheDescriptorItWasGivenSoTheRetriedInitNeverAttachesIt)
{
  BoolPrefRestore launch("network.dns.disableIPv6");
  StringPrefRestore roads("network.trr.stealth.roads");
  ASSERT_TRUE(NS_SUCCEEDED(
      Preferences::SetBool("network.dns.disableIPv6", true)));
  ASSERT_TRUE(NS_SUCCEEDED(Preferences::SetCString(
      "network.trr.stealth.roads",
      "7=socks5,name,address,v4,v6:2001:db8::1;8=socks5,name,address,v4"_ns)));

  ConnectOutcome seven = ConnectOfContext(7);
  ASSERT_TRUE(seven.mMade);
  EXPECT_TRUE(seven.mAliveBeforeClose)
      << "the transport is not alive before Close: IsAlive peeks held, whose peer is open, so the check after Close would pass "
         "for any transport";
  EXPECT_FALSE(seven.mAliveAfterClose)
      << "the transport is still alive after Close(NS_ERROR_ABORT): its condition did not fail, so the MSG_RETRY_INIT_SOCKET "
         "that InitWithConnectedSocket posted is not blocked (nsSocketTransport::OnSocketEvent) and would attach held after it "
         "is closed; held is left open";
}

}  // namespace mozilla::net
