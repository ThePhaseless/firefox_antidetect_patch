/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Included by Adapter.cpp at file scope, before the constructor of Adapter: the declaration of Adapter.cpp's own
// ToJsKey (a function with internal linkage, defined below the constructor), which the hook of the constructor names
// (StealthAdaptLimitKey<ToJsKey>) before its definition. It is only a declaration of a function that file defines, so it
// is not a header: another file that included it would declare a function of its own.

static std::string_view ToJsKey(const Limit limit);

// The bits the constructor's loop walks: with a declaration, the declared features instead of the host's, so that
// Mozilla's loop inserts them into the setlike in its own order, the order of the bits, as on retail.
// FeatureImplementationStatus is Adapter.cpp's own, above the include.
static uint64_t StealthWebGPUFeatureBits(const uint64_t aHostBits) {
  if (!StealthWebGPUDeclared()) {
    return aHostBits;
  }
  return StealthWebGPUBitsOf<FeatureImplementationStatus>(
      StealthDeclaredWebGPUFeatures());
}
