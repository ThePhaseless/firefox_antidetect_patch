/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsWindow.h"

#include "GtkCompositorWidget.h"
#include "StealthDeclarationGate.h"
#include "StealthFrameGtk.h"
#include "StealthFullscreen.h"
#include "StealthGtkWindow.h"
#include "nsIWidgetListener.h"

using namespace mozilla;

// Fullscreen on an X display with no window manager, the way the engine runs
// on Linux servers (Xvfb). GTK's fullscreen is a request to the window
// manager (_NET_WM_STATE_FULLSCREEN): with nobody to answer it,
// nsWindow::MakeFullScreen refuses, the DOM side completes anyway, and the
// widget stays in its old size mode. A page then read display-mode:
// fullscreen false, window.fullScreen false and an innerHeight that was the
// work area, where retail Windows (whose widget decides fullscreen itself)
// gives the screen. The decision is taken here, in front of Mozilla's own
// refusal, and only where that refusal would be its answer (an X display with
// no window manager), the way Windows and HeadlessWidget take it: the real X window is resized to the
// declared screen, the widget knows its new size at once (so AppWindow's
// fullscreen change, which compares the window with the screen, finishes
// without waiting), then the size mode changes and the listener hears it.
// Leaving restores the rectangle and the mode the window had. With the
// engine off, a window manager, or a kiosk monitor, it answers false and
// Mozilla's code runs.
bool StealthGtkWindow::StealthMakeFullScreenWithoutWM(nsWindow* aSelf,
                                                      bool aFullScreen) {
  if (!gfx::StealthEngineActive() || !aSelf->mShell ||
      aSelf->mKioskMonitor.isSome() ||
      !widget::StealthDisplayHasNoWindowManager()) {
    return false;
  }

  DesktopRect target;
  if (aFullScreen) {
    if (aSelf->mSizeMode == nsSizeMode_Fullscreen) {
      return true;
    }
    const Maybe<DesktopRect> declared =
        widget::StealthDeclaredFullscreenRect(*aSelf);
    if (!declared) {
      return false;
    }
    if (aSelf->mSizeMode != nsSizeMode_Minimized) {
      aSelf->mLastSizeModeBeforeFullscreen = aSelf->mSizeMode;
    }
    if (!aSelf->mSavedBounds) {
      aSelf->mSavedBounds = Some(nsWindow::FullscreenSavedState());
    }
    aSelf->mSavedBounds->windowRect =
        aSelf->GetScreenBounds() / aSelf->GetDesktopToDeviceScale();
    target = *declared;
  } else {
    if (aSelf->mSizeMode != nsSizeMode_Fullscreen || !aSelf->mSavedBounds) {
      return true;
    }
    target = aSelf->mSavedBounds->windowRect;
  }

  // No window manager stands between the request and the X server, so the
  // window is what was asked for: the widget's own rectangle follows now, as
  // NativeMoveResize does for the windows only we place (popups), and the
  // ConfigureNotify that arrives later finds nothing to change. The size mode
  // is the new one before the listener is told the new size: a fullscreen
  // window has no frame, so its client area is the screen.
  aSelf->mSizeMode = aFullScreen ? nsSizeMode_Fullscreen
                              : aSelf->mLastSizeModeBeforeFullscreen;
  aSelf->Resize(target, true);
  aSelf->mClientArea.SizeTo(aSelf->mLastSizeRequest);
  aSelf->mClientArea.MoveTo(aSelf->mLastMoveRequest);
  aSelf->NotifyWindowMoved(aSelf->mClientArea.TopLeft());
  aSelf->DispatchResized();

  if (aFullScreen) {
    aSelf->mSavedBounds->screenRect = target;
  }
  if (aSelf->mWidgetListener) {
    aSelf->mWidgetListener->SizeModeChanged(aSelf->mSizeMode);
  }
  if (aSelf->mCompositorWidgetDelegate) {
    aSelf->mCompositorWidgetDelegate->NotifyFullscreenChanged(aFullScreen);
  }
  return true;
}
