/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_widget_StealthDeclaredFrame_h
#define mozilla_widget_StealthDeclaredFrame_h

// The frame of a top-level window is the declared Windows frame, on every
// platform and in every widget. A widget gets its frame (the margin from the
// window to its client area, the size of the window when it is maximized) from
// the host: a real Windows window from DefWindowProc and AdjustWindowRectEx at
// the host's DPI, a real GTK window from the window manager. Every size Firefox derives
// from "the window minus its frame" (SizeShell, SizeOpenedWindow,
// SizeShellToWithLimit, the size constraints, the client size the listener is
// told) then ran on the host's frame, or on a frame of zero. Here the margin is
// the one the core declares for Windows, and a window has ONE client area: its
// bounds minus that margin, the margin of the size mode it is in. Every reader
// gets it: the listener and the compositor widget are told its size, and the
// getters of the widget (GetClientBounds, GetClientOffset,
// NormalSizeModeClientToWindowMargin) answer it.
//
// The margin, in device pixels, from the declared frame (border b, popup client
// top t): (t, b, b, b) for a window without a custom titlebar (a popup), in the
// normal and the maximized size mode; (0, b, b, b) normal and (b, b, b, b)
// maximized for a window with a custom titlebar; none in fullscreen.
//
// With the engine off, or for a widget that is not a top-level window or a
// dialog, each answer is Mozilla's value.
//
// Each platform's own widget calls these where Firefox reads the host
// (widget/windows/StealthDeclaredFrameWin.h, widget/gtk/StealthFrameGtk.h).

#include "Units.h"
#include "mozilla/Maybe.h"
#include "nsIWidgetListener.h"  // nsSizeMode

class nsIWidget;

namespace mozilla::widget {

struct SizeConstraints;

// The smallest size a window with a caption may take is Windows' minimum track
// size at the declared scale (StealthWindowFrame::mMinTrackWidth/Height), not
// the host's and not GTK's or the headless widget's none. A real Windows window
// gets it in widget/windows/StealthDeclaredFrameWin.h. The two functions below
// do nothing when aWidget has no declared frame (StealthHasDeclaredFrame).

// A widget whose window is the outer window (GTK on a display the core owns):
// raises the minimum of aConstraints, desktop pixels of outer sizes, to the
// declared one.
void StealthClampConstraintsToDeclaredMinimum(nsIWidget* aWidget,
                                              SizeConstraints& aConstraints);

// A widget whose window is its client area (headless): raises *aWidth and
// *aHeight, device pixels, to the declared minimum less the frame of a popup.
void StealthClampToDeclaredClientMinimum(nsIWidget* aWidget, int32_t* aWidth,
                                         int32_t* aHeight);

// Whether aWidget has a declared window frame: the engine is on and the widget
// is a top-level window or a dialog. A popup (a menu, a tooltip), a child and
// the invisible window are drawn without a window frame.
bool StealthHasDeclaredFrame(nsIWidget* aWidget);

// Whether the window is one that has the custom titlebar, as far as the chrome
// flags it was created with say (known before its document): browser.xhtml asks
// for it, a window a page opens as a popup never has it (CHROME_MINIMAL_POPUP).
// A platform whose widget knows its own state (Windows: mCustomNonClient) passes
// that state to StealthDeclaredFrameMargin instead.
bool StealthWidgetHasCustomTitlebar(nsIWidget* aWidget);

// The margin from the window to its client area, in device pixels, in size mode
// aMode: the normal margin in the normal size mode, the maximized margin (a
// border on every side, a caption on a window without a custom titlebar) when
// maximized, none otherwise (fullscreen, minimized). Nothing() when aWidget has
// no declared frame (StealthHasDeclaredFrame): the caller keeps Mozilla's value.
Maybe<LayoutDeviceIntMargin> StealthDeclaredFrameMargin(
    nsIWidget* aWidget, nsSizeMode aMode, bool aCustomTitlebar);

// NormalSizeModeClientToWindowMargin (and with it
// nsIWidget::NormalSizeModeClientToWindowSizeDifference): the margin the
// widget's own answer gave (aMozilla), or the declared frame's.
LayoutDeviceIntMargin StealthClientToWindowMargin(
    nsIWidget* aWidget, const LayoutDeviceIntMargin& aMozilla);

// The margin from the window to its client area in the size mode the widget is
// in, the custom titlebar read from the chrome flags. None for a widget that is
// not a declared frame. The one margin the listener's size and GetClientBounds'
// size of a widget whose own window is all client area are made from (a GTK
// window with no window manager). Its position is never declared here: the
// window's origin is the client area's origin and GetClientOffset is
// Mozilla's, 0; the declared client offset reaches a page only through
// StealthDeclaredWindowDimensions.
LayoutDeviceIntMargin StealthDeclaredClientMargin(nsIWidget* aWidget);

// The size the listener and the compositor widget are told, aBounds (the
// window) as Mozilla has it, minus StealthDeclaredClientMargin.
LayoutDeviceIntSize StealthDeclaredClientSize(
    nsIWidget* aWidget, const LayoutDeviceIntSize& aBounds);

// aBounds (the window) with the size of StealthDeclaredClientSize and the
// origin of aBounds: Mozilla's, since nothing draws a frame around the window.
LayoutDeviceIntRect StealthDeclaredClientBounds(
    nsIWidget* aWidget, const LayoutDeviceIntRect& aBounds);

// The client area of a window of aBounds: aBounds minus aMargin, and never
// negative. Pure.
LayoutDeviceIntSize StealthClientSizeWithin(
    const LayoutDeviceIntSize& aBounds, const LayoutDeviceIntMargin& aMargin);

// Where the real window of a declared window goes, for the declared top-left of
// its outer rect (device pixels). A Windows window has its non-client border,
// so the two are the same place. A GTK window under the declared frame has
// none: the X window is the client area, and it goes to the declared client
// origin (StealthDeclaredClientOrigin). The page reads that place, Mozilla's
// code reads it from the widget, and a native popup opens against it. Every
// position given to such a window as an absolute one passes here: the
// maximize and the placement of a popup; a later move is relative to it
// (StealthRealOuterRequest) and a restore returns to it.
LayoutDeviceIntPoint StealthRealWindowOrigin(
    nsIWidget* aWidget, const LayoutDeviceIntPoint& aDeclared, bool aPopup);

}  // namespace mozilla::widget

#endif  // mozilla_widget_StealthDeclaredFrame_h
