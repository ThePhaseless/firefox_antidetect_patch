/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise: the seed of the noise of the
// interpolators, and the scope that hands it to the translator.

#ifndef DOM_CANVAS_STEALTHINTERPOLATORNOISESEED_H_
#define DOM_CANVAS_STEALTHINTERPOLATORNOISESEED_H_

#include <stdint.h>

#include "GLSLANG/StealthInterpolatorNoiseScope.h"

namespace mozilla {

namespace gl {
class GLContext;
}  // namespace gl

// The seed the translator gets while `WebGLShader::CompileShader` compiles for
// the driver, 0 when the shader must be translated as written: no seed
// declared, noise declared off, engine off, or no dFdx and dFdy in `gl`.
uint64_t StealthInterpolatorNoiseSeed(const gl::GLContext& gl);

}  // namespace mozilla

#endif  // DOM_CANVAS_STEALTHINTERPOLATORNOISESEED_H_
