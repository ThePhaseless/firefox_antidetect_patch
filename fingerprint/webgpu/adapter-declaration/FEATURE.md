# fingerprint/webgpu/adapter-declaration

Category: spoof
Prefs: zoom.stealth.webgpu.adapter, zoom.stealth.webgpu.features, zoom.stealth.webgpu.limits, zoom.stealth.fpp.hw_seed (the software adapter on Windows)
Test: gfx/tests/gtest/TestStealthWebGPUDeclaration.cpp (StealthWebGPUDeclaration.*, among them RequestDeviceIsClampedToTheRealAdapter (the request the server gives wgpu is cut to the host adapter and the answer is what was asked; engine off leaves it as Firefox builds it); StealthWebGPUDeclaration.DeviceStageLimitsAreTheLargestAsked (the answered per-stage limits are raised to the largest asked, as wgpu does); StealthWebGPUDeclaration.TheDeclaredOrderDoesNotReachThePage (the declaration reaches the constructor's loop as bits); StealthWebGPUBundledVulkan.AllowWebGPUFollowsTheBundledVulkan, Linux x86_64 (StealthWebGPUPlatformInit maps nothing and leaves AllowWebGPU as Firefox decided when our driver is there; engine off leaves it alone); StealthWebGPUBundledVulkan.StartupLeavesTheDriverToTheFirstServer, Linux x86_64 (in a fresh process: after startup our driver is not mapped; the first server maps it under the loader's name and the adapter is ours); StealthWebGPUBundledVulkan.AnotherLoaderNamedLikeOursIsNeverUsed, Linux x86_64 (in a fresh process: with another loader mapped under the name libvulkan.so.1 after startup, the first server maps nothing of ours, Vulkan leaves its backends and there is no adapter, never the host's); StealthWebGPUAdapter.* (gfx/tests/gtest/TestStealthWebGPUDeclaration.cpp), Windows only (among them NoCompositorDeviceLeavesNoUninitialisedLuid: the compositor LUID the server reads is the same whatever the memory held before the call): on the GPU-less CI runner the compositor search finds nothing and the adapter must be WARP, engine off keeps null, a found adapter is left alone). Wrapper e2e (tests/test_webgpu_adapter_is_declared_e2e.py: the page sees the declared features, limits and isFallbackAdapter, forceFallbackAdapter answers true, a requestDevice at a declared maximum succeeds; a declared GPU without Direct3D 12 resolves requestAdapter with null and an unknown featureLevel warns and resolves null as stock; tests/test_webgpu_external_texture_e2e.py: importExternalTexture exists on every OS). Host gate: navigator.gpu.requestAdapter() non-null with info.isFallbackAdapter false on the GPU-less Windows runner. Linux x86_64: StealthWebGPUBundledVulkan.* (the loader's name leads to our lavapipe, the adapter is ours at 128 bits and has every declared limit, no host libvulkan is mapped); scripts/ci/test_ci.py (the workflow builds and ships it, the library check).

## What it does

On Windows the server answers null when the compositor's D3D12 adapter is not
among wgpu's, which is every host without a GPU (the Basic Render Driver
adapter is dropped by wgpu-hal, or there is no compositor device). With the
engine on, that search falling empty takes the software D3D12 adapter (WARP),
present on every Windows host, so a page gets an adapter as on retail with the
declared GPU; features, limits and isFallbackAdapter stay declared
(gfx/wgpu_bindings/src/stealth_webgpu_adapter.rs). The compositor LUID out
parameter is zeroed first, so a missing compositor device is no match rather
than uninitialised memory read by Mozilla's code.

The WebGPU adapter a page sees is declared by invisible_core, never read from the host. Firefox's
Adapter::Adapter hands the page the features and limits wgpu reports for the real adapter (D3D12 on
Windows, Vulkan on Linux, a CPU adapter on a Linux machine with no GPU), clamped only under
resistFingerprinting. Retail Firefox 159 for Windows reports
13 features and 35 limits that are identical for an RTX 5080, an Intel iGPU and WARP:
constants of Firefox's D3D12 backend, not of the GPU. Linux without the declaration answers
isFallbackAdapter true, one extra feature (clip-distances) and different limits. So the core declares them once, and "none" for a
GPU without Direct3D 12 (requestAdapter resolves null, as on such a machine). isFallbackAdapter is true
only for an adapter asked for with forceFallbackAdapter, as retail's WARP answers.

What reaches wgpu stays real: the server cuts the features and limits of a RequestDevice to what the
host adapter supports, so asking for a declared maximum the host lacks still gives a device, and
`device.limits` answers what the page asked for, as on retail, with the per-stage limits raised to the
largest asked as wgpu does.

`adapter.features` is a setlike a page iterates, so its order is Firefox's: the declaration reaches the
loop of `Adapter::Adapter` as feature bits, and the loop inserts them in the order of the bits.

## Linux: our own Vulkan driver

WebGPU on Linux has only wgpu's Vulkan backend: with no Vulkan driver on the host
`requestAdapter()` would answer null, and with the host's Mesa its version would decide
limits and raster bytes. The driver ships in the package (`lavapipe/`, built in CI
by `scripts/ci/lavapipe_build.py` from pinned Mesa and LLVM, patched so no host
value reaches it: no environment, the x86-64 baseline, exact sqrt, fixed heap,
budget and threads, no udmabuf). There is no Vulkan loader: the library carries
the loader's SONAME and exports `vkGetInstanceProcAddr`, and
`StealthWebGPUPlatformInit` (gfxPlatform::InitWebGPUConfig, parent) only decides whether it can be
used and maps nothing; the first WebGPU server maps it in `wgpu_server_new` (`stealth_bundled_vulkan`),
right before wgpu opens "libvulkan.so.1" by name, so a browser whose pages never use WebGPU does not
carry it. Fail closed: a host loader mapped first or a missing file turn WebGPU off at startup; a mapping
that fails at the first server (another loader under the name, a file that cannot be mapped) takes Vulkan
out of the server's backends, and there is no adapter rather than the host's. x86_64 only: arm64
ships without it and WebGPU answers null there.

The host's `WGPU_*` variables do not reach the engine: invisible_core removes every variable whose name starts
with `WGPU_` from the environment it launches the engine with, and a core test
(`invisible_core/tests/test_the_wgpu_names_the_engine_reads_are_removed.py`, run by the series' checks on the Firefox tag)
fails on a name the engine's wgpu sources know and the core does not remove. The engine has no hook for them.
Started without the core nothing is declared and the variables act as in stock Firefox, so a page reads no
difference from it.

## Tests by hook

- `Instance::RequestAdapter`, the features, limits and `isFallbackAdapter`: wrapper:tests/test_webgpu_adapter_is_declared_e2e.py::test_the_page_sees_the_declared_adapter_e2e.
- The device request cut to the host and its answer (`server.rs`): wrapper:tests/test_webgpu_adapter_is_declared_e2e.py::test_a_declared_limit_above_the_real_one_still_gives_a_device_e2e (red when the descriptor reaches wgpu uncut).
- `settle` (the software adapter): wrapper:tests/test_webgpu_adapter_is_declared_e2e.py::test_the_page_sees_the_declared_adapter_e2e, its adapter is not null on the GPU-less Windows runner.
- LUID, `StealthWebGPUPlatformInit`, the bundled driver: the gtests above. `StealthWebGPUPlatformInit` has no test from a page: with the driver missing or a host loader mapped there is no adapter either way.

## Hooks in Mozilla files

- `dom/webgpu/Adapter.cpp`: the include in a block of ours after Mozilla's (registration); `if (StealthWebGPUDeclared()) return StealthWebGPUIsFallback(mParent.get());` first statement of `AdapterInfo::IsFallbackAdapter` (guard with a value; the engine is on, and the answer is the note the request left for the adapter, false for one without a note); the include of `StealthAdaptLimitKey.inc.h` at file scope before the constructor (registration: it declares Adapter.cpp's own static `ToJsKey`, so the declaration is keyed by the names the page reads); `remainingFeatureBits = StealthWebGPUFeatureBits(remainingFeatureBits);` before the `while (remainingFeatureBits)` loop of `Adapter::Adapter` (rewire: with the engine on the loop walks the declared bits instead of the host's, so it inserts them in Firefox's order; the function is in `StealthAdaptLimitKey.inc.h`, where Adapter.cpp's `FeatureImplementationStatus` names each bit); `StealthWebGPUDeclareAdapter(...)` right after the loop (anchor: it replaces the limits with the declared ones before the RFP clamp that Mozilla applies after).
- `dom/webgpu/Instance.cpp`: the include; `if (StealthWebGPUNoAdapter(promise)) return promise.forget();` in `Instance::RequestAdapter` right after the power preference is computed (anchor with a guard: it must run after Mozilla's own checks (the rejections, the `JS::WarnUTF8` for `featureLevel` and `xrCompatible`, null for an unknown `featureLevel`), which a guard at the top would change for the page, and before `wgpu_client_request_adapter`, the request to the real adapter; `StealthWebGPUNoAdapter` resolves the promise with null when the declared GPU has no Direct3D 12 adapter, and refuses a declaration that is neither "d3d12" nor "none"); `StealthWebGPUNoteRequest(this, adapter_id, aOptions.mForceFallbackAdapter)` after `RawId adapter_id = ...` and before `EnqueueRequestAdapterPromise` (anchor: it needs `adapter_id`, and the Adapter constructor consumes the note when the answer arrives).
- `dom/webgpu/ipc/WebGPUParent.cpp` (Windows): `StealthWebGPUZeroLuid(aOutLuid);` first statement of `wgpu_parent_get_compositor_device_luid` (notice): the out parameter is zeroed before Mozilla's code fills it only when it finds the LUID, so a missing compositor device reads as no match, not as uninitialised memory; the include.
- `dom/webgpu/moz.build`: `EXPORTS.mozilla.webgpu += [...]` and `SOURCES += [...]` after the closing `]` of the lists (registration); non-unified because our file has file-static helpers with short names.
- `gfx/thebes/gfxPlatform.cpp`: the include; `mozilla::webgpu::StealthWebGPUPlatformInit();` in `gfxPlatform::InitWebGPUConfig` after the `if (!IsGfxInfoStatusOkay(FEATURE_WEBGPU_EXTERNAL_TEXTURE...)) {...}` block and before the force-disable `#if` (anchor: the decision answers false when a host Vulkan loader is already mapped, so it stays after the gfxInfo call of the external texture, which could map one; it is not a wrap of `SetAllowWebGPU`). Linux's Vulkan driver is ours (see above). Declared exception: the line `#if !defined(XP_WIN) && !defined(XP_MACOSX) && 0` compiles out the force-disable of WebGPU external textures off Windows and macOS, because the engine presents Windows on every OS where the feature is on and the import runs on the shared-memory buffer path; restoring Mozilla's `#if` and wrapping `SetAllowWebGPUExternalTexture` is not provably identical (a user pref set to false, a gfxInfo blocklist).
- `gfx/wgpu_bindings/src/server.rs`: the `mod` line of our file at file level after the `use` block (registration; the `#[path]` is relative to the folder of the file, `gfx/wgpu_bindings/src`); `let backends = stealth_webgpu_adapter::stealth_bundled_vulkan(backends);` right after the `let backends = ...;` of `wgpu_server_new` (rewire, its Rust form: with the engine on it maps the bundled Vulkan driver under the loader's name before the instance opens the loader by name, and takes `VULKAN` out of the backends when it cannot be mapped; on any other OS and with the engine off the backends are returned as they came); `stealth_webgpu_adapter::settle(global, &desc, adapter_id, &mut result);` after the Windows compositor-LUID block of the `RequestAdapter` message (anchor: it changes `result`, which Mozilla reads on the next statement); `let (desc, asked) = stealth_webgpu_adapter::stealth_device_request(global, adapter_id, desc);` before the call that creates the device in the `RequestDevice` message (anchor: with the engine on wgpu gets the features and limits cut to the host adapter); `stealth_webgpu_adapter::stealth_device_answer(asked, global.device_limits(device_id))` around the limits of the answer (wrap: the answer is what was asked for). The per-stage rule of the answer is a copy of wgpu-core's, which is private: `STEALTH-MIRROR(webgpu-stage-limits)` in our file.
- `modules/libpref/init/StaticPrefList.yaml`: `dom.webgpu.external-texture.enabled` takes `true` (Windows' value) on its own line in the `#else` branch (declared value: the pref has a mirror `once` and reads this default).

## Our own files

- `dom/webgpu/StealthWebGPUDeclaration.cpp`
- `dom/webgpu/StealthWebGPUDeclaration.h`
- `gfx/tests/gtest/TestStealthWebGPUDeclaration.cpp`
- `gfx/wgpu_bindings/src/stealth_webgpu_adapter.rs`
- `dom/webgpu/StealthAdaptLimitKey.inc.h`

External textures (the host gate): retail Windows exposes GPUDevice.importExternalTexture
and it works; without the declaration Linux has no such method, because dom.webgpu.external-texture.enabled defaults to false
off Windows and macOS, and with the pref on gfxPlatform::InitWebGPUConfig force-disables the feature
("not supported on this Operating System"). The pref takes Windows' value on its own line in
StaticPrefList.yaml, and the force-disable is compiled out (one rewritten line each, in
removed-budget.json); off Windows the import runs on the generic shared-memory buffer path.

## Shape

chosen: hooks=22 files=8 removed=3 conflicts=0; declaration born in the wgpu server: hooks=15 files=6 removed=3 conflicts=0; why the declaration is read and refused in the content process, and born in the server a malformed one would take down the GPU process instead, a different result.

The other shape would rewrite features, limits and device type in the `RequestAdapter` message of `gfx/wgpu_bindings/src/server.rs`
(`process_message`) and drop the hooks of `dom/webgpu/Adapter.cpp` and `dom/webgpu/Instance.cpp`. `Adapter::Adapter` would then fill
the page's adapter from the answer with no hook. The three declaration prefs would be read, and refused through `StealthRefuse`, in the
process that runs the wgpu server, which every tab shares.

## Port note

Firefox 160 zeroes the compositor LUID out parameter itself: at that port `StealthWebGPUZeroLuid`, its line in
`WebGPUParent.cpp` and its gtest are removed.
