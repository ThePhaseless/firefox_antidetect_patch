/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthHttp3Socks.h"

#include "Http3ConnectUDPStream.h"
#include "nsCOMPtr.h"
#include "nsHttpConnectionInfo.h"
#include "nsIProxyInfo.h"
#include "nsIUDPSocket.h"
#include "nsProxyInfo.h"

namespace mozilla::net {

// The one place that decides HTTP/3 behind a road: a SOCKS5 proxy carries it only when the road measured its UDP coherent (the proxy info
// has CARRIES_COHERENT_UDP, which the session sets for `udp: whole`); behind a road with `udp: none` HTTP/3 is not allowed, for any request
// and for DoH alike, and Mozilla's code goes its way for "HTTP/3 not allowed". Anything that is not a SOCKS5 proxy (no proxy, direct, an
// HTTP/3 proxy, an HTTP proxy) keeps Mozilla's answer (aMozilla). A page then reads h2 behind a road with no UDP, as behind a proxy in a
// retail Firefox, with no failed HTTP/3 attempt and no wait for it; it asks nothing of the user's environment that the retail does not.
bool StealthRoadCarriesHttp3(nsProxyInfo* aPi, bool aMozilla) {
  if (aPi && StealthIsSocks5(aPi)) {
    return !!(aPi->Flags() & nsIProxyInfo::CARRIES_COHERENT_UDP);
  }
  return aMozilla;
}

// The nsIProxyInfo* entry of the one predicate: the same conversion as Mozilla's (TRRServiceBase::CreateConnInfoHelper), then StealthRoadCarriesHttp3.
bool StealthRoadCarriesHttp3Of(nsIProxyInfo* aProxyInfo, bool aMozilla) {
  nsCOMPtr<nsProxyInfo> pi = do_QueryInterface(aProxyInfo);
  return StealthRoadCarriesHttp3(pi, aMozilla);
}

bool StealthRoadBlocksHttp3(nsProxyInfo* aPi, bool aMozilla) { return !StealthRoadCarriesHttp3(aPi, !aMozilla); }

bool StealthProxyAllowsHttp3(nsProxyInfo* aPi, bool aMozilla) { return StealthRoadCarriesHttp3(aPi, aMozilla); }

bool StealthHttp3ThroughSocks5(nsHttpConnectionInfo* aConnInfo, bool aMozilla) {
  return aMozilla || (aConnInfo->IsHttp3() && StealthRoadCarriesHttp3(aConnInfo->ProxyInfo(), false));
}

bool StealthSocksResolvesHost(bool aIsHttp3, bool aMozilla) { return aMozilla && !aIsHttp3; }

bool StealthUseNsprForSocksUdp(nsHttpConnectionInfo* aConnInfo, bool aMozilla) {
  return aMozilla || StealthRoadCarriesHttp3(aConnInfo->ProxyInfo(), false);
}

bool StealthSocksProxyIsHttp3Capable(nsIProxyInfo* aProxyInfo, bool aMozilla) {
  return aMozilla || StealthRoadCarriesHttp3(static_cast<nsProxyInfo*>(aProxyInfo), false);
}

bool StealthSocksProxyOfUdpSocketFailed(nsHttpConnectionInfo* aConnInfo, nsIUDPSocket* aSocket, bool aIsInTunnel) {
  if (!aIsInTunnel && aConnInfo && aConnInfo->ProxyInfo() && StealthIsSocks5(aConnInfo->ProxyInfo())) {
    // A connection that is not HTTP/3 behind this road never gets here; if one did, it must not leave direct: it fails.
    if (!StealthRoadCarriesHttp3(aConnInfo->ProxyInfo(), false)) {
      return true;
    }
    return NS_FAILED(aSocket->SetSocksProxy(aConnInfo->ProxyInfo()));
  }
  return false;
}

// nsIUDPSocket.setSocksProxy is for the sockets that leave by a SOCKS5 proxy; this stream goes by its own HTTP proxy (CONNECT-UDP).
NS_IMETHODIMP Http3ConnectUDPStream::SetSocksProxy(nsIProxyInfo* aProxyInfo) { return NS_ERROR_NOT_IMPLEMENTED; }

}  // namespace mozilla::net
