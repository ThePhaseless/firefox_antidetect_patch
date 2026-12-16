/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The select dropdown's popup answers outside clicks and keys as the one of
// Windows does, on every platform, when the engine is active. The predicate is
// nsIDOMWindowUtils.stealthEngineActive, which is process-wide: any chrome
// window of the parent process answers it. Only parent-side code imports this
// file.

function engineActive() {
  return !!Services.wm.getMostRecentWindow(null)?.windowUtils
    ?.stealthEngineActive;
}

// The `ignorekeys` of the popup when its search field loses focus
// (SelectParentHelper.onSearchBlur). Mozilla's value is "shortcuts" on Windows
// and "false" elsewhere; with the engine active every platform answers as
// Windows does, at the place the value is born. With no window to ask, or the
// engine off, it is Mozilla's value.
export function StealthSelectIgnoreKeys(aMozillaValue) {
  return engineActive() ? "shortcuts" : aMozillaValue;
}

// The popup of the select dropdown at its birth (SelectParent._createMenulist):
// Mozilla gives it `consumeoutsideclicks` false and `ignorekeys` shortcuts on
// Windows only; with the engine active the popup of every platform has them.
export function StealthSelectWindowsPopup(aPopup) {
  if (!engineActive()) {
    return;
  }
  aPopup.setAttribute("consumeoutsideclicks", "false");
  aPopup.setAttribute("ignorekeys", "shortcuts");
}
