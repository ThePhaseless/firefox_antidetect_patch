/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthGLSampleCounts.h"

#include <algorithm>
#include <utility>

#include "GLContext.h"
#include "StealthDeclarationGate.h"
#include "nsPrintfCString.h"
#include "nsString.h"

namespace mozilla {

namespace gl {

bool StealthSampleMaxIsDeclarable(uint32_t aMax) {
  return aMax >= 4 && aMax <= 32 && (aMax & (aMax - 1)) == 0;
}

Maybe<std::vector<int32_t>> StealthSampleCountList(uint32_t aMax) {
  if (!StealthSampleMaxIsDeclarable(aMax)) {
    return Nothing();
  }
  std::vector<int32_t> list;
  for (uint32_t count = aMax; count >= 1; count >>= 1) {
    list.push_back(int32_t(count));
  }
  return Some(std::move(list));
}

Maybe<uint32_t> StealthNearestSampleCount(uint32_t aMax, uint32_t aRequested) {
  if (!StealthSampleMaxIsDeclarable(aMax)) {
    return Nothing();
  }
  if (aRequested == 0 || aRequested > aMax) {
    return Some(uint32_t(0));
  }
  uint32_t count = 1;
  while (count < aRequested) {
    count <<= 1;
  }
  return Some(count);
}

StealthFormatSamples StealthRenderbufferFormatSamples(GLenum aInternalFormat) {
  switch (aInternalFormat) {
    case LOCAL_GL_RGB:
    case LOCAL_GL_RGBA:
    case LOCAL_GL_R8I:
    case LOCAL_GL_R8UI:
    case LOCAL_GL_R16I:
    case LOCAL_GL_R16UI:
    case LOCAL_GL_R32I:
    case LOCAL_GL_R32UI:
    case LOCAL_GL_RG8I:
    case LOCAL_GL_RG8UI:
    case LOCAL_GL_RG16I:
    case LOCAL_GL_RG16UI:
    case LOCAL_GL_RG32I:
    case LOCAL_GL_RG32UI:
    case LOCAL_GL_RGBA8I:
    case LOCAL_GL_RGBA8UI:
    case LOCAL_GL_RGBA16I:
    case LOCAL_GL_RGBA16UI:
    case LOCAL_GL_RGBA32I:
    case LOCAL_GL_RGBA32UI:
    case LOCAL_GL_RGB10_A2UI:
    case LOCAL_GL_R8:
    case LOCAL_GL_RG8:
    case LOCAL_GL_RGB8:
    case LOCAL_GL_RGBA8:
    case LOCAL_GL_SRGB8_ALPHA8:
    case LOCAL_GL_RGB565:
    case LOCAL_GL_RGB5_A1:
    case LOCAL_GL_RGBA4:
    case LOCAL_GL_RGB10_A2:
    case LOCAL_GL_R16F:
    case LOCAL_GL_RG16F:
    case LOCAL_GL_RGBA16F:
    case LOCAL_GL_R32F:
    case LOCAL_GL_RG32F:
    case LOCAL_GL_RGBA32F:
    case LOCAL_GL_R11F_G11F_B10F:
    case LOCAL_GL_R16:
    case LOCAL_GL_RG16:
    case LOCAL_GL_RGBA16:
    case LOCAL_GL_DEPTH_COMPONENT16:
    case LOCAL_GL_DEPTH_COMPONENT24:
    case LOCAL_GL_DEPTH_COMPONENT32F:
    case LOCAL_GL_DEPTH24_STENCIL8:
    case LOCAL_GL_DEPTH32F_STENCIL8:
    case LOCAL_GL_STENCIL_INDEX8:
      return StealthFormatSamples::List;
    case LOCAL_GL_DEPTH_STENCIL:
      return StealthFormatSamples::GLInvalidEnum;
    default:
      return StealthFormatSamples::Host;
  }
}

bool StealthRenderbufferFormatHasCounts(GLenum aInternalFormat) {
  return StealthRenderbufferFormatSamples(aInternalFormat) ==
         StealthFormatSamples::List;
}

namespace {

constexpr uint32_t kMaxSamplesPname = LOCAL_GL_MAX_SAMPLES;

// A decimal whole number, nothing else around it but blanks.
Maybe<uint32_t> ParseWhole(const nsACString& aText) {
  size_t first = 0;
  size_t last = aText.Length();
  while (first < last &&
         (aText.CharAt(first) == ' ' || aText.CharAt(first) == '\t')) {
    ++first;
  }
  while (last > first &&
         (aText.CharAt(last - 1) == ' ' || aText.CharAt(last - 1) == '\t' ||
          aText.CharAt(last - 1) == '\r' || aText.CharAt(last - 1) == '\n')) {
    --last;
  }
  if (first == last || last - first > 9) {
    return Nothing();
  }
  uint32_t value = 0;
  for (size_t i = first; i < last; ++i) {
    const char c = aText.CharAt(i);
    if (c < '0' || c > '9') {
      return Nothing();
    }
    value = value * 10 + uint32_t(c - '0');
  }
  return Some(value);
}

}  // namespace

Maybe<uint32_t> StealthParseDeclaredMaxSamples(const nsACString& aIntParams) {
  nsAutoCString text;
  if (gfx::StealthFindParamEntry(aIntParams, nsPrintfCString("%u", kMaxSamplesPname),
                                 text)) {
    const Maybe<uint32_t> value = ParseWhole(text);
    if (value && StealthSampleMaxIsDeclarable(*value)) {
      return value;
    }
  }
  return Nothing();
}

Maybe<uint32_t> StealthReadDeclaredMaxSamples() {
  const nsCString intParams = gfx::StealthReadWebGLPersona().mIntParams;
  return StealthParseDeclaredMaxSamples(intParams);
}

}  // namespace gl

namespace {

// The context whose host list this thread is asking for right now: that one
// call of fGetInternalformativ is the host's, not the declared one.
thread_local const gl::GLContext* sAskingTheHost = nullptr;

class AskingTheHost final {
 public:
  explicit AskingTheHost(const gl::GLContext* aGl) : mPrevious(sAskingTheHost) {
    sAskingTheHost = aGl;
  }
  ~AskingTheHost() { sAskingTheHost = mPrevious; }
  AskingTheHost(const AskingTheHost&) = delete;
  AskingTheHost& operator=(const AskingTheHost&) = delete;

 private:
  const gl::GLContext* mPrevious;
};

// The counts the host can allocate for a renderbuffer format, in the order it
// lists them. Empty when it lists none.
std::vector<GLint> HostSampleCounts(gl::GLContext* aGl, GLenum aInternalFormat) {
  const AskingTheHost asking(aGl);
  GLint size = 0;
  aGl->fGetInternalformativ(LOCAL_GL_RENDERBUFFER, aInternalFormat,
                            LOCAL_GL_NUM_SAMPLE_COUNTS, 1, &size);
  std::vector<GLint> counts;
  if (size > 0) {
    counts.resize(size_t(size));
    aGl->fGetInternalformativ(LOCAL_GL_RENDERBUFFER, aInternalFormat,
                              LOCAL_GL_SAMPLES, GLsizei(counts.size()),
                              counts.data());
  }
  return counts;
}

}  // namespace

bool StealthDeclaredInternalformativ(gl::GLContext* aGl, GLenum aTarget,
                                     GLenum aInternalFormat, GLenum aPname,
                                     GLsizei aBufSize, GLint* aParams) {
  if (aTarget != LOCAL_GL_RENDERBUFFER ||
      (aPname != LOCAL_GL_SAMPLES && aPname != LOCAL_GL_NUM_SAMPLE_COUNTS)) {
    return false;
  }
  const gl::StealthFormatSamples answer =
      gl::StealthRenderbufferFormatSamples(aInternalFormat);
  if (answer == gl::StealthFormatSamples::Host) {
    return false;
  }
  if (aGl && sAskingTheHost == aGl) {
    return false;
  }
  const Maybe<uint32_t> max = gl::StealthReadDeclaredMaxSamples();
  if (!max) {
    return false;
  }
  if (answer == gl::StealthFormatSamples::GLInvalidEnum) {
    // ANGLE refuses DEPTH_STENCIL with an INVALID_ENUM and writes nothing
    // (RetailCaptures webgl-sample-counts: an empty list and the one error).
    // The error is the host's: one call with a target no GL takes for this
    // query, which the hook above leaves to the host, raises it in its GL.
    if (aGl) {
      aGl->fGetInternalformativ(0, aInternalFormat, aPname, aBufSize, aParams);
    }
    return true;
  }
  const Maybe<std::vector<int32_t>> list = gl::StealthSampleCountList(*max);
  if (!list || !aParams) {
    return false;
  }
  if (aPname == LOCAL_GL_NUM_SAMPLE_COUNTS) {
    if (aBufSize >= 1) {
      aParams[0] = GLint(list->size());
    }
    return true;
  }
  // As ANGLE writes it (SAMPLES): the list from the greatest down, as many as
  // the buffer holds.
  const size_t count = std::min(list->size(), size_t(std::max(aBufSize, 0)));
  for (size_t i = 0; i < count; ++i) {
    aParams[i] = (*list)[i];
  }
  return true;
}

bool StealthDeclaredRenderbufferSamples(GLenum aPname, uint32_t aRequested,
                                        GLint* aOut) {
  if (aPname != LOCAL_GL_RENDERBUFFER_SAMPLES) {
    return false;
  }
  const Maybe<uint32_t> max = gl::StealthReadDeclaredMaxSamples();
  if (!max) {
    return false;
  }
  const Maybe<uint32_t> nearest = gl::StealthNearestSampleCount(*max, aRequested);
  if (!nearest) {
    return false;
  }
  *aOut = GLint(*nearest);
  return true;
}

Maybe<uint32_t> StealthDeclaredMaxSamples(bool aMozillaFixedIt,
                                          GLenum aSizedFormat) {
  if (aMozillaFixedIt ||
      !gl::StealthRenderbufferFormatHasCounts(aSizedFormat)) {
    return Nothing();
  }
  return gl::StealthReadDeclaredMaxSamples();
}

GLsizei StealthPhysicalRenderbufferSamples(gl::GLContext* aGl,
                                           GLenum aInternalFormat,
                                           GLsizei aSamples) {
  if (aSamples <= 0 ||
      !gl::StealthRenderbufferFormatHasCounts(aInternalFormat)) {
    return aSamples;
  }
  const Maybe<uint32_t> max = gl::StealthReadDeclaredMaxSamples();
  if (!max) {
    return aSamples;
  }
  const Maybe<uint32_t> declared =
      gl::StealthNearestSampleCount(*max, uint32_t(aSamples));
  if (!declared || *declared == 0) {
    return aSamples;
  }
  if (*declared == 1) {
    // The declared GPU lists 1; a count of 1 is a renderbuffer that is not
    // multisampled.
    return 0;
  }
  if (!aGl->IsSupported(gl::GLFeature::internalformat_query)) {
    return aSamples;
  }
  // The smallest count the host does that is at least the declared one, or the
  // greatest it does; none, or only 1, is not multisampled.
  GLint atLeast = 0;
  GLint greatest = 0;
  for (const GLint count : HostSampleCounts(aGl, aInternalFormat)) {
    greatest = std::max(greatest, count);
    if (count >= GLint(*declared) && (atLeast == 0 || count < atLeast)) {
      atLeast = count;
    }
  }
  const GLint physical = atLeast ? atLeast : greatest;
  return physical >= 2 ? physical : 0;
}

uint32_t StealthDeclaredFramebufferSamplesOf(uint32_t aRequested,
                                             uint32_t aPhysical) {
  const Maybe<uint32_t> max = gl::StealthReadDeclaredMaxSamples();
  if (!max) {
    return aPhysical;
  }
  const Maybe<uint32_t> nearest = gl::StealthNearestSampleCount(*max, aRequested);
  return nearest ? *nearest : aPhysical;
}

}  // namespace mozilla
