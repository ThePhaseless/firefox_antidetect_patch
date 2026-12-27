/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise: the reader of the declaration of the
// noise (`zoom.stealth.webgl.interpolator_noise` and the hardware seed). Its
// one caller is WebGLShader::CompileShader.

#include "StealthInterpolatorNoiseSeed.h"

#include "GLContext.h"
#include "StealthEngineActive.h"
#include "mozilla/StaticPrefs_zoom.h"

namespace mozilla {

uint64_t StealthInterpolatorNoiseSeed(const gl::GLContext& gl) {
  const int32_t seed = StaticPrefs::zoom_stealth_fpp_hw_seed();
  // Not positive: nobody declared a seed. The step needs dFdx and dFdy, which
  // an OpenGL ES 2 context may lack.
  if (seed <= 0 || !gfx::StealthEngineActive() ||
      !StaticPrefs::zoom_stealth_webgl_interpolator_noise() ||
      !gl.IsSupported(gl::GLFeature::standard_derivatives)) {
    return 0;
  }
  return static_cast<uint32_t>(seed);
}

}  // namespace mozilla
