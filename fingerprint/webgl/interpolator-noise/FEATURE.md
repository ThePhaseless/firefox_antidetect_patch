# fingerprint/webgl/interpolator-noise

Category: spoof
Prefs: zoom.stealth.webgl.interpolator_noise (bool, true), zoom.stealth.fpp.hw_seed (the seed; 0 or absent leaves every shader as written)
Test: `gtest:StealthInterpolatorNoise.AVaryingIsReadAPartOfAPixelAway`; `wrapper:tests/test_the_interpolators_of_a_shader_carry_the_seed_e2e.py::test_the_scenes_computed_from_a_varying_carry_the_noise_and_by_one_level_at_most`

## What it does

Two GPUs differ in the last bits of every interpolated value. A step of ours in the ANGLE translator reads each smooth float varying of a fragment shader as `v + dFdx(v) * ex + dFdy(v) * ey`, that is a part of a pixel (at most 1/4096) away; `ex` and `ey` depend only on `gl_FragCoord.xy` and on the seed. The offset depends only on the position, so two varyings with the same values stay equal and a constant varying stays exact. The step touches the driver's translation only: the text a page reads with `getTranslatedShaderSource` is the same with the noise on and off. A program keeps the image of the seed it was compiled with; a new seed of the persona file takes effect on the shaders compiled after the change.

Left as written: flat varyings, integers, arrays, matrices and structs; every varying that reaches the coordinate (or lod, gradient, offset) of a texture call; the whole shader when its varyings leave no free vector for `gl_FragCoord`; every shader when the GL has no `dFdx` and `dFdy`. ESSL 1.00 shaders get `GL_OES_standard_derivatives` enabled in the translation, also on a WebGL2 context (ANGLE and Mesa accept it on an ES3 context).

## Hooks in Mozilla and ANGLE files

- `dom/canvas/WebGLShader.cpp`, `CompileShader`: the include of our header and one statement, a scope object with `StealthInterpolatorNoiseSeed(*gl)`, around `ValidateAndTranslate`.
- `dom/canvas/WebGLShader.h`: member `mStealthPageSource`, the text the page gave. Only `fingerprint/webgl/shader-language` reads it (`StealthWebGLShaderLanguage.cpp`).
- `third_party/angle/src/compiler/translator/Compiler.cpp`, `checkAndSimplifyAST`: the include and one call of `StealthInterpolatorNoise`.
- `third_party/angle/translator_gn/moz.build`, `dom/canvas/moz.build`, `dom/canvas/gtest/moz.build`: registration of our sources.

## Known limits

- One attribute in two varyings, one used as a texture coordinate (left as written) and one not (moved): `a == b` is true in retail and false here. Test: `wrapper:tests/test_the_interpolators_of_a_shader_carry_the_seed_e2e.py::test_an_attribute_in_a_texture_coordinate_and_in_a_plain_varying_differs_which_is_declared`.
- A smooth-lit sphere changes little: 10 (Linux) and 26 (Windows) distinct images over 64 seeds, measured in run 51494314754. The same file draws 16 seeds in every round and asks for at least two images.
- A shader that compares a varying with its value reads the offset: 4 ulp at 1024 px and 16 ulp at 256 px (2^12 over the size), against 0 with the noise off. Test: `wrapper:tests/test_the_interpolators_of_a_shader_carry_the_seed_e2e.py::test_a_shader_that_compares_a_varying_with_its_value_reads_the_offset_which_is_declared`.

## Test

The gtest `TestStealthInterpolatorNoise.cpp` checks the translated text: with a seed the varying is read away, without a seed the shader is as written, coordinates reached by any path are left alone. The e2e draws the scenes on the engine, on and off, and compares.

## Shape

chosen: hooks=9 files=6 removed=0 conflicts=0; the seed as a member of ShBuiltInResources, set where the validator is built: hooks=10 files=7 removed=0 conflicts=0; why it costs one hook and one ANGLE header more: a validator would then carry the seed for its whole life.

That shape would drop the include and the scope object in WebGLShader::CompileShader (dom/canvas/WebGLShader.cpp) and set the member in WebGLContext::CreateShaderValidator (include and assignment in dom/canvas/WebGLShaderValidator.cpp), with the member declared in third_party/angle/include/GLSLANG/ShaderLang.h.
sh::ConstructCompiler copies the resources into the TCompiler, so every translation of a validator built that way adds the noise, and the translation that gives the page its text, which is built by the same CreateShaderValidator, would need a further switch to leave it out.
