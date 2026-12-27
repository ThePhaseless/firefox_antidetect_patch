# fingerprint/webgl/multisample

Category: spoof
Prefs: webgl.msaa-samples
Test: gfx/gl/gtest/TestStealthGLMultisample.cpp (StealthGLMultisample.TheDeclaredSampleCountDecides, StealthGLMultisample.BasicRenderDriverBlendsIntoAMultisampledTarget and StealthGLMultisample.BasicRenderDriverDropsMultisampleWhenNothingIsDeclared, the negative control with webgl.msaa-samples=0; Windows only); the WebGL surface of the host gate (webgl1/webgl2 attributes.antialias, SAMPLES) on the Windows runner, which has no GPU. The sample counts a WebGL2 page reads: wrapper e2e `tests/test_the_sample_counts_of_a_webgl2_renderbuffer_are_the_retails_e2e.py::test_the_top_document_reads_the_retail_lists_and_cells_for_every_format` and `::test_rgb_rgba_and_depth_stencil_read_the_retail_list_and_the_error_right_after_it_in_every_way` (the lists, the cells and the error right after them against the capture of retail, at three declared MAX_SAMPLES, each reading with the host's own count as its control), `tests/test_the_coverage_levels_of_a_multisample_edge_follow_the_count_the_host_allocates_e2e.py::test_the_levels_an_edge_has_follow_the_count_the_host_allocates`, and the gtest `StealthGLSampleCounts.TheListIsTheGreatestDownToOne` for the build files; the node test `juggler/tests/the_sample_counts_of_the_declared_gpu_are_read_by_the_hooks_in_their_place.test.mjs` stays as the guard of the only entry of each read, not as a test of behaviour.

## What it does

Multisampling is part of the GPU the core declares (`webgl.msaa-samples`, 4 on
every identity, which every declared GPU pairs with: its declared MAX_SAMPLES is
4 or more). Mozilla's driver workarounds decide it from the host's renderer
instead: on the Microsoft Basic Render Driver, the software D3D device every
Windows machine without a GPU renders on, it is dropped (bug 978966, a Windows 8
blending bug), and a page read `antialias: false` and `SAMPLES 0`, a fact about
the host. The decision is taken back where it is born, by the renderer Mozilla drops it
for: when the core declares samples and the renderer is that one, the context
has them after the workarounds. A declared 0 needs nothing here (Mozilla turns antialias off for every
context). The software device blends correctly into a 4x target: the gtest
draws one and reads the resolved pixel on the Windows CI host, which has no GPU.

## The sample counts of a format

The formats a page reaches (`getInternalformatParameter(RENDERBUFFER, f, SAMPLES)`,
`renderbufferStorageMultisample`, `RENDERBUFFER_SAMPLES`, `SAMPLES` with a
framebuffer bound) read the most samples the declared GPU has: the MAX_SAMPLES
entry (36183) of the declared `int_params`, read at every call and never kept,
because the persona file changes the GPU while the browser runs. The list is the
one of ANGLE's D3D11 renderer: the powers of two from that maximum down to 1,
the same for every sized color, depth and stencil format and the unsized RGB and
RGBA. A maximum that is not a power of two from 4 to 32 is not a GPU and gets no
number made up. DEPTH_STENCIL (WebGL 1's) is born as in the retail: an empty
list and one INVALID_ENUM raised by the GL, whatever the GPU. A format Mozilla
refuses before the GL stays Mozilla's. The logic is in `StealthGLSampleCounts`
(its parser reads the text with Mozilla's strings: `std::string_view` is not
wrapped to default visibility on Linux and libxul would not link); the hooks are
a guard at the top of `GLContext::fGetInternalformativ`, of
`FormatUsageInfo::MaxSamples` (`WebGLFormats.h`) and of
`WebGLRenderbuffer::GetRenderbufferParameter`, one line that replaces the
`samples` argument before the storage is allocated
(`WebGLRenderbuffer.cpp`), and the wrap of the host `SAMPLES` read in
`WebGLContext::GetParameter` (`WebGLContextState.cpp`). The parser of the
declared table is `gfx::StealthFindParamEntry`, shared with
fingerprint/webgl/parameters. Sources:
RetailCaptures webgl-sample-counts (#35) and webgl-sample-counts-unsized (#37).
The gtest is `gfx/gl/gtest/TestStealthGLSampleCounts.cpp` and the node test of
the hooks is `juggler/tests/the_sample_counts_of_the_declared_gpu_are_read_by_the_hooks_in_their_place.test.mjs`.

Where the host allocates fewer samples than declared, the page reads the
declared count and an edge has the levels the host gives: a known limit,
covered by wrapper:tests/test_the_coverage_levels_of_a_multisample_edge_follow_the_count_the_host_allocates_e2e.py.

## Hooks in Mozilla files

- `gfx/gl/GLContext.cpp`, anchor after the `if (WorkAroundDriverBugs()) { ... }` block: `StealthRestoreMultisample(mAvailableFeatures, Renderer());` puts the feature bit back when the renderer is the Basic Render Driver and the core declares samples (webgl.msaa-samples > 0, StealthDeclaredMultisample). The four extension bits that `MarkUnsupported` cleared stay cleared.
- `gfx/gl/GLContext.cpp`: the include of `StealthGLMultisample.h`, in a block of ours after Mozilla's includes.
- `gfx/gl/gtest/moz.build`: builds TestStealthGLMultisample.cpp.
- `gfx/gl/moz.build`: builds StealthGLMultisample.cpp.

## Our own files

- `gfx/gl/StealthGLMultisample.cpp`
- `gfx/gl/StealthGLMultisample.h`
- `gfx/gl/StealthGLSampleCounts.cpp`
- `gfx/gl/StealthGLSampleCounts.h`
- `gfx/gl/gtest/TestStealthGLMultisample.cpp`
- `gfx/gl/gtest/TestStealthGLSampleCounts.cpp`

## Shape

chosen: hooks=14 files=7 removed=1 conflicts=0; noting the feature the driver reports before the workarounds: hooks=16 files=7 removed=1 conflicts=0; why the renderer Mozilla drops the feature for is known after the workarounds, so nothing has to be noted before them.

The other shape touches gfx/gl/GLContext.cpp a second time and adds a member to the class in gfx/gl/GLContext.h.
It puts the feature back only if the driver reported it; the chosen one puts it back on the Basic Render Driver, which reports it in both context versions the browser creates there.
