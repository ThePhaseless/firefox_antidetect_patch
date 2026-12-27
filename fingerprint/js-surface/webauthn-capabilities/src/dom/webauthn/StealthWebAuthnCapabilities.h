/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef mozilla_dom_StealthWebAuthnCapabilities_h
#define mozilla_dom_StealthWebAuthnCapabilities_h

// The client capabilities that say what the Windows build can use (not what the
// machine has). A declared machine answers as the Windows build; the argument is
// the answer of the build at hand, which stands when the engine is off.
// Header-only: the one includer is PublicKeyCredential.cpp.

#include "StealthDeclarationGate.h"

namespace mozilla::dom {

inline bool StealthWindowsBuildCapability(bool aThisBuild) {
  return aThisBuild || gfx::StealthEngineActive();
}

}  // namespace mozilla::dom

#endif
