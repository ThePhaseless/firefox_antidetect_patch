# firefox_antidetect_patch, linux-arm64 fork

This fork of [oss-invisible/firefox_antidetect_patch](https://github.com/oss-invisible/firefox_antidetect_patch) builds upstream's stealth Firefox natively for linux-arm64 on GitHub's `ubuntu-24.04-arm` runner, with no x86 emulation. This branch, `arm64-73`, is pinned to upstream tag `firefox-73` (Firefox 159.0, BuildID 20261209161758), the tag `invisible-core 73.87.0` is sealed to. The firefox-58 port stays on the branch `arm64` with its release `firefox-58-arm64`.

## What this fork is, and what it is not

It contains only the changes an aarch64 build needs to draw, compute and report what upstream's linux-x86_64 build does. It adds no features and no fixes that upstream lacks, and it leaves the x86 builds as they are. Every hunk in a Mozilla, Skia, ffvpx or Mesa source file sits under an aarch64-only guard (`__aarch64__`, `SK_CPU_ARM64`, `DETECT_ARCH_AARCH64`) or in a file only the aarch64 build compiles. There are two exceptions. `0005` has no guard; see [The closed gfx/idwr](#the-closed-gfxidwr). And `0002` adds a Mesa patch file, `scripts/ci/lavapipe/0010-gallivm-aarch64-fixed-profile.patch`. Its hunks are guarded, but `lavapipe_build.py` applies every patch in that directory and hashes each into `lavapipe/VERSION.json` and the cache key. An x86 lavapipe built from the overlaid tree would therefore differ in that metadata. The fork never builds one: the x86 archives are upstream's, used as they are. The guards test only the CPU, so an Android, macOS or Windows aarch64 build of this tree would take them too; none is built.

Upstream's patch series stays byte-identical. The fork's changes are an overlay in `arm64/patches/`, applied in order by `arm64/apply.sh` after `tools/engine.py materialize`:

| Patch | What it changes |
| --- | --- |
| `0001-ci-linux-arm64-leg.patch` | Restores the `linux-arm64` CI leg that upstream removed after firefox-55: the leg row in `legs.py`, its retail platform and LTO mode in `upstream_toolchain.py`, a `linux-arm64` row in the toolchain lock, and the test edits a third leg needs. See [The CI leg](#the-ci-leg). |
| `0002-webgpu-lavapipe-aarch64.patch` | Builds two Mesa drivers natively for aarch64: lavapipe for WebGPU and, new at firefox-73, the llvmpipe that WebGL renders on (`llvmpipe/` in the archive). Both use a fixed CPU profile (`generic`, ARMv8.0 baseline), so no host CPU feature reaches LLVM. On top of that the patch reproduces two of x86's results. A multiply and an add are never fused, in the shader JIT or in Mesa's own C, because upstream's x86-64 profile has no FMA. Float `min` and `max` flush a subnormal operand to a signed zero, as x86's `minps` and `maxps` do under DAZ. One hunk in `gfx/gl/GLContextProviderEGL.cpp` asks WebGL's llvmpipe for desktop GL, as on x86. See [The WebGL context](#the-webgl-context). |
| `0003-canvas-aarch64-x86-arithmetic.patch` | Three NEON-only Skia paths (lowp `div255`, the `s32a_opaque` row blit, and the NEON-only legacy filter for rotated image shaders) are turned off on aarch64, so it runs the arithmetic x86 runs. Unchanged from firefox-58. |
| `0004-audio-fft-aarch64-x86-codelets.patch` | ffvpx's FFT codelets for 8, 16 and 32 points and the split-radix combine are ported from x86's FMA3 assembly instruction by instruction, so WebAudio's FFT gives the same bits as on x86. Unchanged from firefox-58. |
| `0005-build-without-closed-idwr.patch` | Removes the one `gfx/moz.build` line that enters `gfx/idwr`, a directory the fork does not have. |

The fork's workflows:

- `.github/workflows/arm64.yml`: build, gate, harnesses, publish.
- `arm64-gate.yml`: upstream's `gate.yml` plus the arm64 leg and a leaf-by-leaf diff.
- `arm64-fft-harness.yml`: the FFT probe on both architectures.
- `arm64-lavapipe-harness.yml`: WebGPU compute and render bytes on both architectures.
- `arm64-guard.yml`: keeps upstream's workflows off.

Upstream's workflows stay in the tree unchanged, because `tools/engine.py check` wants them equal to the series' copies. The fork's one edit outside its own files is in `tools/export_paths.py`, which lists the workflows that exist only at the repository root and now names the fork's five.

GitHub can disable a workflow only after its first run. `release.yml`, `theta-sweeper.yml` and `noreply-identity.yml` are disabled; the others have never run here. `arm64-guard.yml` disables every workflow that is not `arm64*.yml` and cancels its queued and running runs. It runs every 20 minutes on Monday from 03:00 UTC, when `release.yml`'s weekly schedule fires, and once a day. So a workflow's first run can still start before the guard disables it: the first push of this branch started `noreply-identity.yml` once, and the guard cancelled it. The branch `arm64` is the default branch. `main` is a copy of upstream's `main` and is not kept current.

### The closed gfx/idwr

At firefox-73 upstream moved `gfx/idwr` into a private repository (`fingerprint/fonts/idwr/CLOSED.json`). Upstream's release fetches it with a deploy key and materializes with it. The fork has no access, so it builds the tree upstream publishes for that case: `exported_tree_open` in `UPSTREAM.json`, the series without its closed directories (tree `768f2bfa5e41f717352fdb27e5fe7bd6e068ca12`). `gfx/moz.build` in that tree still enters `gfx/idwr`, which is not there, and `0005` removes that line. It is the fork's only hunk in a Mozilla file without an aarch64 guard. It applies only to the fork's own build: the x86 archives are upstream's.

The fork's archive therefore has no idwr code. Two things say this changes nothing a page can read:

- In the last public copy of idwr, its only includer is its own gtest. Upstream's `fingerprint/fonts/idwr/FEATURE.md` says: "Canvas and page text do not go through it: on Windows the system DWrite.dll rasterizes, on Linux FreeType does". The closed copy differs from the last public one, so this reading alone does not cover it.
- Upstream's firefox-73 linux-x86_64 archive was built with the closed idwr. The leaf diff compares the fork's arm64 build, built without it, against that archive. It finds 0 differences, with all 75294 `text.*` leaves and all 144 `blend.*` leaves compared and none excused (see Results).

The proof covers what the gate's pages draw and read. Closed idwr code that neither dump reaches stays unproven.

The `Idwr` gtest suite is not built: its sources live in the closed directory, and the fork builds no gtests (see [Not run on arm64](#not-run-on-arm64)).

### The CI leg

Since firefox-73, upstream reads the Rust release and Mozilla's PGO profile only from a committed lock, `scripts/ci/locks/upstream-FIREFOX_159_0_RELEASE.json`, which has rows for `linux-x86_64` and `win-x86_64`. `0001` adds a `linux-arm64` row and changes no other byte of the file. The row names Mozilla's own `linux64-aarch64` build of the same changeset (`5add844c2661`): Rust 1.95.0, and the PGO profile from Taskcluster task `UKqb36XTQgO0jyxyO2zhcg` (sha256 `900cf7ba54d9ddd2c6489b5239315ef3bb7314932cc2b4a17de34e94bf173911`, 19053704 bytes).

The plan job runs upstream's own CI tests, and a third leg reaches four of them. `0001` edits `test_ci.py`, `test_release_builder.py`, `test_hook_tests_judge_job.py` and `test_upstream_toolchain.py` to expect three legs: the two x86_64 legs on upstream's own build node, and linux-arm64 on GitHub's runner. It also restricts the two loops of `red_on_old_verdict.py` to the legs on the node. That verdict judges gtest reports, and the arm64 leg has none. For upstream's two legs the verdict is unchanged, and the fork never runs the verdict job. `scripts/ci/floors.json`, which holds each test module to an exact case count, is unchanged.

### The WebGL context

At firefox-73 WebGL on Linux no longer renders on the host's Mesa. It renders on an llvmpipe built from the same Mesa tree as lavapipe and shipped in the archive, and the gate's guards fail an archive without it. `0002` builds and ships that llvmpipe on linux-arm64.

Mozilla's `gfx.egl.prefer-gles.enabled` is true only on aarch64 GTK, so the arm64 build asked llvmpipe for GLES where x86 asks for desktop GL. [Run 49724985153](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49724985153) failed the gate's WebGL guards on it: `EXT_shader_texture_lod` was not served. That run produced no arm64 dump. A dump of its archive made by hand on an aarch64 host, outside CI, differed from x86 in `control.webgl1` and `control.webgl2`: 54 of 1024 pixels, at most one step per channel, on all 6 visits. The hunk in `gfx/gl/GLContextProviderEGL.cpp`, under `MOZ_WIDGET_GTK` and `__aarch64__`, sets the preference aside when WebGL's own llvmpipe is in use. The next run has both keys equal.

## Results

Release: [firefox-73-arm64](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/tag/firefox-73-arm64)

Release run: [49764475281](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49764475281) (commit `70b0f934`). Every job passed: plan, lavapipe, build-linux-arm64, both harnesses, the gate on linux-arm64, linux-x86_64 and win-x86_64, host-gate, leaf-diff and publish. The archive is byte-identical to the one push run [49738917172](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49738917172) built from an earlier commit of this branch with the same overlay.

- [host-gate](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49764475281/job/153334250075): upstream's host gate from wrapper `v0.63.1`, run on the arm64 dump beside upstream's own firefox-73 x86 archives. Result: `HOST GATE OK: 0 failures`.
- [leaf-diff](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49764475281/job/153334250165): every leaf of the linux-arm64 dump against the linux-x86_64 dump, same seeds and DPRs. Result: 6 visits (DPR 1.0 and 1.5, seeds 11, 12 and 13), 98628 checked leaves equal, 0 failures. By namespace: `blend` 144, `control` 192, `state` 378, `surface` 22620, `text` 75294.
- [lavapipe-harness](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49764475281/job/153313684800): WebGPU compute and render bytes from this run's lavapipe library on Neoverse-N2 against the library in upstream's x86 archive on an AMD EPYC 9V45. All three render targets are equal. Compute is equal except for 111 NaN words, which carry each CPU's default NaN (see Not covered).
- [fft-harness](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49764475281/job/153313352211): WebAudio's FFT on both architectures. The aarch64 output equals the x86 AVX2 and FMA3 codelets'.

The release keeps the output and the full logs of the two gate jobs, because run logs expire: [host-gate.txt](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64/host-gate.txt), [host-gate.log](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64/host-gate.log), [leaf-diff.txt](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64/leaf-diff.txt), [leaf-diff.log](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64/leaf-diff.log) and [exceptions.diff](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64/exceptions.diff).

The proof uses wrapper `invisible-playwright v0.63.1` and core `invisible-core v73.87.0`. A different wrapper ref needs a new proof, because the leaf diff follows that wrapper's compare.

### The one change to exceptions.json

Upstream's `exceptions.json` has one entry that excuses `control.webgl1` and `control.webgl2` on its Linux legs, where the gate compares each leg with Windows. The arm64 leg draws WebGL on the same llvmpipe as those legs, built for aarch64, so the gate adds `linux-arm64` to that same entry:

```diff
@@ -42,7 +42,7 @@
               "text.metrics.*.actualBoundingBoxRight", "text.fallbackwidth.*.serif",
               "text.fallbackwidth.*.monospace"],
      "why": "phase 4: text from idwr (DWrite 26100) on every OS; today Windows asks the host's DWrite and Linux FreeType. Only the rasterised glyphs, their advances and ink extents and the serif/monospace fallback widths differ (firefox-59 dumps): text.adjust, text.fonts, text.rect, text.units and the vertical metrics are held"},
-    {"keys": ["control.webgl1", "control.webgl2"], "legs": ["linux-x86_64", "linux-x86_64-debian12"],
+    {"keys": ["control.webgl1", "control.webgl2"], "legs": ["linux-x86_64", "linux-x86_64-debian12", "linux-arm64"],
      "why": "WebGL draws through the host's driver (llvmpipe here, ANGLE on Windows); a host-independent rasterizer is its own project"}
   ]
 }
```

That is the only change, and the host-gate job stops if the edit is anything but this one line. No entry is added for arm64 alone, and no other key is excused for arm64 alone. The leaf diff still holds the two WebGL keys, and every `surface.webgl*` leaf, to equality between the Linux legs. Its allowlist, `arm64/tools/leaf_diff_allow.json`, is empty. In the release run both keys are equal on all 6 visits.

### Keys the gate does not hold to equality

The leaf diff drops `diag.*` and `ab.*` keys, as the gate's compare does. It follows what the gate excuses on every leg, so these keys are listed with their state but never fail:

- the wrapper's `noise` and `network` entries, both empty in v0.63.1;
- the wrapper's `measurement` entry, `surface.document.hasFocus` (a runtime focus state). In the release run it is equal on all 6 visits.

The gate also excuses `blend.*` and a list of `text.*` keys on every leg as known defects. The leaf diff does not: it holds every `text.*` and `blend.*` leaf to equality between linux-arm64 and linux-x86_64.

### Not run on arm64

The fork runs upstream's `gate` job with every step on three rows (upstream's linux-x86_64 and win-x86_64 archives, and the arm64 build), upstream's `host-gate`, the leaf diff and the two harnesses. The arm64 row drives the gate with `--click`, as upstream's Windows row does; only upstream's linux-x86_64 row runs `--full`.

These upstream jobs are not run on the arm64 build:

- from the gate: `wrapper-e2e`, and `wrapper-e2e-complete`, `playwright-firefox` and `linux-deps-e2e`, which exist only for it;
- `xpcshell`, `cargo-tests` and `package-ab`;
- from the release: the gtests (`gtest-linux`, `gtest-cross`, `linux-deps-gtest`, `hook-tests-judge` and the red-on-old verdict), `wrapper-refs`, `checks` and `junit-py`.

The build makes no gtests and no crash symbols.

### How the arm64 jobs differ from upstream's

The build job's steps are firefox-73's `release.yml`'s. Upstream runs them on its own build node. The fork runs them on a GitHub-hosted runner. The inputs arrive differently, and no build flag changes:

- Disk cleanup, compressed swap and a 32 GB swap file come first, as in the fork's firefox-58 build.
- CPython 3.12.16 and 3.11.18 come from `actions/setup-python`. Upstream asserts they are already in its node's tool cache.
- The Python wheelhouses come from upstream's `py-deps.yml`, called with the arm64 runner.
- Linux packages come from Ubuntu's mirror at run time: the build tools, lavapipe's tools (`glslang-tools` pinned at `14.0.0-2`, as on upstream's node) and, on the gate's arm64 row, `playwright install-deps firefox`. Upstream's `linux-deps` packages are amd64 only.
- lavapipe and llvmpipe are built in a job of their own before the build and cached by their inputs. The build takes them from that job's artifact.
- The compiler and sysroot are the ones the build bootstraps, and the Rust release and PGO profile come from the lock, as on x86.
- `MOZ_BUILD_DATE` is upstream's x86 BuildID, read from upstream's seal, so the engine directory has the same name on both architectures.
- The compile cache is saved only from `arm64-73`, and a run keeps its archive as an artifact for 7 days.

## Not covered

The gate, the leaf diff and the two harnesses measure only what their scenes draw and read. The fork makes no claim about the following:

- NaN bit patterns. A NaN that an operation creates (`inf - inf`, or `mod` by zero in a shader) is the CPU's default NaN: `ffc00000` on x86, with the sign bit set, and `7fc00000` on aarch64. A page can read it back as bits through WebGPU compute. The lavapipe harness finds it in 111 results of `mod()` by a subnormal, which flushes to zero. It counts exactly that pair and fails on anything else. Plain JavaScript shows the same. Measured on the firefox-58 build: `Infinity - Infinity`, computed at runtime and stored in a `Float64Array`, reads back through a `Uint8Array` as `[0,0,0,0,0,0,248,255]` on x86 and `[0,0,0,0,0,0,248,127]` on arm64 (`Float32Array`: `[0,0,192,255]` and `[0,0,192,127]`), in the interpreter and in the JIT. SpiderMonkey keeps the hardware's NaN on purpose. Matching it would mean rewriting NaN results in lavapipe's JIT and in SpiderMonkey, code no upstream patch touches, so the fork leaves it.
- WebGPU outside the lavapipe harness's shaders. The harness holds 60 float operations, interpolated varyings, derivatives, trilinear and bilinear filtering, blending and subnormal `min`/`max` to byte equality. No other shader, texture format or sampler mode is checked.
- WebGL outside the gate's scenes. The gate compares one drawn image each for WebGL 1 and 2 (`control.webgl1`, `control.webgl2`) and the `surface.webgl*` leaves. llvmpipe's shader JIT emits different instructions on the two architectures, and no harness compares its output beyond those scenes.
- JIT timing.
- Decoded audio bits (`decodeAudioData`). They were measured on the firefox-58 build in [run 46063377712](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/46063377712) and not again at firefox-73. MP3, Vorbis, FLAC and WAV decoded to the same bits at the clip's own sample rate. The last bits differed (at most about 5e-7) in three cases:
  - whenever the decode resamples: x86 compiles the Speex resampler's `resample_sse.c`, and aarch64 runs its scalar loop (`media/libspeex_resampler/src/moz.build` enables NEON only for 32-bit arm);
  - for Opus at any rate: libopus has aarch64 NEON code for the inverse MDCT, the comb filter and de-emphasis, where x86 runs C and SSE;
  - for AAC, which Firefox decodes with the host's own libavcodec, not engine code.

  No upstream patch touches these paths, so the fork leaves them.
- The six blend modes that go through x86's approximate `RCPPS` reciprocal: `color-dodge`, `color-burn`, `hue`, `saturation`, `color` and `luminosity`. The gate's composite scenes draw all six (`control.composite.*`), and they are equal between the Linux legs there. Other inputs are unproven, because x86's `RCPPS` result depends on the CPU vendor.
- Skia's `rcp_precise` and `rsqrt` stages. x86 AVX2 uses `RCPPS` plus one fused Newton step and `RSQRTPS`; NEON uses `vrecpe` plus two `vrecps` steps and `vrsqrte` plus one step. They are reached by perspective transforms and SkSL `inverse()` of a 2x2 matrix, which canvas 2D cannot reach.
- Only one arm CPU model was tested: Neoverse-N2, GitHub's `ubuntu-24.04-arm` runner. In the release run the x86 gate legs ran on an Intel Xeon 6975P-C (Linux) and an AMD EPYC 9V45 (Windows). Push run 49738917172, on an Intel Xeon Platinum 8573C and an AMD EPYC 9V74, gave a byte-identical leaf diff.
- Android, macOS and Windows on aarch64 are not built.
- Constant expressions that LLVM or Mesa fold at shader compile time with the host's libm (for example `sin` of a constant). The harness feeds only runtime inputs.
- Closed `gfx/idwr` code that the gate's pages do not reach (see [The closed gfx/idwr](#the-closed-gfxidwr)).

## Using the engine

The core's packaged seal has no linux-arm64 asset and lists arm64 as retired after firefox-55. A seal file that has the arm64 entry gets past that. The release's `seal.json` is upstream's firefox-73 seal with two differences, and the publish job asserts there are no others:

- It has one more asset, the arm64 archive, with the x86 archives' BuildID:

  ```json
  "firefox-159.0-stealth-linux-arm64.tar.gz": {"arch": "arm64", "build_id": "20261209161758", "entry_rel": "firefox", "omni_sha256": "83173bd7794ba19b2dcb634868c7fb097b4b6a201ea1150b722c29a42b2ab99c", "platform": "linux", "sha256": "605b760b0e5bb85ad872059456b23548bde041b366e70cef3154690e9f405f66", "size": 289409663}
  ```

  The release's `checksums.txt` has the `sha256` of the archive and of `seal.json`.
- Its `source_commit` is `ed4b64dc67ce559c132325664c79c2d871e1ac46`, the commit `tools/engine.py materialize` makes of the open tree. `materialize` commits with fixed dates and a fixed identity, so every run and every local checkout gets this same commit. Upstream's seal has `87df9e14f3db13c8b7b1f4d4b8cf7e574fc30dd6`, the commit of the tree with the closed files, which the fork never had.

`series_commit` is upstream's in both seals (`203c5f1c80bf5a3451657521ce947559c8a94088`). To check that a core and this engine belong to the same series, compare `series_commit`, not `source_commit`.

The arm64 binary is that open tree plus `arm64/patches` at the commit in the release's `fork-commit.txt`, because the seal schema has no field for an overlay. The release's `source-tree.txt` holds the tree id, and the release notes say the same.

The core downloads only from upstream's release URL, so the engine has to be in place before it looks. Point `INVISIBLE_PLAYWRIGHT_ENGINE_DIR` at a directory holding the extracted archive under `firefox-73_159.0_20261209161758/` (the core's content-keyed name, `<tag>_<upstream_version>_<build_id>` from the seal), and `INVISIBLE_SEAL_FILE` at the seal. The archive has `./firefox` and `./application.ini` at its root. The first `invisible_playwright fetch` adopts the tree and writes its stamp, `.invisible-seal.json`, into it (it needs write access to that directory once), and no download happens. After that, a user without write access gets stamp hits. The core prints `invisible-core: substituted seal in effect: …` on stderr.

### Byparr

A design for Byparr's Dockerfile, the form of its firefox-58 pull request with this release's values (amd64 keeps the packaged seal and upstream's download):

```dockerfile
FROM base AS engine-amd64

FROM base AS engine-arm64
ARG ARM64_ENGINE_URL=https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-73-arm64
ARG ARM64_SEAL_SHA256=4b5ba77749977fe18fb0214fd1e9ea1adcca192f95440bab96cfcc3d4f51ae8c
ARG ARM64_ARCHIVE_SHA256=605b760b0e5bb85ad872059456b23548bde041b366e70cef3154690e9f405f66
ARG ARM64_ENGINE_TREE=firefox-73_159.0_20261209161758
ENV INVISIBLE_SEAL_FILE=/opt/invisible/seal.json \
    INVISIBLE_PLAYWRIGHT_ENGINE_DIR=/opt/invisible/engine
RUN mkdir -p "/opt/invisible/engine/$ARM64_ENGINE_TREE" \
 && curl -fsSL --retry 3 --retry-all-errors -o /opt/invisible/seal.json "$ARM64_ENGINE_URL/seal.json" \
 && curl -fsSL --retry 3 --retry-all-errors -o /tmp/engine.tar.gz "$ARM64_ENGINE_URL/firefox-159.0-stealth-linux-arm64.tar.gz" \
 && echo "$ARM64_SEAL_SHA256  /opt/invisible/seal.json" | sha256sum -c - \
 && echo "$ARM64_ARCHIVE_SHA256  /tmp/engine.tar.gz" | sha256sum -c - \
 && tar xzf /tmp/engine.tar.gz --no-same-owner -C "/opt/invisible/engine/$ARM64_ENGINE_TREE" \
 && rm /tmp/engine.tar.gz

# TARGETARCH is predefined in the global scope, so FROM can use it
FROM engine-${TARGETARCH} AS app
# ... the existing app stage, with this check right after `uv sync`:
RUN if [ -n "${INVISIBLE_SEAL_FILE:-}" ]; then uv run python -c 'import os, sys; from invisible_core.seal import load_seal, packaged_seal_path; p, e = load_seal(packaged_seal_path()), load_seal(os.environ["INVISIBLE_SEAL_FILE"]); k = lambda s: (s.tag, s.upstream_version, s.series_commit); k(p) == k(e) or sys.exit(f"invisible-core is sealed to {p.tag} ({p.upstream_version}, series {p.series_commit}) but the arm64 engine seal is {e.tag} ({e.upstream_version}, series {e.series_commit}): publish a matching arm64 release in ThePhaseless/firefox_antidetect_patch and update the ARM64_* args")'; fi
# ... and its root-time `uv run python -m invisible_playwright fetch` adopts and stamps
# /opt/invisible/engine at build time
```

- `ARM64_ARCHIVE_SHA256` is the `sha256` of the arm64 entry in the seal. Both values come from the release's `checksums.txt`; a new fork release means updating both.
- The check after `uv sync` stops a lock bump from pairing a newer core with this engine. It compares the locked core's packaged seal (`tag`, `upstream_version`, `series_commit`) with the fork's seal and fails the build on any difference. It reads `series_commit` because `source_commit` differs from upstream's by design. With `invisible-core 73.87.0`, the packaged seal and this release's seal have the same `series_commit` and different `source_commit`s.
- Extract straight into `firefox-73_159.0_20261209161758`, the name the core adopts.
- The engine sits in `/opt/invisible/engine`, outside `/cache`, so a volume or tmpfs over `/cache` cannot hide it.
- Both variables stay set at runtime. Without `INVISIBLE_SEAL_FILE` the core refuses arm64 as a retired leg.

The adoption was checked on an aarch64 host in `python:3.13-slim` with `invisible-core 73.87.0` and `invisible-playwright 0.63.1`, on the files from this release's URLs. Both files passed `sha256sum -c` against `checksums.txt`, and the `series_commit` check passed. `asset_for('linux', 'aarch64')` returned the arm64 entry. The root-time `fetch` printed `adopted the engine already cached at /opt/invisible/engine/firefox-73_159.0_20261209161758 ... no download needed`. Uid 1000 cannot write to `/opt/invisible`. With an empty `/cache`, it got that tree's `firefox` from both `fetch` and `ensure_binary()`, and from `ensure_binary()` again behind a dead proxy. The bare image has no GTK, so Firefox does not start there. With the GTK and X libraries installed, `firefox --version` prints `Mozilla Firefox 159.0`.

## License

The fork's own changes are under 0BSD; see [LICENSE](LICENSE) for the scope. Mozilla files stay under MPL-2.0, and patch hunks to Skia, ffvpx and Mesa files keep those projects' licenses. Upstream's own code is not relicensed.
