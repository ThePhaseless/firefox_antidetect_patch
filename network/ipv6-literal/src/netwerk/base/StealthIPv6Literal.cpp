/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthIPv6Literal.h"

#include "HttpConnectionBase.h"
#include "StealthExitFamily.h"
#include "nsAHttpTransaction.h"
#include "mozilla/OriginAttributes.h"
#include "nsHttpConnectionInfo.h"
#include "nsIUDPSocket.h"
#include "nsSocketTransport2.h"
#include "nsString.h"
#include "nsThreadUtils.h"
#include "prerr.h"

namespace mozilla::net {

PRErrorCode StealthIPv6ConnectError(const NetAddr& aAddr, bool aIPv6Disabled) {
  if (!aIPv6Disabled || aAddr.raw.family != AF_INET6) {
    return 0;
  }
  const IPv6Addr& ip = aAddr.inet6.ip;
  if (IPv6ADDR_IS_LOOPBACK(&ip)) {
    return 0;
  }
  // fe80::/10: an interface decides, the OS answers.
  if (ip.u8[0] == 0xfe && (ip.u8[1] & 0xc0) == 0x80) {
    return 0;
  }
  // An IPv4-mapped address is no route question; StealthConnectError has it.
  if (IPv6ADDR_IS_V4MAPPED(&ip)) {
    return 0;
  }
  // The same on every route table: Windows refuses these at connect().
  if (IPv6ADDR_IS_UNSPECIFIED(&ip) || ip.u8[0] == 0xff) {
    return PR_ADDRESS_NOT_AVAILABLE_ERROR;
  }
  return PR_NETWORK_UNREACHABLE_ERROR;
}

PRErrorCode StealthConnectError(const NetAddr& aAddr,
                                StealthConnectTarget aTarget,
                                bool aIPv6Disabled) {
  if (aTarget == StealthConnectTarget::kDirect &&
      aAddr.raw.family == AF_INET6) {
    const IPv6Addr& ip = aAddr.inet6.ip;
    // Windows: WSAEADDRNOTAVAIL on a V6ONLY socket, declared or not.
    if (IPv6ADDR_IS_V4MAPPED(&ip)) {
      return PR_ADDRESS_NOT_AVAILABLE_ERROR;
    }
  }
  return StealthIPv6ConnectError(aAddr, aIPv6Disabled);
}

PRStatus StealthConnect(PRFileDesc* aFd, const NetAddr& aAddr,
                        StealthConnectTarget aTarget, bool aExitHasIPv6,
                        const PRNetAddr* aPrAddr, PRIntervalTime aTimeout) {
  PRErrorCode error = StealthConnectError(aAddr, aTarget, !aExitHasIPv6);
  if (error) {
    if (aTarget == StealthConnectTarget::kBehindSocksProxy) {
      // The SOCKS layer of Mozilla reports a destination its proxy cannot
      // reach as PR_UNKNOWN_ERROR with the real error in the OS error
      // (nsSOCKSSocketInfo::HandshakeFinished). nsSocketTransport::
      // InitiateSocket then takes the error from the OS error and gives
      // NS_ERROR_CONNECTION_REFUSED, as for a connection with no proxy, and
      // the proxy is not failed over.
      PR_SetError(PR_UNKNOWN_ERROR, error);
    } else {
      PR_SetError(error, 0);
    }
    return PR_FAILURE;
  }
  return PR_Connect(aFd, aPrAddr, aTimeout);
}

PRStatus StealthConnect(const NetAddr& aAddr, bool aProxyTransparent,
                        const nsACString& aProxyHost, bool aExitHasIPv6,
                        PRFileDesc* aFd, const PRNetAddr* aPrAddr,
                        PRIntervalTime aTimeout) {
  // An HTTP or HTTPS proxy: mNetAddr is the proxy's address, the road to it.
  if (!aProxyTransparent && !aProxyHost.IsEmpty()) {
    return PR_Connect(aFd, aPrAddr, aTimeout);
  }
  // Behind a SOCKS proxy mNetAddr is the destination, which the proxy reaches.
  StealthConnectTarget target = aProxyHost.IsEmpty()
                                    ? StealthConnectTarget::kDirect
                                    : StealthConnectTarget::kBehindSocksProxy;
  return StealthConnect(aFd, aAddr, target, aExitHasIPv6, aPrAddr, aTimeout);
}

struct StealthSocketTransportAccess {
  static PRStatus Connect(nsSocketTransport* aTransport, PRFileDesc* aFd,
                          const PRNetAddr* aPrAddr, PRIntervalTime aTimeout) {
    // The exit is the one of the transport's user context.
    return StealthConnect(
        aTransport->mNetAddr, aTransport->mProxyTransparent,
        aTransport->mProxyHost,
        StealthContextHasIPv6(aTransport->mOriginAttributes.mUserContextId),
        aFd, aPrAddr, aTimeout);
  }
};

PRStatus StealthConnect(nsSocketTransport* aTransport, PRFileDesc* aFd,
                        const PRNetAddr* aPrAddr, PRIntervalTime aTimeout) {
  return StealthSocketTransportAccess::Connect(aTransport, aFd, aPrAddr,
                                               aTimeout);
}

bool StealthUdpPeerIsUnreachable(const NetAddr& aPeer, bool aExitHasIPv6) {
  // Only what the OS answers with "no route" is refused: the multicast and the
  // unspecified address answer something else, and the bind does not ask.
  return !aExitHasIPv6 &&
         StealthIPv6ConnectError(aPeer, true) == PR_NETWORK_UNREACHABLE_ERROR;
}

bool StealthUdpPeerRefused(HttpConnectionBase* aConn, const NetAddr& aPeer,
                           bool aIsInTunnel) {
  nsHttpConnectionInfo* info = aConn ? aConn->ConnectionInfo() : nullptr;
  if (!info) {
    return false;
  }
  // Inside a tunnel the peer is the tunnel's, and only an IPv6 peer is a
  // question of the exit. The peer of a connection to an HTTP/3 proxy (MASQUE)
  // is the proxy itself (HttpConnectionUDP::Init takes its port), not the
  // destination behind it, and is not judged. Behind a SOCKS5 proxy the peer is
  // the destination the proxy would reach, and it is judged like a direct one.
  if (aIsInTunnel || info->IsHttp3ProxyConnection() ||
      aPeer.raw.family != AF_INET6) {
    return false;
  }
  return StealthUdpPeerIsUnreachable(
      aPeer,
      StealthContextHasIPv6(info->GetOriginAttributes().mUserContextId));
}

nsresult StealthUdpRefusal(const nsHttpConnectionInfo* aInfo, nsresult aReason,
                           nsresult& aErrorBeforeConnect,
                           nsCOMPtr<nsIUDPSocket>& aSocket) {
  if (!aInfo->GetHappyEyeballsEnabled()) {
    return aReason;
  }
  aErrorBeforeConnect = aReason;
  aSocket = nullptr;
  return NS_OK;
}

bool StealthUdpRefusedActivate(const nsHttpConnectionInfo* aInfo,
                               bool aHasSession, nsresult aErrorBeforeConnect,
                               nsAHttpTransaction* aTrans) {
  if (!aInfo->GetHappyEyeballsEnabled() || aHasSession ||
      NS_SUCCEEDED(aErrorBeforeConnect)) {
    return false;
  }
  NS_DispatchToCurrentThread(NS_NewRunnableFunction(
      "StealthUdpRefusedActivate",
      [trans = RefPtr{aTrans}, aErrorBeforeConnect] {
        trans->Close(aErrorBeforeConnect);
      }));
  return true;
}

}  // namespace mozilla::net
