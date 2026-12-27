/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/interpolator-noise: shader in, shader out. Every output is
// compiled again, as libGLESv2 does, so a shader the step breaks fails here.

#include <string>

#include <GLES2/gl2.h>

#include "GLSLANG/ShaderLang.h"
#include "GLSLANG/StealthInterpolatorNoiseScope.h"
#include "gtest/gtest.h"

namespace {

struct Translation {
  std::string code;
  bool applied = false;
};

std::string Compile(GLenum type, ShShaderSpec spec, const std::string& source,
                    int maxVaryingVectors, int derivatives) {
  ShBuiltInResources resources;
  sh::InitBuiltInResources(&resources);
  resources.MaxVaryingVectors = maxVaryingVectors;
  resources.OES_standard_derivatives = derivatives;
  resources.FragmentPrecisionHigh = 1;
  const ShHandle compiler =
      sh::ConstructCompiler(type, spec, SH_ESSL_OUTPUT, &resources);
  EXPECT_TRUE(compiler);

  ShCompileOptions options = {};
  options.objectCode = true;
  const char* const strings[] = {source.c_str()};
  std::string code;
  if (sh::Compile(compiler, strings, 1, options)) {
    code = sh::GetObjectCode(compiler);
  } else {
    ADD_FAILURE() << sh::GetInfoLog(compiler) << source;
  }
  sh::Destruct(compiler);
  return code;
}

Translation Translate(const std::string& source, uint64_t seed,
                      ShShaderSpec spec = SH_WEBGL_SPEC,
                      int maxVaryingVectors = 8,
                      GLenum type = GL_FRAGMENT_SHADER,
                      // The page has not asked for OES_standard_derivatives.
                      int derivatives = 0) {
  sh::Initialize();
  Translation result;
  {
    const mozilla::StealthInterpolatorNoiseScope noise(seed);
    result.code = Compile(type, spec, source, maxVaryingVectors, derivatives);
    result.applied = mozilla::StealthInterpolatorNoiseApplied();
  }
  Compile(type, spec, result.code, maxVaryingVectors, 1);
  return result;
}

size_t Count(const std::string& text, const std::string& part) {
  size_t count = 0;
  for (size_t at = text.find(part); at != std::string::npos;
       at = text.find(part, at + part.size())) {
    ++count;
  }
  return count;
}

const char kColour[] =
    "precision mediump float;\n"
    "varying vec4 c;\n"
    "void main() { gl_FragColor = c; }\n";

}  // namespace

TEST(StealthInterpolatorNoise, NoSeedLeavesTheShaderAsWritten)
{
  const Translation out = Translate(kColour, 0);
  EXPECT_FALSE(out.applied);
  EXPECT_EQ(Count(out.code, "dFdx"), 0u);
  EXPECT_EQ(Count(out.code, "gl_FragCoord"), 0u);
}

TEST(StealthInterpolatorNoise, AVaryingIsReadAPartOfAPixelAway)
{
  const Translation out = Translate(kColour, 7);
  EXPECT_TRUE(out.applied);
  EXPECT_EQ(Count(out.code, "dFdx("), 1u);
  EXPECT_EQ(Count(out.code, "dFdy("), 1u);
  EXPECT_EQ(Count(out.code, "GL_OES_standard_derivatives"), 1u);
  EXPECT_NE(out.code, Translate(kColour, 8).code);
  EXPECT_EQ(out.code, Translate(kColour, 7).code);
}

TEST(StealthInterpolatorNoise, TheSameWhenThePageAskedForTheDerivatives)
{
  const Translation out = Translate(kColour, 7, SH_WEBGL_SPEC, 8,
                                    GL_FRAGMENT_SHADER, 1);
  EXPECT_TRUE(out.applied);
  EXPECT_EQ(Count(out.code, "dFdx("), 1u);
  EXPECT_EQ(Count(out.code, "GL_OES_standard_derivatives"), 1u);
}

TEST(StealthInterpolatorNoise, ACoordinateWrittenByABuiltInIsLeftAlone)
{
  const Translation out = Translate(
      "#version 300 es\n"
      "precision mediump float;\n"
      "in vec2 uv;\n"
      "in vec4 c;\n"
      "uniform sampler2D s;\n"
      "out vec4 colour;\n"
      "void main() { vec2 whole; modf(uv, whole); colour = texture(s, whole) + c; }\n",
      7, SH_WEBGL2_SPEC);
  EXPECT_TRUE(out.applied);
  EXPECT_EQ(Count(out.code, "dFdx("), 1u) << out.code;
}

TEST(StealthInterpolatorNoise, ACoordinateIsLeftAloneThroughAnyPath)
{
  const char* const bodies[] = {
      // Read directly.
      "void main() { gl_FragColor = texture2D(s, uv) + c; }",
      // Through a local variable.
      "void main() { vec2 t; t = uv * 2.0; vec2 u = t.yx;\n"
      "  gl_FragColor = texture2D(s, u) + c; }",
      // Through a parameter.
      "vec4 f(vec2 p) { return texture2D(s, p); }\n"
      "void main() { gl_FragColor = f(uv) + c; }",
      // Through an out parameter.
      "void f(out vec2 p) { p = uv; }\n"
      "void main() { vec2 t; f(t); gl_FragColor = texture2D(s, t) + c; }",
      // Through a return value.
      "vec2 f() { return uv; }\n"
      "void main() { gl_FragColor = texture2D(s, f()) + c; }",
  };
  for (const char* body : bodies) {
    const std::string source =
        std::string(
            "precision mediump float;\n"
            "varying vec2 uv;\n"
            "varying vec4 c;\n"
            "uniform sampler2D s;\n") +
        body + "\n";
    const Translation out = Translate(source, 7);
    EXPECT_TRUE(out.applied) << body;
    // Only the colour moves.
    EXPECT_EQ(Count(out.code, "dFdx("), 1u) << body << out.code;
  }
}

TEST(StealthInterpolatorNoise, FlatIntegerAndUnreadInputsStay)
{
  const Translation out = Translate(
      "#version 300 es\n"
      "precision mediump float;\n"
      "flat in vec4 f;\n"
      "flat in int i;\n"
      "in vec4 unread;\n"
      "out vec4 colour;\n"
      "void main() { colour = f + vec4(float(i)); }\n",
      7, SH_WEBGL2_SPEC);
  EXPECT_FALSE(out.applied);
  EXPECT_EQ(Count(out.code, "dFdx"), 0u);
}

TEST(StealthInterpolatorNoise, AShaderWithNoFreeVectorStaysAsWritten)
{
  EXPECT_FALSE(Translate(kColour, 7, SH_WEBGL_SPEC, 2).applied);
  EXPECT_TRUE(Translate(kColour, 7, SH_WEBGL_SPEC, 3).applied);
}

TEST(StealthInterpolatorNoise, AVertexShaderStaysAsWritten)
{
  const Translation out = Translate(
      "attribute vec4 p; varying vec4 c;\n"
      "void main() { c = p; gl_Position = p; }\n",
      7, SH_WEBGL_SPEC, 8, GL_VERTEX_SHADER);
  EXPECT_FALSE(out.applied);
}
