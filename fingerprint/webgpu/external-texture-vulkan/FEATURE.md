# fingerprint/webgpu/external-texture-vulkan

Category: backport, spoof
Prefs: none read directly
Test: gtest StealthWebGPUExternalTexture.* (gfx/tests/gtest/TestStealthWebGPUExternalTexture.cpp, calling gfx/wgpu_bindings/src/stealth_external_texture.rs; the SPIR-V the shaders compile to), wrapper:tests/test_webgpu_external_texture_e2e.py::test_an_imported_video_frame_is_sampled_with_its_colours_on_every_os_e2e (a VideoFrame imported, sampled and read back: binding and sampling on the real device)

## What it does

Every Linux host runs WebGPU on Vulkan, and Windows on D3D12. The vendored wgpu (4f4dc63)
has external textures on D3D12 only: without this folder on Linux `GPUDevice.importExternalTexture` exists but
every external texture and every bind group layout with one fails validation
(Features::EXTERNAL_TEXTURE missing), and a `texture_external` in a shader would
abort the GPU process at the SPIR-V writer's `unimplemented!()`. A page could tell.

The folder carries upstream wgpu's Vulkan external-texture work ahead of Mozilla
(BACKPORT.json: the merged binding support, the WIP SPIR-V lowering and its
prerequisites, the wgpu-core fixes that come with exposing the feature), with our fixes
to the WIP where it panics, writes invalid SPIR-V, or computes otherwise than the HLSL
helpers D3D12 runs (rounding, chroma scaling, clamp, plane-count default).

Upstream code is category `backport`: it is not ours, so it has no hook budget. It is
carried as the 32 commits in `commits/` (14 upstream picks, 12 fixes of ours, 6 test-only
commits that are not replayed), listed in BACKPORT.json and replayed on the revision the
tag vendors ([port-04](../../../docs/decisions/port-04-backport-as-commits.md)): `hooks.patch`
(its vendored part, checksum lines included) and the vendored file in `src/` are what the
replay produces, and `check --against <tag>` fails when they are not. The commits the
revision already has are dropped and recorded in `contained_in`; the whole folder is dropped
when Mozilla vendors a wgpu that has the feature (`drop_when`). The Cargo.toml table and the
Cargo.lock line of the `bytemuck` dependency of naga-types come from the third commit by rule;
`workspace_dependencies` gives the workspace table they expand.

## Hooks in Mozilla files

- `Cargo.lock` (the naga-types package's dependencies, hard): naga-types depends on bytemuck from upstream wgpu 66e992c3a (ExternalTextureTransferFunction moved there); the lock says what the vendored Cargo.toml says.
- `gfx/wgpu_bindings/src/lib.rs` (the module list after RawString): Declares our module with the function the gtest StealthWebGPUExternalTexture calls; the module is ours.
- `third_party/rust/naga-types/.cargo-checksum.json` (the hashes of the files the backport changes, hard): Cargo verifies vendored crates against these hashes; each changed or added file of the crate has its new sha256.
- `third_party/rust/naga-types/Cargo.toml` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga-types/src/lib.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga-types/src/spv.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/.cargo-checksum.json` (the hashes of the files the backport changes, hard): Cargo verifies vendored crates against these hashes; each changed or added file of the crate has its new sha256.
- `third_party/rust/naga/src/back/hlsl/writer.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/msl/writer.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/block.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/helpers.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/image.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/index.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/mod.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/ray/mod.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/ray/pipeline.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/ray/query.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/back/spv/writer.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/common/mod.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/front/type_gen.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/proc/namer.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/proc/type_methods.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/naga/src/valid/type.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-core/.cargo-checksum.json` (the hashes of the files the backport changes, hard): Cargo verifies vendored crates against these hashes; each changed or added file of the crate has its new sha256.
- `third_party/rust/wgpu-core/src/device/resource.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-hal/.cargo-checksum.json` (the hashes of the files the backport changes, hard): Cargo verifies vendored crates against these hashes; each changed or added file of the crate has its new sha256.
- `third_party/rust/wgpu-hal/src/vulkan/adapter.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-hal/src/vulkan/conv.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-hal/src/vulkan/device.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-hal/src/vulkan/mod.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.
- `third_party/rust/wgpu-types/.cargo-checksum.json` (the hashes of the files the backport changes, hard): Cargo verifies vendored crates against these hashes; each changed or added file of the crate has its new sha256.
- `third_party/rust/wgpu-types/src/texture/external_texture.rs` (upstream wgpu code (see BACKPORT.json), hard): Upstream wgpu's Vulkan external-texture code, as BACKPORT.json lists it, on the vendored 4f4dc63.

## Our own files

- `gfx/tests/gtest/TestStealthWebGPUExternalTexture.cpp`
- `gfx/wgpu_bindings/src/stealth_external_texture.rs`

## Upstream's file in `src/`

- `third_party/rust/naga/src/common/external_texture.rs` is upstream's file, created by the
  second commit (upstream eb4678dd0), not ours: the replay writes it, `check` compares it, and
  once Mozilla vendors it the replay drops it.

## Shape

chosen: hooks=2 files=33 removed=523 conflicts=1; leave the defect: hooks=0 files=0 removed=0 conflicts=0; why without it `GPUDevice.importExternalTexture` exists on a Linux host but every external texture fails validation, so a page reads an error where the retail browser on Windows gets a texture, and video in WebGPU does not work.

The other shape touches no Mozilla file. The wgpu that Firefox vendors (`third_party/rust/wgpu-hal/src/vulkan/device.rs`, `third_party/rust/naga/src/back/spv/image.rs`) has no external textures on Vulkan: there is no pref or hook point that provides them, the code has to be in the vendored crates, taken from upstream wgpu commits plus our fixes. The folder is dropped when Mozilla vendors a wgpu that has it.
