/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsJugglerExitReflex.h"

#include "StealthPcUdpRoad.h"
#include "StealthRoute.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/ErrorResult.h"
#include "mozilla/MozPromise.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/Promise.h"
#include "mozilla/net/StealthTRRWarm.h"
#include "nsProxyRelease.h"
#include "nsThreadUtils.h"
#include "xpcpublic.h"

namespace mozilla {

namespace {

StaticRefPtr<nsJugglerExitReflex> sService;

// The promise of the caller, and what settles it: whether the process that makes the ICE sockets has the road. A rejection of the
// engine's promise is answered with false.
already_AddRefed<dom::Promise> NewPromise(JSContext* aCx, nsresult* aRv) {
  ErrorResult rv;
  RefPtr<dom::Promise> promise = dom::Promise::Create(xpc::CurrentNativeGlobal(aCx), rv);
  *aRv = rv.StealNSResult();
  return promise.forget();
}

void Settle(const RefPtr<GenericPromise>& aDeclared, const RefPtr<dom::Promise>& aPromise) {
  aDeclared->Then(
      GetMainThreadSerialEventTarget(), __func__, [aPromise](bool aValue) { aPromise->MaybeResolve(aValue); },
      [aPromise](nsresult) { aPromise->MaybeResolve(false); });
}

}  // namespace

NS_IMPL_ISUPPORTS(nsJugglerExitReflex, nsIJugglerExitReflex)

already_AddRefed<nsIJugglerExitReflex> nsJugglerExitReflex::GetSingleton() {
  if (!sService) {
    sService = new nsJugglerExitReflex();
    ClearOnShutdown(&sService);
  }
  return do_AddRef(sService);
}

// The road of the UDP of a PeerConnection: the process that makes the ICE sockets has it when the promise settles (true), or when the last
// resort ends the wait for a process that never answers (false): net::kStealthPcUdpRoadLastResortMs (netwerk/socket/StealthPcUdpRoad.h).
NS_IMETHODIMP nsJugglerExitReflex::DeclareLaunchUdpRoad(nsIProxyInfo* aProxy, JSContext* aCx, dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  nsresult rv;
  RefPtr<dom::Promise> promise = NewPromise(aCx, &rv);
  NS_ENSURE_SUCCESS(rv, rv);
  Settle(net::StealthPcUdpRoadDeclare(false, 0, true, aProxy, net::kStealthPcUdpRoadLastResortMs), promise);
  promise.forget(aPromise);
  return NS_OK;
}

NS_IMETHODIMP nsJugglerExitReflex::DeclareContextUdpRoad(uint32_t aUserContextId, bool aHasOwn, nsIProxyInfo* aProxy, JSContext* aCx,
                                                         dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  nsresult rv;
  RefPtr<dom::Promise> promise = NewPromise(aCx, &rv);
  NS_ENSURE_SUCCESS(rv, rv);
  Settle(net::StealthPcUdpRoadDeclare(true, aUserContextId, aHasOwn, aProxy, net::kStealthPcUdpRoadLastResortMs), promise);
  promise.forget(aPromise);
  return NS_OK;
}

NS_IMETHODIMP nsJugglerExitReflex::NameGoesToTheProxy(const nsACString& aEntry, bool aTheDoHServer, bool* aResult) {
  MOZ_ASSERT(NS_IsMainThread());
  bool malformed = false;
  *aResult = net::StealthNameGoesToTheProxy(aEntry, aTheDoHServer, &malformed);
  return malformed ? NS_ERROR_INVALID_ARG : NS_OK;
}

NS_IMETHODIMP nsJugglerExitReflex::WarmTheDoHOfAContext(uint32_t aUserContextId) {
  MOZ_ASSERT(NS_IsMainThread());
  net::StealthWarmTheDoHOfAContext(aUserContextId);
  return NS_OK;
}

// The confirmation of the DoH of a road: the promise is resolved by the engine on the main thread, once, with whether the DoH answered
// (netwerk/dns/StealthTRRWarm.h). The promise is held by a main-thread handle, so it is let go on the main thread whichever thread drops the
// last reference to the confirmation.
NS_IMETHODIMP nsJugglerExitReflex::ConfirmTheDoHOfAContext(uint32_t aUserContextId, JSContext* aCx, dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  nsresult rv;
  RefPtr<dom::Promise> promise = NewPromise(aCx, &rv);
  NS_ENSURE_SUCCESS(rv, rv);
  nsMainThreadPtrHandle<dom::Promise> handle(new nsMainThreadPtrHolder<dom::Promise>("nsJugglerExitReflex::ConfirmTheDoHOfAContext", promise.get()));
  net::StealthConfirmTheDoHOfAContext(aUserContextId, [handle](bool aConfirmed) { handle->MaybeResolve(aConfirmed); });
  promise.forget(aPromise);
  return NS_OK;
}

}  // namespace mozilla
