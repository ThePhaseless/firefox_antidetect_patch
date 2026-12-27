/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The declared-to-real map of the chrome popups that content anchors on the
// screen; see StealthScreenToReal.h. The methods are the bodies of the
// [ChromeOnly] members that BrowsingContext.webidl registers on
// CanonicalBrowsingContext, and are called by the parent-side actors only.

#include "StealthScreenToReal.h"

#include "mozilla/AppUnits.h"
#include "StealthWindowOrigin.h"
#include "mozilla/dom/BrowserParent.h"
#include "mozilla/dom/CanonicalBrowsingContext.h"
#include "mozilla/dom/DOMRect.h"
#include "mozilla/dom/Document.h"
#include "mozilla/dom/DocumentInlines.h"
#include "mozilla/dom/Element.h"
#include "mozilla/dom/WindowGlobalParent.h"
#include "nsPresContext.h"

namespace mozilla {

void StealthMapDragRect(dom::WindowContext* aTopWindowContext,
                        LayoutDeviceIntRect* aRect) {
  dom::WindowGlobalParent* wgp =
      aTopWindowContext ? aTopWindowContext->Canonical() : nullptr;
  dom::BrowserParent* top =
      dom::StealthTopBrowserParent(wgp ? wgp->GetBrowserParent() : nullptr);
  if (!top) {
    return;
  }
  *aRect = StealthRealFromDeclaredDevRect(*aRect,
                                          StealthDeclaredMinusRealOrigin(top));
}

namespace dom {

namespace {

// The map of the tab that a BrowsingContext belongs to. A tab whose top
// document is not in a content process has no BrowserParent: its coordinates
// were never declared, so the map is the identity.
struct StealthScreenMap {
  LayoutDeviceIntPoint mDelta;
  // Device px per CSS px of the chrome page that hosts the tab: the unit of
  // getElementBoundingScreenRect (nsDOMWindowUtils::ToScreenRectInCSSUnits).
  double mDevPxPerCssPx = 1.0;
};

StealthScreenMap StealthScreenMapOf(CanonicalBrowsingContext* aContext) {
  StealthScreenMap map;
  // The BrowserParent that hosts this context's current window, which is the
  // one of a frame, in-process or out-of-process; StealthTopBrowserParent
  // takes it to the tab. The current window global stays set while a tab's
  // process switch is pending, which mCurrentBrowserParent does not.
  WindowGlobalParent* wgp = aContext->GetCurrentWindowGlobal();
  BrowserParent* browserParent = StealthTopBrowserParent(
      wgp ? wgp->GetBrowserParent() : aContext->GetBrowserParent());
  if (!browserParent) {
    return map;
  }
  map.mDelta = StealthDeclaredMinusRealOrigin(browserParent);
  Element* owner = browserParent->GetOwnerElement();
  Document* chromeDoc = owner ? owner->OwnerDoc() : nullptr;
  nsPresContext* presContext = chromeDoc ? chromeDoc->GetPresContext() : nullptr;
  if (presContext && presContext->AppUnitsPerDevPixel() > 0) {
    map.mDevPxPerCssPx = double(AppUnitsPerCSSPixel()) /
                         double(presContext->AppUnitsPerDevPixel());
  }
  return map;
}

}  // namespace

already_AddRefed<DOMRectReadOnly>
CanonicalBrowsingContext::StealthScreenRectToReal(DOMRectReadOnly& aRect) {
  const StealthScreenMap map = StealthScreenMapOf(this);
  return MakeAndAddRef<DOMRectReadOnly>(
      GetParentObject(),
      StealthRealFromDeclaredCssPx(aRect.X(), map.mDelta.x, map.mDevPxPerCssPx),
      StealthRealFromDeclaredCssPx(aRect.Y(), map.mDelta.y, map.mDevPxPerCssPx),
      aRect.Width(), aRect.Height());
}

double CanonicalBrowsingContext::StealthScreenXDevPxToReal(double aXDevPx) {
  return StealthRealFromDeclaredDevPx(aXDevPx,
                                      StealthScreenMapOf(this).mDelta.x);
}

double CanonicalBrowsingContext::StealthScreenYDevPxToReal(double aYDevPx) {
  return StealthRealFromDeclaredDevPx(aYDevPx,
                                      StealthScreenMapOf(this).mDelta.y);
}

void CanonicalBrowsingContext::StealthWindowFollowsViewport(bool aClientChose,
                                                           bool aCompact) {
  // A popup declares an outer size at birth and when its page asks for one. A
  // viewport the client sets resizes the real window from the browser window,
  // so the declared one is the client plus the declared frame again, as
  // StealthDeclaredWindowDimensions answers with no size of its own. Called
  // before the resize: the client is still the old one, and a page reads the
  // same window until the new client arrives.
  gfx::StealthDeclaredPopup popup = gfx::StealthPopupOfContext(Top()->Id());
  popup.mOuterSize = Nothing();
  gfx::StealthKeepPopup(Top()->Id(), popup);
  // A browser window a client gave a viewport is a restored one, as a user's
  // window is once it is no longer maximized. The default viewport the core
  // declares is the maximized content itself and restores nothing.
  if (aClientChose) {
    const uint64_t chrome =
        Top()->Canonical()->TopCrossChromeBoundary()->Id();
    gfx::StealthDeclaredPopup window = gfx::StealthPopupOfContext(chrome);
    window.mRestored = true;
    window.mWasCompact = aCompact;
    gfx::StealthKeepPopup(chrome, window);
  }
}

}  // namespace dom
}  // namespace mozilla
