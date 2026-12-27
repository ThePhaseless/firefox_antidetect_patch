/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The multisample counts of a renderbuffer are the ones of the declared GPU
// (StealthGLSampleCounts.cpp): the rule of ANGLE's D3D11 renderer with the
// declared MAX_SAMPLES as the most the device does. The functions are pure, so
// every case is run here with no GL context; the hooks that call them in
// Mozilla's files are placed by the node test of the folder.

#include <set>
#include <vector>

#include "GLContext.h"
#include "StealthGLSampleCounts.h"
#include "gtest/gtest.h"
#include "mozilla/Preferences.h"
#include "mozilla/ScopeExit.h"
#include "nsString.h"

namespace mozilla {

namespace {

constexpr char kPersonaPref[] = "zoom.stealth.webgl.persona";

nsAutoCString PersonaWithMax(uint32_t aMax) {
  nsAutoCString text(
      "renderer=ANGLE (Intel, Intel(R) UHD Graphics Direct3D11 vs_5_0 "
      "ps_5_0)\nvendor=Google Inc. (Intel)\nint_params=3379|16384,36183|"_ns);
  text.AppendInt(aMax);
  text.AppendLiteral(",35658|4095");
  return text;
}

// An attach point of WebGLFramebuffer, as far as the template needs it.
struct FakeImageInfo {
  uint8_t mSamples = 0;
};
struct FakeAttachPoint {
  const FakeImageInfo* mInfo = nullptr;
  const FakeImageInfo* GetImageInfo() const { return mInfo; }
};

}  // namespace

// ANGLE lists 1 and the powers of two up to the most the device does, from the
// greatest down: [8,4,2,1] is what the retail Firefox of the reference machine
// answers (MAX_SAMPLES 8).
TEST(StealthGLSampleCounts, TheListIsTheGreatestDownToOne)
{
  EXPECT_EQ(*gl::StealthSampleCountList(4), (std::vector<int32_t>{4, 2, 1}));
  EXPECT_EQ(*gl::StealthSampleCountList(8), (std::vector<int32_t>{8, 4, 2, 1}));
  EXPECT_EQ(*gl::StealthSampleCountList(16),
            (std::vector<int32_t>{16, 8, 4, 2, 1}));
  EXPECT_EQ(*gl::StealthSampleCountList(32),
            (std::vector<int32_t>{32, 16, 8, 4, 2, 1}));
}

// Every format the retail lists counts for, the integer ones included
// (RetailCaptures webgl-sample-counts, 2026-12-20: [8,4,2,1] with MAX_SAMPLES 8,
// the 19 integer formats like the others), has the list [M..1] for every M. That
// a storage of an integer format with 1 or more samples is refused is Mozilla's
// validation (WebGLFormats.h FormatUsageInfo), not ours.
TEST(StealthGLSampleCounts, IntegerFormatsListTheCountsLikeTheOthers)
{
  const GLenum integers[] = {
      LOCAL_GL_R8I,
      LOCAL_GL_R8UI,
      LOCAL_GL_R16I,
      LOCAL_GL_R16UI,
      LOCAL_GL_R32I,
      LOCAL_GL_R32UI,
      LOCAL_GL_RG8I,
      LOCAL_GL_RG8UI,
      LOCAL_GL_RG16I,
      LOCAL_GL_RG16UI,
      LOCAL_GL_RG32I,
      LOCAL_GL_RG32UI,
      LOCAL_GL_RGBA8I,
      LOCAL_GL_RGBA8UI,
      LOCAL_GL_RGBA16I,
      LOCAL_GL_RGBA16UI,
      LOCAL_GL_RGBA32I,
      LOCAL_GL_RGBA32UI,
      LOCAL_GL_RGB10_A2UI,
  };
  EXPECT_EQ(sizeof(integers) / sizeof(integers[0]), 19u);
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  for (const uint32_t max : {4u, 8u, 16u, 32u}) {
    Preferences::SetCString(kPersonaPref, PersonaWithMax(max));
    const std::vector<int32_t> want = *gl::StealthSampleCountList(max);
    ASSERT_EQ(uint32_t(want.front()), max);
    ASSERT_EQ(want.back(), 1);
    for (const GLenum format : integers) {
      EXPECT_TRUE(gl::StealthRenderbufferFormatHasCounts(format)) << format;
      GLint count = -1;
      ASSERT_TRUE(StealthDeclaredInternalformativ(
          nullptr, LOCAL_GL_RENDERBUFFER, format, LOCAL_GL_NUM_SAMPLE_COUNTS, 1,
          &count))
          << format;
      EXPECT_EQ(size_t(count), want.size()) << format << " M " << max;
      GLint got[8] = {};
      ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                                  format, LOCAL_GL_SAMPLES, 8,
                                                  got))
          << format;
      for (size_t i = 0; i < want.size(); ++i) {
        EXPECT_EQ(got[i], want[i]) << format << " M " << max << " at " << i;
      }
    }
  }
  // The retail machine, MAX_SAMPLES 8.
  EXPECT_EQ(*gl::StealthSampleCountList(8), (std::vector<int32_t>{8, 4, 2, 1}));
  // The formats that are not integer ones list them too.
  const GLenum others[] = {
      LOCAL_GL_R8,           LOCAL_GL_RG8,         LOCAL_GL_RGB8,
      LOCAL_GL_RGBA8,        LOCAL_GL_SRGB8_ALPHA8, LOCAL_GL_RGB565,
      LOCAL_GL_RGB5_A1,      LOCAL_GL_RGBA4,       LOCAL_GL_RGB10_A2,
      LOCAL_GL_R16F,         LOCAL_GL_RG16F,       LOCAL_GL_RGBA16F,
      LOCAL_GL_R32F,         LOCAL_GL_RG32F,       LOCAL_GL_RGBA32F,
      LOCAL_GL_R11F_G11F_B10F, LOCAL_GL_R16,       LOCAL_GL_RG16,
      LOCAL_GL_RGBA16,       LOCAL_GL_DEPTH_COMPONENT16,
      LOCAL_GL_DEPTH_COMPONENT24, LOCAL_GL_DEPTH_COMPONENT32F,
      LOCAL_GL_DEPTH24_STENCIL8, LOCAL_GL_DEPTH32F_STENCIL8,
      LOCAL_GL_STENCIL_INDEX8};
  for (const GLenum format : others) {
    EXPECT_TRUE(gl::StealthRenderbufferFormatHasCounts(format)) << format;
  }
}

// Every format of the two retail captures (RetailCaptures
// webgl-sample-counts and webgl-sample-counts-unsized, 2026-12-20, Firefox
// 159.0.1 BuildID 20261102144711, libGLESv2.dll sha256 eaae55c1...; the launch
// files, by the start of their sha256: 29ac8e94, 765547b1, b9406ca6, 4834f8a2)
// has the answer the retail gave to getInternalformatParameter(RENDERBUFFER, f,
// SAMPLES), and the code answers the same, format by format:
//  - List: the list [8,4,2,1] with no error (MAX_SAMPLES 8 there);
//  - GLInvalidEnum: an empty list and an INVALID_ENUM, with the storage of 0
//    samples accepted, so that the call reached the GL (DEPTH_STENCIL);
//  - NotReachingGL: null and an INVALID_ENUM, with the storage refused too:
//    Mozilla's own validation, before the GL (SRGB8, RGB16F, RGB32F, RGB16_EXT).
// The table is written by a script from the launch files (enum, list, error,
// error of the storage with 0 samples), not by hand. And no format outside the
// table is answered: every other enum is the host's.
TEST(StealthGLSampleCounts, EveryFormatOfTheRetailCapturesIsAnsweredAsTheRetailDid)
{
  enum class Kind { List, GLInvalidEnum, NotReachingGL };
  struct Row {
    GLenum mEnum;
    const char* mName;
    Kind mKind;
  };
  static const Row kCaptured[] = {
    {0x1907, "RGB", Kind::List},
    {0x1908, "RGBA", Kind::List},
    {0x8051, "RGB8", Kind::List},
    {0x8054, "RGB16_EXT", Kind::NotReachingGL},
    {0x8056, "RGBA4", Kind::List},
    {0x8057, "RGB5_A1", Kind::List},
    {0x8058, "RGBA8", Kind::List},
    {0x8059, "RGB10_A2", Kind::List},
    {0x805B, "RGBA16_EXT", Kind::List},
    {0x81A5, "DEPTH_COMPONENT16", Kind::List},
    {0x81A6, "DEPTH_COMPONENT24", Kind::List},
    {0x8229, "R8", Kind::List},
    {0x822A, "R16_EXT", Kind::List},
    {0x822B, "RG8", Kind::List},
    {0x822C, "RG16_EXT", Kind::List},
    {0x822D, "R16F", Kind::List},
    {0x822E, "R32F", Kind::List},
    {0x822F, "RG16F", Kind::List},
    {0x8230, "RG32F", Kind::List},
    {0x8231, "R8I", Kind::List},
    {0x8232, "R8UI", Kind::List},
    {0x8233, "R16I", Kind::List},
    {0x8234, "R16UI", Kind::List},
    {0x8235, "R32I", Kind::List},
    {0x8236, "R32UI", Kind::List},
    {0x8237, "RG8I", Kind::List},
    {0x8238, "RG8UI", Kind::List},
    {0x8239, "RG16I", Kind::List},
    {0x823A, "RG16UI", Kind::List},
    {0x823B, "RG32I", Kind::List},
    {0x823C, "RG32UI", Kind::List},
    {0x84F9, "DEPTH_STENCIL", Kind::GLInvalidEnum},
    {0x8814, "RGBA32F", Kind::List},
    {0x8815, "RGB32F", Kind::NotReachingGL},
    {0x881A, "RGBA16F", Kind::List},
    {0x881B, "RGB16F", Kind::NotReachingGL},
    {0x88F0, "DEPTH24_STENCIL8", Kind::List},
    {0x8C3A, "R11F_G11F_B10F", Kind::List},
    {0x8C41, "SRGB8", Kind::NotReachingGL},
    {0x8C43, "SRGB8_ALPHA8", Kind::List},
    {0x8CAC, "DEPTH_COMPONENT32F", Kind::List},
    {0x8CAD, "DEPTH32F_STENCIL8", Kind::List},
    {0x8D48, "STENCIL_INDEX8", Kind::List},
    {0x8D62, "RGB565", Kind::List},
    {0x8D70, "RGBA32UI", Kind::List},
    {0x8D76, "RGBA16UI", Kind::List},
    {0x8D7C, "RGBA8UI", Kind::List},
    {0x8D82, "RGBA32I", Kind::List},
    {0x8D88, "RGBA16I", Kind::List},
    {0x8D8E, "RGBA8I", Kind::List},
    {0x906F, "RGB10_A2UI", Kind::List},
  };
  std::set<GLenum> listed;
  for (const Row& row : kCaptured) {
    const gl::StealthFormatSamples got =
        gl::StealthRenderbufferFormatSamples(row.mEnum);
    switch (row.mKind) {
      case Kind::List:
        EXPECT_EQ(got, gl::StealthFormatSamples::List) << row.mName;
        EXPECT_TRUE(gl::StealthRenderbufferFormatHasCounts(row.mEnum))
            << row.mName;
        listed.insert(row.mEnum);
        break;
      case Kind::GLInvalidEnum:
        EXPECT_EQ(got, gl::StealthFormatSamples::GLInvalidEnum) << row.mName;
        EXPECT_FALSE(gl::StealthRenderbufferFormatHasCounts(row.mEnum))
            << row.mName;
        break;
      case Kind::NotReachingGL:
        EXPECT_EQ(got, gl::StealthFormatSamples::Host) << row.mName;
        break;
    }
  }
  // The other way: nothing the capture does not list is listed, and
  // DEPTH_STENCIL is the one enum that raises (every enum of 16 bits).
  for (uint32_t e = 0; e <= 0xFFFF; ++e) {
    if (listed.count(GLenum(e))) {
      continue;
    }
    const gl::StealthFormatSamples got =
        gl::StealthRenderbufferFormatSamples(GLenum(e));
    if (e == LOCAL_GL_DEPTH_STENCIL) {
      EXPECT_EQ(got, gl::StealthFormatSamples::GLInvalidEnum);
    } else {
      EXPECT_EQ(got, gl::StealthFormatSamples::Host) << "0x" << std::hex << e;
    }
  }
  EXPECT_EQ(listed.size(), size_t(46));
}

// The count a renderbuffer gets for n samples asked, n from 0 to 33 (33 is past
// the most any declared GPU does): 0 for 0, the first count of the list that is
// at least n, and 0 past the greatest, as ANGLE's getNearestSamples.
TEST(StealthGLSampleCounts, TheNearestCountForEveryCountAsked)
{
  // M = 8, as the reference machine: asked 0 1 2 3 4 5 6 7 8 9.
  const uint32_t expected8[] = {0, 1, 2, 4, 4, 8, 8, 8, 8, 0};
  for (uint32_t n = 0; n < 10; ++n) {
    EXPECT_EQ(*gl::StealthNearestSampleCount(8, n), expected8[n]) << n;
  }
  for (const uint32_t max : {4u, 8u, 16u, 32u}) {
    const std::vector<int32_t> list = *gl::StealthSampleCountList(max);
    for (uint32_t n = 0; n <= 33; ++n) {
      // The definition, from the list itself: the smallest that is at least n.
      uint32_t want = 0;
      if (n > 0) {
        for (auto it = list.rbegin(); it != list.rend(); ++it) {
          if (uint32_t(*it) >= n) {
            want = uint32_t(*it);
            break;
          }
        }
      }
      const Maybe<uint32_t> got = gl::StealthNearestSampleCount(max, n);
      ASSERT_TRUE(got.isSome()) << max << " " << n;
      EXPECT_EQ(*got, want) << "M " << max << " asked " << n;
    }
  }
}

// A MAX_SAMPLES that is no power of two from 4 to 32 is no GPU: refused by the
// three functions, with no number made up.
TEST(StealthGLSampleCounts, AMaxThatIsNotAPowerOfTwoFromFourToThirtyTwoIsRefused)
{
  for (const uint32_t max :
       {0u, 1u, 2u, 3u, 5u, 6u, 7u, 9u, 12u, 24u, 31u, 33u, 36u, 64u, 128u}) {
    EXPECT_FALSE(gl::StealthSampleMaxIsDeclarable(max)) << max;
    EXPECT_TRUE(gl::StealthSampleCountList(max).isNothing()) << max;
    EXPECT_TRUE(gl::StealthNearestSampleCount(max, 4).isNothing()) << max;
  }
  for (const uint32_t max : {4u, 8u, 16u, 32u}) {
    EXPECT_TRUE(gl::StealthSampleMaxIsDeclarable(max)) << max;
  }
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("36183|6"_ns).isNothing());
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("36183|64"_ns).isNothing());
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("36183|"_ns).isNothing());
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("36183|8x"_ns).isNothing());
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("36183|-8"_ns).isNothing());
  // Another entry named like it is not it.
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples("3618|8,361830|8"_ns).isNothing());
  EXPECT_TRUE(gl::StealthParseDeclaredMaxSamples(""_ns).isNothing());
  EXPECT_EQ(*gl::StealthParseDeclaredMaxSamples("3379|16384,36183|8,35658|4095"_ns), 8u);
  EXPECT_EQ(*gl::StealthParseDeclaredMaxSamples("36183|16"_ns), 16u);
}

// The persona file changes the GPU while the browser runs: the maximum is read
// at every call, so the same format has the list of the GPU declared at that
// moment, never the one of the first call.
TEST(StealthGLSampleCounts, TheMaxIsReadFromTheDeclarationAtEveryCall)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });

  Preferences::SetCString(kPersonaPref, PersonaWithMax(8));
  EXPECT_EQ(*gl::StealthReadDeclaredMaxSamples(), 8u);
  GLint params[8] = {};
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                              8, params));
  EXPECT_EQ(params[0], 8);
  EXPECT_EQ(params[3], 1);

  Preferences::SetCString(kPersonaPref, PersonaWithMax(16));
  EXPECT_EQ(*gl::StealthReadDeclaredMaxSamples(), 16u);
  GLint after[8] = {};
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                              8, after));
  EXPECT_EQ(after[0], 16);
  EXPECT_EQ(after[4], 1);

  GLint count = 0;
  ASSERT_TRUE(StealthDeclaredInternalformativ(
      nullptr, LOCAL_GL_RENDERBUFFER, LOCAL_GL_RGBA8,
      LOCAL_GL_NUM_SAMPLE_COUNTS, 1, &count));
  EXPECT_EQ(count, 5);
  Preferences::SetCString(kPersonaPref, PersonaWithMax(4));
  ASSERT_TRUE(StealthDeclaredInternalformativ(
      nullptr, LOCAL_GL_RENDERBUFFER, LOCAL_GL_RGBA8,
      LOCAL_GL_NUM_SAMPLE_COUNTS, 1, &count));
  EXPECT_EQ(count, 3);
}

// What the page reads through getInternalformatParameter, and what
// FormatUsageInfo::ResolveMaxSamples asks (a buffer of one, to get the
// greatest): the list cut to the buffer; an integer format lists the same as
// the others; RGB and RGBA list as RGB8 and RGBA8; DEPTH_STENCIL writes
// nothing; a format that never reaches the GL is left to the host.
TEST(StealthGLSampleCounts, TheInternalformatQueryAnswersTheDeclaredListCutToTheBuffer)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  Preferences::SetCString(kPersonaPref, PersonaWithMax(16));

  GLint one = -1;
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_DEPTH24_STENCIL8,
                                              LOCAL_GL_SAMPLES, 1, &one));
  EXPECT_EQ(one, 16);

  GLint integer = -1;
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_R32UI, LOCAL_GL_SAMPLES,
                                              1, &integer));
  EXPECT_EQ(integer, 16);
  GLint integerCount = -1;
  ASSERT_TRUE(StealthDeclaredInternalformativ(
      nullptr, LOCAL_GL_RENDERBUFFER, LOCAL_GL_R32UI,
      LOCAL_GL_NUM_SAMPLE_COUNTS, 1, &integerCount));
  EXPECT_EQ(integerCount, 5);

  // RGB and RGBA, unsized: the list of RGB8 and RGBA8, as ANGLE answers.
  GLint unsized[8] = {};
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_RGBA, LOCAL_GL_SAMPLES,
                                              8, unsized));
  EXPECT_EQ(unsized[0], 16);
  EXPECT_EQ(unsized[4], 1);
  GLint unsizedCount = -1;
  ASSERT_TRUE(StealthDeclaredInternalformativ(
      nullptr, LOCAL_GL_RENDERBUFFER, LOCAL_GL_RGB, LOCAL_GL_NUM_SAMPLE_COUNTS,
      1, &unsizedCount));
  EXPECT_EQ(unsizedCount, 5);

  // DEPTH_STENCIL: the hook answers and writes nothing (the INVALID_ENUM is
  // the GL's, raised by the call it makes on the context, which this test has
  // not).
  GLint untouched = -1;
  EXPECT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_DEPTH_STENCIL,
                                              LOCAL_GL_SAMPLES, 1, &untouched));
  EXPECT_EQ(untouched, -1);
  // A format that never reaches the GL: the hook stands aside.
  EXPECT_FALSE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                               LOCAL_GL_SRGB8,
                                               LOCAL_GL_SAMPLES, 1, &untouched));
  EXPECT_EQ(untouched, -1);

  // A buffer of zero writes nothing.
  GLint nothing = -1;
  ASSERT_TRUE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                              LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                              0, &nothing));
  EXPECT_EQ(nothing, -1);
}

// Negative control: the hooks answer only what they are made for, and stand
// aside, leaving Mozilla's own answer, with nothing declared or with a MAX_SAMPLES
// that is no GPU.
TEST(StealthGLSampleCounts, NothingDeclaredLeavesMozillasAnswer)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  GLint out = -1;

  Preferences::ClearUser(kPersonaPref);
  EXPECT_TRUE(gl::StealthReadDeclaredMaxSamples().isNothing());
  EXPECT_FALSE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                               LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                               1, &out));
  EXPECT_FALSE(StealthDeclaredRenderbufferSamples(
      LOCAL_GL_RENDERBUFFER_SAMPLES, 4, &out));
  EXPECT_EQ(StealthDeclaredFramebufferSamplesOf(4, 2), 2u);
  EXPECT_EQ(out, -1);

  // A MAX_SAMPLES of 6 is no GPU: nothing is made up.
  Preferences::SetCString(kPersonaPref, PersonaWithMax(6));
  EXPECT_FALSE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_RENDERBUFFER,
                                               LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                               1, &out));
  EXPECT_EQ(StealthDeclaredFramebufferSamplesOf(4, 2), 2u);

  // Declared, but the question is not the hook's: another target, another pname.
  Preferences::SetCString(kPersonaPref, PersonaWithMax(8));
  EXPECT_FALSE(StealthDeclaredInternalformativ(nullptr, LOCAL_GL_TEXTURE_2D,
                                               LOCAL_GL_RGBA8, LOCAL_GL_SAMPLES,
                                               1, &out));
  EXPECT_FALSE(StealthDeclaredInternalformativ(
      nullptr, LOCAL_GL_RENDERBUFFER, LOCAL_GL_RGBA8,
      LOCAL_GL_INTERNALFORMAT_SUPPORTED, 1, &out));
  EXPECT_FALSE(StealthDeclaredRenderbufferSamples(
      LOCAL_GL_RENDERBUFFER_WIDTH, 4, &out));
  EXPECT_EQ(out, -1);
}

// RENDERBUFFER_SAMPLES is the count of the declared GPU for the count asked,
// whatever the host allocated: 3 asked reads 4, 5 reads 8 (M 8), 0 reads 0.
TEST(StealthGLSampleCounts, RenderbufferSamplesIsTheNearestDeclaredCount)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  Preferences::SetCString(kPersonaPref, PersonaWithMax(8));
  const struct {
    uint32_t asked;
    GLint read;
  } cases[] = {{0, 0}, {1, 1}, {2, 2}, {3, 4}, {4, 4}, {5, 8}, {8, 8}};
  for (const auto& c : cases) {
    GLint out = -1;
    ASSERT_TRUE(StealthDeclaredRenderbufferSamples(
        LOCAL_GL_RENDERBUFFER_SAMPLES, c.asked, &out));
    EXPECT_EQ(out, c.read) << c.asked;
  }
}

// SAMPLES with a framebuffer bound is the declared count for what the page asked
// on the attachments, not what the host reports; an attachment with nothing in it
// is skipped, and a framebuffer with no sampled image reads 0.
TEST(StealthGLSampleCounts, FramebufferSamplesIsTheDeclaredCountOfItsAttachments)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });
  Preferences::SetCString(kPersonaPref, PersonaWithMax(8));

  const FakeImageInfo three{3};
  const FakeImageInfo none{0};
  const std::vector<const FakeAttachPoint*> attach;
  const FakeAttachPoint empty{nullptr};
  const FakeAttachPoint withThree{&three};
  const FakeAttachPoint withNone{&none};

  // Physical 2 on the host, 3 asked: the page reads 4.
  EXPECT_EQ(StealthDeclaredFramebufferSamples(
                std::vector<const FakeAttachPoint*>{&empty, &withThree}, 2),
            4u);
  // Nothing multisampled: 0, as the host.
  EXPECT_EQ(StealthDeclaredFramebufferSamples(
                std::vector<const FakeAttachPoint*>{&withNone}, 0),
            0u);
  // Nothing attached anywhere: what the host says.
  EXPECT_EQ(StealthDeclaredFramebufferSamples(
                std::vector<const FakeAttachPoint*>{&empty}, 5),
            5u);
  EXPECT_EQ(StealthDeclaredFramebufferSamples(attach, 5), 5u);
}

// FormatUsageInfo::MaxSamples asks this first: the most a format has is the
// MAX_SAMPLES declared at the moment of the call, so the same object answers the
// new GPU after a change with no new object; the formats Mozilla's constructor
// fixes at 0 (the integer color formats, whose storage with samples it refuses)
// stay with Mozilla; no GPU declared, or a format with no list, is Mozilla's.
TEST(StealthGLSampleCounts, TheMostAFormatHasIsTheDeclaredMaxAtEveryCall)
{
  auto restore = MakeScopeExit([] { Preferences::ClearUser(kPersonaPref); });

  Preferences::ClearUser(kPersonaPref);
  EXPECT_TRUE(StealthDeclaredMaxSamples(false, LOCAL_GL_RGBA8).isNothing());

  Preferences::SetCString(kPersonaPref, PersonaWithMax(8));
  EXPECT_EQ(*StealthDeclaredMaxSamples(false, LOCAL_GL_RGBA8), 8u);
  EXPECT_EQ(*StealthDeclaredMaxSamples(false, LOCAL_GL_DEPTH24_STENCIL8), 8u);
  EXPECT_EQ(*StealthDeclaredMaxSamples(false, LOCAL_GL_RGBA16F), 8u);
  Preferences::SetCString(kPersonaPref, PersonaWithMax(16));
  EXPECT_EQ(*StealthDeclaredMaxSamples(false, LOCAL_GL_RGBA8), 16u);
  Preferences::SetCString(kPersonaPref, PersonaWithMax(4));
  EXPECT_EQ(*StealthDeclaredMaxSamples(false, LOCAL_GL_DEPTH_COMPONENT16), 4u);

  // What Mozilla's constructor fixed (maxSamplesKnown true) is not ours: the
  // integer formats list [M..1] but their maximum for a storage stays 0.
  EXPECT_TRUE(StealthDeclaredMaxSamples(true, LOCAL_GL_R8UI).isNothing());
  EXPECT_TRUE(StealthDeclaredMaxSamples(true, LOCAL_GL_RGBA8).isNothing());
  // A format with no list, or none: Mozilla asks the GL, as it does.
  EXPECT_TRUE(StealthDeclaredMaxSamples(false, LOCAL_GL_SRGB8).isNothing());
  EXPECT_TRUE(StealthDeclaredMaxSamples(false, LOCAL_GL_NONE).isNothing());
  // A MAX_SAMPLES that is no GPU: nothing made up.
  Preferences::SetCString(kPersonaPref, PersonaWithMax(6));
  EXPECT_TRUE(StealthDeclaredMaxSamples(false, LOCAL_GL_RGBA8).isNothing());
}

}  // namespace mozilla
