# firefox_antidetect_patch, linux-arm64 fork

This fork of [oss-invisible/firefox_antidetect_patch](https://github.com/oss-invisible/firefox_antidetect_patch) builds upstream's stealth Firefox natively for linux-arm64 on GitHub's `ubuntu-24.04-arm` runner, with no x86 emulation. This branch, `arm64-79`, is pinned to upstream tag `firefox-79` (Firefox 159.0, BuildID 20261225195858), the tag `invisible-core 79.93.0` is sealed to. Its release is `firefox-79-arm64`; see [Results](#results). The firefox-73 port stays on the branch `arm64-73` with its release `firefox-73-arm64`, and the firefox-58 port on the branch `arm64` with `firefox-58-arm64`.

## What this fork is, and what it is not

It contains only the changes an aarch64 build needs to draw, compute and report what upstream's linux-x86_64 build does. It adds no features and no fixes that upstream lacks, and it leaves the x86 builds as they are. Every hunk in a Mozilla, Skia, ffvpx or Mesa source file sits under an aarch64-only guard (`__aarch64__`, `SK_CPU_ARM64`, `DETECT_ARCH_AARCH64`) or in a file only the aarch64 build compiles. `0006` also widens four of upstream's own tests from x86_64 to x86_64 or aarch64, and on x86_64 each answers as before. There are two exceptions. `0005` has no guard; see [The closed gfx/idwr](#the-closed-gfxidwr). And `0002` adds a Mesa patch file, `scripts/ci/lavapipe/0011-gallivm-aarch64-fixed-profile.patch`. Its hunks are guarded, but `lavapipe_build.py` applies every patch in that directory and hashes each into `lavapipe/VERSION.json` and the cache key. An x86 lavapipe built from the overlaid tree would therefore differ in that metadata. The fork never builds one: the x86 archives are upstream's, used as they are. The guards test only the CPU, so an Android, macOS or Windows aarch64 build of this tree would take them too; none is built.

Upstream's patch series stays byte-identical. The fork's changes are an overlay in `arm64/patches/`, applied in order by `arm64/apply.sh` after `tools/engine.py materialize`:

| Patch | What it changes |
| --- | --- |
| `0001-ci-linux-arm64-leg.patch` | Restores the `linux-arm64` CI leg that upstream removed after firefox-55: the leg row in `legs.py` (GitHub's runner, beside upstream's two legs on Ubicloud's), its retail platform and LTO mode in `upstream_toolchain.py`, a `linux-arm64` row in the toolchain lock, and the test edits a third leg needs. See [The CI leg](#the-ci-leg). |
| `0002-webgpu-lavapipe-aarch64.patch` | Builds two Mesa drivers natively for aarch64: lavapipe for WebGPU and the llvmpipe that WebGL renders on (`llvmpipe/` in the archive). Both use a fixed CPU profile (`generic`, ARMv8.0 baseline), so no host CPU feature reaches LLVM. On top of that the patch reproduces two of x86's results. A multiply and an add are never fused, in the shader JIT or in Mesa's own C, because upstream's x86-64 profile has no FMA. Float `min` and `max` flush a subnormal operand to a signed zero, as x86's `minps` and `maxps` do under DAZ. One hunk in `gfx/gl/GLContextProviderEGL.cpp` asks WebGL's llvmpipe for desktop GL, as on x86. See [The WebGL context](#the-webgl-context). |
| `0003-canvas-aarch64-x86-arithmetic.patch` | Three NEON-only Skia paths (lowp `div255`, the `s32a_opaque` row blit, and the NEON-only legacy filter for rotated image shaders) are turned off on aarch64, so it runs the arithmetic x86 runs. Unchanged from firefox-58. |
| `0004-audio-fft-aarch64-x86-codelets.patch` | ffvpx's FFT codelets for 8, 16 and 32 points and the split-radix combine are ported from x86's FMA3 assembly instruction by instruction, so WebAudio's FFT gives the same bits as on x86. Unchanged from firefox-58. |
| `0005-build-without-closed-idwr.patch` | Removes what needs `gfx/idwr`, a directory the fork does not have: the `gfx/moz.build` line that enters it, and in `Preferences.cpp` one include and the two calls of `StealthBindMath()`, which only idwr defines. |
| `0006-bundled-h264-aac-aarch64.patch` | New at firefox-79. Builds upstream's bundled H.264 and AAC decoders on linux-arm64 as upstream builds them on Linux x86_64, with the six aarch64 files of FFmpeg that Mozilla's ffvpx lacks. See [The bundled H.264 and AAC decoders](#the-bundled-h264-and-aac-decoders). |

The fork's workflows:

- `.github/workflows/arm64.yml`: build, gate, harnesses, publish.
- `arm64-gate.yml`: upstream's `gate.yml` plus the arm64 leg and a leaf-by-leaf diff.
- `arm64-fft-harness.yml`: the FFT probe on both architectures.
- `arm64-lavapipe-harness.yml`: WebGPU compute and render bytes on both architectures.
- `arm64-guard.yml`: keeps upstream's workflows off.

Upstream's workflows stay in the tree unchanged, because `tools/engine.py check` wants them equal to the series' copies. The fork's one edit outside its own files is in `tools/export_paths.py`, which lists the workflows that exist only at the repository root and now names the fork's five.

GitHub can disable a workflow only after its first run. `release.yml`, `theta-sweeper.yml` and `noreply-identity.yml` are disabled; the others have never run here. `arm64-guard.yml` disables every workflow that is not `arm64*.yml` and cancels its queued and running runs. It runs every 20 minutes on Monday from 03:00 UTC, when `release.yml`'s weekly schedule fires, and once a day. So a workflow's first run can still start before the guard disables it: the first push of this branch started `noreply-identity.yml` once, and the guard cancelled it. The branch `arm64` is the default branch. `main` is a copy of upstream's `main` and is not kept current.

### The closed gfx/idwr

At firefox-73 upstream moved `gfx/idwr` into a private repository (`fingerprint/fonts/idwr/CLOSED.json`). Upstream's release fetches it with a deploy key and materializes with it. The fork has no access, so it builds the tree upstream publishes for that case: `exported_tree_open` in `UPSTREAM.json`, the series without its closed directories (tree `0ecfd65fba3c517fffe632afa62fd52618937e85` at firefox-79). `gfx/moz.build` in that tree still enters `gfx/idwr`, which is not there, and since firefox-78 `Preferences.cpp` calls `StealthBindMath()`, which only idwr defines, so libxul does not link. `0005` removes both. Its hunks are the fork's only ones in Mozilla files without an aarch64 guard. It applies only to the fork's own build: the x86 archives are upstream's.

The fork's archive therefore has no idwr code. For text that changes nothing the gate can see. For math it does change what a page can read.

**Text.** Upstream's `fingerprint/fonts/idwr/FEATURE.md` says that canvas and page text do not go through idwr. At firefox-73 the leaf diff compared the arm64 build without idwr against upstream's linux-x86_64 archive with it, and found 0 differences in 75294 `text.*` and 144 `blend.*` leaves. The firefox-79 release run shows the same again, with the same counts. Closed code that neither dump reaches stays unproven.

**Math.** idwr now also carries the math of Windows' ucrtbase.dll, and upstream's x86_64 libxul computes with it. The arm64 build uses the host's libm. Computed with glibc 2.43 on aarch64 and compared with the wrapper's readings of retail Firefox on Windows (`ci/retail-math.json`, 2000 inputs per function):

| Function | Results that differ in the last bits |
| --- | --- |
| `sin` | 66 |
| `cos` | 76 |
| `tan` | 96 |
| `pow` | 0, but `Math.pow(29.5, -4.75)`, the wrapper's own witness, differs |

The CSS math functions and rotation matrices use libm too. The gate's `surface.math` leaf reads one input per function, and `sin`, `cos` and `tan` agree on theirs, so a green gate does not mean the math is equal.

The `Idwr` gtest suite is not built: its sources live in the closed directory, and the fork builds no gtests (see [Not run on arm64](#not-run-on-arm64)).

### The CI leg

Since firefox-73, upstream reads the Rust release and Mozilla's PGO profile only from a committed lock, `scripts/ci/locks/upstream-FIREFOX_159_0_RELEASE.json`, which has rows for `linux-x86_64` and `win-x86_64`. `0001` adds a `linux-arm64` row and changes no other byte of the file. The row names Mozilla's own `linux64-aarch64` build of the same changeset (`5add844c2661`): Rust 1.95.0, and the PGO profile from Taskcluster task `UKqb36XTQgO0jyxyO2zhcg` (sha256 `900cf7ba54d9ddd2c6489b5239315ef3bb7314932cc2b4a17de34e94bf173911`, 19053704 bytes). The lock is unchanged between firefox-73 and firefox-79, and the profile still downloads and matches its hash (checked on 2026-12-28).

From firefox-74 on, upstream builds each leg on a managed Ubicloud runner of its own (`ubicloud-premium-30-ubuntu-2404`), and a leg row no longer has a `node` field. `0001` adds the linux-arm64 row with GitHub's `ubuntu-24.04-arm` as its runner. Where the firefox-73 patch told the legs apart by `node`, this one tells them apart by the runner type.

The plan job runs upstream's own CI tests, and a third leg reaches four of them. `0001` edits `test_ci.py`, `test_release_builder.py`, `test_hook_tests_judge_job.py` and `test_upstream_toolchain.py` to expect three legs: the two x86_64 legs on upstream's runner type, and linux-arm64 on GitHub's runner. In `test_release_builder.py`, the rule for upstream's closed-source key lets a job on the matrix's runner hold the key when every leg's runner is Ubicloud's. `0001` also accepts a leg on a GitHub-hosted runner, where the same rule already lets a hosted job hold it. The fork has no such key and no step that reads it. `0001` also restricts the two loops of `red_on_old_verdict.py` to the legs on upstream's runner type. That verdict judges gtest reports, and the arm64 leg has none. For upstream's two legs the verdict is unchanged, and the fork never runs the verdict job. `scripts/ci/floors.json`, which holds each test module to an exact case count, is unchanged.

### The WebGL context

At firefox-73 WebGL on Linux no longer renders on the host's Mesa. It renders on an llvmpipe built from the same Mesa tree as lavapipe and shipped in the archive, and the gate's guards fail an archive without it. `0002` builds and ships that llvmpipe on linux-arm64.

Mozilla's `gfx.egl.prefer-gles.enabled` is true only on aarch64 GTK, so the arm64 build asked llvmpipe for GLES where x86 asks for desktop GL. [Run 49724985153](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/49724985153) failed the gate's WebGL guards on it: `EXT_shader_texture_lod` was not served. That run produced no arm64 dump. A dump of its archive made by hand on an aarch64 host, outside CI, differed from x86 in `control.webgl1` and `control.webgl2`: 54 of 1024 pixels, at most one step per channel, on all 6 visits. The hunk in `gfx/gl/GLContextProviderEGL.cpp`, under `MOZ_WIDGET_GTK` and `__aarch64__`, sets the preference aside when WebGL's own llvmpipe is in use. The next run has both keys equal.

### The bundled H.264 and AAC decoders

At firefox-79 upstream compiles FFmpeg's H.264 and AAC decoders into ffvpx and makes the module of the system libavcodec refuse both codecs (`fingerprint/media/bundled-h264-aac`), so a page gets the same decoder on every host and a host without libavcodec still plays both. Upstream builds that piece on Linux x86_64 only. `0006` builds it on linux-arm64 too, by upstream's own switches:

- The `stealth.build` files of `libavcodec` and `libavutil` test `TARGET_CPU == 'x86_64'`; `0006` makes that `in ('x86_64', 'aarch64')`. The aarch64 build then compiles the same 44 and 3 sources with the same defines as x86_64.
- `StealthConfigH264Aac.h` and `StealthFfvpxDecodes.h` test `__x86_64__`; `0006` adds `|| defined(__aarch64__)`. Android, macOS and Windows stay off, as before.
- Upstream adds FFmpeg's x86 assembly through `libavcodec/x86/stealth.build`. `0006` adds `libavcodec/aarch64/stealth.build` the same way, with what FFmpeg's own `libavcodec/aarch64/Makefile` builds for `CONFIG_H264QPEL` and `CONFIG_AAC_DECODER` and Mozilla's list does not have: `h264qpel_init_aarch64.c`, `h264qpel_neon.S`, `aacpsdsp_init_aarch64.c`, `aacpsdsp_neon.S`, `sbrdsp_init_aarch64.c` and `sbrdsp_neon.S`. They hold the three init functions the decoders call on aarch64 (`ff_h264qpel_init_aarch64`, `ff_psdsp_init_aarch64`, `ff_sbrdsp_init_aarch64`) and their NEON code. Mozilla's aarch64 ffvpx already builds the rest (H.264 chroma, DSP, IDCT and prediction, and the half-pel code qpel uses).

The six files are copied unchanged from FFmpeg n9.0.1 (`bf1b838f2ab88b4f8fd83443325c782ea0e0f7fa`), the revision upstream copied its x86 files from, and each has the git blob id that revision has. FFmpeg's own code was taken over empty init functions because it is what FFmpeg builds for this target, as the x86 assembly is for upstream's.

On x86_64 nothing changes: read in mozbuild's sandbox for Linux x86_64, the five ffvpx build files list the same sources and defines with and without `0006`, and both preprocessor tests evaluate as before.

H.264 decoding is exact integer arithmetic, so its pictures do not depend on which routines run. On an aarch64 host the five H.264 streams of the wrapper's `tests/data/webcodecs_h264_times.json` (136 pictures, with P and B frames) decode to the same bytes with NEON and with every CPU flag off.

AAC decoding is in floats, and its samples can differ from x86's in the last bits. On x86 it runs FFmpeg's SSE, AVX and FMA3 routines for the inverse MDCT, the window products and the SBR and parametric-stereo filters; on aarch64 it runs FFmpeg's NEON routines, and `0004` makes only the FFT codelets Web Audio uses round as x86 does. The fork accepts this difference and does not measure it against x86. On the same aarch64 host, the tree's two ADTS files (`dom/media/test/adts.aac`, `adts-cbr.aac`, both AAC-LC) decode whole, 31 and 705 frames of 1024 samples, and NEON and plain C already differ from each other there. Neither file is HE-AAC, so the SBR and parametric-stereo NEON code was linked and not run.

The `StealthBundledCodecs` gtests keep their x86_64 test, because the fork builds no gtests.

## Results

Release: [firefox-79-arm64](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/tag/firefox-79-arm64)

Release run: [52218473935](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935) (commit `3ffa268c`). Every job passed: plan, lavapipe, build-linux-arm64, both harnesses, the gate on linux-arm64, linux-x86_64 and win-x86_64, host-gate, leaf-diff and publish.

- [host-gate](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935/job/161504372964): upstream's host gate from wrapper `v79.67.0`, run on the arm64 dump beside upstream's own firefox-79 x86 archives. Result: `HOST GATE OK: 0 failures`.
- [leaf-diff](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935/job/161504372929): every leaf of the linux-arm64 dump against the linux-x86_64 dump, same seeds and DPRs. Result: 6 visits (DPR 1.0 and 1.5, seeds 11, 12 and 13), 98628 checked leaves equal, 0 failures. By namespace: `blend` 144, `control` 192, `state` 378, `surface` 22620, `text` 75294. The math difference described under [The closed gfx/idwr](#the-closed-gfxidwr) does not show here, because the inputs these pages use agree.
- [gate-linux-arm64](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935/job/161497677039): the core's regression tests, 336 passed, as on linux-x86_64. The core's browser tests, 13 passed and 8 skipped, also as on linux-x86_64; the 8 are for Windows only.
- [lavapipe-harness](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935/job/161484866891): WebGPU compute and render bytes from this run's lavapipe library on aarch64 against the library in upstream's x86 archive. All three render targets are equal. Compute is equal except for 111 NaN words, which carry each CPU's default NaN (see [Not covered](#not-covered)).
- [fft-harness](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52218473935/job/161484137119): WebAudio's FFT on both architectures. The aarch64 output equals the x86 AVX2 and FMA3 codelets'.

The release keeps the output and the full logs of the two gate jobs, because run logs expire: [host-gate.txt](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64/host-gate.txt), [host-gate.log](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64/host-gate.log), [leaf-diff.txt](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64/leaf-diff.txt), [leaf-diff.log](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64/leaf-diff.log) and [exceptions.diff](https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64/exceptions.diff).

The gate reads the core's regression registry at `invisible-core` commit `0f404757c8a9aabfe3f4ce5ddf8b17c8fe5eecc6`, the core's `main` on the day upstream released firefox-79. Upstream's gate reads the current `main`. The `main` of 2026-12-26 and later names a test that core v79.93.0 does not have, and its Windows rows do not fit in one command line, so candidate run [52211305884](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/52211305884) failed on upstream's own x86 archives too. Tests that upstream registered after that day are not run. The next port has to move this pin.

Checked before the first run on an aarch64 workstation, without a build:

- `arm64/apply.sh` applies the six patches to the materialized firefox-79 open tree.
- With the patches applied, `scripts/ci/test_ci.py` passes 2043 of its 2044 cases and `scripts/test_upstream_toolchain.py` all 35. The one failure also fails on the unpatched tree there: it compares the text of an apt error, and the workstation's apt is newer than Ubuntu 24.04's.
- `tools/engine.py check` passes with upstream's `firefox-79` as `origin/main`, as the plan job sets it.
- `arm64/tools/leaf_diff.py --selftest` passes against wrapper `v79.67.0`, and the host-gate job's exceptions step makes its one-line change on that wrapper's `exceptions.json`.
- `invisible-core 79.93.0` loads a seal of the form the publish job makes and returns its arm64 asset for `('linux', 'aarch64')`.
- With `0006`, the 255 sources mozbuild lists for `mozavutil` and `mozavcodec` on Linux aarch64 compile there with gcc 15 and link. `mozavcodec` then needs nothing new from outside but libc, libm and seven fdlibm functions the tree's fdlibm has, and no symbol of FFmpeg's that `mozavutil` does not export.
- Upstream's new library gate, run on the firefox-73-arm64 archive, finds the fork-built `lavapipe/` and `llvmpipe/` libraries within the symbol versions of Mozilla's aarch64 Firefox 159.0 (GLIBC 2.28, GLIBCXX 3.4.21, CXXABI 1.3.7, GCC 4.5.0).

The gate's defaults are wrapper `invisible-playwright v79.67.0` and core `invisible-core v79.93.0`. A different wrapper ref needs a new proof, because the leaf diff follows that wrapper's compare.

### The one change to exceptions.json

Upstream's `exceptions.json` has one entry that excuses `control.webgl1` and `control.webgl2` on its Linux leg, where the gate compares each leg with Windows. The arm64 leg draws WebGL on the same llvmpipe as that leg, built for aarch64, so the gate adds `linux-arm64` to that same entry. At wrapper `v79.67.0` the change is:

```diff
@@ -42,7 +42,7 @@
               "text.metrics.*.actualBoundingBoxRight", "text.fallbackwidth.*.serif",
               "text.fallbackwidth.*.monospace"],
      "why": "phase 4: text from idwr (DWrite 26100) on every OS; today Windows asks the host's DWrite and Linux FreeType. Only the rasterised glyphs, their advances and ink extents and the serif/monospace fallback widths differ (firefox-59 dumps): text.adjust, text.fonts, text.rect, text.units and the vertical metrics are held"},
-    {"keys": ["control.webgl1", "control.webgl2"], "legs": ["linux-x86_64"],
+    {"keys": ["control.webgl1", "control.webgl2"], "legs": ["linux-x86_64", "linux-arm64"],
      "why": "On the Linux legs WebGL draws through the llvmpipe the engine carries next to its executable, never through the host's driver (tests/test_webgl_draws_on_the_engine_s_own_gl_e2e.py), and on Windows through ANGLE, so the control drawings do not have the pixels of Windows; a rasterizer that gives them on every OS is its own project"}
   ]
 }
```

That is the only change, and the host-gate job stops if the edit is anything but this one line. No entry is added for arm64 alone, and no other key is excused for arm64 alone. The leaf diff still holds the two WebGL keys, and every `surface.webgl*` leaf, to equality between the Linux legs. Its allowlist, `arm64/tools/leaf_diff_allow.json`, is empty.

From wrapper `v79.67.0` on, the compare is also told which legs owe a dump (`HOST_GATE_LEGS`) and fails on a dump from any other. Upstream's `gate.yml` names its two legs. The fork's gate adds `linux-arm64` when there is an arm64 archive.

### Keys the gate does not hold to equality

The leaf diff drops `diag.*` and `ab.*` keys, as the gate's compare does. It follows what the gate excuses on every leg, so these keys are listed with their state but never fail:

- the wrapper's `noise` and `network` entries, both empty in v79.67.0;
- the wrapper's `measurement` entry, `surface.document.hasFocus` (a runtime focus state).

The gate also excuses `blend.*` and a list of `text.*` keys on every leg as known defects. The leaf diff does not: it holds every `text.*` and `blend.*` leaf to equality between linux-arm64 and linux-x86_64.

### Not run on arm64

The fork runs upstream's `gate` job with every step on three rows (upstream's linux-x86_64 and win-x86_64 archives, and the arm64 build), upstream's `host-gate`, the leaf diff and the two harnesses. The arm64 row drives the gate with `--click`, as upstream's Windows row does; only upstream's linux-x86_64 row runs `--full`.

These upstream jobs are not run on the arm64 build:

- from the gate: `wrapper-e2e`, and `wrapper-e2e-complete`, `playwright-firefox` and `linux-deps-e2e`, which exist only for it;
- `xpcshell`, `cargo-tests`, `official-suite` and `package-ab`;
- from the release: the gtests (`gtest-linux`, `gtest-cross`, `linux-deps-gtest`, `hook-tests-judge` and the red-on-old verdict), `wrapper-refs`, `checks` and `junit-py`.

The build makes no gtests and no crash symbols. The published mode that firefox-79's `gate.yml` has (`release_tag`) is never used: upstream's x86 archives reach the gate as artifacts of the `assets` job.

### How the arm64 jobs differ from upstream's

The build job's steps are the ones of upstream's `release.yml` that a GitHub-hosted runner takes. From firefox-74 on, upstream builds on managed runners with 30 vCPU and 120 GB of memory, and its `release.yml` prepares them in steps of its own: a memory ceiling in a systemd slice, an apt closure resolved against the runner's image, CPython, Node.js and rustup by sha256, and a build in the background with a still copy of the compile cache. The fork runs none of those steps. The inputs arrive differently, and no build flag changes:

- Disk cleanup, compressed swap and a 32 GB swap file come first, as in the fork's firefox-58 build.
- CPython 3.12.16 and 3.11.18 come from `actions/setup-python`. Upstream installs them into its runner's tool cache (`scripts/ci/leg_toolchain.sh`).
- The Python wheelhouses come from upstream's `py-deps.yml`, called with the arm64 runner.
- Linux packages come from Ubuntu's mirror at run time: the build tools, lavapipe's tools (`glslang-tools` pinned at `14.0.0-2`, as in upstream's `scripts/ci/leg_apt_closure.sh`) and, on the gate's arm64 row, `playwright install-deps firefox`. Upstream's `linux-deps` packages are amd64 only.
- lavapipe and llvmpipe are built in a job of their own before the build and cached by their inputs. The build takes them from that job's artifact.
- The compiler and sysroot are the ones the build bootstraps, and the Rust release and PGO profile come from the lock, as on x86.
- `MOZ_BUILD_DATE` is upstream's x86 BuildID, read from upstream's seal, so the engine directory has the same name on both architectures.
- The compile cache is saved only from `arm64-79`, and a run keeps its archive as an artifact for 7 days.

Two things are new for the arm64 build at firefox-79 and come from upstream's own scripts. Its Linux mozconfig layer sets `MOZ_STDCXX_COMPAT=1` for every Linux leg, linux-arm64 included. And its package step holds every ELF of the archive to the symbol versions that Mozilla's Firefox of the same version and platform asks for. The firefox-73-arm64 archive, built without that flag, is above them in `libxul.so`, `firefox`, `firefox-bin`, `updater`, `libmozsandbox.so`, `libmozinference.so` and `libclearkey.so` (GLIBCXX 3.4.22 to 3.4.29 against 3.4.21). With the flag, the firefox-79 build passes that check: every ELF is within GLIBC 2.28, GLIBCXX 3.4.21, CXXABI 1.3.7 and GCC 4.5.0.

## Not covered

The gate, the leaf diff and the two harnesses measure only what their scenes draw and read. The fork makes no claim about the following:

- NaN bit patterns. A NaN that an operation creates (`inf - inf`, or `mod` by zero in a shader) is the CPU's default NaN: `ffc00000` on x86, with the sign bit set, and `7fc00000` on aarch64. A page can read it back as bits through WebGPU compute. The lavapipe harness finds it in 111 results of `mod()` by a subnormal, which flushes to zero. It counts exactly that pair and fails on anything else. Plain JavaScript shows the same. Measured on the firefox-58 build: `Infinity - Infinity`, computed at runtime and stored in a `Float64Array`, reads back through a `Uint8Array` as `[0,0,0,0,0,0,248,255]` on x86 and `[0,0,0,0,0,0,248,127]` on arm64 (`Float32Array`: `[0,0,192,255]` and `[0,0,192,127]`), in the interpreter and in the JIT. SpiderMonkey keeps the hardware's NaN on purpose. Matching it would mean rewriting NaN results in lavapipe's JIT and in SpiderMonkey, code no upstream patch touches, so the fork leaves it.
- WebGPU outside the lavapipe harness's shaders. The harness holds 60 float operations, interpolated varyings, derivatives, trilinear and bilinear filtering, blending and subnormal `min`/`max` to byte equality. No other shader, texture format or sampler mode is checked.
- WebGL outside the gate's scenes. The gate compares one drawn image each for WebGL 1 and 2 (`control.webgl1`, `control.webgl2`) and the `surface.webgl*` leaves. llvmpipe's shader JIT emits different instructions on the two architectures, and no harness compares its output beyond those scenes.
- JIT timing.
- Decoded audio bits (`decodeAudioData`). They were measured on the firefox-58 build in [run 46063377712](https://github.com/ThePhaseless/firefox_antidetect_patch/actions/runs/46063377712) and not again since. MP3, Vorbis, FLAC and WAV decoded to the same bits at the clip's own sample rate. The last bits differed (at most about 5e-7) in three cases:
  - whenever the decode resamples: x86 compiles the Speex resampler's `resample_sse.c`, and aarch64 runs its scalar loop (`media/libspeex_resampler/src/moz.build` enables NEON only for 32-bit arm);
  - for Opus at any rate: libopus has aarch64 NEON code for the inverse MDCT, the comb filter and de-emphasis, where x86 runs C and SSE;
  - for AAC, decoded at firefox-58 by the host's own libavcodec. From firefox-79 on the engine decodes it itself, with NEON routines where x86 has SSE, AVX and FMA3 ones (see [The bundled H.264 and AAC decoders](#the-bundled-h264-and-aac-decoders)).

  No upstream patch touches the first two paths, so the fork leaves them. The AAC difference is accepted.
- Colour-managed images. Upstream's `fingerprint/canvas/color-profile`, new since firefox-73, gives every host the same output profile, and Mozilla's qcms converts tagged images to it. qcms rounds to nearest in its SSE2 and AVX code (`_mm_cvtps_epi32`) and truncates in its NEON code (`vcvtq_s32_f32`), so a converted channel can land one table entry apart. No upstream patch touches qcms, and the gate draws no tagged image, so the fork leaves it.
- The six blend modes that go through x86's approximate `RCPPS` reciprocal: `color-dodge`, `color-burn`, `hue`, `saturation`, `color` and `luminosity`. The gate's composite scenes draw all six (`control.composite.*`), and they are equal between the Linux legs there. Other inputs are unproven, because x86's `RCPPS` result depends on the CPU vendor.
- Skia's `rcp_precise` and `rsqrt` stages. x86 AVX2 uses `RCPPS` plus one fused Newton step and `RSQRTPS`; NEON uses `vrecpe` plus two `vrecps` steps and `vrsqrte` plus one step. They are reached by perspective transforms and SkSL `inverse()` of a 2x2 matrix, which canvas 2D cannot reach.
- Only one arm CPU model was tested: Neoverse-N2, GitHub's `ubuntu-24.04-arm` runner. In the firefox-73 release run the x86 gate legs ran on an Intel Xeon 6975P-C (Linux) and an AMD EPYC 9V45 (Windows). Push run 49738917172, on an Intel Xeon Platinum 8573C and an AMD EPYC 9V74, gave a byte-identical leaf diff. In the firefox-79 release run both x86 legs ran on an AMD EPYC 7763.
- Android, macOS and Windows on aarch64 are not built.
- Constant expressions that LLVM or Mesa fold at shader compile time with the host's libm (for example `sin` of a constant). The harness feeds only runtime inputs.
- The Windows math of the closed `gfx/idwr`, which a page can tell apart, and its other code that the gate's pages do not reach (see [The closed gfx/idwr](#the-closed-gfxidwr)).

## Using the engine

The core's packaged seal has no linux-arm64 asset and lists arm64 as retired after firefox-55. A seal file that has the arm64 entry gets past that. The release's `seal.json` is upstream's firefox-79 seal with two differences, and the publish job asserts there are no others:

- It has one more asset, `firefox-159.0-stealth-linux-arm64.tar.gz`, with the x86 archives' BuildID (`20261225195858`). The release's `checksums.txt` has the `sha256` of the archive and of `seal.json`.
- Its `source_commit` is `8b9d42aa471beb809214122adedf024bcae610c4`, the commit `tools/engine.py materialize` makes of the open tree. `materialize` commits with fixed dates and a fixed identity, so every run and every local checkout gets this same commit. Upstream's seal has `8a3134575d71d754ecfaf605dfd1ac253233a9e6`, the commit of the tree with the closed files, which the fork never had.

`series_commit` is upstream's in both seals (`87ee8b5360b9531eb74a0b0dd21fff76edc1c217`). To check that a core and this engine belong to the same series, compare `series_commit`, not `source_commit`.

The arm64 binary is that open tree plus `arm64/patches` at the commit in the release's `fork-commit.txt`, because the seal schema has no field for an overlay. The release's `source-tree.txt` holds the tree id, and the release notes say the same.

The core downloads only from upstream's release URL, so the engine has to be in place before it looks. Point `INVISIBLE_PLAYWRIGHT_ENGINE_DIR` at a directory holding the extracted archive under `firefox-79_159.0_20261225195858/` (the core's content-keyed name, `<tag>_<upstream_version>_<build_id>` from the seal), and `INVISIBLE_SEAL_FILE` at the seal. The archive has `./firefox` and `./application.ini` at its root. The first `invisible_playwright fetch` adopts the tree and writes its stamp, `.invisible-seal.json`, into it (it needs write access to that directory once), and no download happens. After that, a user without write access gets stamp hits. The core prints `invisible-core: substituted seal in effect: …` on stderr.

### Byparr

What Byparr's Dockerfile needs for this release (amd64 keeps the packaged seal and upstream's download):

```dockerfile
FROM base AS engine-amd64

FROM base AS engine-arm64
ARG ARM64_ENGINE_URL=https://github.com/ThePhaseless/firefox_antidetect_patch/releases/download/firefox-79-arm64
ARG ARM64_SEAL_SHA256=d8729df39f6c2aee875debdbed60aa145e4c7d77857600315da9121a7e9fae37
ARG ARM64_ARCHIVE_SHA256=f451d53debc42c2f5a18457a2e5743055421d6552b781ba4d6f0b307fc43fca1
ARG ARM64_ENGINE_TREE=firefox-79_159.0_20261225195858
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
- The check after `uv sync` stops a lock bump from pairing a newer core with this engine. It compares the locked core's packaged seal (`tag`, `upstream_version`, `series_commit`) with the fork's seal and fails the build on any difference. It reads `series_commit` because `source_commit` differs from upstream's by design. With `invisible-core 79.93.0`, the packaged seal and a seal of this release's form have the same `series_commit` and different `source_commit`s.
- Extract straight into `firefox-79_159.0_20261225195858`, the name the core adopts.
- The engine sits in `/opt/invisible/engine`, outside `/cache`, so a volume or tmpfs over `/cache` cannot hide it.
- Both variables stay set at runtime. Without `INVISIBLE_SEAL_FILE` the core refuses arm64 as a retired leg.

The adoption was checked on an aarch64 host in Byparr's own image with `invisible-core 79.93.0` and `invisible-playwright 79.67.0`, on the files from this release's URLs. Both files passed `sha256sum -c`, and the `series_commit` check passed. The root-time `fetch` printed `adopted the engine already cached at /opt/invisible/engine/firefox-79_159.0_20261225195858 ... no download needed`. Uid 1000, with an empty `/cache`, got that tree's `firefox` from `ensure_binary()`, and from `fetch` behind a dead proxy.

## License

The fork's own changes are under 0BSD; see [LICENSE](LICENSE) for the scope. Mozilla files stay under MPL-2.0, and patch hunks to Skia, ffvpx and Mesa files keep those projects' licenses. Upstream's own code is not relicensed.
