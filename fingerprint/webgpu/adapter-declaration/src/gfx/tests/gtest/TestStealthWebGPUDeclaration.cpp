/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The parsers of the declared WebGPU adapter (StealthWebGPUDeclaration.h).
// A declaration that leaves a limit out, or names something Firefox does not
// have, must be refused: anything it did not set would keep the host's value,
// which is the leak the declaration exists against.

#include <cstring>

#include "gfxPlatform.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/dom/WebGPUBinding.h"
#include "mozilla/gfx/gfxVars.h"
#include "mozilla/gtest/MozAssertions.h"
#include "mozilla/webgpu/StealthWebGPUDeclaration.h"
#include "mozilla/webgpu/SupportedLimits.h"
#include "mozilla/webgpu/ffi/wgpu.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIDirectoryEnumerator.h"
#include "nsIFile.h"
#include "nsString.h"

using namespace mozilla;
using namespace mozilla::webgpu;

namespace {

// The JS names, as Adapter.cpp's ToJsKey gives them. The test only needs a
// key per limit; using the real names keeps the specs readable.
nsDependentCSubstring Key(const Limit aLimit) {
  switch (aLimit) {
#define STEALTH_KEY(X, S) \
  case Limit::X: \
    return nsDependentCSubstring(S, sizeof(S) - 1);
    STEALTH_KEY(MaxTextureDimension1D, "maxTextureDimension1D")
    STEALTH_KEY(MaxTextureDimension2D, "maxTextureDimension2D")
    STEALTH_KEY(MaxTextureDimension3D, "maxTextureDimension3D")
    STEALTH_KEY(MaxTextureArrayLayers, "maxTextureArrayLayers")
    STEALTH_KEY(MaxBindGroups, "maxBindGroups")
    STEALTH_KEY(MaxBindGroupsPlusVertexBuffers, "maxBindGroupsPlusVertexBuffers")
    STEALTH_KEY(MaxBindingsPerBindGroup, "maxBindingsPerBindGroup")
    STEALTH_KEY(MaxDynamicUniformBuffersPerPipelineLayout,
      "maxDynamicUniformBuffersPerPipelineLayout")
    STEALTH_KEY(MaxDynamicStorageBuffersPerPipelineLayout,
      "maxDynamicStorageBuffersPerPipelineLayout")
    STEALTH_KEY(MaxSampledTexturesPerShaderStage, "maxSampledTexturesPerShaderStage")
    STEALTH_KEY(MaxSamplersPerShaderStage, "maxSamplersPerShaderStage")
    STEALTH_KEY(MaxStorageBuffersInVertexStage, "maxStorageBuffersInVertexStage")
    STEALTH_KEY(MaxStorageBuffersInFragmentStage, "maxStorageBuffersInFragmentStage")
    STEALTH_KEY(MaxStorageBuffersPerShaderStage, "maxStorageBuffersPerShaderStage")
    STEALTH_KEY(MaxStorageTexturesInVertexStage, "maxStorageTexturesInVertexStage")
    STEALTH_KEY(MaxStorageTexturesInFragmentStage, "maxStorageTexturesInFragmentStage")
    STEALTH_KEY(MaxStorageTexturesPerShaderStage, "maxStorageTexturesPerShaderStage")
    STEALTH_KEY(MaxUniformBuffersPerShaderStage, "maxUniformBuffersPerShaderStage")
    STEALTH_KEY(MaxUniformBufferBindingSize, "maxUniformBufferBindingSize")
    STEALTH_KEY(MaxStorageBufferBindingSize, "maxStorageBufferBindingSize")
    STEALTH_KEY(MinUniformBufferOffsetAlignment, "minUniformBufferOffsetAlignment")
    STEALTH_KEY(MinStorageBufferOffsetAlignment, "minStorageBufferOffsetAlignment")
    STEALTH_KEY(MaxVertexBuffers, "maxVertexBuffers")
    STEALTH_KEY(MaxBufferSize, "maxBufferSize")
    STEALTH_KEY(MaxVertexAttributes, "maxVertexAttributes")
    STEALTH_KEY(MaxVertexBufferArrayStride, "maxVertexBufferArrayStride")
    STEALTH_KEY(MaxInterStageShaderVariables, "maxInterStageShaderVariables")
    STEALTH_KEY(MaxColorAttachments, "maxColorAttachments")
    STEALTH_KEY(MaxColorAttachmentBytesPerSample, "maxColorAttachmentBytesPerSample")
    STEALTH_KEY(MaxComputeWorkgroupStorageSize, "maxComputeWorkgroupStorageSize")
    STEALTH_KEY(MaxComputeInvocationsPerWorkgroup, "maxComputeInvocationsPerWorkgroup")
    STEALTH_KEY(MaxComputeWorkgroupSizeX, "maxComputeWorkgroupSizeX")
    STEALTH_KEY(MaxComputeWorkgroupSizeY, "maxComputeWorkgroupSizeY")
    STEALTH_KEY(MaxComputeWorkgroupSizeZ, "maxComputeWorkgroupSizeZ")
    STEALTH_KEY(MaxComputeWorkgroupsPerDimension, "maxComputeWorkgroupsPerDimension")
#undef STEALTH_KEY
  }
  return nsDependentCSubstring();
}

// Retail Firefox 159 for Windows, headed, 2026-10-31 (the D3D12 constants).
const char kRetail[] =
    "maxTextureDimension1D=16384\nmaxTextureDimension2D=16384\n"
    "maxTextureDimension3D=2048\nmaxTextureArrayLayers=2048\n"
    "maxBindGroups=8\nmaxBindGroupsPlusVertexBuffers=24\n"
    "maxBindingsPerBindGroup=4294967295\n"
    "maxDynamicUniformBuffersPerPipelineLayout=8\n"
    "maxDynamicStorageBuffersPerPipelineLayout=4\n"
    "maxSampledTexturesPerShaderStage=64\nmaxSamplersPerShaderStage=64\n"
    "maxStorageBuffersInVertexStage=64\nmaxStorageBuffersInFragmentStage=64\n"
    "maxStorageBuffersPerShaderStage=64\nmaxStorageTexturesInVertexStage=64\n"
    "maxStorageTexturesInFragmentStage=64\n"
    "maxStorageTexturesPerShaderStage=64\nmaxUniformBuffersPerShaderStage=64\n"
    "maxUniformBufferBindingSize=65536\n"
    "maxStorageBufferBindingSize=2147483644\n"
    "minUniformBufferOffsetAlignment=256\nminStorageBufferOffsetAlignment=32\n"
    "maxVertexBuffers=16\nmaxBufferSize=2147483644\nmaxVertexAttributes=30\n"
    "maxVertexBufferArrayStride=2048\nmaxInterStageShaderVariables=31\n"
    "maxColorAttachments=8\nmaxColorAttachmentBytesPerSample=128\n"
    "maxComputeWorkgroupStorageSize=32768\n"
    "maxComputeInvocationsPerWorkgroup=1024\nmaxComputeWorkgroupSizeX=1024\n"
    "maxComputeWorkgroupSizeY=1024\nmaxComputeWorkgroupSizeZ=64\n"
    "maxComputeWorkgroupsPerDimension=65535\n";

}  // namespace

TEST(StealthWebGPUDeclaration, EveryLimitIsSetFromTheDeclaration)
{
  ffi::WGPULimits limits = {};
  ASSERT_TRUE(StealthParseWebGPULimits(nsLiteralCString(kRetail), Key, limits));
  EXPECT_EQ(GetLimit(limits, Limit::MaxBindingsPerBindGroup), 4294967295u);
  EXPECT_EQ(GetLimit(limits, Limit::MinUniformBufferOffsetAlignment), 256u);
  EXPECT_EQ(GetLimit(limits, Limit::MaxComputeWorkgroupSizeZ), 64u);
  EXPECT_EQ(GetLimit(limits, Limit::MaxStorageBufferBindingSize),
            2147483644u);
}

TEST(StealthWebGPUDeclaration, ALimitLeftOutIsRefused)
{
  nsAutoCString spec(kRetail);
  spec.ReplaceSubstring("maxComputeWorkgroupSizeZ=64\n"_ns, ""_ns);
  ffi::WGPULimits limits = {};
  EXPECT_FALSE(StealthParseWebGPULimits(spec, Key, limits));
}

TEST(StealthWebGPUDeclaration, AnUnknownOrRepeatedOrMalformedLimitIsRefused)
{
  ffi::WGPULimits limits = {};
  EXPECT_FALSE(StealthParseWebGPULimits(
      nsAutoCString(nsLiteralCString(kRetail) + "maxNothing=1\n"_ns), Key,
      limits));
  EXPECT_FALSE(StealthParseWebGPULimits(
      nsAutoCString(nsLiteralCString(kRetail) + "maxBindGroups=8\n"_ns), Key,
      limits));
  nsAutoCString bad(kRetail);
  bad.ReplaceSubstring("maxBindGroups=8\n"_ns, "maxBindGroups=eight\n"_ns);
  EXPECT_FALSE(StealthParseWebGPULimits(bad, Key, limits));
  EXPECT_FALSE(StealthParseWebGPULimits(""_ns, Key, limits));
}

TEST(StealthWebGPUDeclaration, FeaturesAreFirefoxsOwnNames)
{
  const auto features = StealthParseWebGPUFeatures(
      "depth-clip-control\nshader-f16\n\ntimestamp-query\n"_ns);
  ASSERT_TRUE(features.isSome());
  EXPECT_EQ(features->Length(), 3u);
  EXPECT_EQ((*features)[1], dom::GPUFeatureName::Shader_f16);
  EXPECT_TRUE(StealthParseWebGPUFeatures("shader-f16\nno-such-feature\n"_ns)
                  .isNothing());
}

// Adapter::RequestDevice hands wgpu a descriptor clamped to the host adapter
// (StealthWebGPUClampToReal): the page may ask for a declared maximum the host
// lacks and still gets a device. Every "max" limit goes down to the host's,
// every "min" limit up to it, and the features are cut to the host's.
TEST(StealthWebGPUDeclaration, RequestDeviceIsClampedToTheRealAdapter)
{
  auto restore =
      MakeScopeExit([] { Preferences::ClearUser("zoom.stealth.fpp.hw_seed"); });
  ffi::WGPUAdapterInformation real = {};
  real.features = 0x5;
  SetLimit(&real.limits, Limit::MaxTextureDimension2D, 8192);
  SetLimit(&real.limits, Limit::MinUniformBufferOffsetAlignment, 64);
  const auto asked = [] {
    ffi::WGPUFfiDeviceDescriptor desc = {};
    desc.required_features = 0x7;
    SetLimit(&desc.required_limits, Limit::MaxTextureDimension2D, 16384);
    SetLimit(&desc.required_limits, Limit::MinUniformBufferOffsetAlignment,
             32);
    return desc;
  };

  // Engine on: the descriptor is the AND of the features, the lower "max" and
  // the higher "min".
  Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  ffi::WGPUFfiDeviceDescriptor desc = asked();
  StealthWebGPUClampToReal(desc, real, Key);
  EXPECT_EQ(desc.required_features, real.features);
  EXPECT_EQ(GetLimit(desc.required_limits, Limit::MaxTextureDimension2D),
            8192u);
  EXPECT_EQ(GetLimit(desc.required_limits, Limit::MinUniformBufferOffsetAlignment),
            64u);

  // Negative control, engine off: Firefox's descriptor is left as it is.
  Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
  desc = asked();
  StealthWebGPUClampToReal(desc, real, Key);
  EXPECT_EQ(desc.required_features, asked().required_features);
  EXPECT_EQ(GetLimit(desc.required_limits, Limit::MaxTextureDimension2D),
            16384u);
  EXPECT_EQ(GetLimit(desc.required_limits, Limit::MinUniformBufferOffsetAlignment),
            32u);
}

#if defined(XP_WIN) ||     (defined(XP_LINUX) && !defined(ANDROID) && defined(__x86_64__))
namespace {
constexpr char kSeedPref[] = "zoom.stealth.fpp.hw_seed";
}
#endif

#ifdef XP_WIN

// The adapter on a Windows host without a GPU (gfx/wgpu_bindings/src/
// stealth_webgpu_adapter.rs). The CI Windows runner has no GPU: the server's
// search for the compositor's D3D12 adapter finds nothing there, and every
// requestAdapter() resolved null where retail on the declared GPU has one.
// Results: 0 null, 1 an adapter of device type Cpu (WARP), 2 another
// adapter, 4 the found adapter left alone.
extern "C" uint32_t stealth_wgpu_adapter_after_search(bool aFound);

TEST(StealthWebGPUAdapter, NoCompositorAdapterIsTheSoftwareOne)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
  Preferences::SetInt(kSeedPref, 7);
  EXPECT_EQ(stealth_wgpu_adapter_after_search(false), 1u);
}

// The server asks the GPU process for the compositor's adapter LUID
// (wgpu_parent_get_compositor_device_luid, dom/webgpu/ipc/WebGPUParent.cpp) into
// memory it has not initialised. Without a compositor device Firefox's code
// writes nothing, so what the server reads is whatever was there: the same
// call must give the same LUID whatever the memory held before. Without the
// zeroing a prefilled LUID stays prefilled where there is no compositor device
// (the CI runner has none), and the two calls differ.
TEST(StealthWebGPUAdapter, NoCompositorDeviceLeavesNoUninitialisedLuid)
{
  gfxPlatform::GetPlatform();
  ffi::WGPUFfiLUID fromZero = {};
  ffi::WGPUFfiLUID fromGarbage;
  memset(&fromGarbage, 0xA5, sizeof(fromGarbage));
  ffi::wgpu_parent_get_compositor_device_luid(&fromZero);
  ffi::wgpu_parent_get_compositor_device_luid(&fromGarbage);
  EXPECT_EQ(memcmp(&fromZero, &fromGarbage, sizeof(fromZero)), 0);
}

TEST(StealthWebGPUAdapter, EngineOffKeepsMozillasNull)
{
  Preferences::ClearUser(kSeedPref);
  EXPECT_EQ(stealth_wgpu_adapter_after_search(false), 0u);
}

TEST(StealthWebGPUAdapter, AFoundCompositorAdapterIsLeftAlone)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
  Preferences::SetInt(kSeedPref, 7);
  EXPECT_EQ(stealth_wgpu_adapter_after_search(true), 4u);
}

// The server's wgpu instance without the host's WGPU_* variables
// (gfx/wgpu_bindings/src/stealth_webgpu_env.rs). Stock Firefox reads seven of
// them into the instance flags; with the engine on, the flags are the ones
// built with no variable set, whatever the host's environment says.
extern "C" uint64_t stealth_wgpu_instance_flags(bool aWithEnv);

TEST(StealthWebGPUInstanceEnv, TheHostsVariablesDoNotReachTheInstance)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
  Preferences::ClearUser(kSeedPref);
  const uint64_t stock = stealth_wgpu_instance_flags(false);
  // Stock reads the environment: the test's variables do change the flags.
  EXPECT_NE(stealth_wgpu_instance_flags(true), stock);
  Preferences::SetInt(kSeedPref, 7);
  // Engine on: the same flags as stock with no variable set, so our copy of
  // Mozilla's expression is still Mozilla's.
  EXPECT_EQ(stealth_wgpu_instance_flags(true), stock);
  EXPECT_EQ(stealth_wgpu_instance_flags(false), stock);
}

#endif  // XP_WIN

#if defined(XP_LINUX) && !defined(ANDROID) && defined(__x86_64__)

#  include <dlfcn.h>

#  include <fstream>
#  include <iterator>
#  include <set>
#  include <string>

// WebGPU's Vulkan driver on Linux is ours (scripts/ci/lavapipe_build.py), in
// dist/bin/lavapipe/ next to the executable, mapped under the loader's name
// (StealthWebGPUPreloadBundledVulkan). Before it, requestAdapter() answered
// null on a host without a Vulkan driver and the host's Mesa elsewhere. x86_64
// only: arm64 ships without it and WebGPU answers null there.

extern "C" uint32_t stealth_wgpu_vulkan_adapter(uint8_t* aName,
                                                size_t aNameLen,
                                                const ffi::WGPULimits* aDeclared,
                                                uint32_t* aBadLimits,
                                                uint8_t* aBadNames,
                                                size_t aBadNamesLen);

TEST(StealthWebGPUBundledVulkan, TheLoaderNameLeadsToOurDriver)
{
  ASSERT_TRUE(StealthWebGPUPreloadBundledVulkan());
  void* byName = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
  ASSERT_TRUE(byName);
  Dl_info info = {};
  ASSERT_TRUE(dladdr(dlsym(byName, "vkGetInstanceProcAddr"), &info));
  dlclose(byName);
  ASSERT_TRUE(info.dli_fname);
  EXPECT_NE(std::string(info.dli_fname).find("/lavapipe/libvulkan_lvp.so"),
            std::string::npos)
      << info.dli_fname;
}

// The adapter is our lavapipe at the pinned profile (128-bit, whatever this
// runner's CPU), and every limit the declaration gives a page is one it has,
// save the known defects below: exactly those, neither more nor fewer, so a
// new gap fails here and a closed one asks for its line to go.
//
// Known defect (decided 2026-11-02 for firefox-55): maxBindingsPerBindGroup.
// Retail on D3D12 reports u32::MAX; lavapipe sizes a set layout by the highest
// binding NUMBER, so it holds about 2^20. A page binding at an index above that
// fails on Linux and not on retail. The work that closes it: dense Vulkan
// binding indices per layout in wgpu-hal and naga's SPIR-V output.
static const char* const kKnownLimitDefects[] = {"max_bindings_per_bind_group"};

static std::set<std::string> LimitNames(const char* aList) {
  std::set<std::string> names;
  std::string list(aList);
  size_t start = 0;
  while (start < list.size()) {
    size_t end = list.find("; ", start);
    if (end == std::string::npos) {
      end = list.size();
    }
    const std::string entry = list.substr(start, end - start);
    names.insert(entry.substr(0, entry.find(' ')));
    start = end + 2;
  }
  return names;
}

TEST(StealthWebGPUBundledVulkan, TheAdapterIsOursAndHoldsTheDeclaration)
{
  ASSERT_TRUE(StealthWebGPUPreloadBundledVulkan());
  ffi::WGPULimits declared = {};
  ASSERT_TRUE(
      StealthParseWebGPULimits(nsLiteralCString(kRetail), Key, declared));
  uint8_t name[256] = {};
  uint32_t badLimits = 0xffffffff;
  uint8_t badNames[2048] = {};
  EXPECT_EQ(stealth_wgpu_vulkan_adapter(name, sizeof(name), &declared,
                                        &badLimits, badNames, sizeof(badNames)),
            1u);
  const std::string adapter(reinterpret_cast<const char*>(name));
  EXPECT_NE(adapter.find("llvmpipe"), std::string::npos) << adapter;
  EXPECT_NE(adapter.find("128 bits"), std::string::npos) << adapter;
  const std::set<std::string> known(std::begin(kKnownLimitDefects),
                                    std::end(kKnownLimitDefects));
  const char* names = reinterpret_cast<const char*>(badNames);
  EXPECT_EQ(LimitNames(names), known) << names;
  EXPECT_EQ(static_cast<size_t>(badLimits), known.size()) << names;
}

// gfxPlatform::InitWebGPUConfig calls StealthWebGPUPlatformInit: with the
// engine on the bundled driver is mapped under the loader's name and WebGPU
// stays as Firefox decided (it is turned off only when the driver cannot be
// mapped, never left to a host driver). Engine off: nothing is mapped here and
// the answer is Firefox's.
TEST(StealthWebGPUBundledVulkan, AllowWebGPUFollowsTheBundledVulkan)
{
  gfxPlatform::GetPlatform();
  const bool before = gfx::gfxVars::AllowWebGPU();
  auto restore = MakeScopeExit([before] {
    Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
    gfx::gfxVars::SetAllowWebGPU(before);
  });

  // Negative control, engine off: Firefox's value is left alone.
  Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
  gfx::gfxVars::SetAllowWebGPU(true);
  StealthWebGPUPlatformInit();
  EXPECT_TRUE(gfx::gfxVars::AllowWebGPU());

  // Engine on: the driver is ours, and WebGPU stays on.
  Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  gfx::gfxVars::SetAllowWebGPU(true);
  StealthWebGPUPlatformInit();
  EXPECT_TRUE(gfx::gfxVars::AllowWebGPU());
  void* byName = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
  ASSERT_TRUE(byName);
  Dl_info info = {};
  ASSERT_TRUE(dladdr(dlsym(byName, "vkGetInstanceProcAddr"), &info));
  dlclose(byName);
  ASSERT_TRUE(info.dli_fname);
  EXPECT_NE(std::string(info.dli_fname).find("/lavapipe/libvulkan_lvp.so"),
            std::string::npos)
      << info.dli_fname;
}

// No library of the host's Vulkan stack is mapped in this process: the only
// libvulkan anywhere in its maps is ours.
TEST(StealthWebGPUBundledVulkan, NoHostVulkanIsMapped)
{
  ASSERT_TRUE(StealthWebGPUPreloadBundledVulkan());
  std::ifstream maps("/proc/self/maps");
  ASSERT_TRUE(maps.is_open());
  std::string line;
  bool ours = false;
  while (std::getline(maps, line)) {
    if (line.find("libvulkan") == std::string::npos) {
      continue;
    }
    EXPECT_NE(line.find("/lavapipe/libvulkan_lvp.so"), std::string::npos)
        << line;
    ours = true;
  }
  EXPECT_TRUE(ours);
}

#endif  // XP_LINUX && !ANDROID && __x86_64__

#if defined(XP_WIN) ||     (defined(XP_LINUX) && !defined(ANDROID) && defined(__x86_64__))

// WGPU_TRACE makes wgpu record every call of a device into the directory it
// names (adapter_request_device in gfx/wgpu_bindings/src/server.rs): a slowdown
// a page can time and files the host gets. With the engine on the variable is
// never read. The server asks for an adapter (WARP on Windows, the bundled
// Vulkan driver on Linux) and a device with the variable set to a fresh
// directory; Firefox's code makes a numbered directory in it before it looks
// at the device, whatever the device request answers.
extern "C" uint32_t stealth_wgpu_request_device_with_trace(
    const char* aTraceDir);

namespace {

// A request for a device with WGPU_TRACE set to a fresh directory. Whether
// anything was created in it goes to *aCreated.
void RequestDeviceWithTrace(bool aEngineOn, bool* aCreated) {
  nsCOMPtr<nsIFile> dir;
  ASSERT_NS_SUCCEEDED(NS_GetSpecialDirectory(NS_OS_TEMP_DIR, getter_AddRefs(dir)));
  ASSERT_NS_SUCCEEDED(dir->AppendNative("stealth_wgpu_trace"_ns));
  ASSERT_NS_SUCCEEDED(dir->CreateUnique(nsIFile::DIRECTORY_TYPE, 0700));
  auto remove = MakeScopeExit([dir] { dir->Remove(true); });
  nsAutoString wide;
  ASSERT_NS_SUCCEEDED(dir->GetPath(wide));
  const NS_ConvertUTF16toUTF8 path(wide);

  if (aEngineOn) {
    Preferences::SetInt(kSeedPref, 7);
  } else {
    Preferences::ClearUser(kSeedPref);
  }
  const uint32_t answer = stealth_wgpu_request_device_with_trace(path.get());
  // 1 a device, 2 a refused request: either way the server went through the
  // line that reads the variable. 0 would be no adapter, 3 another OS.
  ASSERT_TRUE(answer == 1u || answer == 2u) << "answer " << answer;

  nsCOMPtr<nsIDirectoryEnumerator> entries;
  ASSERT_NS_SUCCEEDED(dir->GetDirectoryEntries(getter_AddRefs(entries)));
  bool more = false;
  ASSERT_NS_SUCCEEDED(entries->HasMoreElements(&more));
  *aCreated = more;
}

}  // namespace

TEST(StealthWebGPUInstanceEnv, WgpuTraceIsNeverRead)
{
  // The bare gtest process has no gfxVars, and the device request reads them.
  gfxPlatform::GetPlatform();
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
#  if defined(XP_LINUX)
  ASSERT_TRUE(StealthWebGPUPreloadBundledVulkan());
#  endif
  // Negative control, engine off: Firefox's code reads the variable and makes
  // the numbered directory, so this test would see a trace.
  bool created = false;
  RequestDeviceWithTrace(false, &created);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_TRUE(created);
  // Engine on: the variable is not read, nothing is created in the directory.
  created = true;
  RequestDeviceWithTrace(true, &created);
  ASSERT_FALSE(HasFatalFailure());
  EXPECT_FALSE(created);
}

#endif  // XP_WIN || XP_LINUX x86_64
