/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef DOM_WEBGPU_STEALTHWEBGPUDECLARATION_H_
#define DOM_WEBGPU_STEALTHWEBGPUDECLARATION_H_

// The WebGPU adapter a page sees, with the engine on: DECLARED, never the
// host's. Called from the hooks in Instance.cpp (RequestAdapter) and
// Adapter.cpp (the Adapter constructor, AdapterInfo::IsFallbackAdapter,
// Adapter::RequestDevice).
//
// WHY. Adapter::Adapter hands the page the features and limits wgpu reports
// for the host's adapter, clamped only under resistFingerprinting. That is the
// D3D12 backend on Windows and Vulkan on Linux, and on a Linux machine with no
// GPU it is a CPU adapter. Measured 2026-10-31 against retail Firefox 159 for
// Windows: Linux answered isFallbackAdapter true, one extra feature
// (clip-distances) and 14 different limits (maxStorageBufferBindingSize
// 134217728 against 2147483644, minUniformBufferOffsetAlignment 32 against
// 256, ...). Retail's 13 features and 35 limits are the same for the RTX 5080,
// the Intel iGPU and WARP on the same machine: they are constants of
// Firefox's D3D12 backend, not of the GPU, so invisible_core declares them
// once for every identity that has a D3D12 adapter.
//
// What is declared (zoom.stealth.webgpu.*):
//  - adapter: "d3d12", or "none" for a GPU without Direct3D 12 (a D3D10-class
//    renderer), where retail's navigator.gpu.requestAdapter() resolves null;
//  - features: the GPUFeatureName strings, one per line;
//  - limits: "jsName=value", one per line, every limit Firefox has.
// isFallbackAdapter is what the page asked for: true only with
// forceFallbackAdapter, as retail's WARP adapter answers.
//
// What reaches wgpu stays real. The page's request is checked against the
// declared values; the server cuts what wgpu gets to what the host adapter
// supports and answers with what was asked for
// (gfx/wgpu_bindings/src/stealth_webgpu_adapter.rs), so a page asking for a
// declared maximum the host lacks gets a device that reports it.

#include "mozilla/Maybe.h"
#include "mozilla/RefPtr.h"
#include "mozilla/webgpu/WebGPUTypes.h"
#include "nsStringFwd.h"
#include "nsTArray.h"

namespace mozilla {
namespace dom {
enum class GPUFeatureName : uint8_t;
class Promise;
}  // namespace dom
namespace webgpu {

class Adapter;
class Instance;
enum class Limit : uint8_t;
namespace ffi {
struct WGPUAdapterInformation;
struct WGPUFfiDeviceDescriptor;
struct WGPULimits;
}  // namespace ffi

// Adapter.cpp's own JS name of a limit ("maxBindGroups"), passed in so the
// declaration is keyed by the very names the page reads. Not a
// std::string_view: <string_view> is not one of the system headers the build
// wraps in default visibility, and hashing one from here declared
// std::_Hash_bytes hidden, which LTO then applied to every caller in libxul.
using StealthLimitKey = nsDependentCSubstring (*)(Limit);

// The key, from a function that answers any contiguous string (ToJsKey answers
// a std::string_view). Instantiated where that type is known, so this header
// does not need it.
template <auto KeyFn>
auto StealthAdaptLimitKey(const Limit aLimit) {
  const auto key = KeyFn(aLimit);
  return nsDependentCSubstring(key.data(), key.size());
}

// Linux: maps Firefox's own Vulkan driver, <libxul's dir>/lavapipe/
// libvulkan_lvp.so (scripts/ci/lavapipe_build.py), under the Vulkan loader's
// name, so that wgpu's dlopen("libvulkan.so.1") is answered by it and never by
// the host's loader or drivers. Called by the first WebGPU server, right before
// wgpu opens that name, from any thread (it takes a lock). False when the file
// is missing, when the host's libvulkan.so.1 is already mapped, or when the
// name does not lead to ours: fail closed, never a host driver. True on other
// OSes (nothing to do).
bool StealthWebGPUPreloadBundledVulkan();

// gfxPlatform::InitWebGPUConfig, parent process: with the engine on, only
// decides, and maps nothing. WebGPU is off when the bundled Vulkan driver
// cannot be used: the host's libvulkan.so.1 is already mapped, or the file is
// missing or unreadable. The first server maps the driver.
void StealthWebGPUPlatformInit();

// Instance::RequestAdapter, right after the power preference is computed
// (Firefox's own validation has run by then): true when the declared GPU has no
// WebGPU adapter, and the promise is resolved with null here; the hook then
// returns the promise. A declaration that is neither "d3d12" nor "none" is
// refused.
bool StealthWebGPUNoAdapter(RefPtr<dom::Promise>& aPromise);

// Instance::RequestAdapter, once the request is made: remembers whether this
// adapter was asked for with forceFallbackAdapter.
void StealthWebGPUNoteRequest(const Instance* aInstance, RawId aAdapter,
                              bool aForceFallback);

// Adapter::Adapter, after Firefox has built the limits from the host's
// adapter: they are replaced with the declaration. False, and nothing touched,
// when the engine is off.
bool StealthWebGPUDeclareAdapter(Adapter* aAdapter, const Instance* aInstance,
                                 RawId aId, ffi::WGPULimits& aLimits,
                                 StealthLimitKey aKey);

// The features zoom.stealth.webgpu.features names; a name this Firefox does not
// have is refused.
nsTArray<dom::GPUFeatureName> StealthDeclaredWebGPUFeatures();

// A declared feature this Firefox does not implement: refused.
[[noreturn]] void StealthRefuseWebGPUFeature();

// Adapter::Adapter: the wgpu bits of the declared features, for the loop of the
// constructor, which inserts into the page's setlike in the order of the bits.
// Status is Adapter.cpp's FeatureImplementationStatus, which names each bit.
template <class Status, class Names>
uint64_t StealthWebGPUBitsOf(const Names& aNames) {
  uint64_t bits = 0;
  for (const auto name : aNames) {
    const auto status = Status::fromDomFeature(name);
    if (status.tag != decltype(status.tag)::Implemented) {
      StealthRefuseWebGPUFeature();
    }
    bits |= status.value.implemented.wgpuBit;
  }
  return bits;
}

// AdapterInfo::IsFallbackAdapter: true when the answer is the declared one
// (the engine is on).
bool StealthWebGPUDeclared();

// AdapterInfo::IsFallbackAdapter with the engine on: the answer declared for
// this adapter (aAdapter is the AdapterInfo's parent), the note the request
// left. An adapter the constructor did not declare answers false.
bool StealthWebGPUIsFallback(const Adapter* aAdapter);

// wgpu_parent_get_compositor_device_luid (Windows, GPU process): the out
// parameter is zeroed before Firefox's code fills it, so a missing compositor
// device reads as no match and never as uninitialised memory. A template so
// that this header names no ffi type.
template <class T>
void StealthWebGPUZeroLuid(T* aOut) {
  *aOut = {};
}

// The parsers, exposed for the gtest. Nothing() on any malformed line.
Maybe<nsTArray<dom::GPUFeatureName>> StealthParseWebGPUFeatures(
    const nsACString& aSpec);
bool StealthParseWebGPULimits(const nsACString& aSpec, StealthLimitKey aKey,
                              ffi::WGPULimits& aOut);

}  // namespace webgpu
}  // namespace mozilla

#endif  // DOM_WEBGPU_STEALTHWEBGPUDECLARATION_H_
