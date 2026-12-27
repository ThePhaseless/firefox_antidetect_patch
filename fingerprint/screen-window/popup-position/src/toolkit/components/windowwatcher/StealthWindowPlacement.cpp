/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthWindowPlacement.h"

#include <cmath>

#include "StealthDeclarationGate.h"
#include "mozilla/AppShutdown.h"
#include "mozilla/Assertions.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/Maybe.h"
#include "mozilla/Services.h"
#include "mozilla/StaticPrefs_layout.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/BrowsingContext.h"
#include "mozilla/dom/CanonicalBrowsingContext.h"
#include "mozilla/widget/StealthDeclaredFrame.h"
#include "nsCOMPtr.h"
#include "nsIAppWindow.h"
#include "nsIBaseWindow.h"
#include "nsIDocShellTreeOwner.h"
#include "nsIObserver.h"
#include "nsIObserverService.h"
#include "nsISimpleEnumerator.h"
#include "nsIWidget.h"
#include "nsIWindowMediator.h"
#include "nsServiceManagerUtils.h"
#include "nsTArray.h"
#include "nsTHashMap.h"

namespace mozilla {

namespace {

using PopupTable = nsTHashMap<nsUint64HashKey, gfx::StealthDeclaredPopup>;
StaticAutoPtr<PopupTable> sPopups;

// Drops what was kept for a context that has ended. A context is marked
// discarded before "browsing-context-discarded" is sent for it.
class PopupDiscardObserver final : public nsIObserver {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD Observe(nsISupports*, const char*, const char16_t*) override {
    if (!sPopups) {
      return NS_OK;
    }
    for (auto iter = sPopups->Iter(); !iter.Done(); iter.Next()) {
      RefPtr<dom::BrowsingContext> context =
          dom::BrowsingContext::Get(iter.Key());
      if (!context || context->IsDiscarded()) {
        iter.Remove();
      }
    }
    return NS_OK;
  }

 private:
  ~PopupDiscardObserver() = default;
};

NS_IMPL_ISUPPORTS(PopupDiscardObserver, nsIObserver)

// What the page asked for, as the declaration's request: CalcSizeSpec's desktop
// pixels are device pixels on Windows (the desktop-to-device scale is 1); the
// declared model is Windows.
gfx::StealthPopupRequest RequestOf(
    const StealthPopupFeatures& aFeatures,
    const DesktopToLayoutDeviceScale& aDesktopToDevice) {
  auto toDevice = [&](const Maybe<int32_t>& aDesktop) -> Maybe<int32_t> {
    if (!aDesktop) {
      return Nothing();
    }
    return Some(int32_t(std::lround(float(*aDesktop) * aDesktopToDevice.scale)));
  };
  gfx::StealthPopupRequest request;
  request.mLeft = toDevice(aFeatures.mLeft);
  request.mTop = toDevice(aFeatures.mTop);
  // SizeOpenedWindow gives an outer size priority over an inner one.
  request.mWidth = aFeatures.mOuterWidth ? aFeatures.mOuterWidth
                                         : aFeatures.mInnerWidth;
  request.mHeight = aFeatures.mOuterHeight ? aFeatures.mOuterHeight
                                           : aFeatures.mInnerHeight;
  request.mWidthIsInner =
      aFeatures.mOuterWidth.isNothing() && aFeatures.mInnerWidth.isSome();
  request.mHeightIsInner =
      aFeatures.mOuterHeight.isNothing() && aFeatures.mInnerHeight.isSome();
  return request;
}

// Declares the popup's position and outer size, stores it on its top browsing context and
// returns it. Everything read here is declared: the frame, the work area, the
// scale, and the positions the other browser windows were declared at. The
// real position of any window is never read, so on Linux the window manager's
// choice, and on Windows the host's screen, never reach the page. Nothing()
// (and nothing stored) when the window's browsing context is not there yet:
// the caller then falls back to Firefox's markup position, the guard.
Maybe<LayoutDeviceIntPoint> DeclarePopupPosition(nsIBaseWindow* aTreeOwnerAsWin,
                          const gfx::StealthPopupRequest& aRequest,
                          const gfx::StealthWindowFrame& aFrame) {
  const Maybe<LayoutDeviceIntRect> avail = gfx::StealthDeclaredAvailDeviceRect();
  const float scale = StaticPrefs::layout_css_devPixelsPerPx();
  if (!avail || !(scale > 0.0f)) {
    return Nothing();
  }
  nsCOMPtr<nsIDocShellTreeOwner> owner = do_QueryInterface(aTreeOwnerAsWin);
  if (!owner) {
    return Nothing();
  }
  RefPtr<dom::BrowsingContext> own;
  owner->GetPrimaryContentBrowsingContext(getter_AddRefs(own));
  if (!own) {
    return Nothing();
  }
  dom::BrowsingContext* ownTop = own->Top();

  // The other browser windows at their DECLARED positions: a popup where it was
  // declared at birth, any other (the maximized main window) at (-border,
  // -border). StaggerPosition looks at the same windows (AppWindow.cpp:1395).
  nsTArray<LayoutDeviceIntPoint> others;
  nsCOMPtr<nsIWindowMediator> mediator =
      do_GetService(NS_WINDOWMEDIATOR_CONTRACTID);
  if (mediator) {
    nsCOMPtr<nsISimpleEnumerator> windows;
    mediator->GetAppWindowEnumerator(u"navigator:browser",
                                     getter_AddRefs(windows));
    bool more = false;
    while (windows && NS_SUCCEEDED(windows->HasMoreElements(&more)) && more) {
      nsCOMPtr<nsISupports> next;
      windows->GetNext(getter_AddRefs(next));
      nsCOMPtr<nsIAppWindow> other = do_QueryInterface(next);
      if (!other) {
        continue;
      }
      RefPtr<dom::BrowsingContext> bc;
      other->GetPrimaryContentBrowsingContext(getter_AddRefs(bc));
      if (bc && bc->Top() == ownTop) {
        continue;  // this window
      }
      Maybe<LayoutDeviceIntPoint> declared;
      if (bc) {
        declared = gfx::StealthPopupOfContext(bc->Top()->Id()).mPosition;
      }
      others.AppendElement(declared ? *declared
                                    : LayoutDeviceIntPoint(-aFrame.mBorder,
                                                           -aFrame.mBorder));
    }
  }

  const LayoutDeviceIntPoint declared = gfx::StealthDeclaredPopupPosition(
      aRequest, aFrame, *avail, scale, others);
  // Its outer size is the sizing arithmetic on the declared frame and work
  // area (gfx::StealthPopupWindowSize): the position's clamp needs it before the
  // window is sized. A headless window is sized by Mozilla's own arithmetic on
  // the same inputs, and the page reads that real size.
  gfx::StealthDeclaredPopup popup;
  popup.mPosition = Some(declared);
  popup.mOuterSize =
      Some(gfx::StealthDeclaredPopupOuterSize(aRequest, aFrame, *avail, scale));
  gfx::StealthKeepPopup(own->Top()->Id(), popup);
  return Some(declared);
}

}  // namespace

namespace gfx {

StealthDeclaredPopup StealthPopupOfContext(uint64_t aContextId) {
  return sPopups ? sPopups->Get(aContextId) : StealthDeclaredPopup();
}

void StealthKeepPopup(uint64_t aContextId,
                      const StealthDeclaredPopup& aPopup) {
  RefPtr<dom::BrowsingContext> context = dom::BrowsingContext::Get(aContextId);
  if ((context && context->IsDiscarded()) ||
      AppShutdown::IsInOrBeyond(ShutdownPhase::XPCOMShutdownFinal)) {
    return;
  }
  if (!sPopups) {
    nsCOMPtr<nsIObserverService> observers = services::GetObserverService();
    if (!observers) {
      return;
    }
    RefPtr<PopupDiscardObserver> observer = new PopupDiscardObserver();
    observers->AddObserver(observer, "browsing-context-discarded", false);
    sPopups = new PopupTable();
    ClearOnShutdown(&sPopups);
  }
  sPopups->InsertOrUpdate(aContextId, aPopup);
}

}  // namespace gfx

void StealthPlacePopup(bool aIsCallerChrome, nsIBaseWindow* aTreeOwnerAsWin,
                       const StealthPopupFeatures& aFeatures,
                       DesktopIntCoord& aLeft, DesktopIntCoord& aTop,
                       bool& aPositionSpecified) {
  // Stealth: a window a PAGE opens is born at the position DECLARED for it,
  // not wherever the host puts it (70-known-bugs.md B258). The position is
  // Firefox's own rule on declared inputs: the markup's (4, 4), the stagger
  // among the declared positions of the other browser windows, the clamp into
  // the declared work area, and the page's own left/top when it gave them
  // (gfx::StealthDeclaredPopupPosition). A popup's screenX is its position, so
  // on Linux the window manager's choice and on a bare X server the absence of
  // one must not be it. Blocked here, at birth, so nothing corrects it
  // afterwards (engine rule 3). Chrome callers keep the stock behaviour.
  //
  // The real window is put at the same position, so the real and the declared
  // window agree.
  if (aIsCallerChrome) {
    return;
  }
  const Maybe<gfx::StealthWindowFrame> stealthFrame =
      gfx::StealthDeclaredWindowFrame();
  if (!stealthFrame) {
    return;
  }
  MOZ_ASSERT(aTreeOwnerAsWin);
  const DesktopToLayoutDeviceScale devToDesktop =
      aTreeOwnerAsWin->DevicePixelsPerDesktopPixel();
  // The REAL window goes to the DECLARED position, so the real window and the
  // declared one agree, the stagger included. Mozilla's own conversion is real
  // desktop = declared device / DevicePixelsPerDesktopPixel(), which is 1 on
  // Windows and on Xvfb (the core strips the GDK_* variables, core
  // environment.py:108-116), so the position is the same number on both sides.
  // SizeOpenedWindow's own clamp (nsWindowWatcher.cpp:2434-2452, the lines
  // after the hook) runs against that screen's work area, the declared one, and
  // leaves a window the declared rule already placed inside it. No clamp of
  // ours.
  //
  // Without the window's browsing context nothing is declared: the guard is
  // Firefox's markup position (4, 4), which is also what the declared side
  // reads when nothing is stored (StealthDeclaredWindowDimensions).
  const gfx::StealthPopupRequest request =
      RequestOf(aFeatures, devToDesktop);
  // A popup with no size and no position opens as the window store has it:
  // maximized, and SizeOpenedWindow neither sizes nor moves it. Its declared
  // window is the maximized one (declared here); Mozilla's positionSpecified,
  // left and top are kept, because a move would restore the headless window
  // to its normal size mode (HeadlessWidget::Move).
  if (gfx::StealthPopupOpensMaximized(request)) {
    DeclarePopupPosition(aTreeOwnerAsWin, request, *stealthFrame);
    return;
  }
  const LayoutDeviceIntPoint at =
      DeclarePopupPosition(aTreeOwnerAsWin, request, *stealthFrame)
          .valueOr(LayoutDeviceIntPoint(gfx::kStealthPopupXulPosition,
                                        gfx::kStealthPopupXulPosition));
  const nsCOMPtr<nsIWidget> mainWidget = aTreeOwnerAsWin->GetMainWidget();
  const DesktopIntPoint real = gfx::StealthRealPopupPosition(
      widget::StealthRealWindowOrigin(mainWidget, at, true));
  aLeft = real.x;
  aTop = real.y;
  aPositionSpecified = true;
}

}  // namespace mozilla
