/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthWorkerDeclaration_h
#define mozilla_dom_StealthWorkerDeclaration_h

#include "MainThreadUtils.h"
#include "js/RealmOptions.h"  // JS::SetRealmLocaleOverride
#include "js/TypeDecls.h"
#include "mozilla/Assertions.h"
#include "mozilla/Attributes.h"
#include "mozilla/dom/Navigator.h"
#include "mozilla/dom/WorkerLoadInfo.h"
#include "mozilla/dom/WorkerPrivate.h"
#include "mozilla/dom/WorkerScope.h"
#include "mozilla/intl/StealthSessionPrefs.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla::dom {

/**
 * STEALTHFOX (firefox-50): the language and the zone a worker declares.
 * Header only, so that WorkerPrivate.cpp's hooks cost no line in moz.build;
 * the feature's history is in fingerprint/locale-time/workers/FEATURE.md.
 */

// Main thread only (the WorkerPrivate constructor, owner-less branch).
// Fills aLoadInfo's mLanguageOverrideLocale, mTimezoneOverride and
// mLanguageOverride with what this worker declares.
//
// The owner's language and zone, or, when the owner carries none (a service
// worker spawned while no page of its context is open, a chrome worker), the
// language and the zone of the worker's container, then the session's
// (stealthfox.language.containers and stealthfox.timezone.containers, the same
// entries the callback of StealthContainerTimezone.cpp follows while the worker
// is alive, so that the worker is born with what it would be moved to;
// aLoadInfo.mOriginAttributes is
// filled by now: from the document for a worker of a window, from the
// principal for a remote worker, RemoteWorkerChild.cpp). From here on aLoadInfo
// holds what this worker declares, and its nested workers copy it
// (WorkerPrivate::GetLoadInfo).
//
// Then navigator.languages of this worker, from the same LanguageOverride its
// owner's window reads (Navigator::GetLanguages). GetLoadInfo already resolved
// the list for a worker with a window owner; it is still empty when the locale
// came from the session or from a RemoteWorkerData that only carries the
// locale (service workers). An empty list means nothing is declared:
// WorkerNavigator then keeps the process-wide list from intl.accept_languages,
// as upstream does.
//
// The worker's realm is born with the language and the zone its owner
// declares, through the same SetDeclaredRealmTimeAndLanguage the window's
// realm goes through (called at the end of xpc::InitGlobalObjectOptions). Upstream's
// update path (UpdateLanguageOverrideInternal, UpdateTimezoneOverrideInternal)
// only runs on a later BrowsingContext change; the session fallback is
// applied here, at birth, before RuntimeService::GetDefaultJSSettings and the
// realm options are read.
//
// Both realm arguments were empty literals once. The language until
// 2026-08-20: the worker spoke the machine's locale while its page spoke the
// declared one, in all of Intl and in toLocaleString ([B165]). The zone until
// firefox-50: the worker took the PROCESS's zone, the `TZ` the core put in the
// environment, which was right only where `TZ` was. On Windows the C runtime
// and ICU read `TZ` differently and no value satisfies both, so
// America/Phoenix gave the machine's zone in a Worker ([B334]), and a second
// context with a zone of its own gave the session's ([B346]).
inline void StealthDeclareWorkerLanguageAndZone(WorkerLoadInfo& aLoadInfo) {
  MOZ_ASSERT(NS_IsMainThread());

  intl::OrContainerLanguage(aLoadInfo.mOriginAttributes.mUserContextId,
                            aLoadInfo.mLanguageOverrideLocale);
  intl::OrContainerTimezone(aLoadInfo.mOriginAttributes.mUserContextId,
                            aLoadInfo.mTimezoneOverride);

  if (!aLoadInfo.mLanguageOverrideLocale.IsEmpty() &&
      aLoadInfo.mLanguageOverride.IsEmpty()) {
    Navigator::GetAcceptLanguages(aLoadInfo.mLanguageOverride,
                                  &aLoadInfo.mLanguageOverrideLocale);
  }
}

// Worker thread. True when the worker follows its owner's LanguageOverride,
// i.e. it ignores the process-wide intl.accept_languages broadcast.
//
// UpdateLanguagesInternal is the intl.accept_languages broadcast. A worker that
// follows its owner's LanguageOverride ignores it, exactly as the owner's
// Navigator::GetLanguages does; its nested workers carry the same list. Reads
// only the worker's own load info.
inline bool StealthWorkerFollowsOwnerLanguage(const WorkerPrivate* aWorker) {
  return !aWorker->GetLanguageOverride().IsEmpty();
}

// Worker thread. `languagechange` in a worker whose languages changed, once, as
// a retail Firefox says it (WorkerPrivate::UpdateLanguagesInternal, the pref's
// broadcast, which a worker that follows its owner ignores: it would say it for
// a list that did not change). The scope is the first statement of
// WorkerPrivate::UpdateLanguageOverrideInternal: it reads the list the worker
// held BEFORE the function overwrites it, and tells the worker's scope when the
// function has returned, with the realm, the navigator and the nested workers
// already on the new list. The decision is intl::StealthLanguageChangeAnnounced.
class MOZ_RAII StealthWorkerLanguageEventScope {
 public:
  StealthWorkerLanguageEventScope(WorkerPrivate* aWorker,
                                  const nsCString& aNewOverride)
      : mWorker(aWorker),
        mAnnounce(intl::StealthLanguageChangeAnnounced(
            aWorker->GetLanguageOverrideLocale(), aNewOverride)) {}

  ~StealthWorkerLanguageEventScope() {
    if (!mAnnounce) {
      return;
    }
    WorkerGlobalScope* globalScope = mWorker->GlobalScope();
    if (!globalScope) {
      return;
    }
    globalScope->DispatchTrustedEvent(u"languagechange"_ns);
  }

 private:
  WorkerPrivate* mWorker;
  const bool mAnnounce;
};

}  // namespace mozilla::dom

#endif  // mozilla_dom_StealthWorkerDeclaration_h
