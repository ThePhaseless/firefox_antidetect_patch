/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

/* STEALTH-HOOK(fingerprint/webrtc/declared-network): the socket of a PeerConnection, R3. */

#ifndef nr_stealth_socket_h__
#define nr_stealth_socket_h__

#include <memory>

#include "nr_socket_prsock.h"
#include "nr_stealth_network.h"

namespace mozilla {

/* Mozilla's NrSocket, made by NrSocketBase::CreateSocket in its place. The address of a host candidate is declared, not
 * the host's (R3): the kernel socket is bound to the wildcard of its family and the socket reports the declared address
 * with the port it holds. Another socket of this browser at a declared address is reached on the loopback. Everything else
 * is Mozilla's own method, called. */
class StealthNrSocket : public NrSocket {
 public:
  /* `aConfig`: the proxy config of the PeerConnection, read by create for the UDP proxy (network/proxy-udp). */
  explicit StealthNrSocket(const std::shared_ptr<NrSocketProxyConfig>& aConfig = nullptr) { mProxyConfig = aConfig; }

  /* Mozilla's create, given the wildcard of a declared address's family with the same port; then my_addr_ is the declared
   * address with the bound port, and a declared UDP socket is registered as one of ours, as the last step. A bind the
   * system refuses because the port is not available is R_ALREADY (the caller takes the next port), not R_INTERNAL. */
  int create(nr_transport_addr* addr) override;
  /* To another socket of this browser at our declared address the datagram goes on the kernel's loopback, same port.
   * "Of this browser": open now, or one this socket already exchanged with (both directions). */
  int sendto(const void* msg, size_t len, int flags, const nr_transport_addr* to) override;
  /* From the loopback and one of our ports, the peer is our declared address. */
  int recvfrom(void* buf, size_t maxlen, size_t* len, int flags, nr_transport_addr* from) override;
  /* The port registered by create is removed. */
  void close() override;

 protected:
  ~StealthNrSocket() override = default;

 private:
  uint16_t mOwnPort = 0;

  /* nr_stealth_own_peer_to_kernel or nr_stealth_own_peer_from_kernel. */
  using RewritePeer = int (*)(const nr_transport_addr*, const StealthOwnPorts&, nr_transport_addr*);
  bool RewriteOwnPeer(RewritePeer aRewrite, nr_transport_addr* aPeer);

  /* The ports of ours this socket has exchanged a datagram with. Lives as long as the socket. */
  StealthOwnPorts mExchangedWith;
};

}  // namespace mozilla

#endif  // nr_stealth_socket_h__
