/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthFrameGtk.h"

#include "StealthCoreOwnedDisplay.h"
#include "StealthDeclarationGate.h"
#include "StealthGtkWindow.h"
#include "WidgetUtilsGtk.h"
#include "gfxPlatform.h"
#include "mozilla/widget/StealthDeclaredFrame.h"
#include "nsIWidgetListener.h"
#include "nsWindow.h"

#ifdef MOZ_X11
#  include <gdk/gdkx.h>
#endif

using namespace mozilla;

namespace mozilla::widget {

bool StealthDisplayHasNoWindowManager() {
#ifdef MOZ_X11
  // The question the drag code of nsWindow.cpp asks: a window manager publishes
  // on the root window the EWMH states it honours. A Wayland session always has
  // a compositor.
  return GdkIsX11Display() &&
         !gdk_x11_screen_supports_net_wm_hint(
             gdk_screen_get_default(),
             gdk_atom_intern("_NET_WM_STATE", FALSE));
#else
  return false;
#endif
}

bool StealthGtkHasDeclaredFrame(nsWindow* aWindow) {
  return StealthHasDeclaredFrame(aWindow) &&
         (StealthDisplayIsCoreOwned() ||
          StealthGtkWindow::StealthNoWindowManager(aWindow));
}

// With or without a window manager the formula is this one: under static
// gravity the position asked is that of the client area, so a manager's
// decoration goes around it and does not move it. A headless widget is not an
// nsWindow and has no X window.
LayoutDeviceIntPoint StealthRealWindowOrigin(
    nsIWidget* aWidget, const LayoutDeviceIntPoint& aDeclared, bool aPopup) {
  const Maybe<gfx::StealthWindowFrame> frame = gfx::StealthDeclaredWindowFrame();
  if (!frame || !aWidget || gfxPlatform::IsHeadless() ||
      !widget::StealthGtkHasDeclaredFrame(static_cast<nsWindow*>(aWidget))) {
    return aDeclared;
  }
  return gfx::StealthDeclaredClientOrigin(
      *frame, aPopup ? Some(aDeclared) : Nothing(), false);
}

}  // namespace mozilla::widget

// Asked once, at the first question of the window, and kept for its life: a
// window manager that starts later does not move a live window from the
// declared frame to its own. A window born after it asks again. A window under
// the declared frame takes static gravity here, once: it asks a window manager
// that starts later to leave the client area where it is (ICCCM 4.1.2.3), and
// with no window manager it changes nothing.
bool StealthGtkWindow::StealthNoWindowManager(nsWindow* aSelf) {
  if (!aSelf->mStealth.mNoWindowManager) {
    aSelf->mStealth.mNoWindowManager =
        Some(widget::StealthDisplayHasNoWindowManager());
    if (aSelf->mShell && widget::StealthGtkHasDeclaredFrame(aSelf)) {
      gtk_window_set_gravity(GTK_WINDOW(aSelf->mShell), GDK_GRAVITY_STATIC);
    }
  }
  return *aSelf->mStealth.mNoWindowManager;
}

// Under the declared frame the X window is the window and the margin to its
// client area is zero, also when a window manager starts later and draws a
// decoration around it: Mozilla's answer would take the host's decoration into
// the margin, and a page would read it in outerWidth, innerWidth and screenX.
bool StealthGtkWindow::StealthFrameBounds(
    const nsWindow* aSelf, mozilla::DesktopIntRect* aClientArea) {
  if (!widget::StealthGtkHasDeclaredFrame(const_cast<nsWindow*>(aSelf))) {
    return false;
  }
  GdkWindow* toplevel = aSelf->GetToplevelGdkWindow();
  GdkRectangle b{0};
  gdk_window_get_geometry(toplevel, nullptr, nullptr, &b.width, &b.height);
  gdk_window_get_origin(toplevel, &b.x, &b.y);
  *aClientArea = mozilla::DesktopIntRect(b.x, b.y, b.width, b.height);
  return true;
}

// Maximize on the display the core started, beside the fullscreen of
// StealthFullscreenGtk.cpp. gtk_window_maximize is a request to the window
// manager (_NET_WM_STATE_MAXIMIZED_*): with nobody to answer it the window
// stays as it was and its size mode stays normal, where a maximized Windows
// window is the declared maximized window (the declared work area plus a border
// on each side, at (-border, -border)). The decision is taken here, where it
// would be refused: the real X window is resized and moved to the declared
// rectangle, the widget knows its new rectangle at once, then the size mode
// changes and the listener hears it. Leaving restores the rectangle the window
// had. With the engine off, or on a display with a window manager that the core
// does not own, Mozilla's call.
//
// A window that is not shown yet only records the request
// (aSelf->mStealth.mMaximizeOnShow) and keeps its bounds: AppWindow sets the size mode
// before the window is shown and reads the window's size back to fill the
// dimension a page's window.open did not give, and Windows records the mode of
// a hidden window without resizing it. nsWindow::Show applies the record.
void StealthGtkWindow::StealthMaximize(nsWindow* aSelf, GtkWindow* aWindow) {
  if (!StealthMaximizeWithoutWM(aSelf, true)) {
    gtk_window_maximize(aWindow);
  }
}

void StealthGtkWindow::StealthUnmaximize(nsWindow* aSelf,
                                          GtkWindow* aWindow) {
  if (!StealthMaximizeWithoutWM(aSelf, false)) {
    gtk_window_unmaximize(aWindow);
  }
}

bool StealthGtkWindow::StealthMaximizeWithoutWM(nsWindow* aSelf,
                                                bool aMaximize) {
  if (!aSelf->mShell || aSelf->mKioskMonitor.isSome() ||
      !widget::StealthGtkHasDeclaredFrame(aSelf)) {
    return false;
  }
  const Maybe<LayoutDeviceIntRect> declared =
      gfx::StealthDeclaredMaximizedWindow();
  if (!declared) {
    return false;
  }

  const DesktopToLayoutDeviceScale scale = aSelf->GetDesktopToDeviceScale();
  DesktopRect target;
  nsSizeMode newMode;
  if (aMaximize) {
    if (aSelf->mSizeMode == nsSizeMode_Maximized) {
      return true;
    }
    if (aSelf->mSizeMode != nsSizeMode_Normal) {
      // A fullscreen or minimized window: the request is Mozilla's, which
      // no window manager answers.
      return false;
    }
    if (!aSelf->mIsShown) {
      aSelf->mStealth.mMaximizeOnShow = true;
      return true;
    }
    aSelf->mStealth.mRestoreRect = Some(aSelf->GetScreenBounds() / scale);
    const LayoutDeviceIntPoint origin =
        widget::StealthRealWindowOrigin(
            aSelf, declared->TopLeft(),
            !widget::StealthWidgetHasCustomTitlebar(aSelf));
    target = LayoutDeviceIntRect(origin, declared->Size()) / scale;
    newMode = nsSizeMode_Maximized;
  } else {
    if (aSelf->mStealth.mMaximizeOnShow) {
      // The record of a maximize asked before the window was shown: forget it
      // and let the last request be the normal one, so that Mozilla's
      // SetSizeMode, which asks whether a request is in flight
      // (mSizeMode != mLastSizeModeRequest) and then deiconifies and presents
      // the window, finds none and keeps the hidden window hidden.
      aSelf->mStealth.mMaximizeOnShow = false;
      aSelf->mLastSizeModeRequest = nsSizeMode_Normal;
    }
    if (aSelf->mSizeMode != nsSizeMode_Maximized) {
      return true;
    }
    target =
        aSelf->mStealth.mRestoreRect.valueOr(aSelf->GetScreenBounds() / scale);
    aSelf->mStealth.mRestoreRect.reset();
    newMode = nsSizeMode_Normal;
  }

  // No window manager stands between the request and the X server, so the
  // window is what was asked for: the widget's own rectangle follows now, as
  // NativeMoveResize does for the windows only we place (popups), and the
  // ConfigureNotify that arrives later finds nothing to change. The size mode
  // is the new one before the listener is told the new size: the client area
  // it gets is the window minus the margin of the mode the window is in.
  aSelf->mSizeMode = newMode;
  aSelf->Resize(target, true);
  aSelf->mClientArea.SizeTo(aSelf->mLastSizeRequest);
  aSelf->mClientArea.MoveTo(aSelf->mLastMoveRequest);
  aSelf->NotifyWindowMoved(aSelf->mClientArea.TopLeft());
  aSelf->DispatchResized();

  if (aSelf->mWidgetListener) {
    aSelf->mWidgetListener->SizeModeChanged(aSelf->mSizeMode);
  }
  return true;
}

// The two moments the size mode of a window on the core's display is
// settled where Mozilla's code does not: nsWindow::Show (aMove false) applies a
// maximize that was asked before the window was shown, and nsWindow::Move
// (aMove true) leaves the maximized or fullscreen mode first, as the Windows
// widget does, since nobody else would restore the window the move is for.
void StealthGtkWindow::StealthDeferredSizeMode(nsWindow* aSelf, bool aMove) {
  if (aMove) {
    if (!aSelf->IsTopLevelWidget() ||
        !widget::StealthGtkHasDeclaredFrame(aSelf)) {
      return;
    }
    if (!aSelf->mIsShown && aSelf->mStealth.mMaximizeOnShow) {
      // A hidden window only has the record of a maximize (Windows records the
      // mode of a hidden window and shows nothing): forget it. SetSizeMode
      // would also present the window, before its size is settled.
      aSelf->mStealth.mMaximizeOnShow = false;
      aSelf->mLastSizeModeRequest = nsSizeMode_Normal;
    } else if (aSelf->mSizeMode != nsSizeMode_Normal) {
      aSelf->SetSizeMode(nsSizeMode_Normal);
    }
    return;
  }
  if (aSelf->mIsShown && aSelf->mStealth.mMaximizeOnShow) {
    aSelf->mStealth.mMaximizeOnShow = false;
    if (aSelf->mSizeMode == nsSizeMode_Normal) {
      StealthMaximizeWithoutWM(aSelf, true);
    }
  }
}

// nsIWidget::PersistClientBounds: whether the sizes AppWindow stores and
// restores are client sizes, which GTK answers yes to. A window with a declared
// frame stores the window's own size, the outer size a Windows window has
// (GetBounds), so AppWindow's GetOuterToInner*Difference must be the frame's
// and not zero: ConvertWindowSize and SavePersistentAttributes then run as
// they do on Windows, and SizeShell no longer adds the margin to a size that
// already has it.
bool StealthGtkWindow::StealthPersistClientBounds(const nsWindow* aSelf,
                                                  bool aMozillaAnswer) {
  return aMozillaAnswer &&
         !widget::StealthGtkHasDeclaredFrame(const_cast<nsWindow*>(aSelf));
}
