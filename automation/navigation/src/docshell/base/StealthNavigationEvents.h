/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthNavigationEvents_h
#define mozilla_dom_StealthNavigationEvents_h

#include <inttypes.h>

#include "MainThreadUtils.h"
#include "mozilla/Assertions.h"
#include "mozilla/Services.h"
#include "mozilla/dom/CanonicalBrowsingContext.h"
#include "mozilla/dom/ContentParent.h"
#include "nsCOMPtr.h"
#include "nsDocShellLoadState.h"
#include "nsIChannel.h"
#include "nsIObserverService.h"
#include "nsISupportsImpl.h"
#include "nsIViewSourceChannel.h"
#include "nsIWritablePropertyBag2.h"
#include "nsPrintfCString.h"
#include "nsString.h"

namespace mozilla::dom {

// Sends one observer notification of the navigation line. Nothing a page can
// see. Main thread only.
inline void StealthNotifyObservers(nsISupports* aSubject, const char* aTopic,
                                   const char16_t* aData) {
  MOZ_ASSERT(NS_IsMainThread());
  if (nsCOMPtr<nsIObserverService> observerService =
          mozilla::services::GetObserverService()) {
    observerService->NotifyObservers(aSubject, aTopic, aData);
  }
}

// Tells the automation layer (observer topic
// "juggler-navigation-started-browser") that a top-level load is about to
// start. The subject is the browsing context, the data is the load identifier
// of aLoadState as a decimal string. Call it right before the Mozilla
// CanonicalBrowsingContext::LoadURI(aLoadState, true) in LoadURI with
// LoadURIOptions, the entry point Juggler's Page.navigate uses
// (browsingContext.loadURI); Juggler listens only while that call runs. Main
// thread only.
//
// Header-only on purpose, so that docshell/base/moz.build needs no extra line:
// it is included from CanonicalBrowsingContext.cpp, and from
// netwerk/ipc/DocumentLoadListener.cpp by its path (it is not exported).
inline void StealthNotifyNavigationStarted(CanonicalBrowsingContext* aContext,
                                           nsDocShellLoadState* aLoadState) {
  MOZ_ASSERT(aContext);
  MOZ_ASSERT(aLoadState);
  StealthNotifyObservers(
      ToSupports(aContext), "juggler-navigation-started-browser",
      NS_ConvertASCIItoUTF16(
          nsPrintfCString("%" PRIu64, aLoadState->GetLoadIdentifier()))
          .get());
}

// Tells the automation layer (observer topic "juggler-navigation-moved") that
// the parent process decided that a document load leaves the docShell that
// started it: DocumentLoadListener::TriggerProcessSwitch, right before it
// disconnects the listeners of the old process. From that instant the stand-in
// of the request that docShell still holds counts for nothing (the Cancel it
// sends is ignored, the load goes on), so a stop of it by the old page is not
// the end of the navigation. The subject is the browsing context the load
// leaves (aContext, whose current process is aContentParent), the data is
// "<load identifier> <child id>" with the child id of aContentParent (the one
// the content process reads as Services.appinfo.uniqueProcessID; not the system
// pid, which a sandbox may show differently to the two sides), 0 when there is
// none: a docShell of the parent process is 0 on both sides. Nothing is told
// for a load that goes to a new tab (the old docShell cancels it for real) nor
// for an object load: the conditions are here, the call site is one line. Main
// thread only.
inline void StealthNotifyNavigationMoved(CanonicalBrowsingContext* aContext,
                                         ContentParent* aContentParent,
                                         uint64_t aLoadIdentifier,
                                         bool aIsDocumentLoad,
                                         bool aIsNewTab) {
  MOZ_ASSERT(aContext);
  if (!aIsDocumentLoad || aIsNewTab) {
    return;
  }
  uint64_t childId = aContentParent ? uint64_t(aContentParent->ChildID()) : 0;
  StealthNotifyObservers(
      ToSupports(aContext), "juggler-navigation-moved",
      NS_ConvertASCIItoUTF16(
          nsPrintfCString("%" PRIu64 " %" PRIu64, aLoadIdentifier, childId))
          .get());
}

// Tells the automation layer (observer topic "juggler-navigation-https-first-
// fallback") that the parent ends a document load HTTPS-First had upgraded and
// starts the same address over in http: DocumentLoadListener::
// MaybeHandleLoadErrorWithURIFixup, only on the HTTPS-First branch (not on a
// URI fixup of another kind). The subject is the browsing context, the data is
// "<load identifier> <load identifier of the fallback>". Main thread only.
inline void StealthNotifyHttpsFirstFallback(CanonicalBrowsingContext* aContext,
                                            uint64_t aLoadIdentifier,
                                            uint64_t aFallbackLoadIdentifier) {
  MOZ_ASSERT(aContext);
  StealthNotifyObservers(
      ToSupports(aContext), "juggler-navigation-https-first-fallback",
      NS_ConvertASCIItoUTF16(
          nsPrintfCString("%" PRIu64 " %" PRIu64, aLoadIdentifier,
                          aFallbackLoadIdentifier))
          .get());
}

// Writes the identifier of a document load on its channel, as a decimal string
// in the property "juggler.loadIdentifier", for the automation layer: the
// navigation id of the requests (juggler/NetworkObserver.js). Every channel
// that replaces this one (a redirect, an internal redirect, a service worker)
// gets the property from HttpBaseChannel::SetupReplacementChannel. A string
// because the properties of the channel cross to the content process, whose
// serializer has no 64-bit integer. A view-source channel has no properties of
// its own: they go on the channel it wraps, the one the automation layer sees.
// Call it on the channel of DocumentLoadListener::Open before AsyncOpen; an
// object load gets none.
inline void StealthSetLoadIdentifier(nsIChannel* aChannel, bool aIsDocumentLoad,
                                     uint64_t aLoadIdentifier) {
  if (!aIsDocumentLoad) {
    return;
  }
  nsCOMPtr<nsIChannel> channel = aChannel;
  if (nsCOMPtr<nsIViewSourceChannel> viewSource = do_QueryInterface(aChannel)) {
    channel = viewSource->GetInnerChannel();
  }
  if (nsCOMPtr<nsIWritablePropertyBag2> properties =
          do_QueryInterface(channel)) {
    properties->SetPropertyAsACString(
        u"juggler.loadIdentifier"_ns,
        nsPrintfCString("%" PRIu64, aLoadIdentifier));
  }
}

}  // namespace mozilla::dom

#endif  // mozilla_dom_StealthNavigationEvents_h
