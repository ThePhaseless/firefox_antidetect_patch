/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise: the step of the translator that moves
// the point where the varyings of a fragment shader are evaluated, by a fraction
// of a pixel chosen by the seed. The contract is in StealthInterpolatorNoise.cpp.

#ifndef COMPILER_TRANSLATOR_TREEOPS_STEALTHINTERPOLATORNOISE_H_
#define COMPILER_TRANSLATOR_TREEOPS_STEALTHINTERPOLATORNOISE_H_

#include "compiler/translator/ExtensionBehavior.h"

namespace sh
{

class TCompiler;
class TIntermBlock;

[[nodiscard]] bool StealthInterpolatorNoise(TCompiler *compiler,
                                            TIntermBlock *root,
                                            TExtensionBehavior *extensionBehavior);

}  // namespace sh

#endif  // COMPILER_TRANSLATOR_TREEOPS_STEALTHINTERPOLATORNOISE_H_
