/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/proxy-udp): see StealthPcUdpRoad.h.

#include "StealthPcUdpRoad.h"

#include <map>
#include <utility>

#include "mozilla/Maybe.h"
#include "mozilla/StaticMutex.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/ipc/ProtocolUtils.h"
#include "mozilla/net/SocketProcessChild.h"
#include "mozilla/net/SocketProcessParent.h"
#include "nsCOMPtr.h"
#include "nsIOService.h"
#include "nsIProxyInfo.h"
#include "nsITimer.h"
#include "nsSOCKSUDPIOLayer.h"
#include "nsThreadUtils.h"

namespace mozilla::net {

namespace {

struct RoadEntry {
  PcUdpRoadState mState = PcUdpRoadState::Inherit;
  PcUdpProxy::Kind mKind = PcUdpProxy::Kind::Resolving;
  PcUdpProxy::Socks5Info mInfo;
};

struct RoadTable {
  Maybe<RoadEntry> mLaunch;
  std::map<uint32_t, RoadEntry> mContexts;
};

StaticMutex sRoadMutex;

// Under sRoadMutex. A function-local static that is not destroyed: a socket thread may still ask at shutdown. A context that ended keeps its
// entry for the life of the browser, as Juggler keeps the proxy of a context that ended for its requests in flight (GoneContexts.js): a
// PeerConnection that outlives its context has the road its context had, and the ids are never reused, so nothing else reads the entry.
RoadTable& TheRoadTable() {
  static auto* sTable = new RoadTable();
  return *sTable;
}

// The second answer of a promise is ignored by the promise: the answer of the process and the last resort may both come.
void SettleWith(const RefPtr<GenericPromise::Private>& aPromise, bool aKept) { aPromise->Resolve(aKept, __func__); }

// A one-shot timer the timer thread keeps alive until it fires: the last resort for a process that never answers. Main thread.
// A rejection of the message already resolves the promise (false) without waiting for it.
void ArmTheLastResort(const RefPtr<GenericPromise::Private>& aPromise, uint32_t aMs) {
  nsCOMPtr<nsITimer> timer;
  NS_NewTimerWithCallback(
      getter_AddRefs(timer), [aPromise](nsITimer*) { SettleWith(aPromise, false); }, aMs, nsITimer::TYPE_ONE_SHOT,
      "StealthPcUdpRoadLastResort"_ns);
}

}  // namespace

void StealthPcUdpRoadKeep(bool aForContext, uint32_t aUserContextId, PcUdpRoadState aState, PcUdpProxy::Kind aKind,
                          const PcUdpProxy::Socks5Info& aInfo) {
  RoadEntry entry;
  entry.mState = aState;
  if (aState == PcUdpRoadState::Declared) {
    entry.mKind = aKind;
    entry.mInfo = aInfo;
  }
  StaticMutexAutoLock lock(sRoadMutex);
  RoadTable& table = TheRoadTable();
  if (aForContext) {
    if (aState == PcUdpRoadState::Inherit) {
      table.mContexts.erase(aUserContextId);
    } else {
      table.mContexts[aUserContextId] = std::move(entry);
    }
  } else if (aState == PcUdpRoadState::Declared) {
    table.mLaunch = Some(std::move(entry));
  } else {
    table.mLaunch.reset();
  }
}

already_AddRefed<PcUdpProxy> StealthPcUdpRoadOf(uint32_t aUserContextId) {
  RoadEntry road;
  {
    StaticMutexAutoLock lock(sRoadMutex);
    const RoadTable& table = TheRoadTable();
    const auto own = table.mContexts.find(aUserContextId);
    if (own != table.mContexts.end()) {
      road = own->second;
    } else if (table.mLaunch.isSome()) {
      road = *table.mLaunch;
    }
  }
  if (road.mState != PcUdpRoadState::Declared) {
    return nullptr;
  }
  return PcUdpProxy::Known(road.mKind, road.mInfo);
}

void StealthPcUdpRoadForgetAllForTests() {
  StaticMutexAutoLock lock(sRoadMutex);
  TheRoadTable() = RoadTable();
}

RefPtr<GenericPromise> StealthPcUdpRoadDeclare(bool aForContext, uint32_t aUserContextId, bool aHasOwn, nsIProxyInfo* aProxy,
                                               uint32_t aGuardMs) {
  MOZ_ASSERT(NS_IsMainThread());
  // No record applies to the lookup: that is no proxy only when the session's proxy type is the engine's own. With another type (the
  // system's settings, a PAC, a manual list, WPAD) a proxy may apply that is no record of Juggler's, and only the lookup says which.
  PcUdpRoadState state = PcUdpRoadState::Inherit;
  if (aHasOwn) {
    state = (aProxy || StaticPrefs::network_proxy_type() == 0) ? PcUdpRoadState::Declared : PcUdpRoadState::Lookup;
  }
  // The kind is the one the lookup of a PeerConnection would have made of the same answer: the same function, the same nsIProxyInfo.
  PcUdpProxy::Socks5Info info;
  PcUdpProxy::Kind kind = PcUdpProxy::Kind::Resolving;
  if (state == PcUdpRoadState::Declared) {
    kind = PcUdpProxy::KindFor(NS_OK, aProxy, &info);
  }
  // The PeerConnections of the content processes make their sockets in the socket process, those of the parent here.
  if (!nsSOCKSUDPIOLayerSocketProcessMakesTheIceSockets()) {
    StealthPcUdpRoadKeep(aForContext, aUserContextId, state, kind, info);
    return GenericPromise::CreateAndResolve(true, __func__);
  }
  RefPtr<GenericPromise::Private> promise = new GenericPromise::Private(__func__);
  RefPtr<nsIOService> io = nsIOService::GetInstance();
  if (!io) {
    SettleWith(promise, false);
    return promise;
  }
  ArmTheLastResort(promise, aGuardMs);
  // The socket process is launched if it is not yet (the PeerConnections need it all the same), and the request waits for it.
  io->CallOrWaitForSocketProcess([promise, aForContext, aUserContextId, state, kind, info] {
    RefPtr<SocketProcessParent> actor = SocketProcessParent::GetSingleton();
    if (!actor) {
      SettleWith(promise, false);
      return;
    }
    // A rejection (the actor is destroyed, the process died) is an answer of false: the wait is not left open.
    actor
        ->SendStealthDeclareUdpRoad(aForContext, aUserContextId, static_cast<uint8_t>(state), static_cast<uint8_t>(kind), info.mHost,
                                    info.mPort, info.mUser, info.mPass)
        ->Then(
            GetMainThreadSerialEventTarget(), __func__, [promise](bool aKept) { SettleWith(promise, aKept); },
            [promise](mozilla::ipc::ResponseRejectReason) { SettleWith(promise, false); });
  });
  return promise;
}

// The socket process: what the parent declared, kept before the answer. The resolver is called on the main thread, the thread of this actor.
mozilla::ipc::IPCResult SocketProcessChild::RecvStealthDeclareUdpRoad(const bool& aForContext, const uint32_t& aUserContextId,
                                                                      const uint8_t& aState, const uint8_t& aKind,
                                                                      const nsACString& aHost, const int32_t& aPort,
                                                                      const nsACString& aUser, const nsACString& aPass,
                                                                      StealthDeclareUdpRoadResolver&& aResolve) {
  const bool declared = aState == static_cast<uint8_t>(PcUdpRoadState::Declared);
  const bool stateOk = aState <= static_cast<uint8_t>(PcUdpRoadState::Declared);
  const bool kindOk = aKind >= static_cast<uint8_t>(PcUdpProxy::Kind::Direct) && aKind <= static_cast<uint8_t>(PcUdpProxy::Kind::Blocked);
  if (!stateOk || (declared && !kindOk)) {
    return IPC_FAIL(this, "a road of the UDP of a PeerConnection that is not one");
  }
  PcUdpProxy::Socks5Info info;
  info.mHost = aHost;
  info.mPort = aPort;
  info.mUser = aUser;
  info.mPass = aPass;
  StealthPcUdpRoadKeep(aForContext, aUserContextId, static_cast<PcUdpRoadState>(aState), static_cast<PcUdpProxy::Kind>(aKind), info);
  aResolve(true);
  return IPC_OK();
}

}  // namespace mozilla::net
