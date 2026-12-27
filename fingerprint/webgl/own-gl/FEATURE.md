# fingerprint/webgl/own-gl

Category: spoof
Prefs: none read directly (on only with the engine on, `zoom.stealth.fpp.hw_seed`)
Test: the build proves the GL before keeping it (`scripts/ci/lavapipe/proof/gl_proof.c`: loads from its directory alone, a surfaceless GLES 3 context, a clear read back, no GL library of the host mapped); `scripts/ci/test_ci.py` (the `webgl:` cases); in the wrapper, `tests/test_webgl_draws_on_the_engine_s_own_gl_e2e.py`, run by the gate's guards under Xvfb (Linux, under X11: the process that draws maps the engine's libEGL and libgallium and no libEGL of the host's, and every declared extension answers as on Windows).

## What it does

On Linux WebGL would draw on whatever GL the host has, GLX or EGL from the system's
libraries: the host's Mesa version, or its GPU driver, would decide which declared
extensions could be served and every pixel a page read back. The GL ships
with the engine, in `llvmpipe/` next to the executable: Mesa's llvmpipe behind
EGL (`libEGL.so.1`, `libGLESv2.so.2`, `libgallium-<mesa>.so`), built by
`scripts/ci/lavapipe_build.py` from WebGPU's lavapipe tree, pins and patches,
surfaceless only, with no GLX and no glvnd. Its Mesa options are compiled in and
the environment is never read, and it has one CPU profile, so the same page
renders the same bytes on every host. With the engine on, the hooks fail
closed: EGL is ours or nothing (`GLLibraryEGL::Init`, never the host's
libEGL), the display is EGL's surfaceless platform, asked for with no native
display (`CreateDisplayLocked`, `StealthOwnGLSurfacelessDisplay`; never the
host's X11, Wayland or render nodes, and not Mozilla's `EGL_DEFAULT_DISPLAY`,
which under X11 is the X11 display and which Mesa refuses there), and a
headless context is always EGL (`GLContextProviderLinux::CreateHeadless`, never GLX). Without the
files WebGL has no context. With the engine off, Firefox is unchanged.

## Hooks in Mozilla files

All in `StealthOwnGL.h`'s functions; each Mozilla line is one call with the marker.

- `gfx/gl/GLLibraryEGL.cpp`, `GLLibraryEGL::Init`, anchor right after `mozilla::ScopedGfxFeatureReporter reporter("EGL");` (a guard at the top would run before the reporter and its `return false` would skip the reporter's failure note): `if (StealthOwnGLRefused(&mEGLLibrary, &mGLLibrary, out_failureId)) return false;`. EGL is the engine's own llvmpipe or nothing (ours or none). The fields are passed from inside the member function (no friend). Windows and engine off: the function returns false and does nothing.
- `gfx/gl/GLLibraryEGL.cpp`, `GLLibraryEGL::CreateDisplayLocked`, guard, first statement: `if (StealthOwnGLRequired()) return StealthOwnGLSurfacelessDisplay(*this, aProofOfLock);`. The display is EGL's surfaceless one only. With the engine on the EGL is our llvmpipe, which never advertises ANGLE_platform_angle_d3d, so the else branch of the ANGLE test is the only one reached; engine off or not GTK: no-op.
- `gfx/gl/GLContextProviderLinux.cpp`, `GLContextProviderLinux::CreateHeadless`, guard, first statement: `if (StealthOwnGLRequired()) return StealthOwnGLCreateHeadless(desc, out_failureId);`. A headless context is always EGL, never GLX (our function calls the static `GLContextProviderEGL::CreateHeadless`, the one Mozilla called through its file-scope instance).
- Both `.cpp` files include `StealthOwnGL.h` in a block of ours after Mozilla's includes.

## Shape

chosen: hooks=5 files=2 removed=0 conflicts=0; the refusal as a guard at the top of `GLLibraryEGL.Init`: hooks=5 files=2 removed=0 conflicts=0; why it gives a different result: a guard before the feature reporter returns without the failure note of the reporter.

The numbers of the other shape are an estimate: the same lines at another place. At a port the three calls go back to `Init`, `CreateDisplayLocked` and `CreateHeadless`. They fall if Mozilla creates a display or a headless context by a path that passes none of them.

## Our own files

- `gfx/gl/StealthOwnGL.h`
