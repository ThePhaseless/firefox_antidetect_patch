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
#include "mozilla/webgpu/StealthWebGPUDeclaration.h"
#include "mozilla/webgpu/SupportedLimits.h"
#include "mozilla/webgpu/ffi/wgpu.h"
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

namespace {
// Adapter.cpp's FeatureImplementationStatus in miniature: each name has a bit.
struct FakeStatus {
  enum class Tag { Implemented, NotImplemented } tag;
  struct {
    struct {
      uint64_t wgpuBit;
    } implemented;
  } value;
  static FakeStatus fromDomFeature(const dom::GPUFeatureName aName) {
    return {Tag::Implemented, {{uint64_t(1) << uint8_t(aName)}}};
  }
};
}  // namespace

// adapter.features is a setlike a page iterates: the constructor's loop inserts
// in the order of the bits, so the declaration reaches it as bits and the order
// of the lines in the pref does not reach the page.
TEST(StealthWebGPUDeclaration, TheDeclaredOrderDoesNotReachThePage)
{
  const auto one = StealthParseWebGPUFeatures(
      "timestamp-query\ndepth-clip-control\nshader-f16\n"_ns);
  const auto other = StealthParseWebGPUFeatures(
      "depth-clip-control\nshader-f16\ntimestamp-query\n"_ns);
  ASSERT_TRUE(one.isSome() && other.isSome());
  const uint64_t bits = StealthWebGPUBitsOf<FakeStatus>(*one);
  EXPECT_EQ(bits, StealthWebGPUBitsOf<FakeStatus>(*other));
  EXPECT_EQ(bits, FakeStatus::fromDomFeature((*one)[0]).value.implemented.wgpuBit |
                      FakeStatus::fromDomFeature((*one)[1]).value.implemented.wgpuBit |
                      FakeStatus::fromDomFeature((*one)[2]).value.implemented.wgpuBit);
}

// In the server, RequestDevice hands wgpu a request cut to the host adapter and
// answers with the one the page made
// (gfx/wgpu_bindings/src/stealth_webgpu_adapter.rs): the page may ask for a
// declared maximum the host lacks, still gets a device, and reads that maximum
// on it. Every "max" limit goes down to the host's, every "min" limit up to it,
// and the features are cut to the host's.
extern "C" bool stealth_wgpu_cut_device_request(
    uint64_t* aFeatures, ffi::WGPULimits* aLimits, uint64_t aHostFeatures,
    const ffi::WGPULimits* aHostLimits, ffi::WGPULimits* aAnswer);

TEST(StealthWebGPUDeclaration, RequestDeviceIsClampedToTheRealAdapter)
{
  auto restore =
      MakeScopeExit([] { Preferences::ClearUser("zoom.stealth.fpp.hw_seed"); });
  constexpr uint64_t kHostFeatures = 0x5;
  ffi::WGPULimits host = {};
  SetLimit(&host, Limit::MaxTextureDimension2D, 8192);
  SetLimit(&host, Limit::MinUniformBufferOffsetAlignment, 64);
  const auto asked = [] {
    ffi::WGPULimits limits = {};
    SetLimit(&limits, Limit::MaxTextureDimension2D, 16384);
    SetLimit(&limits, Limit::MinUniformBufferOffsetAlignment, 32);
    return limits;
  };

  // Engine on: wgpu gets the AND of the features, the lower "max" and the
  // higher "min"; the answer is what was asked for.
  Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  uint64_t features = 0x7;
  ffi::WGPULimits limits = asked();
  ffi::WGPULimits answer = {};
  EXPECT_TRUE(stealth_wgpu_cut_device_request(&features, &limits, kHostFeatures,
                                              &host, &answer));
  EXPECT_EQ(features, kHostFeatures);
  EXPECT_EQ(GetLimit(limits, Limit::MaxTextureDimension2D), 8192u);
  EXPECT_EQ(GetLimit(limits, Limit::MinUniformBufferOffsetAlignment), 64u);
  EXPECT_EQ(GetLimit(answer, Limit::MaxTextureDimension2D), 16384u);
  EXPECT_EQ(GetLimit(answer, Limit::MinUniformBufferOffsetAlignment), 32u);

  // Negative control, engine off: Firefox's request is left as it is.
  Preferences::ClearUser("zoom.stealth.fpp.hw_seed");
  features = 0x7;
  limits = asked();
  EXPECT_FALSE(stealth_wgpu_cut_device_request(&features, &limits,
                                               kHostFeatures, &host, &answer));
  EXPECT_EQ(features, 0x7u);
  EXPECT_EQ(GetLimit(limits, Limit::MaxTextureDimension2D), 16384u);
  EXPECT_EQ(GetLimit(limits, Limit::MinUniformBufferOffsetAlignment), 32u);
}

// The answer follows the specification's steps for a new device, as a device
// made from the uncut request would: the per-stage storage limits are the
// largest of the three asked, whatever the host has.
TEST(StealthWebGPUDeclaration, DeviceStageLimitsAreTheLargestAsked)
{
  auto restore =
      MakeScopeExit([] { Preferences::ClearUser("zoom.stealth.fpp.hw_seed"); });
  Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
  uint64_t features = 0;
  ffi::WGPULimits host = {};
  SetLimit(&host, Limit::MaxStorageBuffersPerShaderStage, 4);
  SetLimit(&host, Limit::MaxStorageBuffersInVertexStage, 4);
  SetLimit(&host, Limit::MaxStorageBuffersInFragmentStage, 4);
  ffi::WGPULimits limits = {};
  SetLimit(&limits, Limit::MaxStorageBuffersPerShaderStage, 8);
  SetLimit(&limits, Limit::MaxStorageBuffersInVertexStage, 10);
  SetLimit(&limits, Limit::MaxStorageBuffersInFragmentStage, 8);
  ffi::WGPULimits answer = {};
  ASSERT_TRUE(stealth_wgpu_cut_device_request(&features, &limits, 0, &host,
                                              &answer));
  EXPECT_EQ(GetLimit(limits, Limit::MaxStorageBuffersInVertexStage), 4u);
  for (const auto limit : {Limit::MaxStorageBuffersPerShaderStage,
                           Limit::MaxStorageBuffersInVertexStage,
                           Limit::MaxStorageBuffersInFragmentStage}) {
    EXPECT_EQ(GetLimit(answer, limit), 10u);
  }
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

#endif  // XP_WIN

#if defined(XP_LINUX) && !defined(ANDROID) && defined(__x86_64__)

#  include <dlfcn.h>
#  include <spawn.h>
#  include <sys/wait.h>
#  include <unistd.h>

#  include <cerrno>
#  include <cstdlib>
#  include <fstream>
#  include <iterator>
#  include <set>
#  include <string>
#  include <vector>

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
// maxBindingsPerBindGroup (u32::MAX, as retail on D3D12) among them.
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
  EXPECT_EQ(badLimits, 0u) << reinterpret_cast<const char*>(badNames);
}

// gfxPlatform::InitWebGPUConfig calls StealthWebGPUPlatformInit: with the
// engine on, WebGPU stays as Firefox decided when the bundled driver is there
// and no loader of the host is mapped (it is turned off otherwise, never left
// to a host driver), and nothing is mapped here: the first server maps the
// driver (StartupLeavesTheDriverToTheFirstServer). Engine off: the answer is
// Firefox's.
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
}

// Startup only decides, it maps nothing: with the engine on, the bundled
// driver is still unmapped after gfxPlatform::InitWebGPUConfig has run, and the
// first WebGPU server maps it right before wgpu opens "libvulkan.so.1", so the
// adapter is ours. The check runs in a fresh process because the tests above
// have already mapped the library in this one; the test starts the same binary
// again, filtered to this case, and reads the verdict from a state file (a
// filter that runs nothing leaves it empty, and the parent fails on that).
// What it avoids: about 20 MiB of resident memory in the main process of a
// browser whose pages never use WebGPU (run 48675080932 of
// oss-invisible/ProcessModel, host-gl).
extern char** environ;

namespace {

constexpr char kLavapipeChildVar[] = "STEALTH_GTEST_LAVAPIPE_CHILD";

// <dir of the executable>/lavapipe/libvulkan_lvp.so, empty when unknown.
std::string BundledLavapipePath() {
  char exe[4096];
  const ssize_t len = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  if (len <= 0) {
    return std::string();
  }
  std::string path(exe, size_t(len));
  const auto slash = path.rfind('/');
  if (slash == std::string::npos) {
    return std::string();
  }
  path.replace(slash, std::string::npos, "/lavapipe/libvulkan_lvp.so");
  return path;
}

// The fresh process: startup with the engine on maps nothing, then the first
// server does.
void StartupLeavesTheDriverChild(const char* aStatePath) {
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
  Preferences::ClearUser(kSeedPref);
  gfxPlatform::GetPlatform();

  Preferences::SetInt(kSeedPref, 7);
  gfx::gfxVars::SetAllowWebGPU(true);
  StealthWebGPUPlatformInit();
  EXPECT_TRUE(gfx::gfxVars::AllowWebGPU());
  const std::string ours = BundledLavapipePath();
  ASSERT_FALSE(ours.empty());
  void* mapped = dlopen(ours.c_str(), RTLD_NOW | RTLD_NOLOAD);
  EXPECT_FALSE(mapped) << "startup mapped the bundled Vulkan driver: " << ours;
  if (mapped) {
    dlclose(mapped);
  }

  // The first server: it maps the driver, and the adapter is ours.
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
  void* byName = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
  ASSERT_TRUE(byName);
  Dl_info info = {};
  ASSERT_TRUE(dladdr(dlsym(byName, "vkGetInstanceProcAddr"), &info));
  dlclose(byName);
  ASSERT_TRUE(info.dli_fname);
  EXPECT_NE(std::string(info.dli_fname).find("/lavapipe/libvulkan_lvp.so"),
            std::string::npos)
      << info.dli_fname;

  if (!::testing::Test::HasFailure()) {
    std::ofstream(aStatePath) << "passed";
  }
}

// The parent: this binary again, with the same arguments and environment
// except for the filter, which selects the case aCase of the suite, and the
// state file.
void RunCaseInFreshProcess(const char* aCase) {
  const char* tmpDir = getenv("TMPDIR");
  std::string statePath =
      std::string(tmpDir && *tmpDir ? tmpDir : "/tmp") +
      "/stealth_lavapipe_child_XXXXXX";
  const int fd = mkstemp(&statePath[0]);
  ASSERT_NE(fd, -1);
  close(fd);
  auto removeState = MakeScopeExit([&] { unlink(statePath.c_str()); });

  std::vector<std::string> args;
  {
    std::ifstream cmdline("/proc/self/cmdline", std::ios::binary);
    ASSERT_TRUE(cmdline.is_open());
    const std::string all((std::istreambuf_iterator<char>(cmdline)),
                          std::istreambuf_iterator<char>());
    size_t start = 0;
    while (start < all.size()) {
      size_t end = all.find('\0', start);
      if (end == std::string::npos) {
        end = all.size();
      }
      const std::string arg = all.substr(start, end - start);
      start = end + 1;
      if (arg.rfind("--gtest_filter", 0) == 0 ||
          arg.rfind("--gtest_output", 0) == 0) {
        continue;
      }
      args.push_back(arg);
    }
  }
  ASSERT_FALSE(args.empty());
  std::vector<char*> argv;
  for (std::string& arg : args) {
    argv.push_back(arg.data());
  }
  argv.push_back(nullptr);

  // The child writes no report of its own: GTEST_OUTPUT and
  // MOZ_GTEST_LOG_PATH (GTestRunner.cpp opens it with "w") name the parent's.
  std::vector<std::string> env;
  for (char** e = environ; e && *e; e++) {
    const std::string entry(*e);
    if (entry.rfind("GTEST_FILTER=", 0) == 0 ||
        entry.rfind("GTEST_OUTPUT=", 0) == 0 ||
        entry.rfind("MOZ_GTEST_LOG_PATH=", 0) == 0 ||
        entry.rfind(std::string(kLavapipeChildVar) + "=", 0) == 0) {
      continue;
    }
    env.push_back(entry);
  }
  env.push_back(std::string("GTEST_FILTER=StealthWebGPUBundledVulkan.") +
                aCase);
  env.push_back(std::string(kLavapipeChildVar) + "=" + statePath);
  std::vector<char*> envp;
  for (std::string& entry : env) {
    envp.push_back(entry.data());
  }
  envp.push_back(nullptr);

  pid_t pid = 0;
  ASSERT_EQ(posix_spawn(&pid, "/proc/self/exe", nullptr, nullptr, argv.data(),
                        envp.data()),
            0);
  int status = 0;
  pid_t waited;
  do {
    waited = waitpid(pid, &status, 0);
  } while (waited == -1 && errno == EINTR);
  ASSERT_EQ(waited, pid);
  ASSERT_TRUE(WIFEXITED(status) && WEXITSTATUS(status) == 0)
      << "the new process failed, its output is above: "
      << (WIFSIGNALED(status) ? "signal " + std::to_string(WTERMSIG(status))
                              : "exit status " +
                                    std::to_string(WEXITSTATUS(status)));

  // A filter that ran nothing exits 0 too: the child writes this only when it
  // ran the case and nothing failed.
  std::ifstream state(statePath);
  const std::string verdict((std::istreambuf_iterator<char>(state)),
                            std::istreambuf_iterator<char>());
  EXPECT_EQ(verdict, "passed");
}

// The fresh process of AnotherLoaderNamedLikeOursIsNeverUsed: startup with the
// engine on maps nothing, then a loader that is not ours is mapped under the
// loader's name, and the first server must not use it.
void AnotherLoaderChild(const char* aStatePath) {
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kSeedPref); });
  Preferences::ClearUser(kSeedPref);
  gfxPlatform::GetPlatform();

  Preferences::SetInt(kSeedPref, 7);
  gfx::gfxVars::SetAllowWebGPU(true);
  StealthWebGPUPlatformInit();
  ASSERT_TRUE(gfx::gfxVars::AllowWebGPU())
      << "a loader was mapped before the test mapped the other one";
  const std::string ours = BundledLavapipePath();
  ASSERT_FALSE(ours.empty());

  // The other loader: a copy of our driver (same SONAME, libvulkan.so.1) under
  // another path and inode, mapped after startup. The copy's file and folder
  // go when this function returns; the mapping stays valid.
  const char* tmpDir = getenv("TMPDIR");
  std::string dir = std::string(tmpDir && *tmpDir ? tmpDir : "/tmp") +
                    "/stealth_other_loader_XXXXXX";
  ASSERT_TRUE(mkdtemp(&dir[0]));
  const std::string copy = dir + "/libvulkan_lvp.so";
  auto removeCopy = MakeScopeExit([&] {
    unlink(copy.c_str());
    rmdir(dir.c_str());
  });
  {
    std::ifstream from(ours, std::ios::binary);
    ASSERT_TRUE(from.is_open()) << ours;
    std::ofstream to(copy, std::ios::binary);
    ASSERT_TRUE(to.is_open()) << copy;
    to << from.rdbuf();
    to.flush();
    ASSERT_TRUE(to.good()) << "the copy of " << ours << " failed";
  }
  void* other = dlopen(copy.c_str(), RTLD_NOW | RTLD_LOCAL);
  const char* error = dlerror();
  ASSERT_TRUE(other) << copy << ": " << (error ? error : "no message");

  // The first server: with a loader mapped under the name that is not ours, it
  // maps nothing and Vulkan leaves its backends, so there is no adapter.
  ffi::WGPULimits declared = {};
  ASSERT_TRUE(
      StealthParseWebGPULimits(nsLiteralCString(kRetail), Key, declared));
  uint8_t name[256] = {};
  uint32_t badLimits = 0xffffffff;
  uint8_t badNames[2048] = {};
  EXPECT_EQ(stealth_wgpu_vulkan_adapter(name, sizeof(name), &declared,
                                        &badLimits, badNames, sizeof(badNames)),
            0u)
      << "an adapter answered with another loader mapped under the name: "
      << reinterpret_cast<const char*>(name);
  void* mapped = dlopen(ours.c_str(), RTLD_NOW | RTLD_NOLOAD);
  EXPECT_FALSE(mapped) << "the server mapped our driver: " << ours;
  if (mapped) {
    dlclose(mapped);
  }
  void* byName = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_NOLOAD);
  ASSERT_TRUE(byName);
  Dl_info info = {};
  ASSERT_TRUE(dladdr(dlsym(byName, "vkGetInstanceProcAddr"), &info));
  dlclose(byName);
  ASSERT_TRUE(info.dli_fname);
  EXPECT_EQ(std::string(info.dli_fname).rfind(dir + "/", 0), 0u)
      << "the name libvulkan.so.1 leads to " << info.dli_fname
      << ", not to the other loader in " << dir;

  if (!::testing::Test::HasFailure()) {
    std::ofstream(aStatePath) << "passed";
  }
}

}  // namespace

TEST(StealthWebGPUBundledVulkan, StartupLeavesTheDriverToTheFirstServer)
{
  if (const char* statePath = getenv(kLavapipeChildVar)) {
    StartupLeavesTheDriverChild(statePath);
  } else {
    RunCaseInFreshProcess("StartupLeavesTheDriverToTheFirstServer");
  }
}

// Fail closed: when "libvulkan.so.1" already leads to a loader that is not
// ours (the host's, mapped after startup by something else in the process), the
// first WebGPU server does not map our driver and does not use that loader:
// Vulkan leaves the backends and there is no adapter, never the host's. The
// other loader here is a copy of our driver under another path, so the name
// resolves through its SONAME exactly as a host loader's would, and nothing
// else tells it from one. It runs in a fresh process (as the case above)
// because the tests above have mapped our driver in this one, and the host's
// loader is the thing that must be mapped there and then, not ours.
TEST(StealthWebGPUBundledVulkan, AnotherLoaderNamedLikeOursIsNeverUsed)
{
  if (const char* statePath = getenv(kLavapipeChildVar)) {
    AnotherLoaderChild(statePath);
  } else {
    RunCaseInFreshProcess("AnotherLoaderNamedLikeOursIsNeverUsed");
  }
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
