/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef HAL_WINDOWS_STEALTHORIENTATIONLOCK_H
#define HAL_WINDOWS_STEALTHORIENTATIONLOCK_H

#include "StealthDeclarationGate.h"

namespace mozilla::hal_impl {

// No declared machine can rotate its screen (none declares touch), so a lock is
// refused as on such a machine, without reading the rotation state of the host.
inline bool StealthOrientationLockRefused() {
  return gfx::StealthEngineActive();
}

}  // namespace mozilla::hal_impl

#endif
