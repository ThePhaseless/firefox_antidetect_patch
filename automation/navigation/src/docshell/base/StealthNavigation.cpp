/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthNavigation.h"

#include <inttypes.h>

#include "StealthNavigationEvents.h"
#include "mozilla/Assertions.h"
#include "nsCOMPtr.h"
#include "nsDocLoader.h"
#include "nsDocShell.h"
#include "nsDocShellLoadState.h"
#include "nsIContent.h"
#include "nsIURI.h"
#include "nsPrintfCString.h"
#include "nsString.h"

using mozilla::dom::StealthNotifyObservers;

StealthNavigationLoad::StealthNavigationLoad(nsDocShell* aDocShell,
                                             nsDocShellLoadState* aLoadState)
    : mDocShell(aDocShell),
      mLoadState(aLoadState),
      mNotify(!aLoadState->URI()->SchemeIs("javascript")) {
  if (!mNotify) {
    return;
  }
  MOZ_ASSERT(mDocShell);
  MOZ_ASSERT(mLoadState);
  // GetAsSupports is the static of nsDocLoader that nsDocShell inherits;
  // from outside nsDocShell it must be named through the class. Same pointer
  // as GetAsSupports(this) inside nsDocShell.
  StealthNotifyObservers(
      nsDocLoader::GetAsSupports(mDocShell),
      "juggler-navigation-started-renderer",
      NS_ConvertASCIItoUTF16(
          nsPrintfCString("%" PRIu64, mLoadState->GetLoadIdentifier()))
          .get());
}

void StealthNavigationLoad::Failed(nsresult aStatus) {
  if (!mNotify) {
    return;
  }
  StealthNotifyObservers(
      nsDocLoader::GetAsSupports(mDocShell),
      "juggler-navigation-failed-renderer",
      NS_ConvertASCIItoUTF16(
          nsPrintfCString("%" PRIu64 " %" PRIu32,
                          mLoadState->GetLoadIdentifier(),
                          static_cast<uint32_t>(aStatus)))
          .get());
}

StealthPlannedNavigation::StealthPlannedNavigation(nsIContent* aContent)
    : mContent(aContent) {
  StealthNotifyObservers(ToSupports(mContent), "juggler-link-click", nullptr);
}

void StealthPlannedNavigation::Done() {
  if (mNotified) {
    return;
  }
  mNotified = true;
  StealthNotifyObservers(ToSupports(mContent), "juggler-link-click-sync",
                         nullptr);
}
