/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The tooltip of a page, mapped where the parent receives it (firefox-71 root,
// DESIGN-window-origin.md section 3).
//
// A content process sends the screen point of a tooltip (PBrowser::ShowTooltip,
// BrowserParent::RecvShowTooltip) to nsIXULBrowserWindow::showTooltip, which
// opens the tooltip popup on the REAL screen. The point is built on the
// declared window origin, so it is mapped back per tab:
// CanonicalBrowsingContext::StealthScreenXDevPxToReal and
// StealthScreenYDevPxToReal. The object of browser.js that implements
// nsIXULBrowserWindow lives in a chrome package that a page can load as a script
// (contentaccessible), so the map is not written there: AppWindow keeps this
// forwarder in front of it, in a file no page can read. The other two methods
// are forwarded as they are.
//
// Header-only and included by AppWindow.cpp alone.

#ifndef STEALTH_XUL_BROWSER_WINDOW_H_
#define STEALTH_XUL_BROWSER_WINDOW_H_

#include "mozilla/dom/BrowsingContext.h"
#include "mozilla/dom/CanonicalBrowsingContext.h"
#include "mozilla/dom/Element.h"
#include "nsCOMPtr.h"
#include "nsFrameLoaderOwner.h"
#include "nsIXULBrowserWindow.h"

class StealthTooltipMappedBrowserWindow final : public nsIXULBrowserWindow {
 public:
  NS_DECL_ISUPPORTS

  explicit StealthTooltipMappedBrowserWindow(nsIXULBrowserWindow* aReal)
      : mReal(aReal) {}

  NS_IMETHOD SetOverLink(const nsAString& aLink) override {
    return mReal->SetOverLink(aLink);
  }

  NS_IMETHOD ShowTooltip(int32_t aX, int32_t aY, const nsAString& aTooltip,
                         const nsAString& aDirection,
                         mozilla::dom::Element* aBrowser) override {
    int32_t x = aX;
    int32_t y = aY;
    RefPtr<nsFrameLoaderOwner> owner = do_QueryObject(aBrowser);
    RefPtr<mozilla::dom::BrowsingContext> context =
        owner ? owner->GetBrowsingContext() : nullptr;
    if (mozilla::dom::CanonicalBrowsingContext* canonical =
            context ? context->Canonical() : nullptr) {
      x = int32_t(canonical->StealthScreenXDevPxToReal(double(aX)));
      y = int32_t(canonical->StealthScreenYDevPxToReal(double(aY)));
    }
    return mReal->ShowTooltip(x, y, aTooltip, aDirection, aBrowser);
  }

  NS_IMETHOD HideTooltip() override { return mReal->HideTooltip(); }

 private:
  ~StealthTooltipMappedBrowserWindow() = default;

  nsCOMPtr<nsIXULBrowserWindow> mReal;
};

NS_IMPL_ISUPPORTS(StealthTooltipMappedBrowserWindow, nsIXULBrowserWindow)

// AppWindow::SetXULBrowserWindow: what the window keeps in place of aReal.
inline already_AddRefed<nsIXULBrowserWindow> StealthMapTooltipOfBrowserWindow(
    nsIXULBrowserWindow* aReal) {
  if (!aReal) {
    return nullptr;
  }
  nsCOMPtr<nsIXULBrowserWindow> mapped =
      new StealthTooltipMappedBrowserWindow(aReal);
  return mapped.forget();
}

#endif  // STEALTH_XUL_BROWSER_WINDOW_H_
