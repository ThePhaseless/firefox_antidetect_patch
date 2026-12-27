/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthContainerTimezone.h"

#include "MainThreadUtils.h"
#include "RuntimeService.h"
#include "mozilla/Assertions.h"
#include "mozilla/Mutex.h"
#include "mozilla/Preferences.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/Navigator.h"
#include "mozilla/dom/WorkerPrivate.h"
#include "mozilla/intl/StealthSessionPrefs.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla::dom::workerinternals {

// What differs between the zones of the containers and their languages: the
// pref Juggler writes, the ids that differ between two of its values, and what a
// service worker of such a container takes.
struct ContainerMap {
  const char* mPref;
  void (*mChanges)(const nsACString&, const nsACString&, nsTArray<uint32_t>&);
  void (*mApply)(WorkerPrivate&, const nsACString& aMap);
  // The value the callback saw last. Null until the call that registers it.
  StaticAutoPtr<nsCString>* mSeen;
};

// The zone of the container's entry, or the session's when it has none.
static void TakeContainerZone(WorkerPrivate& aWorker, const nsACString& aMap) {
  nsAutoString zone;
  if (!intl::ContainerTimezone(
          aMap, aWorker.GetOriginAttributes().mUserContextId, zone)) {
    intl::OrSessionTimezone(zone);
  }
  aWorker.UpdateTimezoneOverride(zone);
}

// The language of the container's entry, or the session's when it has none,
// through the update the dedicated workers of a window go through: the list
// they read and the one `languagechange` they say.
static void TakeContainerLanguage(WorkerPrivate& aWorker,
                                  const nsACString& aMap) {
  nsAutoCString language;
  if (!intl::ContainerLanguage(
          aMap, aWorker.GetOriginAttributes().mUserContextId, language)) {
    intl::OrSessionLanguage(language);
  }
  nsTArray<nsString> resolved;
  Navigator::GetAcceptLanguages(resolved,
                                language.IsEmpty() ? nullptr : &language);
  aWorker.UpdateLanguageOverride(language, resolved);
}

// RuntimeService's friend (RuntimeService.h): the one door to the workers it
// holds and to the mutex that guards them.
class StealthContainerTimezone {
 public:
  // The service workers of the containers in aChanged take their value in aMap.
  static void UpdateServiceWorkers(RuntimeService& aService,
                                   const ContainerMap& aContainers,
                                   const nsACString& aMap,
                                   const nsTArray<uint32_t>& aChanged) {
    AssertIsOnMainThread();
    AutoTArray<WorkerPrivate*, 100> workers;
    {
      MutexAutoLock lock(aService.mMutex);
      aService.AddAllTopLevelWorkersToArray(workers);
    }
    for (WorkerPrivate* worker : workers) {
      if (worker->IsServiceWorker() &&
          aChanged.Contains(worker->GetOriginAttributes().mUserContextId)) {
        aContainers.mApply(*worker, aMap);
      }
    }
  }
};

static StaticAutoPtr<nsCString> sStealthContainerZonesSeen;
static StaticAutoPtr<nsCString> sStealthContainerLanguagesSeen;
static bool sStealthContainerZonesRegistered = false;

static ContainerMap sStealthContainerMaps[] = {
    {"stealthfox.timezone.containers", intl::ContainerTimezoneChanges,
     TakeContainerZone, &sStealthContainerZonesSeen},
    {"stealthfox.language.containers", intl::ContainerLanguageChanges,
     TakeContainerLanguage, &sStealthContainerLanguagesSeen},
};

static void StealthContainerMapChanged(const char* /* aPrefName */,
                                       void* aClosure) {
  AssertIsOnMainThread();
  const ContainerMap& containers = *static_cast<ContainerMap*>(aClosure);
  StaticAutoPtr<nsCString>& seen = *containers.mSeen;
  // The pref itself, not its static mirror: the mirror is updated by a
  // callback of its own, and this one must not depend on which runs first.
  nsAutoCString now;
  (void)Preferences::GetCString(containers.mPref, now);
  if (!seen) {
    // The call that registers: nothing changed, and no worker needs it.
    seen = new nsCString(now);
    return;
  }
  nsTArray<uint32_t> changed;
  containers.mChanges(*seen, now, changed);
  *seen = now;
  if (changed.IsEmpty()) {
    return;
  }
  if (RuntimeService* runtime = RuntimeService::GetService()) {
    StealthContainerTimezone::UpdateServiceWorkers(*runtime, containers, now,
                                                   changed);
  }
}

void StealthRegisterContainerTimezone() {
  AssertIsOnMainThread();
  if (sStealthContainerZonesRegistered) {
    return;
  }
  sStealthContainerZonesRegistered = true;
  for (ContainerMap& containers : sStealthContainerMaps) {
    (void)Preferences::RegisterCallbackAndCall(
        StealthContainerMapChanged, nsDependentCString(containers.mPref),
        &containers);
  }
}

void StealthUnregisterContainerTimezone() {
  AssertIsOnMainThread();
  if (!sStealthContainerZonesRegistered) {
    return;
  }
  sStealthContainerZonesRegistered = false;
  for (ContainerMap& containers : sStealthContainerMaps) {
    (void)Preferences::UnregisterCallback(
        StealthContainerMapChanged, nsDependentCString(containers.mPref),
        &containers);
    *containers.mSeen = nullptr;
  }
}

}  // namespace mozilla::dom::workerinternals
