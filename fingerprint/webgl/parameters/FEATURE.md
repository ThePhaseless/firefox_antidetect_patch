# fingerprint/webgl/parameters

Category: spoof
Prefs: webgl.sanitize-unmasked-renderer, zoom.stealth.webgl.persona, zoom.stealth.webgl.extensions, zoom.stealth.webgl.float_params, zoom.stealth.webgl.int2_params, zoom.stealth.webgl.shader_precisions, zoom.stealth.webgl2.extensions
Test: wrapper:tests/test_webgl_declared_parameters_e2e.py (declared numbers, renderer and vendor, shader precision, stencil masks, extension list), wrapper:tests/test_webgl_declared_limits_e2e.py (a call over each declared limit, compared with retail, and the limits a host keeps below the declared ones), wrapper:tests/test_a_declared_webgl_extension_survives_its_use_e2e.py (the six entry points on both context kinds, then a question to the page), gtest:StealthWebGLParams.*, gtest:StealthWebGLLimits.*

## What it does

A WebGL context tells the page what the session declares, not what the host GL is: `getParameter` (numbers, renderer, vendor), `getShaderPrecisionFormat`, the extension list and the initial stencil masks. An empty pref means "not overridden" and Mozilla's code answers.

## Where the values are born

- **Extension list and the limits that size the context.** At the end of `MakeLimits` (`StealthDeclareLimits`): the declared list replaces the served one, and the declared numbers narrow texture sizes, texture units, vertex attributes, draw buffers, uniform buffer bindings and alignment, so Mozilla sizes and checks everything from the narrowed values. The page reads the list in Firefox's enum order.
- **The other limits** (renderbuffer size, per-stage texture units, uniform vectors, varyings, texel offsets, uniform blocks): the `mGLMax*` constants, narrowed once the context is built (`StealthDeclareContextLimits`).
- **The declared limits travel with the creation request**, so a context keeps the limits it was born with when the persona changes live.
- **getParameter** also answers the declared entries from the content process, over Mozilla's answer, so that pnames whose value the context does not enforce read the declared machine too. Renderer, vendor and shader precisions are answered there.

A limit is only ever narrowed. Where the host gives less than declared, the host's value is the one enforced while `getParameter` still says the declared one: a known limit, covered by wrapper:tests/test_webgl_declared_limits_e2e.py and gtest:StealthWebGLLimits.*.

Two checks are ours, because Mozilla asks them of the driver: the samplers of a linked program (ANGLE's own error text) and the transform feedback components. They run only where the host has more than declared.

## Hooks in Mozilla files

- `dom/canvas/ClientWebGLContext.cpp`: the declared limits on the creation request; the entry guard of `GetParameter` for RENDERER and the unmasked strings, before `FuncScope` (the host string is never read); the object `StealthWebGLParameterAnswer`, which replaces a number on the way out, after Mozilla has decided whether the pname exists for the context; the guard of `getShaderPrecisionFormat` after the lost-context check.
- `dom/canvas/WebGLContext.cpp` and `.h`, `WebGLTypes.h`: the declared array, its adoption and the two friends.
- `dom/canvas/WebGLContextValidate.cpp`: `StealthDeclareLimits` before `return limits;` of `MakeLimits`; the four stencil mask reads become `StealthGetUIntegerv`, which never asks the host (GL ES 3.0 starts them at all ones); `StealthDeclareContextLimits` at the end of `InitAndValidateGL`.
- `dom/canvas/WebGLProgram.cpp`: the two link checks. The sampler check gets `SamplerBaseType`, private to that file, as an argument, so it uses Mozilla's own table.
- `dom/canvas/WebGLContextExtensions.cpp`: the declared `WEBGL_provoking_vertex` is served ahead of Mozilla's per-platform policy, and a declared extension the host does not serve is not created.
- `dom/canvas/WebGLContextGL.cpp`, `WebGLContextFramebufferOperations.cpp`: the entry points of extensions the context did not enable return before Mozilla's assert (after the lost-context check and the enum validation, which must run first). Without them a declared extension the host refuses takes the main process down on Linux.

Not proven by a test: on a host whose GL serves the extension, removing one of the guards in the last two points changes no result.

## Our own files

- `dom/canvas/StealthWebGLParams.h` and `.cpp`: the declared values and the functions above. The `name|value` tables are read by `gfx::StealthFindParamEntry` (`gfx/thebes/StealthDeclarationGate.h`), shared with fingerprint/webgl/multisample.
- `dom/canvas/gtest/TestStealthWebGLParams.cpp`.

## Shape

chosen: hooks=35 files=11 removed=5 conflicts=0; Firefox's override prefs for renderer and vendor: hooks=34 files=11 removed=5 conflicts=0; only the declared extensions the host also serves: hooks=26 files=9 removed=5 conflicts=0; why both change what a page reads.

The override prefs (`webgl.override-unmasked-renderer` and `-vendor`, read in `ClientWebGLContext::GetParameter`) would drop the entry guard, but renderer, vendor and limits would arrive as separate pref messages (`ContentChild::RecvPreferenceUpdate`), so a live change of the persona lets one task read the renderer of one GPU with the limits of another. One persona pref cannot feed Mozilla's two.
Serving the intersection with the host would drop the guard of `RequestExtension` and the six entry points of `WebGLContextGL.cpp` and `WebGLContextFramebufferOperations.cpp` (`ColorMask`, `BlendEquationSeparate`, `BlendFuncSeparate`, `PolygonOffsetClampEXT`, `ProvokingVertex`, `ClipControlEXT`), but the list of `getSupportedExtensions` would then depend on the host.
