/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef WIDGET_WINDOWS_STEALTHTABLETMODE_H
#define WIDGET_WINDOWS_STEALTHTABLETMODE_H

#include "StealthDeclarationGate.h"

namespace mozilla::widget {

// Tablet mode is a state of the host: a declared machine is not in it, and the
// host is not asked. Born here, so every reader of the state (window density,
// "tablet-mode-change", media queries) sees the same value.
template <typename State>
inline bool StealthTabletModeDeclared(State& aState) {
  if (!gfx::StealthEngineActive()) {
    return false;
  }
  aState = State::Off;
  return true;
}

}  // namespace mozilla::widget

#endif
