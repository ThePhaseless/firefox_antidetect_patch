# fingerprint/fonts/idwr

Category: build
Prefs: `zoom.stealth.libraries.enabled` (declared by platform/prefs), `javascript.options.use_fdlibm_for_sin_cos_tan`
Test: the gtest `Idwr.TexturesAreDirectWrites` (golden textures of DirectWrite, read in libxul; its suite `Idwr.*` is
in the default gtest filter of release.yml). It checks the library in isolation, not the text the browser draws.
For the math: the gtests `IdwrLibm.*` and, outside Windows, `IdwrLibmXul.*` (vectors read from ucrtbase.dll) and the
wrapper's `tests/test_the_math_of_a_page_is_the_retail_windows_one_e2e.py` (retail readings, the dynamic symbols of
libxul.so, the flag off).

## What it does

`gfx/idwr` is invisible_DWriteCore: DirectWrite 10.0.26100.9711 and the math of ucrtbase.dll in portable C,
vendored (fix it upstream and vendor again, never here) and built into libxul on x86_64 and aarch64
(`gfx/moz.build` `DIRS += ["idwr"]`). The browser uses its math. Its text rasterizer has no caller outside its gtest
`Idwr.*`: canvas and page text do not go through it, on Windows the system DWrite.dll rasterizes and on Linux
FreeType does. Nothing of Mozilla's text drawing changes in this folder.

## The math (outside Windows)

A page reads libm's results (Math.*, calc() with sin, pow and the others, rotation
matrices), and glibc differs from retail Windows' ucrtbase.dll in the last bit of some:
Math.pow(29.5, -4.75) is one call that tells. The library gives all of libxul
(C++, Rust, SpiderMonkey and its JIT) hidden definitions of sin, cos, tan, pow, exp, log
and the other names, so no code of Mozilla's changes and libxul imports none of them.
Each is a jump through a table of pointers, as a DLL import is on retail; the table is born
on its ports, with the fma instruction where the CPU has it and software fma with
the same results where it does not. `mozilla::StealthBindMath()` points it at the host
libm when `zoom.stealth.libraries.enabled` is off.

The reference is the FMA3 branch of ucrtbase.dll 10.0.26100.10248: over 110 billion inputs
the 22 ported functions differ from it in 0 results. Against the SSE2 branch the same
ports differ in 29,494,746 results (among them sinf 44,232, cosf 18,018, pow 1,711, tanf 0).
cbrt, cbrtf and log2 differ in 0 results.

GPU, RDD and utility processes do not pass the call and stay on the ports. That
is accepted: the flag off is a comparison state for what page script and layout compute, in the
parent and content processes, and those three would each need a further call in Mozilla code.

## Hooks in Mozilla files

- `gfx/moz.build` (registration, top level, before `TEST_DIRS`, a Mozilla line on each side): `DIRS += ["idwr"]`. One line with the marker, outside Mozilla's `DIRS` list. Without it `mozilla::StealthBindMath()` has no definition and libxul does not link.
- `modules/libpref/Preferences.cpp` (include, and two anchored calls): `mozilla::StealthBindMath()` where the parent has read user.js and where a content process has applied the parent's prefs. The line serves the libraries turned off (`zoom.stealth.libraries.enabled` false): libm is born bound to the rebuilt one and the line moves the parent to the host's libm; without it the flag off leaves libxul on the ports.
- `modules/libpref/init/StaticPrefList.yaml` (declared value): `javascript.options.use_fdlibm_for_sin_cos_tan` false outside Windows too, as on retail Windows.

## Limits

- The call in the parent has no page-visible test: the e2e reads content and worker processes. `build/stealth_check_sources.py`
  requires the call.

## Shape

chosen: hooks=5 files=3 removed=1 conflicts=0; drop the math binding in the parent process: hooks=4 files=3 removed=1 conflicts=0; why with the libraries off the parent and content processes would not compute with the same math.

The other shape would remove the StealthBindMath call of InitializeUserPrefs (modules/libpref/Preferences.cpp) and keep the one in the content branch.
With zoom.stealth.libraries.enabled false, content would bind the host libm while the parent stayed on the ported functions.
