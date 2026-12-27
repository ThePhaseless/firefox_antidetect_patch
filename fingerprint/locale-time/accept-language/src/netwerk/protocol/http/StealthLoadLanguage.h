/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef NETWERK_PROTOCOL_HTTP_STEALTHLOADLANGUAGE_H_
#define NETWERK_PROTOCOL_HTTP_STEALTHLOADLANGUAGE_H_

#include "mozilla/Assertions.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPrefs_stealthfox.h"
#include "mozilla/dom/BrowsingContext.h"
#include "mozilla/intl/StealthSessionPrefs.h"
#include "mozilla/net/rust_helper.h"
#include "nsILoadInfo.h"
#include "nsIPrincipal.h"
#include "nsString.h"

namespace mozilla::net {

// Whether a request has a BrowsingContext, its own or the one it is associated
// with: the two HttpBaseChannel::Init asks for. A context that was discarded is
// none, as it is there.
inline bool StealthLoadHasABrowsingContext(nsILoadInfo* aLoadInfo) {
  RefPtr<dom::BrowsingContext> context;
  aLoadInfo->GetBrowsingContext(getter_AddRefs(context));
  if (!context) {
    aLoadInfo->GetAssociatedBrowsingContext(getter_AddRefs(context));
  }
  return !!context;
}

// The languageOverride HttpBaseChannel::Init hands to
// AddStandardRequestHeaders: what Accept-Language is made of. An empty value
// lets the session's intl.accept_languages stand.
//
// A request with a BrowsingContext has the languageOverride of its top context.
// One with none (of a service worker or of a shared worker, the script of a
// service worker, the request a closing page leaves behind) has, as Mozilla
// gives it, an empty one, and would carry the session's list while the context
// it belongs to may have a language of its own. That language is declared in
// stealthfox.language.containers (userContextId to list), which is there whether
// or not a page of the context is alive; the request's context is the
// userContextId of its LoadInfo. The value stays empty when:
//  - the context has no entry in the map;
//  - the request is the browser's: no triggering principal (the DoH request),
//    the system principal (updates, OCSP, Remote Settings) or an expanded one.
// A null principal is a page's (a shared worker from a data: URL) and is read
// as a web one. The pref is a DataMutexString, read on any thread.
//
// The override is a language LIST here, not one tag (navigator.languages is
// split from it), so it goes through the function intl.accept_languages goes
// through, and a request with a BrowsingContext and one without it say the same
// bytes in the same context. A single tag prepares to itself.
inline nsCString StealthAcceptLanguageOfALoad(
    nsILoadInfo* aLoadInfo, const nsCString& aLanguageOverride) {
  nsCString language(aLanguageOverride);
  if (!aLoadInfo) {
    return language;
  }
  if (!StealthLoadHasABrowsingContext(aLoadInfo)) {
    nsIPrincipal* principal = aLoadInfo->TriggeringPrincipal();
    if (!principal || principal->IsSystemPrincipal() ||
        principal->GetIsExpandedPrincipal()) {
      return language;
    }
    auto declared = StaticPrefs::stealthfox_language_containers();
    if (!intl::ContainerLanguage(
            *declared, aLoadInfo->GetOriginAttributes().mUserContextId,
            language)) {
      return aLanguageOverride;
    }
  }
  nsCString prepared;
  nsresult rv = rust_prepare_accept_languages(&language, &prepared);
  MOZ_ASSERT(NS_SUCCEEDED(rv));
  (void)rv;
  return prepared;
}

}  // namespace mozilla::net

#endif  // NETWERK_PROTOCOL_HTTP_STEALTHLOADLANGUAGE_H_
