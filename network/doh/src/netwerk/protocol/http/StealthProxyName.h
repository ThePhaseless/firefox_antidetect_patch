/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_net_StealthProxyName_h
#define mozilla_net_StealthProxyName_h

// STEALTH-HOOK(network/doh)

#include "mozilla/OriginAttributes.h"

/*
 * The name of a proxy is asked of the resolver once for the road, not once for each page.
 *
 * Behind an HTTP or an HTTPS proxy the connection resolves the name of the PROXY (DnsAndConnectSocket::SetupConnInfo sets the host of the
 * transport to it: mProxyNotTransparent), and it asks with the origin attributes of the connection info, which are the page's: the user
 * context and the partition key. The resolver keeps one record for each attributes suffix, so each user context, and each pair of a user
 * context and a site, asked the system for the same name again. A retail Firefox asks once. A SOCKS proxy does it right already:
 * nsSOCKSIOLayer.cpp (the lookup of the proxy host, mFD = fd, before the connect) asks with empty attributes.
 *
 * The private browsing id stays, the one thing that separates the resolver of a private window from the others.
 */

namespace mozilla::net {

// The attributes the name of a proxy is resolved with. aProxyNotTransparent is DnsAndConnectSocket::mProxyNotTransparent (true when the
// host being resolved is the host of an HTTP or HTTPS proxy): the attributes are then the empty ones with only aAttributes'
// privateBrowsingId. A direct connection and a transparent (SOCKS) proxy resolve the origin, whose attributes are the page's: aAttributes
// is returned unchanged.
inline OriginAttributes StealthProxyNameAttributes(bool aProxyNotTransparent, const OriginAttributes& aAttributes) {
  if (!aProxyNotTransparent) {
    return aAttributes;
  }
  OriginAttributes proxyName;
  proxyName.mPrivateBrowsingId = aAttributes.mPrivateBrowsingId;
  return proxyName;
}

}  // namespace mozilla::net

#endif  // mozilla_net_StealthProxyName_h
