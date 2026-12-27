/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthWebGLParams.h"

#include <algorithm>
#include <array>
#include <cstdio>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include "ClientWebGLContext.h"
#include "GLSLANG/ShaderVars.h"
#include "StealthDeclarationGate.h"
#include "GLContext.h"
#include "WebGLContext.h"
#include "WebGLShader.h"
#include "WebGLShaderValidator.h"
#include "js/String.h"
#include "js/Value.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPrefs_webgl.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "mozilla/dom/TypedArray.h"
#include "mozilla/dom/WebGLRenderingContextBinding.h"
#include "nsDependentSubstring.h"
#include "nsPrintfCString.h"

namespace mozilla {

namespace webgl {
std::string SanitizeRenderer(const std::string&);  // SanitizeRenderer.cpp
}  // namespace webgl

namespace {

// Parse a comma-separated "ENUM|VALUE" pref entry for the getParameter
// override. ENUM in decimal, VALUE may itself contain ':' for vec2. Returns
// true if `aPname` was found and fills out the split body into `aValueOut`.
bool LookupStealthParamEntry(const nsACString& aPref, GLenum aPname,
                             nsACString& aValueOut) {
  return gfx::StealthFindParamEntry(
      aPref, nsPrintfCString("%u", unsigned(aPname)), aValueOut);
}

// The two halves of an "a:b" value.
bool SplitPair(const nsACString& aBody, nsAutoCString& aFirst,
               nsAutoCString& aSecond) {
  const int32_t colon = aBody.FindChar(':');
  if (colon <= 0) {
    return false;
  }
  aFirst = Substring(aBody, 0, colon);
  aSecond = Substring(aBody, colon + 1);
  return true;
}

// The whitelist for WebGL 1 or WebGL 2: the trimmed names of the
// corresponding pref. Empty = no override (use the native list).
std::vector<nsCString> GetStealthExtensionWhitelist(bool aIsWebGL2) {
  std::vector<nsCString> out;
  nsAutoCString raw;
  {
    auto lock = aIsWebGL2
                    ? mozilla::StaticPrefs::zoom_stealth_webgl2_extensions()
                    : mozilla::StaticPrefs::zoom_stealth_webgl_extensions();
    raw = *lock;
  }
  if (raw.IsEmpty()) return out;
  int32_t start = 0;
  while (start < static_cast<int32_t>(raw.Length())) {
    int32_t comma = raw.FindChar(',', start);
    if (comma < 0) comma = raw.Length();
    nsAutoCString item(Substring(raw, start, comma - start));
    item.Trim(" \t\r\n");
    if (!item.IsEmpty()) out.push_back(item);
    start = comma + 1;
  }
  return out;
}

}  // namespace

StealthWebGLParameterAnswer::~StealthWebGLParameterAnswer() {
  // Null is Firefox's "no such pname here" (with its error already queued):
  // that answer is the retail one and stays.
  if (mRetval.isNull() || mRv.Failed()) {
    return;
  }
  StealthWebGLParameterOverride(mCtx, mCx, mPname, mRetval, mRv);
}

bool StealthWebGLParameterOverride(ClientWebGLContext& aCtx, JSContext* aCx,
                                   GLenum aPname,
                                   JS::MutableHandle<JS::Value> aRetval,
                                   ErrorResult& aRv) {
  nsWrapperCache* const creator = &aCtx;
  nsAutoCString intPref, floatPref, int2Pref;
  // The int parameters belong to the GPU declaration: one reading of it.
  intPref = gfx::StealthReadWebGLPersona().mIntParams;
  {
    auto lk = mozilla::StaticPrefs::zoom_stealth_webgl_float_params();
    floatPref = *lk;
  }
  {
    auto lk = mozilla::StaticPrefs::zoom_stealth_webgl_int2_params();
    int2Pref = *lk;
  }
  nsAutoCString body;
  if (LookupStealthParamEntry(intPref, aPname, body)) {
    long long v = 0;
    nsAutoCString bodyCopy(body);
    if (sscanf(bodyCopy.get(), "%lld", &v) == 1) {
      aRetval.set(JS::NumberValue(double(v)));
      return true;
    }
  }
  if (LookupStealthParamEntry(floatPref, aPname, body)) {
    nsAutoCString bodyCopy(body);
    nsAutoCString a, b;
    if (SplitPair(body, a, b)) {
      double fa = 0, fb = 0;
      if (sscanf(a.get(), "%lf", &fa) == 1 &&
          sscanf(b.get(), "%lf", &fb) == 1) {
        const auto arr = std::array<float, 2>{float(fa), float(fb)};
        aRetval.set(JS::ObjectOrNullValue(
            dom::Float32Array::Create(aCx, creator, arr, aRv)));
        return true;
      }
    } else {
      double fv = 0;
      if (sscanf(bodyCopy.get(), "%lf", &fv) == 1) {
        aRetval.set(JS::NumberValue(fv));
        return true;
      }
    }
  }
  if (LookupStealthParamEntry(int2Pref, aPname, body)) {
    nsAutoCString a, b;
    if (SplitPair(body, a, b)) {
      int32_t ia = 0, ib = 0;
      if (sscanf(a.get(), "%d", &ia) == 1 && sscanf(b.get(), "%d", &ib) == 1) {
        const auto arr = std::array<int32_t, 2>{ia, ib};
        aRetval.set(JS::ObjectOrNullValue(
            dom::Int32Array::Create(aCx, creator, arr, aRv)));
        return true;
      }
    }
  }
  return false;
}

bool StealthWebGLParameterString(const GLenum aPname,
                                 const bool aDebugRendererInfoEnabled,
                                 Maybe<std::string>& aAnswer) {
  switch (aPname) {
    case LOCAL_GL_RENDERER:
      return StealthWebGLRendererOverride(aAnswer);
    case dom::WEBGL_debug_renderer_info_Binding::UNMASKED_RENDERER_WEBGL:
      return aDebugRendererInfoEnabled &&
             StealthWebGLUnmaskedRendererOverride(aAnswer);
    case dom::WEBGL_debug_renderer_info_Binding::UNMASKED_VENDOR_WEBGL:
      return aDebugRendererInfoEnabled &&
             StealthWebGLUnmaskedVendorOverride(aAnswer);
    default:
      return false;
  }
}

bool StealthWebGLParameter(ClientWebGLContext& aCtx, JSContext* aCx,
                           const GLenum aPname,
                           JS::MutableHandle<JS::Value> aRetval,
                           ErrorResult& aRv, const bool aDebug) {
  if (aDebug || aCtx.IsContextLost()) {
    return false;
  }
  Maybe<std::string> answer;
  if (!StealthWebGLParameterString(
          aPname,
          aCtx.IsExtensionEnabled(WebGLExtensionID::WEBGL_debug_renderer_info),
          answer)) {
    return false;
  }
  // As Mozilla's StringValue: a string, or null with the error when there is no memory.
  JSString* const str = JS_NewStringCopyN(aCx, answer->data(), answer->size());
  if (!str) {
    aRv.Throw(NS_ERROR_OUT_OF_MEMORY);
    aRetval.setNull();
    return true;
  }
  aRetval.setString(str);
  StealthWebGLParameterOverride(aCtx, aCx, aPname, aRetval, aRv);
  return true;
}

bool StealthWebGLRendererOverride(Maybe<std::string>& aRet) {
  const nsCString stealthRenderer = gfx::StealthReadWebGLPersona().mRenderer;
  if (stealthRenderer.IsEmpty()) {
    return false;
  }
  aRet = Some(std::string{webgl::SanitizeRenderer(stealthRenderer.get())});
  return true;
}

bool StealthWebGLUnmaskedRendererOverride(Maybe<std::string>& aRet) {
  const nsCString stealthRenderer = gfx::StealthReadWebGLPersona().mRenderer;
  if (stealthRenderer.IsEmpty()) {
    return false;
  }
  if (StaticPrefs::webgl_sanitize_unmasked_renderer()) {
    aRet = Some(webgl::SanitizeRenderer(stealthRenderer.get()));
  } else {
    aRet = Some(nsCString{stealthRenderer});
  }
  return true;
}

bool StealthWebGLUnmaskedVendorOverride(Maybe<std::string>& aRet) {
  const nsCString stealthVendor = gfx::StealthReadWebGLPersona().mVendor;
  if (stealthVendor.IsEmpty()) {
    return false;
  }
  aRet = Some(nsCString{stealthVendor});
  return true;
}

Maybe<webgl::ShaderPrecisionFormat> StealthWebGLShaderPrecision(
    const GLenum aShaderType, const GLenum aPrecisionType) {
  nsAutoCString pref;
  {
    auto lk = mozilla::StaticPrefs::zoom_stealth_webgl_shader_precisions();
    pref = *lk;
  }
  if (pref.IsEmpty()) {
    return Nothing();
  }
  // The entry "SHADERTYPE*PRECISIONTYPE|rmin:rmax:p".
  nsAutoCString val;
  int rmin = 0, rmax = 0, prec = 0;
  if (gfx::StealthFindParamEntry(
          pref,
          nsPrintfCString("%u*%u", unsigned(aShaderType),
                          unsigned(aPrecisionType)),
          val) &&
      sscanf(val.get(), "%d:%d:%d", &rmin, &rmax, &prec) == 3) {
    webgl::ShaderPrecisionFormat fake;
    fake.rangeMin = static_cast<uint8_t>(rmin & 0xFF);
    fake.rangeMax = static_cast<uint8_t>(rmax & 0xFF);
    fake.precision = static_cast<uint8_t>(prec & 0xFF);
    return Some(fake);
  }
  return Nothing();
}

bool StealthWebGLShaderPrecisionFormat(
    const GLenum aShaderType, const GLenum aPrecisionType,
    already_AddRefed<WebGLShaderPrecisionFormatJS>* const aOut) {
  const auto fake = StealthWebGLShaderPrecision(aShaderType, aPrecisionType);
  if (!fake) {
    return false;
  }
  // Born with its reference (a RefCounted starts at 0): wrapped without one,
  // the binding's first release frees it under the JS reflector.
  *aOut = MakeAndAddRef<WebGLShaderPrecisionFormatJS>(*fake);
  return true;
}

Maybe<bool> StealthWebGLExtensionVerdict(const bool aIsWebGL2,
                                         const WebGLExtensionID aExt) {
  auto whitelist = GetStealthExtensionWhitelist(aIsWebGL2);
  if (whitelist.empty()) {
    return Nothing();
  }
  const auto& extName = GetExtensionName(aExt);
  for (const auto& allowed : whitelist) {
    if (allowed.Equals(extName)) return Some(true);
  }
  return Some(false);
}

bool StealthDeclaredExtension(const bool aIsWebGL2, const WebGLExtensionID aExt,
                              const bool aServed) {
  const auto verdict = StealthWebGLExtensionVerdict(aIsWebGL2, aExt);
  return verdict ? *verdict : aServed;
}

void StealthDeclareLimits(const WebGLContext& aWebGL, webgl::Limits* aLimits) {
  StealthDeclareExtensions(aWebGL.IsWebGL2(), aLimits->supportedExtensions);
  const auto narrow = [&](const webgl::StealthLimit aLimit, uint32_t& aValue) {
    aValue = StealthEnforcedLimit(aWebGL.mStealthDeclared, aLimit, aValue);
  };
  narrow(webgl::StealthLimit::MaxTex2dSize, aLimits->maxTex2dSize);
  narrow(webgl::StealthLimit::MaxTexCubeSize, aLimits->maxTexCubeSize);
  narrow(webgl::StealthLimit::MaxTex3dSize, aLimits->maxTex3dSize);
  narrow(webgl::StealthLimit::MaxTexArrayLayers, aLimits->maxTexArrayLayers);
  narrow(webgl::StealthLimit::MaxCombinedTextureImageUnits,
         aLimits->maxTexUnits);
  narrow(webgl::StealthLimit::MaxVertexAttribs, aLimits->maxVertexAttribs);
  narrow(webgl::StealthLimit::MaxDrawBuffers, aLimits->maxColorDrawBuffers);
  narrow(webgl::StealthLimit::MaxUniformBufferBindings,
         aLimits->maxUniformBufferBindings);
  narrow(webgl::StealthLimit::UniformBufferOffsetAlignment,
         aLimits->uniformBufferOffsetAlignment);
}

bool StealthWebGLExtensionServed(const WebGLContext* const aCtx,
                                 const WebGLExtensionID aExt) {
  return StealthWebGLExtensionVerdict(aCtx->IsWebGL2(), aExt) == Some(true);
}

bool StealthWebGLExtensionUnserved(const WebGLContext* const aCtx,
                                   const WebGLExtensionID aExt) {
  return !aCtx->IsExtensionSupported(aExt);
}

bool StealthWebGLDrawBuffersIndexedMissing(const WebGLContext* const aCtx) {
  return !aCtx->IsExtensionEnabled(WebGLExtensionID::OES_draw_buffers_indexed);
}

bool StealthWebGLPolygonOffsetClampMissing(const WebGLContext* const aCtx) {
  return !aCtx->IsExtensionEnabled(WebGLExtensionID::EXT_polygon_offset_clamp);
}

bool StealthWebGLProvokingVertexMissing(const WebGLContext* const aCtx) {
  return !aCtx->IsExtensionEnabled(WebGLExtensionID::WEBGL_provoking_vertex);
}

bool StealthWebGLClipControlMissing(const WebGLContext* const aCtx) {
  return !aCtx->IsExtensionEnabled(WebGLExtensionID::EXT_clip_control);
}

void StealthGetUIntegerv(const gl::GLContext* /* aGL, never asked */,
                         const GLenum aPname, GLuint* const aOut) {
  // The initial value of the four stencil masks is all ones (GL ES 3.0 spec,
  // section 4.1.4 and the state tables): a constant of the spec, the same on
  // every machine. The host GL is never asked, so a driver that trims the
  // masks to its stencil bits (Mesa: 255) cannot show through.
  switch (aPname) {
    case LOCAL_GL_STENCIL_VALUE_MASK:
    case LOCAL_GL_STENCIL_BACK_VALUE_MASK:
    case LOCAL_GL_STENCIL_WRITEMASK:
    case LOCAL_GL_STENCIL_BACK_WRITEMASK:
      *aOut = UINT32_MAX;
      return;
    default:
      MOZ_CRASH("StealthGetUIntegerv answers only the four stencil masks");
  }
}

// -
// The limits a context enforces.

namespace {

using webgl::StealthLimit;

static_assert(
    std::is_same_v<decltype(webgl::InitContextDesc::stealthDeclared),
                   webgl::StealthDeclaredLimits>);

// The pname each limit is declared under in int_params.
constexpr std::array<GLenum, size_t(StealthLimit::Count)> kStealthLimitPnames{
    LOCAL_GL_MAX_TEXTURE_SIZE,
    LOCAL_GL_MAX_CUBE_MAP_TEXTURE_SIZE,
    LOCAL_GL_MAX_RENDERBUFFER_SIZE,
    LOCAL_GL_MAX_3D_TEXTURE_SIZE,
    LOCAL_GL_MAX_ARRAY_TEXTURE_LAYERS,
    LOCAL_GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS,
    LOCAL_GL_MAX_TEXTURE_IMAGE_UNITS,
    LOCAL_GL_MAX_VERTEX_TEXTURE_IMAGE_UNITS,
    LOCAL_GL_MAX_VERTEX_ATTRIBS,
    LOCAL_GL_MAX_VERTEX_UNIFORM_VECTORS,
    LOCAL_GL_MAX_FRAGMENT_UNIFORM_VECTORS,
    LOCAL_GL_MAX_VERTEX_OUTPUT_COMPONENTS,
    LOCAL_GL_MAX_FRAGMENT_INPUT_COMPONENTS,
    LOCAL_GL_MAX_DRAW_BUFFERS,
    LOCAL_GL_MAX_UNIFORM_BUFFER_BINDINGS,
    LOCAL_GL_UNIFORM_BUFFER_OFFSET_ALIGNMENT,
    LOCAL_GL_MAX_VERTEX_UNIFORM_BLOCKS,
    LOCAL_GL_MAX_FRAGMENT_UNIFORM_BLOCKS,
    LOCAL_GL_MIN_PROGRAM_TEXEL_OFFSET,
    LOCAL_GL_MAX_PROGRAM_TEXEL_OFFSET,
    LOCAL_GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS,
    LOCAL_GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS,
};

size_t CountSamplersOf(const sh::ShaderVariable& aVariable,
                       const StealthSamplerType aSamplerType) {
  size_t elements = 1;
  for (const auto size : aVariable.arraySizes) {
    elements *= size;
  }
  if (!aVariable.isStruct()) {
    return aSamplerType(aVariable.type) ? elements : 0;
  }
  size_t fields = 0;
  for (const auto& field : aVariable.fields) {
    fields += CountSamplersOf(field, aSamplerType);
  }
  return fields * elements;
}

// As ANGLE's linker counts them: the active samplers, those in structs and
// arrays included.
size_t CountActiveSamplers(const std::vector<sh::ShaderVariable>& aUniforms,
                           const StealthSamplerType aSamplerType) {
  size_t count = 0;
  for (const auto& uniform : aUniforms) {
    if (uniform.active) {
      count += CountSamplersOf(uniform, aSamplerType);
    }
  }
  return count;
}

}  // namespace

webgl::StealthDeclaredLimits StealthParseDeclaredLimits(
    const nsACString& aIntParams) {
  webgl::StealthDeclaredLimits declared{};
  for (size_t i = 0; i < declared.size(); i++) {
    nsAutoCString body;
    if (!LookupStealthParamEntry(aIntParams, kStealthLimitPnames[i], body)) {
      continue;
    }
    long long value = 0;
    nsAutoCString copy(body);
    if (sscanf(copy.get(), "%lld", &value) == 1) {
      // The minimum texel offset is negative: its 32 bits are stored.
      declared[i] = static_cast<uint32_t>(static_cast<int64_t>(value));
    }
  }
  return declared;
}

webgl::StealthDeclaredLimits StealthReadDeclaredLimits() {
  return StealthParseDeclaredLimits(
      gfx::StealthReadWebGLPersona().mIntParams);
}

webgl::InitContextDesc StealthWithDeclaredLimits(
    webgl::InitContextDesc aDesc) {
  aDesc.stealthDeclared = StealthReadDeclaredLimits();
  return aDesc;
}

void StealthAdoptDeclaredLimits(webgl::StealthDeclaredLimits& aContext,
                                const webgl::InitContextDesc& aDesc) {
  aContext = aDesc.stealthDeclared;
}

uint32_t StealthEnforcedLimit(const webgl::StealthDeclaredLimits& aDeclared,
                              const webgl::StealthLimit aLimit,
                              const uint32_t aHost) {
  const uint32_t declared = aDeclared[size_t(aLimit)];
  if (!declared) {
    return aHost;
  }
  if (aLimit == StealthLimit::MinProgramTexelOffset) {
    return static_cast<uint32_t>(std::max(static_cast<int32_t>(declared),
                                          static_cast<int32_t>(aHost)));
  }
  if (aLimit == StealthLimit::UniformBufferOffsetAlignment) {
    return std::max(declared, aHost);
  }
  return std::min(declared, aHost);
}

void StealthNarrowLimit(webgl::StealthDeclaredLimits& aDeclared,
                        const webgl::StealthLimit aLimit, uint32_t& aValue) {
  const uint32_t host = aValue;
  aValue = StealthEnforcedLimit(aDeclared, aLimit, host);
  if (aValue == host) {
    aDeclared[size_t(aLimit)] = 0;
  }
}

void StealthDeclareContextLimits(WebGLContext& aWebGL) {
  auto& declared = aWebGL.mStealthDeclared;
  const auto narrow = [&](const StealthLimit aLimit, uint32_t& aValue) {
    StealthNarrowLimit(declared, aLimit, aValue);
  };
  narrow(StealthLimit::MaxRenderbufferSize, aWebGL.mGLMaxRenderbufferSize);
  narrow(StealthLimit::MaxFragmentTextureImageUnits,
         aWebGL.mGLMaxFragmentTextureImageUnits);
  narrow(StealthLimit::MaxVertexTextureImageUnits,
         aWebGL.mGLMaxVertexTextureImageUnits);
  narrow(StealthLimit::MaxVertexUniformVectors,
         aWebGL.mGLMaxVertexUniformVectors);
  narrow(StealthLimit::MaxFragmentUniformVectors,
         aWebGL.mGLMaxFragmentUniformVectors);
  // Declared in components, kept in vectors of four.
  const auto narrowVectors = [&](const StealthLimit aLimit, uint32_t& aValue) {
    const uint32_t components = declared[size_t(aLimit)];
    if (components) {
      aValue = std::min(aValue, components / 4);
    }
  };
  narrowVectors(StealthLimit::MaxVertexOutputComponents,
                aWebGL.mGLMaxVertexOutputVectors);
  narrowVectors(StealthLimit::MaxFragmentInputComponents,
                aWebGL.mGLMaxFragmentInputVectors);
  if (aWebGL.IsWebGL2()) {
    narrow(StealthLimit::MinProgramTexelOffset,
           aWebGL.mGLMinProgramTexelOffset);
    narrow(StealthLimit::MaxProgramTexelOffset,
           aWebGL.mGLMaxProgramTexelOffset);
    narrow(StealthLimit::MaxVertexUniformBlocks,
           aWebGL.mGLMaxVertexUniformBlocks);
    narrow(StealthLimit::MaxFragmentUniformBlocks,
           aWebGL.mGLMaxFragmentUniformBlocks);
    // The two transform feedback numbers are asked of the driver at each link
    // (StealthDeclareTfComponents): here only their entries are settled.
    const std::array<std::pair<GLenum, StealthLimit>, 2> tfLimits{
        {{LOCAL_GL_MAX_TRANSFORM_FEEDBACK_INTERLEAVED_COMPONENTS,
          StealthLimit::MaxTransformFeedbackInterleavedComponents},
         {LOCAL_GL_MAX_TRANSFORM_FEEDBACK_SEPARATE_COMPONENTS,
          StealthLimit::MaxTransformFeedbackSeparateComponents}}};
    for (const auto& [pname, limit] : tfLimits) {
      if (declared[size_t(limit)]) {
        GLuint host = 0;
        aWebGL.gl->GetUIntegerv(pname, &host);
        narrow(limit, host);
      }
    }
  }
}

void StealthDeclareTfComponents(const WebGLContext& aWebGL,
                                const GLenum aBufferMode, GLuint& aComponents) {
  const auto limit =
      aBufferMode == LOCAL_GL_INTERLEAVED_ATTRIBS
          ? StealthLimit::MaxTransformFeedbackInterleavedComponents
          : StealthLimit::MaxTransformFeedbackSeparateComponents;
  aComponents =
      StealthEnforcedLimit(aWebGL.mStealthDeclared, limit, aComponents);
}

bool StealthSamplerUnitsExceeded(const webgl::StealthDeclaredLimits& aDeclared,
                                 const size_t aVertSamplers,
                                 const size_t aFragSamplers,
                                 std::string& aLog) {
  // In ANGLE's order, the vertex shader first. The text is libANGLE's
  // LogUniformsExceedLimit, with the newline its InfoLog adds.
  const std::array<std::tuple<size_t, StealthLimit, const char*, const char*>,
                   2>
      stages{{{aVertSamplers, StealthLimit::MaxVertexTextureImageUnits,
               "VERTEX", "MAX_VERTEX_TEXTURE_IMAGE_UNITS"},
              {aFragSamplers, StealthLimit::MaxFragmentTextureImageUnits,
               "FRAGMENT", "MAX_TEXTURE_IMAGE_UNITS"}}};
  for (const auto& [samplers, limit, stage, name] : stages) {
    const uint32_t units = aDeclared[size_t(limit)];
    if (units && samplers > units) {
      aLog = nsPrintfCString(
                 "%s shader texture image units count exceeds %s(%u)\n", stage,
                 name, units)
                 .get();
      return true;
    }
  }
  return false;
}

bool StealthWebGLSamplerLimitExceeded(const WebGLContext& aWebGL,
                                      const WebGLShader& aVert,
                                      const WebGLShader& aFrag,
                                      std::string& aLog,
                                      const StealthSamplerType aSamplerType) {
  return StealthSamplerUnitsExceeded(
      aWebGL.mStealthDeclared,
      CountActiveSamplers(aVert.CompileResults()->mUniforms, aSamplerType),
      CountActiveSamplers(aFrag.CompileResults()->mUniforms, aSamplerType),
      aLog);
}

}  // namespace mozilla
