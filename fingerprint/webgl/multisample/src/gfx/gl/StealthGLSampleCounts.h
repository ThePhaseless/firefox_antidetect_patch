/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_GL_STEALTH_GL_SAMPLE_COUNTS_H_
#define GFX_GL_STEALTH_GL_SAMPLE_COUNTS_H_

#include <cstdint>
#include <vector>

#include "GLTypes.h"
#include "mozilla/Maybe.h"
#include "nsStringFwd.h"

// The multisample counts of a renderbuffer, as the declared GPU answers them.
//
// The rule is the one of ANGLE's D3D11 renderer (renderer11_utils.cpp,
// GenerateTextureFormatCaps; Context.cpp, updateCaps), which is what a retail
// Windows Firefox runs: for a color, depth or stencil format the supported
// counts are 1 and the powers of two up to the most the device does, listed
// from the greatest down; and a renderbuffer asked for n samples gets the first
// supported count that is at least n (SupportedSampleSet::getNearestSamples),
// 0 staying 0. The integer formats list the same counts as the others in the
// retail Firefox (RetailCaptures webgl-sample-counts, 2026-12-20: [8,4,2,1] with
// MAX_SAMPLES 8); that a storage of one of them with 1 or more samples is an
// error is Mozilla's own validation (FormatUsageInfo's constructor, WebGLFormats.h),
// not ours.
//
// The most the device does is born once, in the declaration of the GPU: the
// MAX_SAMPLES entry (36183) of int_params in zoom.stealth.webgl.persona. It is
// read at every call and never kept, because the persona file changes the GPU
// while the browser runs (a count tabled per format, as Mozilla's
// FormatUsageInfo::maxSamples does, would go on answering the old GPU).

namespace mozilla {

namespace gl {
class GLContext;

// MAX_SAMPLES of the GPUs the core declares: a power of two from 4 to 32 (32 is
// ANGLE's D3D11 ceiling, Constants.h MAX_SAMPLES_LIMIT). Anything else is not a
// GPU: the functions below refuse it, and never make a number up.
bool StealthSampleMaxIsDeclarable(uint32_t aMax);

// The counts getInternalformativ(RENDERBUFFER, f, SAMPLES) lists for a format,
// descending: aMax, aMax/2 ... 1, the same for every format. Nothing when aMax
// is not declarable.
Maybe<std::vector<int32_t>> StealthSampleCountList(uint32_t aMax);

// The count a renderbuffer asked for aRequested samples has: 0 for 0, the
// smallest listed count that is at least aRequested; 0 above aMax, as ANGLE's
// getNearestSamples (the page never gets there: more than MAX_SAMPLES is
// INVALID_OPERATION before). Nothing when aMax is not declarable.
Maybe<uint32_t> StealthNearestSampleCount(uint32_t aMax, uint32_t aRequested);

// What the retail Firefox answers to getInternalformatParameter(RENDERBUFFER,
// f, SAMPLES) once Mozilla's own validation has let the format through to the GL
// (WebGL2ContextRenderbuffers.cpp: a format that is not a renderbuffer format is
// refused before the GL, with null). RetailCaptures webgl-sample-counts and
// webgl-sample-counts-unsized, 2026-12-20, each format by its enum:
//  - List: the counts of the declared GPU, the sized color, depth and stencil
//    formats of WebGL 2 (the integer ones included) and the unsized RGB and RGBA,
//    which ANGLE answers as RGB8 and RGBA8;
//  - GLInvalidEnum: DEPTH_STENCIL (WebGL 1's), which ANGLE refuses: an empty list
//    and one INVALID_ENUM raised by the GL, whatever the GPU;
//  - Host: no other format reaches the GL; it is not the hooks' (SRGB8, the RGB
//    float and norm16 formats are refused by Mozilla before it).
enum class StealthFormatSamples { List, GLInvalidEnum, Host };
StealthFormatSamples StealthRenderbufferFormatSamples(GLenum aInternalFormat);

// Whether the declared GPU lists counts for a format: StealthFormatSamples::List.
bool StealthRenderbufferFormatHasCounts(GLenum aInternalFormat);

// The value of the entry 36183 of an int_params text ("ENUM|value,ENUM|value"),
// when the entry is there, is a whole number and is declarable. Nothing
// otherwise: not declared, or not a GPU.
Maybe<uint32_t> StealthParseDeclaredMaxSamples(const nsACString& aIntParams);

// The declared MAX_SAMPLES, read now from the persona (one reading of the
// pref, any thread). Nothing when nothing is declared (a bare binary is stock
// Firefox) or what is declared is not declarable.
Maybe<uint32_t> StealthReadDeclaredMaxSamples();

}  // namespace gl

// What the hooks of Mozilla's WebGL files call. Each answers true / the
// declared value when the persona declares a MAX_SAMPLES, and leaves Mozilla's
// own answer when it does not.

// GLContext::fGetInternalformativ, first statement. For target RENDERBUFFER and
// pname SAMPLES or NUM_SAMPLE_COUNTS writes the declared list (or its size) and
// returns true: the list, MAX_SAMPLES per format (the first of it, which
// FormatUsageInfo::ResolveMaxSamples asks for with a buffer of one) and the
// validation of renderbufferStorageMultisample all read it from here. For
// DEPTH_STENCIL it writes nothing and makes the host raise the INVALID_ENUM
// ANGLE raises: one call of the host's own with a target it does not accept
// (ES 3.0 6.1.15: only RENDERBUFFER), so that the error is born in the GL as at
// the retail. The one caller that wants the host's list,
// StealthPhysicalRenderbufferSamples, gets it through the same function, which
// stands aside while that call runs on its thread.
bool StealthDeclaredInternalformativ(gl::GLContext* aGl, GLenum aTarget,
                                     GLenum aInternalFormat, GLenum aPname,
                                     GLsizei aBufSize, GLint* aParams);

// FormatUsageInfo::MaxSamples, first statement: the most samples a format has
// when a GPU is declared, which is its MAX_SAMPLES, read now. Mozilla keeps the
// answer of the GL in the FormatUsageInfo, once per format and context
// (maxSamplesKnown), so a GPU changed while the context lives would be validated
// on the old maximum while the list and MAX_SAMPLES say the new one. Nothing
// (Mozilla's own answer) when no GPU is declared, when the format has no list
// (StealthFormatSamples::List), and when aMozillaFixedIt, which is the
// maxSamplesKnown of the object: Mozilla's constructor sets it, with a maximum
// of 0, for the color formats that are not floating point, whose storage with
// samples it refuses, and that answer stays Mozilla's, with no copy of its
// condition here. The case this does not cover: a GPU that appears while the
// browser runs, after a format was resolved with none declared (maxSamplesKnown
// then true): the product always starts with its GPU declared.
Maybe<uint32_t> StealthDeclaredMaxSamples(bool aMozillaFixedIt,
                                          GLenum aSizedFormat);

// WebGLRenderbuffer::GetRenderbufferParameter, first statement:
// RENDERBUFFER_SAMPLES is the declared count for the count the page asked for
// (aRequested, what the ImageInfo keeps), not the count the host allocated.
bool StealthDeclaredRenderbufferSamples(GLenum aPname, uint32_t aRequested,
                                        GLint* aOut);

// DoRenderbufferStorageMaybeMultisample: the count that is allocated on the
// host for the one the page asked for. The page reads the declared count
// everywhere else; the host allocates the smallest count it can do that is at
// least the declared one, or the greatest it can do, and a count of 1 (or none
// the host can do) is a plain, not multisampled, renderbuffer.
GLsizei StealthPhysicalRenderbufferSamples(gl::GLContext* aGl,
                                           GLenum aInternalFormat,
                                           GLsizei aSamples);

// WebGLContext::GetStateUncached, SAMPLES with a framebuffer bound: the declared
// count for the samples the page asked for on its attachments (the ImageInfo of
// any attachment: a complete framebuffer has the same on all of them), in place
// of aPhysical, what the host reports. aAttachments is WebGLFramebuffer's list
// of attach points (anything iterable of pointers that have GetImageInfo(), a
// null ImageInfo meaning nothing attached there); a template, because gfx/gl
// does not know the types of dom/canvas.
uint32_t StealthDeclaredFramebufferSamplesOf(uint32_t aRequested,
                                             uint32_t aPhysical);

template <typename AttachPoints>
uint32_t StealthDeclaredFramebufferSamples(const AttachPoints& aAttachments,
                                           uint32_t aPhysical) {
  for (const auto& attach : aAttachments) {
    const auto* const info = attach->GetImageInfo();
    if (!info) {
      continue;
    }
    return StealthDeclaredFramebufferSamplesOf(info->mSamples, aPhysical);
  }
  return aPhysical;
}

}  // namespace mozilla

#endif  // GFX_GL_STEALTH_GL_SAMPLE_COUNTS_H_
