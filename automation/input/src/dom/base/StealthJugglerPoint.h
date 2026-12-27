/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthJugglerPoint_h
#define StealthJugglerPoint_h

// The arithmetic of the point of an input event of Juggler (the mouse, the
// drag and the wheel doors of dom/base/StealthJugglerInput.h), apart from
// everything that needs a window: the point of the page in the child's own
// device pixels, and the CSS point that nsDOMWindowUtils::SendWheelEvent turns
// back into a given point of the widget. Header-only: the includers are the
// doors and the gtest.
//
// THE PAGE'S POINT IS CHILD SPACE. Juggler says where on the page an event is,
// in CSS pixels of the chrome relative to the <browser> (the page's CSS pixels
// times the zoom in effect). The door gives it device pixels as nsContentUtils::
// ToWidgetPoint does (CSS pixels to app units, then to device pixels, rounded),
// and BrowserParent::TransformChildToParent, in the same call that sends the
// event, gives it its place in the widget of the window. The parent hands the
// event to the child with the inverse of the same matrix
// (BrowserParent::TransformParentToChild), so the point the page receives is the
// one Juggler asked for, whatever the <browser> is doing in the chrome.

#include "Units.h"
#include "nsCoord.h"
#include "nsPoint.h"

namespace mozilla {

// A point in CSS pixels of the chrome, relative to the <browser>, in the device
// pixels of the chrome window: ToWidgetPoint with no offset (the chrome's
// visual viewport has no offset and no scale).
inline LayoutDeviceIntPoint StealthBrowserDevicePoint(
    const CSSPoint& aPoint, nscoord aAppUnitsPerDevPixel) {
  return LayoutDeviceIntPoint::FromAppUnitsRounded(CSSPoint::ToAppUnits(aPoint),
                                                   aAppUnitsPerDevPixel);
}

// The point of the widget in app units: the point that ToWidgetPoint rounds to
// device pixels.
inline nsPoint StealthDevicePointInAppUnits(const LayoutDeviceIntPoint& aPoint,
                                            nscoord aAppUnitsPerDevPixel) {
  return nsPoint(aPoint.x.value * aAppUnitsPerDevPixel,
                 aPoint.y.value * aAppUnitsPerDevPixel);
}

// The CSS point that nsContentUtils::ToWidgetPoint (CSS pixels to app units,
// plus aOffset, then LayoutToVisual and rounding to device pixels) turns into
// the point whose layout-space app units are aLayoutPoint. nsDOMWindowUtils::
// SendWheelEvent, Mozilla's own and unchanged, takes a CSS point and makes the
// widget point of it with ToWidgetPoint; the wheel door has the widget point
// already and hands it over in this form, so that the point the wheel event
// carries is exactly the one the door decided on.
inline CSSPoint StealthCssPointOfLayoutPoint(const nsPoint& aLayoutPoint,
                                             const nsPoint& aOffset) {
  return CSSPoint::FromAppUnits(aLayoutPoint - aOffset);
}

}  // namespace mozilla

#endif  // StealthJugglerPoint_h
