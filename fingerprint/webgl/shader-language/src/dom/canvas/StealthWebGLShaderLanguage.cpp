/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// fingerprint/webgl/shader-language: the rendering of a shader meant for the
// PAGE (getTranslatedShaderSource), in the language declared by
// `zoom.stealth.webgl.shader_output_language`. Hook in
// WebGLShader::CompileShader (WebGLShader.cpp); reader in
// WebGLContext::GetCompileResult (WebGLContext.cpp, StealthPageObjectCode).
// Also the reader of the declaration itself (StealthDeclaredShaderOutput) and
// the choice of the language to compile with (StealthShaderOutputLanguage),
// called from WebGLContext::CreateShaderValidator (WebGLShaderValidator.cpp),
// which takes the one bit it needs from WebGLContext::mStealthPerPage.

#include <string>

#include "GLContext.h"
#include "GLSLANG/StealthInterpolatorNoiseScope.h"
#include "StealthWebGLShaderLanguage.h"
#include "WebGLContext.h"
#include "WebGLShader.h"
#include "WebGLShaderValidator.h"
#include "mozilla/Assertions.h"
#include "mozilla/Maybe.h"
#include "mozilla/StaticPrefs_zoom.h"
#include "nsDebug.h"
#include "nsString.h"

namespace mozilla {

namespace webgl {

// The ONLY place that reads the declared language, and the only one that knows
// how to translate the name into an ANGLE constant. If this knowledge lived in
// two places, the two could answer differently and nobody would notice: it is
// the same shape as the mouse-geometry defect, where the same arithmetic was
// copied in three places.
//
// `Nothing()` means "no declaration", and then the language stays the one the
// GL context imposes. A declared name we do not know is also `Nothing()` AND a
// warning: inventing a default would be the fallback that the rules forbid, and
// crashing here would switch WebGL off for a user because of a typo in a pref.
Maybe<ShShaderOutput> StealthDeclaredShaderOutput() {
  auto lock = StaticPrefs::zoom_stealth_webgl_shader_output_language();
  const nsCString declared(*lock);
  if (declared.IsEmpty()) {
    return Nothing();
  }
  if (declared.EqualsLiteral("essl")) {
    return Some(SH_ESSL_OUTPUT);
  }
  NS_WARNING(
      "zoom.stealth.webgl.shader_output_language declares a language that this "
      "build does not know; the translation stays the one of the GL context");
  return Nothing();
}

}  // namespace webgl

ShShaderOutput StealthShaderOutputLanguage(gl::GLContext* gl,
                                           bool aForPage) {
  // Always read, even for the driver: the warning for an unknown name fires at
  // every construction of the validator.
  const auto declared = webgl::StealthDeclaredShaderOutput();
  if (aForPage && declared) {
    return *declared;
  }
  return ShaderOutputForDriver(gl);
}

// What the PAGE reads (WebGLContext::GetCompileResult): its own translation of
// the source, made the first time the page asks for it. The driver has already
// received `mObjectCode` in `WebGLShader::CompileShader` and it is not touched.
//
// It is not a second source of truth for the same thing: they are two different
// consumers of the same validated tree, the driver and the page. What is
// declared is the LANGUAGE, which has a finite domain with a single element;
// the string stays computed by the translator, because its domain is infinite
// and a table would be forbidden. The page's translation also leaves out the
// noise of the interpolators, which is not part of the shader the page wrote.
//
// Empty means "the driver's translation is the page's": on Windows with the
// noise off, where the context goes through ANGLE and is already in the
// declared language.
const std::string& WebGLShader::ObjectCodeForPage() const {
  if (mStealthPageSource.empty() || !mContext || !mContext->gl) {
    return mObjectCodeForPage;
  }
  const std::string source = std::move(mStealthPageSource);
  mStealthPageSource.clear();

  // The bit "this is the translation for the page" travels in a field of the
  // context (WebGLContext::mStealthPerPage), true only around this synchronous
  // call: every other validator (the driver's, in CompileShader) is built as
  // before. The noise of the interpolators is on only in CompileShader, so this
  // translation leaves it out.
  struct PerPageScope {
    bool& mFlag;
    explicit PerPageScope(bool& aFlag) : mFlag(aFlag) { mFlag = true; }
    ~PerPageScope() { mFlag = false; }
  };
  PerPageScope scope(mContext->mStealthPerPage);

  const auto forPage = mContext->CreateShaderValidator(mType);
  if (!forPage) {
    return mObjectCodeForPage;
  }
  const auto translation = forPage->ValidateAndTranslate(source.c_str());
  // If the second translation fails, the driver's is kept: an answer in the
  // wrong language is a realness defect, an empty answer is a broken page.
  if (translation && translation->mValid) {
    mObjectCodeForPage = translation->mObjectCode;
  } else {
    NS_WARNING(
        "the rendering for the page did not validate; "
        "getTranslatedShaderSource will return the driver's one");
  }
  return mObjectCodeForPage;
}

// What `WebGLContext::GetCompileResult` puts in `translatedSource`: the
// rendering for the PAGE when the shader has one (non-empty), otherwise the
// translation the validator made for the driver. It is the choice the hook used
// to make inline; Mozilla's expression (`info->mObjectCode`) arrives as the
// second argument, evaluated once.
const std::string& StealthPageObjectCode(const WebGLShader& aShader,
                                         const std::string& aDriverObjectCode) {
  const auto& forPage = aShader.ObjectCodeForPage();
  return forPage.empty() ? aDriverObjectCode : forPage;
}

// Called by WebGLShader::CompileShader once the validation for the driver is
// final (mCompileResults), before Mozilla's `if (!success) return;`: sets
// what `ObjectCodeForPage` translates when asked. It is cleared first, so a
// compilation with nothing to declare, or one that failed, leaves no string of
// a previous compilation.
//
// A member of WebGLShader and not a free function because
// `WebGLContext::CreateShaderValidator` is protected and WebGLContext declares
// only `WebGLShader` as a friend (WebGLContext.h `friend class WebGLShader`).
void WebGLShader::StealthSetObjectCodeForPage() {
  mObjectCodeForPage.clear();
  mStealthPageSource.clear();
  if (!mCompileResults->mValid) {
    return;
  }

  // The driver's translation is the page's too, unless it was made in a language
  // other than the declared one or carries the noise of the interpolators. Then
  // the source is kept, as the page may replace it before asking.
  const auto declared = webgl::StealthDeclaredShaderOutput();
  if ((declared && *declared != ShaderOutputForDriver(mContext->gl)) ||
      StealthInterpolatorNoiseApplied()) {
    mStealthPageSource = mSource;
  }
}

}  // namespace mozilla
