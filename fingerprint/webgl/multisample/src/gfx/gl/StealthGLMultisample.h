/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_GL_STEALTH_GL_MULTISAMPLE_H_
#define GFX_GL_STEALTH_GL_MULTISAMPLE_H_

#include <bitset>

#include "GLContext.h"

namespace mozilla::gl {

// Whether the context takes back the feature Mozilla's workaround for bug 978966
// dropped, decided by the declaration. The Basic Render Driver is ANGLE's D3D11
// software device, which reports multisampling in ES2 and ES3 alike.
bool StealthDeclaredMultisample(GLRenderer aRenderer);

// GLContext::InitImpl, right after the driver-workaround block: puts the
// feature back when the declaration says the context multisamples
// (aFeatures is GLContext::mAvailableFeatures). Only the feature bit, as it
// always was: the extension bits the workaround cleared stay cleared.
void StealthRestoreMultisample(
    std::bitset<size_t(GLFeature::EnumMax)>& aFeatures, GLRenderer aRenderer);

}  // namespace mozilla::gl

#endif  // GFX_GL_STEALTH_GL_MULTISAMPLE_H_
