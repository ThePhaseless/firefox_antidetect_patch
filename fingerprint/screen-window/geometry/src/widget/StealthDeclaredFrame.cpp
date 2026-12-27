/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthDeclaredFrame.h"

#include <algorithm>

#include "StealthDeclarationGate.h"
#include "nsIAppWindow.h"
#include "nsIWebBrowserChrome.h"
#include "nsIWidget.h"
#include "nsIWidgetListener.h"

namespace mozilla::widget {

bool StealthHasDeclaredFrame(nsIWidget* aWidget) {
  if (!gfx::StealthEngineActive()) {
    return false;
  }
  // The widgets that have a window frame: the top-level windows and the
  // dialogs. A popup (a menu, a tooltip), a child and the invisible window are
  // drawn without one.
  const auto type = aWidget->GetWindowType();
  return type == WindowType::TopLevel || type == WindowType::Dialog;
}

bool StealthWidgetHasCustomTitlebar(nsIWidget* aWidget) {
  // The same flags are what the window was created with, known before its
  // document, so the margin is the same from the first size on.
  nsIWidgetListener* listener = aWidget->GetWidgetListener();
  nsIAppWindow* appWindow = listener ? listener->GetAppWindow() : nullptr;
  if (!appWindow) {
    return false;
  }
  uint32_t flags = 0;
  if (NS_FAILED(appWindow->GetChromeFlags(&flags))) {
    return false;
  }
  return !!(flags & nsIWebBrowserChrome::CHROME_TOOLBAR);
}

Maybe<LayoutDeviceIntMargin> StealthDeclaredFrameMargin(
    nsIWidget* aWidget, nsSizeMode aMode, bool aCustomTitlebar) {
  if (!StealthHasDeclaredFrame(aWidget)) {
    return Nothing();
  }
  const Maybe<gfx::StealthWindowFrame> frame = gfx::StealthDeclaredWindowFrame();
  if (!frame) {
    return Nothing();
  }
  if (aMode == nsSizeMode_Normal) {
    return Some(
        gfx::StealthDeclaredClientToWindowMargin(*frame, aCustomTitlebar));
  }
  if (aMode == nsSizeMode_Maximized) {
    return Some(gfx::StealthDeclaredMaximizedClientToWindowMargin(
        *frame, aCustomTitlebar));
  }
  // A fullscreen window fills the screen and has no margin.
  return Some(LayoutDeviceIntMargin());
}

LayoutDeviceIntMargin StealthClientToWindowMargin(
    nsIWidget* aWidget, const LayoutDeviceIntMargin& aMozilla) {
  if (!StealthHasDeclaredFrame(aWidget)) {
    return aMozilla;
  }
  return StealthDeclaredFrameMargin(aWidget, nsSizeMode_Normal,
                                    StealthWidgetHasCustomTitlebar(aWidget))
      .valueOr(aMozilla);
}

LayoutDeviceIntSize StealthClientSizeWithin(
    const LayoutDeviceIntSize& aBounds, const LayoutDeviceIntMargin& aMargin) {
  return LayoutDeviceIntSize(
      std::max(0, aBounds.width - aMargin.LeftRight()),
      std::max(0, aBounds.height - aMargin.TopBottom()));
}

LayoutDeviceIntMargin StealthDeclaredClientMargin(nsIWidget* aWidget) {
  if (!StealthHasDeclaredFrame(aWidget)) {
    return LayoutDeviceIntMargin();
  }
  return StealthDeclaredFrameMargin(aWidget, aWidget->SizeMode(),
                                    StealthWidgetHasCustomTitlebar(aWidget))
      .valueOr(LayoutDeviceIntMargin());
}

LayoutDeviceIntSize StealthDeclaredClientSize(
    nsIWidget* aWidget, const LayoutDeviceIntSize& aBounds) {
  if (!StealthHasDeclaredFrame(aWidget)) {
    return aBounds;
  }
  return StealthClientSizeWithin(aBounds, StealthDeclaredClientMargin(aWidget));
}

LayoutDeviceIntRect StealthDeclaredClientBounds(
    nsIWidget* aWidget, const LayoutDeviceIntRect& aBounds) {
  if (!StealthHasDeclaredFrame(aWidget)) {
    return aBounds;
  }
  return LayoutDeviceIntRect(
      aBounds.TopLeft(),
      StealthClientSizeWithin(aBounds.Size(),
                              StealthDeclaredClientMargin(aWidget)));
}

#ifndef MOZ_WIDGET_GTK
LayoutDeviceIntPoint StealthRealWindowOrigin(
    nsIWidget* aWidget, const LayoutDeviceIntPoint& aDeclared, bool aPopup) {
  return aDeclared;
}
#endif

void StealthClampConstraintsToDeclaredMinimum(nsIWidget* aWidget,
                                              SizeConstraints& aConstraints) {
  const Maybe<gfx::StealthWindowFrame> frame = gfx::StealthDeclaredWindowFrame();
  if (!frame || !StealthHasDeclaredFrame(aWidget)) {
    return;
  }
  const double scale = aWidget->GetDesktopToDeviceScale().scale;
  aConstraints.mMinSize.width =
      std::max(aConstraints.mMinSize.width,
               NSToIntRound(frame->mMinTrackWidth / scale));
  aConstraints.mMinSize.height =
      std::max(aConstraints.mMinSize.height,
               NSToIntRound(frame->mMinTrackHeight / scale));
}

void StealthClampToDeclaredClientMinimum(nsIWidget* aWidget, int32_t* aWidth,
                                         int32_t* aHeight) {
  const Maybe<gfx::StealthWindowFrame> frame = gfx::StealthDeclaredWindowFrame();
  if (!frame || !StealthHasDeclaredFrame(aWidget)) {
    return;
  }
  const LayoutDeviceIntSize client = StealthDeclaredClientSize(
      aWidget, LayoutDeviceIntSize(frame->mMinTrackWidth,
                                   frame->mMinTrackHeight));
  *aWidth = std::max(*aWidth, client.width);
  *aHeight = std::max(*aHeight, client.height);
}

}  // namespace mozilla::widget
