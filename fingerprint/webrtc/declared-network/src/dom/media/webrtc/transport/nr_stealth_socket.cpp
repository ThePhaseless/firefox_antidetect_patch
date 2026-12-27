/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* STEALTH-HOOK(fingerprint/webrtc/declared-network): see nr_stealth_socket.h. */

#include "prerror.h"
#include "prio.h"
#include "prnetdb.h"

// nICEr is C++: its headers are not wrapped in extern "C". The config header first: the definitions nICEr is built with.
// clang-format off
#include "nr_stealth_nicer_config.h"
#include <csi_platform.h>
#include "nr_api.h"
#include "transport_addr.h"
#include "nr_stealth_network.h"
#include "nr_stealth_socket.h"
// clang-format on

namespace mozilla {

namespace {

/* The wildcard of the family of `aAddr` on its port, same protocol. False when the port cannot be read or the address set.
 * An address of no IP family or of another protocol is left as it is, so that Mozilla's create, which converts neither
 * (nr_transport_addr_to_praddr), fails on it with its own answer. */
bool WildcardOnThePortOf(const nr_transport_addr* aAddr, nr_transport_addr* aWildcard) {
  const bool v4 = aAddr->ip_version == NR_IPV4;
  if ((!v4 && aAddr->ip_version != NR_IPV6) ||
      (aAddr->protocol != IPPROTO_TCP && aAddr->protocol != IPPROTO_UDP)) {
    return !nr_transport_addr_copy(aWildcard, aAddr);
  }
  PRNetAddr naddr;
  uint16_t port = 0;
  return !nr_transport_addr_get_port(aAddr, &port) &&
         PR_SetNetAddr(PR_IpAddrAny, v4 ? PR_AF_INET : PR_AF_INET6, port, &naddr) == PR_SUCCESS &&
         !nr_praddr_to_transport_addr(&naddr, aWildcard, aAddr->protocol, 0);
}

}  // namespace

int StealthNrSocket::create(nr_transport_addr* addr) {
  const bool declared = !nr_stealth_addr_is_wildcard_ip(addr) && !nr_transport_addr_is_loopback(addr);
  nr_transport_addr wildcard;
  if (declared && !WildcardOnThePortOf(addr, &wildcard)) {
    return R_INTERNAL;
  }

  // Mozilla's create answers R_INTERNAL for a failed bind and logs it, neither of which changes the NSPR error of this
  // thread: the error read here is the bind's. Cleared first, so that a later step that fails without one is not taken
  // for a busy port.
  PR_SetError(0, 0);
  int r = NrSocket::create(declared ? &wildcard : addr);
  if (r == R_INTERNAL && (PR_GetError() == PR_ADDRESS_IN_USE_ERROR || PR_GetError() == PR_NO_ACCESS_RIGHTS_ERROR)) {
    return R_ALREADY;
  }
  const bool udp = addr->protocol == IPPROTO_UDP;
  // Tests only (StealthFailNextSocketAttachForTests): the last step of create fails, before the port is one of ours.
  if (!r && udp && StealthTakeFailNextSocketAttachForTests()) {
    NrSocket::close();
    return R_INTERNAL;
  }
  if (r || !declared) {
    return r;
  }

  // The declared address with the port the socket holds. Same thread as every reader of my_addr_, and nothing has run on
  // it since the create above.
  uint16_t port = 0;
  if ((r = nr_transport_addr_get_port(&my_addr_, &port)) || (r = nr_transport_addr_copy(&my_addr_, addr)) ||
      (r = nr_transport_addr_set_port(&my_addr_, port))) {
    NrSocket::close();
    return r;
  }
  if (udp) {
    mOwnPort = port;
    StealthOwnPortsOfThisProcess().Add(my_addr_.ip_version, mOwnPort);
  }
  return 0;
}

/* The peer is one of ours if its port is one of the process's now, or this socket already exchanged with it as ours: a
 * datagram is read after its sender closed (the DTLS close_notify of a closing PeerConnection), and one is still sent to
 * a peer that just closed. No time and no queue: the memory is the socket's own. */
bool StealthNrSocket::RewriteOwnPeer(RewritePeer aRewrite, nr_transport_addr* aPeer) {
  if (!aRewrite(&my_addr_, StealthOwnPortsOfThisProcess(), aPeer)) {
    return aRewrite(&my_addr_, mExchangedWith, aPeer) != 0;
  }
  uint16_t port = 0;
  if (!nr_transport_addr_get_port(aPeer, &port)) {
    mExchangedWith.Add(aPeer->ip_version, port);
  }
  return true;
}

int StealthNrSocket::sendto(const void* msg, size_t len, int flags, const nr_transport_addr* to) {
  nr_transport_addr peer;
  if (!nr_transport_addr_copy(&peer, to) && RewriteOwnPeer(nr_stealth_own_peer_to_kernel, &peer)) {
    to = &peer;
  }
  return NrSocket::sendto(msg, len, flags, to);
}

int StealthNrSocket::recvfrom(void* buf, size_t maxlen, size_t* len, int flags, nr_transport_addr* from) {
  const int r = NrSocket::recvfrom(buf, maxlen, len, flags, from);
  if (!r) {
    (void)RewriteOwnPeer(nr_stealth_own_peer_from_kernel, from);
  }
  return r;
}

void StealthNrSocket::close() {
  if (mOwnPort) {
    StealthOwnPortsOfThisProcess().Remove(my_addr_.ip_version, mOwnPort);
    mOwnPort = 0;
  }
  NrSocket::close();
}

}  // namespace mozilla
