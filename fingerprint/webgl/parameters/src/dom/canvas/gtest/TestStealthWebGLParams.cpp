/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this file,
 * You can obtain one at http://mozilla.org/MPL/2.0/. */

// getShaderPrecisionFormat answers from the declaration
// (zoom.stealth.webgl.shader_precisions, StealthWebGLParams.cpp) with an object
// built there. WebGLShaderPrecisionFormatJS is RefCounted and is born with a
// count of 0: the object has to leave StealthWebGLShaderPrecisionFormat with
// its reference already taken (AsAddRefed, MakeAndAddRef), as it does from
// Mozilla's own path. Wrapped without one (already_AddRefed(new ...)), the
// first release of the binding freed it under the JS reflector, and a page read
// 229,229,229 (0xE5, freed memory) instead of the declared precision.

#include <atomic>
#include <thread>
#include <utility>

#include "ClientWebGLContext.h"
#include "StealthDeclarationGate.h"
#include "StealthWebGLParams.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/ScopeExit.h"

namespace mozilla {

namespace {

constexpr char kPrecisionsPref[] = "zoom.stealth.webgl.shader_precisions";

// FRAGMENT_SHADER * HIGH_FLOAT, and the triple declared for it.
constexpr GLenum kFragment = 0x8B30;
constexpr GLenum kHighFloat = 0x8DF2;
constexpr char kDeclared[] = "35632*36338|127:127:23";

}  // namespace

// The one reference the caller holds is the only reference there is, and the
// declared triple is still there once a second one has come and gone.
TEST(StealthWebGLParams, DeclaredShaderPrecisionObjectIsHeldByItsReferences)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPrecisionsPref); });
  Preferences::SetCString(kPrecisionsPref, nsDependentCString(kDeclared));

  already_AddRefed<WebGLShaderPrecisionFormatJS> rv;
  ASSERT_TRUE(StealthWebGLShaderPrecisionFormat(kFragment, kHighFloat, &rv));
  RefPtr<WebGLShaderPrecisionFormatJS> first(std::move(rv));
  ASSERT_TRUE(first);
  // Born at 0 and never added to, this reads 0.
  ASSERT_EQ(first->refCount(), 1u);

  {
    RefPtr<WebGLShaderPrecisionFormatJS> second = first;
    EXPECT_EQ(first->refCount(), 2u);
  }

  EXPECT_EQ(first->refCount(), 1u);
  EXPECT_EQ(first->RangeMin(), 127);
  EXPECT_EQ(first->RangeMax(), 127);
  EXPECT_EQ(first->Precision(), 23);
}


namespace {

// The GPU a page reads is ONE pref: three lines, one value (gfx/thebes/StealthWebGLPersona.h).
constexpr char kPersonaPref[] = "zoom.stealth.webgl.persona";
constexpr GLenum kRenderer = 0x1F01;
constexpr GLenum kUnmaskedVendor = 0x9245;
constexpr GLenum kUnmaskedRenderer = 0x9246;
constexpr GLenum kVersion = 0x1F02;

}  // namespace

// The entry guard of getParameter answers RENDERER, UNMASKED_RENDERER_WEBGL and UNMASKED_VENDOR_WEBGL from the declared values
// (StealthWebGLParameter asks StealthWebGLParameterString for the pname). The two controls: nothing declared, where Mozilla
// answers; and a declared value for a pname that is not one of the three, or for an UNMASKED_* one without the extension
// (Mozilla queues INVALID_ENUM there), where Mozilla answers as well.
TEST(StealthWebGLParams, TheDeclaredRendererAndVendorAnswerTheirPnames)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  Preferences::SetCString(kPersonaPref,
                          "renderer=ANGLE (Intel, Intel(R) UHD Graphics Direct3D11 vs_5_0 ps_5_0)\n"
                          "vendor=Google Inc. (Intel)\n"
                          "int_params=3379|16384"_ns);

  Maybe<std::string> answer;
  EXPECT_TRUE(StealthWebGLParameterString(kRenderer, false, answer));
  EXPECT_TRUE(answer.isSome());

  answer.reset();
  EXPECT_TRUE(StealthWebGLParameterString(kUnmaskedRenderer, true, answer));
  EXPECT_TRUE(answer.isSome());

  answer.reset();
  ASSERT_TRUE(StealthWebGLParameterString(kUnmaskedVendor, true, answer));
  ASSERT_TRUE(answer.isSome());
  EXPECT_EQ(*answer, "Google Inc. (Intel)");

  // Declared, but not for Mozilla's answer to be replaced: nothing is taken from it.
  answer.reset();
  EXPECT_FALSE(StealthWebGLParameterString(kUnmaskedVendor, false, answer));
  EXPECT_FALSE(StealthWebGLParameterString(kUnmaskedRenderer, false, answer));
  EXPECT_FALSE(StealthWebGLParameterString(kVersion, true, answer));
  EXPECT_TRUE(answer.isNothing());
}

TEST(StealthWebGLParams, AnUndeclaredContextKeepsMozillasAnswer)
{
  Preferences::ClearUser(kPersonaPref);

  Maybe<std::string> answer;
  EXPECT_FALSE(StealthWebGLParameterString(kRenderer, true, answer));
  EXPECT_FALSE(StealthWebGLParameterString(kUnmaskedRenderer, true, answer));
  EXPECT_FALSE(StealthWebGLParameterString(kUnmaskedVendor, true, answer));
  EXPECT_TRUE(answer.isNothing());
}

// The composite: a valid declaration gives its three values, a malformed one gives what it can and never invents a value.
TEST(StealthWebGLPersona, AValidDeclarationGivesItsThreeValues)
{
  const gfx::StealthWebGLPersona persona = gfx::StealthParseWebGLPersona(
      "renderer=ANGLE (NVIDIA, NVIDIA GeForce GTX 1660 Direct3D11 vs_5_0 ps_5_0, D3D11)\n"
      "vendor=Google Inc. (NVIDIA)\n"
      "int_params=3379|16384,35658|4095"_ns);
  EXPECT_EQ(persona.mRenderer, "ANGLE (NVIDIA, NVIDIA GeForce GTX 1660 Direct3D11 vs_5_0 ps_5_0, D3D11)");
  EXPECT_EQ(persona.mVendor, "Google Inc. (NVIDIA)");
  EXPECT_EQ(persona.mIntParams, "3379|16384,35658|4095");
  // The renderer has "=" inside: the key ends at the first one. CRLF is the same text.
  const gfx::StealthWebGLPersona crlf = gfx::StealthParseWebGLPersona(
      "renderer=a=b\r\nvendor=v\r\nint_params=1|2\r\n"_ns);
  EXPECT_EQ(crlf.mRenderer, "a=b");
  EXPECT_EQ(crlf.mVendor, "v");
  EXPECT_EQ(crlf.mIntParams, "1|2");
}

TEST(StealthWebGLPersona, AMalformedDeclarationInventsNothing)
{
  // No lines: nothing is declared.
  const gfx::StealthWebGLPersona none = gfx::StealthParseWebGLPersona(""_ns);
  EXPECT_TRUE(none.mRenderer.IsEmpty() && none.mVendor.IsEmpty() && none.mIntParams.IsEmpty());
  // A line with no key, a key that is not one of the three, a missing line: empty values, the others stay.
  const gfx::StealthWebGLPersona partial = gfx::StealthParseWebGLPersona(
      "=x\nfloat_params=1|2\nno equals here\nvendor=V"_ns);
  EXPECT_TRUE(partial.mRenderer.IsEmpty());
  EXPECT_EQ(partial.mVendor, "V");
  EXPECT_TRUE(partial.mIntParams.IsEmpty());
  // A key twice: the first wins, as one writer never writes it twice.
  const gfx::StealthWebGLPersona twice = gfx::StealthParseWebGLPersona(
      "renderer=A\nrenderer=B"_ns);
  EXPECT_EQ(twice.mRenderer, "A");
}

// The three values of today's readings are the three the three prefs used to give: the declaration of a persona, read as
// one, answers the renderer, the vendor and an int parameter exactly as the three prefs did.
// The declared renderer has the form the retail gives ("ANGLE (<vendor>, <device> Direct3D11 vs_5_0 ps_5_0, D3D11-<driver>)"):
// the renderer the page reads is Mozilla's SanitizeRenderer of it (dom/canvas/SanitizeRenderer.cpp, kReAngleDirect3D, line 305, branch at
// :315, which wants the ", D3D11-..." suffix; without it nothing matches and the reading is "Generic Renderer"). For
// "Intel(R) UHD Graphics" the sanitizer's answer is "Intel(R) HD Graphics" (kIntelHD, SanitizeRenderer.cpp:209-221, no model
// number after "Graphics"), kept with the vendor and the " Direct3D11 vs_5_0 ps_5_0" part, without the driver suffix, and
// closed with ")" and ", or similar": SanitizeRenderer adds that suffix to every answer (SanitizeRenderer.cpp:382,
// `return *replacementDevice + ", or similar"`), as the retail 151 gives it for the masked and the unmasked renderer alike
// (StealthWebGLParams.h:110-111).
TEST(StealthWebGLPersona, ThePersonaGivesTheValuesTheThreePrefsGave)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  Preferences::SetCString(kPersonaPref,
                          "renderer=ANGLE (Intel, Intel(R) UHD Graphics Direct3D11 vs_5_0 ps_5_0, D3D11-27.20.100.9168)\n"
                          "vendor=Google Inc. (Intel)\n"
                          "int_params=3379|16384"_ns);
  Maybe<std::string> answer;
  ASSERT_TRUE(StealthWebGLRendererOverride(answer));
  EXPECT_EQ(*answer, "ANGLE (Intel, Intel(R) HD Graphics Direct3D11 vs_5_0 ps_5_0), or similar");
  answer.reset();
  ASSERT_TRUE(StealthWebGLUnmaskedVendorOverride(answer));
  EXPECT_EQ(*answer, "Google Inc. (Intel)");
  EXPECT_EQ(gfx::StealthReadWebGLPersona().mIntParams, "3379|16384");
}

// A reading never sees a pair of two declarations: one thread writes A and B in turn, another reads the three values
// in one call and every reading is A or B whole. Red when the three values come from separate reads of separate prefs.
// The limit is the reading, not the task: this reader is a thread other than the writer, as a worker is, and two readings
// of it may fall either side of a write (gfx/thebes/StealthWebGLPersona.h, "THE EXACT LIMIT"); the assertion is that
// each ONE reading is A whole or B whole, which is what a worker's getParameter relies on. On the window's thread the pref
// does not change inside one task, so there two readings of one task agree: that part is the e2e of the window.
TEST(StealthWebGLPersona, AReadingNeverSeesAMixedGPUWhileTheDeclarationChanges)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  const nsCString kA =
      "renderer=ANGLE (NVIDIA, GTX 1660)\nvendor=Google Inc. (NVIDIA)\nint_params=3379|16384,35658|4095"_ns;
  const nsCString kB =
      "renderer=ANGLE (AMD, RX 6600)\nvendor=Google Inc. (AMD)\nint_params=3379|16384,35658|16383"_ns;
  Preferences::SetCString(kPersonaPref, kA);
  const gfx::StealthWebGLPersona a = gfx::StealthParseWebGLPersona(kA);
  const gfx::StealthWebGLPersona b = gfx::StealthParseWebGLPersona(kB);
  std::atomic<bool> stop{false};
  std::atomic<int> mixed{0};
  std::atomic<int> reads{0};
  std::thread reader([&] {
    while (!stop) {
      const gfx::StealthWebGLPersona now = gfx::StealthReadWebGLPersona();
      const bool isA = now.mRenderer == a.mRenderer && now.mVendor == a.mVendor && now.mIntParams == a.mIntParams;
      const bool isB = now.mRenderer == b.mRenderer && now.mVendor == b.mVendor && now.mIntParams == b.mIntParams;
      if (!isA && !isB) {
        ++mixed;
      }
      ++reads;
    }
  });
  // The changes start once the reader has read, and go on until kReads readings were made during them: a loaded
  // machine takes longer, it never ends the test with a reader that did not run.
  while (reads.load() == 0) {
    std::this_thread::yield();
  }
  constexpr int kReads = 2000;
  const int before = reads.load();
  for (int i = 0; reads.load() - before < kReads; ++i) {
    Preferences::SetCString(kPersonaPref, (i % 2) ? kA : kB);
  }
  stop = true;
  reader.join();
  EXPECT_GT(reads.load(), 0);
  EXPECT_EQ(mixed.load(), 0);
}

// The four stencil masks start at all ones: a constant of the spec, never read
// from the host GL.
TEST(StealthWebGLParams, TheFourStencilMasksStartAtAllOnes)
{
  for (const GLenum pname :
       {LOCAL_GL_STENCIL_VALUE_MASK, LOCAL_GL_STENCIL_BACK_VALUE_MASK,
        LOCAL_GL_STENCIL_WRITEMASK, LOCAL_GL_STENCIL_BACK_WRITEMASK}) {
    GLuint out = 0;
    StealthGetUIntegerv(nullptr, pname, &out);
    EXPECT_EQ(out, 4294967295u) << "pname " << pname;
  }
}

TEST(StealthWebGLLimits, TheDeclarationNarrowsTheHostAndNeverWidensIt)
{
  using webgl::StealthLimit;
  const auto declared = StealthParseDeclaredLimits(
      "3379|16384,35661|32,34930|16,35380|256,35076|-8,35077|7,35978|120,"
      "3386|32767:32767"_ns);
  // A host with more gives the declared number.
  EXPECT_EQ(StealthEnforcedLimit(declared, StealthLimit::MaxTex2dSize, 32768u),
            16384u);
  EXPECT_EQ(StealthEnforcedLimit(
                declared, StealthLimit::MaxCombinedTextureImageUnits, 192u),
            32u);
  EXPECT_EQ(StealthEnforcedLimit(
                declared, StealthLimit::MaxFragmentTextureImageUnits, 32u),
            16u);
  // A stricter alignment and a narrower texel offset are the larger numbers.
  EXPECT_EQ(
      StealthEnforcedLimit(
          declared, StealthLimit::UniformBufferOffsetAlignment, 16u),
      256u);
  EXPECT_EQ(static_cast<int32_t>(StealthEnforcedLimit(
                declared, StealthLimit::MinProgramTexelOffset,
                static_cast<uint32_t>(-32))),
            -8);
  EXPECT_EQ(StealthEnforcedLimit(declared, StealthLimit::MaxProgramTexelOffset,
                                 31u),
            7u);
  // A host that gives less keeps its own number: llvmpipe's 64.
  EXPECT_EQ(
      StealthEnforcedLimit(
          declared, StealthLimit::MaxTransformFeedbackInterleavedComponents,
          64u),
      64u);
  // What is not declared is the host's.
  EXPECT_EQ(StealthEnforcedLimit(declared, StealthLimit::MaxVertexAttribs, 32u),
            32u);
}

TEST(StealthWebGLLimits, OurLinkChecksRunOnlyWhereTheHostHasMoreThanDeclared)
{
  using webgl::StealthLimit;
  const auto limit = StealthLimit::MaxFragmentTextureImageUnits;
  // A host at the declared number, or under it, refuses by itself.
  for (const uint32_t host : {16u, 8u}) {
    auto declared = StealthParseDeclaredLimits("34930|16"_ns);
    uint32_t value = host;
    StealthNarrowLimit(declared, limit, value);
    EXPECT_EQ(value, host);
    EXPECT_EQ(declared[size_t(limit)], 0u) << "host " << host;
    std::string log;
    EXPECT_FALSE(StealthSamplerUnitsExceeded(declared, 0, 17, log));
    EXPECT_EQ(log, "");
  }
  // A host with more is refused by us, with libANGLE's text.
  auto declared = StealthParseDeclaredLimits("34930|16"_ns);
  uint32_t value = 32;
  StealthNarrowLimit(declared, limit, value);
  EXPECT_EQ(value, 16u);
  std::string log;
  EXPECT_FALSE(StealthSamplerUnitsExceeded(declared, 0, 16, log));
  EXPECT_TRUE(StealthSamplerUnitsExceeded(declared, 0, 17, log));
  EXPECT_EQ(log,
            "FRAGMENT shader texture image units count exceeds "
            "MAX_TEXTURE_IMAGE_UNITS(16)\n");
}

}  // namespace mozilla
