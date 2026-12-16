/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef StealthJugglerRollup_h
#define StealthJugglerRollup_h

// What a popup of the browser window (the select dropdown, a context menu) does
// with a mouse press and with a wheel that Juggler sends (a panel of the
// browser's own UI, a doorhanger or the autocomplete list, takes no part: see
// mTakesPart): the
// decision of nsWindow::DealWithPopups (widget/windows/nsWindow.cpp),
// the glue the platform's window procedure runs before it processes a mouse
// message. A real mouse reaches the popup manager through it; an event that
// Juggler hands to the widget never passes the window procedure, so the door
// (StealthJugglerInput.h) runs the same decision on the same Mozilla object,
// the rollup listener (nsXULPopupManager).
//
// The decision is a function of the listener and of the geometry of each popup
// widget (its screen rectangle and whether its popup is open), which the
// caller reads (`aGeometryOf`), so that a test can give both without a window.
// Header-only: the includers are the door and the gtest.

#include <cstdint>

#include "Units.h"
#include "mozilla/widget/InitData.h"
#include "mozilla/widget/nsAutoRollup.h"
#include "nsIRollupListener.h"
#include "nsIWidget.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsTArray.h"

namespace mozilla {

struct StealthMouseRollup {
  // The popup widget whose screen bounds hold the point: the event is
  // dispatched at it (as the window under the pointer receives a real one),
  // and a press there rolls nothing up. Null when the point is outside every
  // popup: the event goes to the window as before.
  nsIWidget* mPopup = nullptr;
  // The rollup consumed the press: it is not dispatched.
  bool mConsumed = false;
};

// STEALTH-MIRROR(popup-takes-part) nsXULPopupManager::ShouldRollupOnMouseWheelEvent and ShouldConsumeOnMouseWheelEvent, nsXULPopupManager.cpp:506-549 at FIREFOX_159_0_RELEASE
// Whether a popup takes part in Juggler's input path, from the popup's own type
// as Mozilla describes it (nsMenuPopupFrame::GetPopupType, set in
// nsMenuPopupFrame::Init, nsMenuPopupFrame.cpp:176-185). Only a popup that the
// page itself opened takes part: a menu, which is the select dropdown
// (ContentSelectDropdownPopup, opened for the page's <select>) and the page's
// context menu. Every panel is the browser's own UI and takes no part, whatever
// its type attribute: the notification and arrow panels (the doorhanger), and
// the autocomplete list (#PopupAutoComplete), which Firefox opens on its own
// for the login and form-history of a focused field
// (LoginManagerChild.sys.mjs #onUsernameFocus, FormAutofillChild), and is the
// one popup of the datalist too, so the popup does not tell a datalist from a
// login list (the two share the panel, and the list mixes them). Stock
// Playwright sends a press over such a panel to the page, so the press goes
// to the page here too; the rollup of the panel still runs on a press outside
// it. A tooltip does not take part.
inline bool StealthPopupTakesPart(widget::PopupType aType) {
  return aType == widget::PopupType::Menu;
}

// What the door reads of a popup widget: the screen rectangle of the widget,
// whether its popup is open, and whether it takes part in Juggler's input path.
//
// STEALTH-MIRROR(getvisiblepopups) nsXULPopupManager::GetVisiblePopups, nsXULPopupManager.cpp:1971-1976 at FIREFOX_159_0_RELEASE
// Mozilla's own hit test (nsLayoutUtils::GetPopupFrameForPoint, which
// PresShell uses to route an event) counts only the popups that are open and
// visible (nsMenuPopupFrame::IsVisible: ePopupVisible or ePopupShown).
// The rollup listener answers more: nsXULPopupManager::GetRollupItem skips only
// ePopupInvisible, so a popup that is still opening (showing, positioning,
// opening) or is in its hiding animation is returned with a widget whose
// bounds catch up only at the next refresh tick. mOpen is that visibility.
//
// mTakesPart is true for the popups that the page opened (the select dropdown
// and the menus); the door reads it from the popup's own type
// (StealthPopupTakesPart above, which StealthJugglerInput.h calls). A popup
// that does not take part (a notification or arrow panel, the autocomplete
// list, any other panel, a tooltip) holds no point for the inside test, so a press over it goes to the page as stock Playwright
// sends it, and its rollup is never consumed nor does it consume the wheel. A press outside still rolls it up, as
// DealWithPopups does for a real press (the popup is what the rollup closes).
struct StealthPopupGeometry {
  bool mOpen = false;
  bool mTakesPart = true;
  LayoutDeviceIntRect mBounds;
};

// STEALTH-MIRROR(eventisinsidewindow) nsWindow::EventIsInsideWindow, nsWindow.cpp:7584-7607 at FIREFOX_159_0_RELEASE
// The window's rectangle in screen coordinates against the point, PtInRect's
// half-open rectangle (left and top in, right and bottom out), which is
// LayoutDeviceIntRect::Contains. The input region margin of the platform's
// window is not read: nsIWidget does not expose it, and the select dropdown
// and the menus that Juggler meets have none. A popup that is not open, or that
// takes no part, is not there for this test (see StealthPopupGeometry): the
// point is not inside it, whatever its rectangle holds.
inline bool StealthPointInsidePopup(const StealthPopupGeometry& aPopup,
                                    const LayoutDeviceIntPoint& aScreenPoint) {
  return aPopup.mOpen && aPopup.mTakesPart &&
         aPopup.mBounds.Contains(aScreenPoint);
}

// STEALTH-MIRROR(getpopupstorollup) nsWindow::GetPopupsToRollup, nsWindow.cpp:7610-7635 at FIREFOX_159_0_RELEASE
// Menus have submenus, and a point in a menu of the chain must not roll up the
// ones of its own type: false when the point is in a popup of the same type as
// the topmost (nothing rolls up, and aPopupWidget is that popup); otherwise
// true with the count of popups to roll up (all of them, or only those of the
// topmost's type when the point is in a menu higher in the chain, which is
// then aPopupWidget).
template <typename GeometryOf>
inline bool StealthPopupsToRollup(nsIRollupListener* aListener,
                                  const LayoutDeviceIntPoint& aScreenPoint,
                                  GeometryOf&& aGeometryOf, uint32_t* aCount,
                                  nsIWidget** aPopupWidget) {
  *aCount = UINT32_MAX;
  AutoTArray<nsIWidget*, 5> widgetChain;
  uint32_t sameTypeCount = aListener->GetSubmenuWidgetChain(&widgetChain);
  for (uint32_t i = 0; i < widgetChain.Length(); ++i) {
    nsIWidget* menu = widgetChain[i];
    if (StealthPointInsidePopup(aGeometryOf(menu), aScreenPoint)) {
      *aPopupWidget = menu;
      if (i < sameTypeCount) {
        return false;
      }
      *aCount = sameTypeCount;
      break;
    }
  }
  return true;
}

// STEALTH-MIRROR(dealwithpopups-press) nsWindow::DealWithPopups, nsWindow.cpp:7711-7733 at FIREFOX_159_0_RELEASE
// A mouse event at a screen point while a popup is open. The caller holds an
// nsAutoRollup across the dispatch (the last rolled-up popup is cleared when
// it goes out of scope), and has taken the event's input source as a mouse:
// the touch compatibility events of the platform do not roll popups up, and
// Juggler sends none.
//
// - the point is inside a popup that is open: nothing rolls up and the event
//   goes to that popup's widget, for every type of event (the window under the
//   pointer takes a real one, press, move and release alike);
// - a press outside, which includes a point that only the stale rectangle of a
//   popup that is not open holds: the popups roll up, and the press is consumed
//   or not as the popup says, never for the right button. DealWithPopups
//   (nsWindow.cpp:7851-7896) rolls up whatever the listener answers and reads
//   no popup state of its own, so neither does this: only the inside test
//   above knows the open state;
// - the consume of that rollup is the popup's (the one the listener names) only
//   if it takes part: the rollup of a panel (an arrow panel, the autocomplete
//   list) runs, and the press goes to the page whatever the panel says;
// - a move or a release outside: nothing rolls up, the event goes to the
//   window.
// aButton is the DOM button (0 left, 1 middle, 2 right).
template <typename GeometryOf>
inline StealthMouseRollup StealthJugglerMouseRollup(
    nsIRollupListener* aListener, bool aIsPress,
    const LayoutDeviceIntPoint& aScreenPoint, int32_t aButton,
    int32_t aClickCount, GeometryOf&& aGeometryOf) {
  StealthMouseRollup result;
  if (!aListener) {
    return result;
  }
  nsIWidget* popup = aListener->GetRollupWidget();
  if (!popup) {
    return result;
  }
  if (StealthPointInsidePopup(aGeometryOf(popup), aScreenPoint)) {
    result.mPopup = popup;
    return result;
  }
  uint32_t popupsToRollup = UINT32_MAX;
  nsIWidget* inChain = nullptr;
  const bool outsideTheSameType =
      StealthPopupsToRollup(aListener, aScreenPoint, aGeometryOf,
                            &popupsToRollup, &inChain);
  result.mPopup = inChain;
  if (!aIsPress || !outsideTheSameType) {
    return result;
  }
  // The second press of a double click is WM_LBUTTONDBLCLK on Windows, a
  // message that DealWithPopups does not handle: the even presses of a run of
  // clicks roll nothing up.
  if (aClickCount > 0 && aClickCount % 2 == 0) {
    return result;
  }

  // STEALTH-MIRROR(dealwithpopups-rollup) nsWindow::DealWithPopups, nsWindow.cpp:7851-7896 at FIREFOX_159_0_RELEASE
  // Only the left press carries its point (the anchor test of
  // nsXULPopupManager::Rollup reads it, and so does the reopening guard of the
  // last rollup); the others roll up without one. Animations are allowed, as
  // for a mouse message.
  nsIRollupListener::RollupOptions rollupOptions{
      popupsToRollup,
      /* mPoint = */ nullptr,
      nsIRollupListener::AllowAnimations::Yes,
  };
  bool consume;
  LayoutDeviceIntPoint pos = aScreenPoint;
  if (aButton == 0) {
    rollupOptions.mPoint = &pos;
    nsIContent* lastRollup = nullptr;
    consume = aListener->Rollup(rollupOptions, &lastRollup);
    widget::nsAutoRollup::SetLastRollup(lastRollup);
  } else {
    consume = aListener->Rollup(rollupOptions);
  }
  // If we are NOT supposed to be consuming events, let it go through. A popup
  // that takes no part in Juggler's input path never consumes (stock Playwright
  // sends the press to the page through such a panel, the login autocomplete
  // list as the doorhanger).
  result.mConsumed =
      consume && aButton != 2 && aGeometryOf(popup).mTakesPart;
  return result;
}

// STEALTH-MIRROR(dealwithpopups-wheel) nsWindow::DealWithPopups, nsWindow.cpp:7761-7774 at FIREFOX_159_0_RELEASE
// A wheel at a screen point while a popup is open: true when the wheel is
// consumed (the page gets no event and nothing scrolls). Outside the popup the
// popup says whether it consumes the wheel and, apart, whether it rolls up on
// it (only the autocomplete list does): a select dropdown or a context menu
// consumes it and stays open. The point is not passed to the rollup. Inside
// the popup the wheel is the popup's own. A popup that takes no part (the
// autocomplete list is one) is left alone: the wheel goes to the page.
template <typename GeometryOf>
inline bool StealthJugglerWheelRollup(nsIRollupListener* aListener,
                                      const LayoutDeviceIntPoint& aScreenPoint,
                                      GeometryOf&& aGeometryOf) {
  if (!aListener) {
    return false;
  }
  nsIWidget* popup = aListener->GetRollupWidget();
  if (!popup || !aGeometryOf(popup).mTakesPart ||
      StealthPointInsidePopup(aGeometryOf(popup), aScreenPoint)) {
    return false;
  }
  bool consume = aListener->ShouldConsumeOnMouseWheelEvent();
  uint32_t popupsToRollup = UINT32_MAX;
  nsIWidget* inChain = nullptr;
  if (aListener->ShouldRollupOnMouseWheelEvent() &&
      StealthPopupsToRollup(aListener, aScreenPoint, aGeometryOf,
                            &popupsToRollup, &inChain)) {
    nsIRollupListener::RollupOptions rollupOptions{
        popupsToRollup,
        /* mPoint = */ nullptr,
        nsIRollupListener::AllowAnimations::Yes,
    };
    consume = aListener->Rollup(rollupOptions);
  }
  return consume;
}

}  // namespace mozilla

#endif  // StealthJugglerRollup_h
