/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp)
//
// The gather of an ICE context does not start while the road of the UDP of its PeerConnection is unknown.
//
// The kind of the road (PcUdpProxy::Kind) is known when the PeerConnection is born whenever Juggler declared it (netwerk/socket/
// StealthPcUdpRoad.h). When it did not (a proxy that does not come as a record, or a socket process born after the declaration), the
// lookup is made as it always was and the kind is Resolving until it answers. nICEr asks the guard of the host addresses
// (nr_stealth_exit_addrs_guard) for the list of the exit in nr_ice_set_local_addresses, at the first step of the gather; with the kind
// still Resolving the guard cannot say which exit the PeerConnection leaves by, and the IPv6 host address is left out. So the gather waits
// for the event that the kind is known (PcUdpProxy::WhenKnown), never for a time, and starts then, on the socket thread it was asked on.

#ifndef StealthIceGatherWait_h__
#define StealthIceGatherWait_h__

#include <memory>

#include "StealthPcUdpProxy.h"
#include "mozilla/RefPtr.h"
#include "nr_socket_proxy_config.h"
#include "nsCOMPtr.h"
#include "nsIEventTarget.h"
#include "nsThreadUtils.h"

namespace mozilla {

// NrIceCtx::StartGathering, first statement: true when the gather is put off until the kind is known (the caller returns; the gather is
// started again by the same call, on the socket thread, as soon as the kind is not Resolving). A template, so that the header does not
// have to know NrIceCtx: the members it asks of it are checked where the call is made. A context that was destroyed while it waited
// (its proxy config is gone) does not gather.
template <typename IceCtxT>
bool StealthIceGatherWaitsForProxy(IceCtxT* aCtx, bool aDefaultRouteOnly, bool aObfuscateHostAddresses) {
  const std::shared_ptr<NrSocketProxyConfig> config = aCtx->GetProxyConfig();
  RefPtr<net::PcUdpProxy> proxy = config ? config->UdpProxy() : nullptr;
  if (!proxy || proxy->GetKind() != net::PcUdpProxy::Kind::Resolving) {
    return false;
  }
  RefPtr<IceCtxT> ctx = aCtx;
  // The callback runs on the thread that learned the answer (the main thread), or here when it is already known: the gather is the
  // socket thread's, so it is dispatched there, with a reference that keeps the context alive until it runs.
  proxy->WhenKnown([ctx, aDefaultRouteOnly, aObfuscateHostAddresses] {
    nsCOMPtr<nsIEventTarget> target = ctx->thread();
    if (!target) {
      return;
    }
    (void)target->Dispatch(NS_NewRunnableFunction("StealthIceGatherWait",
                                                  [ctx, aDefaultRouteOnly, aObfuscateHostAddresses] {
                                                    if (!ctx->GetProxyConfig()) {
                                                      return;  // the context was destroyed while the kind was unknown
                                                    }
                                                    (void)ctx->StartGathering(aDefaultRouteOnly, aObfuscateHostAddresses);
                                                  }),
                           NS_DISPATCH_NORMAL);
  });
  return true;
}

}  // namespace mozilla

#endif  // StealthIceGatherWait_h__
