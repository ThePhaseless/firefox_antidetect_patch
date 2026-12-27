/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise: the seed of the noise of the
// interpolators, handed to the translator by scope. Whoever compiles builds one
// around sh::Compile; a thread with none compiles as ANGLE does, so libGLESv2,
// which translates the same shader a second time, never adds the step again.

#ifndef GLSLANG_STEALTHINTERPOLATORNOISESCOPE_H_
#define GLSLANG_STEALTHINTERPOLATORNOISESCOPE_H_

#include <stdint.h>

namespace mozilla
{

class StealthInterpolatorNoiseScope
{
  public:
    // A zero seed leaves the shader as written.
    explicit StealthInterpolatorNoiseScope(uint64_t seed);
    ~StealthInterpolatorNoiseScope();

    StealthInterpolatorNoiseScope(const StealthInterpolatorNoiseScope &)            = delete;
    StealthInterpolatorNoiseScope &operator=(const StealthInterpolatorNoiseScope &) = delete;

  private:
    const uint64_t mPrevious;
};

// Whether the step changed the last shader compiled on this thread under a
// scope.
bool StealthInterpolatorNoiseApplied();

}  // namespace mozilla

#endif  // GLSLANG_STEALTHINTERPOLATORNOISESCOPE_H_
