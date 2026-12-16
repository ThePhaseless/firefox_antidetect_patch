/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// What the Linux font list takes from the declaration and from no host file
// (Linux only):
//  - the subpixel order and the antialias of the text come from the declared
//    pixel geometry, not from GDK or Xft;
//  - font-family: system-ui is the declared ui.font.menu family, and
//    -moz-default is the declared row of the generics table, not what
//    fontconfig suggests;
//  - the descriptor a screenshot sends for a bundle font makes that very file,
//    with no fontconfig lookup.
// Each case runs on the empty fontconfig configuration with no application
// fonts, which is what the product has (gfx.bundled-fonts.activate is 0 there).
// The host's configuration would add rules and fonts of its own, and its answer
// is what each case must not show.

#include "gtest/gtest.h"

#include <fontconfig/fontconfig.h>

#include "SharedFontList-impl.h"
#include "StealthBundleFontList.h"
#include "StealthFcFontList.h"
#include "TestStealthBundledConsolas.h"
#include "gfxFcPlatformFontList.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"
#include "mozilla/LookAndFeel.h"
#include "mozilla/Preferences.h"
#include "mozilla/UniquePtr.h"
#include "mozilla/gfx/2D.h"
#include "mozilla/gfx/StealthBundleFontFile.h"
#include "mozilla/gfx/UnscaledFontFreeType.h"
#include "nsGkAtoms.h"
#include "nsPrintfCString.h"
#include "nsString.h"
#include "nsTArray.h"

using mozilla::Preferences;
using mozilla::gfx::Factory;
using mozilla::gfx::SubpixelOrder;

namespace {

const char kPixelStructure[] =
    "gfx.font_rendering.cleartype_params.pixel_structure";
const char kAntialias[] = "zoom.stealth.text.freetype_antialias";
const char kGenerics[] = "zoom.stealth.fonts.generics";
const char kMenuFont[] = "ui.font.menu";

// The fontconfig application fonts, gone for the length of a case and back
// after it, so a case sees the configuration the product runs on: nothing in
// it that the declaration did not put there.
// Made after the platform exists: asking fontconfig for its current
// configuration before that would load the host's.
class ScopedNoApplicationFonts {
 public:
  // aDirectory is the bundle's, put back if the application fonts were there.
  explicit ScopedNoApplicationFonts(const nsCString& aDirectory)
      : mDirectory(aDirectory) {
    FcFontSet* app = FcConfigGetFonts(nullptr, FcSetApplication);
    mHadFonts = app && app->nfont > 0;
    FcConfigAppFontClear(nullptr);
  }
  ~ScopedNoApplicationFonts() {
    if (mHadFonts && !mDirectory.IsEmpty()) {
      FcConfigAppFontAddDir(nullptr, (const FcChar8*)mDirectory.get());
    }
  }

 private:
  bool mHadFonts = false;
  nsCString mDirectory;
};

struct BundleFace {
  nsCString mFile;  // the name in the manifest
  nsCString mPath;  // <GRE>/fonts/<name>
  uint32_t mIndex = 0;
};

nsTArray<BundleFace> BundleFaces() {
  nsTArray<BundleFace> out;
  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  for (const auto& family : bundle->Families()) {
    nsTArray<mozilla::fontlist::Face::InitData> faces;
    bundle->GetFaces(family.mName, faces);
    for (const auto& face : faces) {
      BundleFace f;
      f.mFile = face.mDescriptor;
      f.mIndex = face.mIndex;
      if (StealthBundleFontList::GetFacePath(f.mFile, f.mPath)) {
        out.AppendElement(std::move(f));
      }
    }
  }
  return out;
}

nsCString DirectoryOf(const nsCString& aPath) {
  int32_t slash = aPath.RFindChar('/');
  return slash > 0 ? nsCString(Substring(aPath, 0, slash)) : nsCString();
}

int PatternInt(FcPattern* aPattern, const char* aObject) {
  int value = -1000;
  FcPatternGetInteger(aPattern, aObject, 0, &value);
  return value;
}

int PatternBool(FcPattern* aPattern, const char* aObject) {
  FcBool value = FcFalse;
  if (FcPatternGetBool(aPattern, aObject, 0, &value) != FcResultMatch) {
    return -1000;
  }
  return value ? 1 : 0;
}

// The pattern a font instance of the bundled Consolas is rendered from, with
// the font that holds it.
struct RenderedFont {
  RefPtr<gfxFont> mFont;
  FcPattern* mPattern = nullptr;
};

}  // namespace

// ---------------------------------------------------------------------------
// The system font options come from the declared pixel geometry.

class StealthFcDeclaredOptions : public ::testing::Test {
 protected:
  void SetUp() override {
    gfxPlatform::GetPlatform();
    mList = gfxFcPlatformFontList::PlatformFontList();
    ASSERT_TRUE(mList);
    nsCString tried;
    mData = StealthLoadBundledConsolas(tried);
    ASSERT_TRUE(mData) << "the bundled consola7_00.ttf could not be read; "
                          "looked at:"
                       << tried.get();
    Preferences::SetInt(kAntialias, 1);
  }

  void TearDown() override {
    Preferences::ClearUser(kPixelStructure);
    Preferences::ClearUser(kAntialias);
    if (mList) {
      StealthUpdateSystemFontOptions(mList);
    }
  }

  // Declares the pixel geometry and runs the update the font list runs at its
  // startup; whether the options changed.
  bool Declare(int32_t aGeometry) {
    Preferences::SetInt(kPixelStructure, aGeometry);
    return StealthUpdateSystemFontOptions(mList);
  }

  // A fresh font of the bundled Consolas, made under the options now in force.
  RenderedFont Render() {
    RenderedFont out;
    RefPtr<gfxFontEntry> entry = StealthMakeConsolasEntry(mData);
    EXPECT_TRUE(entry);
    if (!entry) {
      return out;
    }
    gfxFontStyle style;
    style.size = 16.0;
    out.mFont = entry->FindOrMakeFont(&style);
    EXPECT_TRUE(out.mFont);
    if (!out.mFont || out.mFont->GetType() != gfxFont::FONT_TYPE_FONTCONFIG) {
      ADD_FAILURE() << "not a fontconfig font";
      out.mFont = nullptr;
      return out;
    }
    out.mPattern =
        static_cast<gfxFontconfigFont*>(out.mFont.get())->GetPattern();
    return out;
  }

  gfxFcPlatformFontList* mList = nullptr;
  RefPtr<FontData> mData;
};

TEST_F(StealthFcDeclaredOptions, SubpixelOrderFollowsTheDeclaredGeometry)
{
  Declare(1);
  RenderedFont rgb = Render();
  ASSERT_TRUE(rgb.mPattern);
  const int rgbaWhenRgb = PatternInt(rgb.mPattern, FC_RGBA);
  EXPECT_EQ(FC_RGBA_RGB, rgbaWhenRgb);
  EXPECT_EQ(SubpixelOrder::RGB, Factory::GetSubpixelOrder());
  // On the empty configuration no rule gives the pattern anything: embedded
  // bitmaps are on and the autohinter is off, as FcDefaultSubstitute says.
  EXPECT_EQ(1, PatternBool(rgb.mPattern, FC_EMBEDDED_BITMAP));
  EXPECT_EQ(0, PatternBool(rgb.mPattern, FC_AUTOHINT));

  EXPECT_TRUE(Declare(2));
  RenderedFont bgr = Render();
  ASSERT_TRUE(bgr.mPattern);
  const int rgbaWhenBgr = PatternInt(bgr.mPattern, FC_RGBA);
  EXPECT_EQ(FC_RGBA_BGR, rgbaWhenBgr);
  EXPECT_EQ(SubpixelOrder::BGR, Factory::GetSubpixelOrder());
  EXPECT_EQ(1, PatternBool(bgr.mPattern, FC_EMBEDDED_BITMAP));
  EXPECT_EQ(0, PatternBool(bgr.mPattern, FC_AUTOHINT));

  // Negative control: the two declarations give different results.
  EXPECT_NE(rgbaWhenRgb, rgbaWhenBgr);
}

TEST_F(StealthFcDeclaredOptions, FlatGeometryIsGrayAntialiasing)
{
  Declare(0);
  RenderedFont flat = Render();
  ASSERT_TRUE(flat.mPattern);
  EXPECT_EQ(FC_RGBA_NONE, PatternInt(flat.mPattern, FC_RGBA));
  EXPECT_EQ(1, PatternBool(flat.mPattern, FC_ANTIALIAS));
  EXPECT_EQ(SubpixelOrder::UNKNOWN, Factory::GetSubpixelOrder());
  EXPECT_EQ(1, PatternBool(flat.mPattern, FC_EMBEDDED_BITMAP));
  EXPECT_EQ(0, PatternBool(flat.mPattern, FC_AUTOHINT));
}

TEST_F(StealthFcDeclaredOptions, DeclaredNoAntialiasMeansNoSubpixelRendering)
{
  Preferences::SetInt(kAntialias, 0);
  Declare(1);
  RenderedFont off = Render();
  ASSERT_TRUE(off.mPattern);
  EXPECT_EQ(0, PatternBool(off.mPattern, FC_ANTIALIAS));
  EXPECT_EQ(FC_RGBA_NONE, PatternInt(off.mPattern, FC_RGBA));
  // The panel is still the declared one.
  EXPECT_EQ(SubpixelOrder::RGB, Factory::GetSubpixelOrder());

  // Negative control: with antialias declared on, the same geometry is RGB.
  Preferences::SetInt(kAntialias, 1);
  Declare(1);
  RenderedFont on = Render();
  ASSERT_TRUE(on.mPattern);
  EXPECT_EQ(1, PatternBool(on.mPattern, FC_ANTIALIAS));
  EXPECT_EQ(FC_RGBA_RGB, PatternInt(on.mPattern, FC_RGBA));
}

TEST_F(StealthFcDeclaredOptions, ReportsWhetherTheOptionsChanged)
{
  Declare(1);
  EXPECT_FALSE(Declare(1));
  EXPECT_TRUE(Declare(2));
  EXPECT_FALSE(Declare(2));
  EXPECT_TRUE(Declare(0));
}

// The same through the path the product takes: Mozilla's own
// UpdateSystemFontOptions, which the font list runs when it is built. Without
// the hook it asks GDK and Xft, and the declaration changes nothing.
TEST_F(StealthFcDeclaredOptions, TheFontListBuildReadsTheDeclaration)
{
  Preferences::SetInt(kPixelStructure, 2);
  mList->UpdateFontList();
  RenderedFont bgr = Render();
  ASSERT_TRUE(bgr.mPattern);
  EXPECT_EQ(FC_RGBA_BGR, PatternInt(bgr.mPattern, FC_RGBA));
  EXPECT_EQ(SubpixelOrder::BGR, Factory::GetSubpixelOrder());

  Preferences::SetInt(kPixelStructure, 1);
  mList->UpdateFontList();
  RenderedFont rgb = Render();
  ASSERT_TRUE(rgb.mPattern);
  EXPECT_EQ(FC_RGBA_RGB, PatternInt(rgb.mPattern, FC_RGBA));
  EXPECT_EQ(SubpixelOrder::RGB, Factory::GetSubpixelOrder());
}

// ---------------------------------------------------------------------------
// system-ui and -moz-default come from the declaration.

class StealthFcDeclaredFamilies : public ::testing::Test {
 protected:
  void SetUp() override {
    gfxPlatform::GetPlatform();
    mList = gfxFcPlatformFontList::PlatformFontList();
    ASSERT_TRUE(mList);
    ASSERT_TRUE(mList->SharedFontList());
    nsTArray<BundleFace> faces = BundleFaces();
    ASSERT_FALSE(faces.IsEmpty());
    mNoApplicationFonts = mozilla::MakeUnique<ScopedNoApplicationFonts>(
        DirectoryOf(faces[0].mPath));

    // Two different families of the bundle: the answer can only be one of
    // them if the declaration said so.
    StealthBundleFontList* bundle = StealthBundleFontList::Get();
    const auto& families = bundle->Families();
    ASSERT_GE(families.Length(), 3u);
    mA = families[families.Length() - 1].mName;
    mB = families[families.Length() - 2].mName;
    ASSERT_FALSE(mA.Equals(mB));
  }

  void TearDown() override {
    Preferences::ClearUser(kGenerics);
    Preferences::ClearUser(kMenuFont);
    mozilla::LookAndFeel::Refresh();
    if (mList) {
      mList->ClearLangGroupPrefFonts();
    }
  }

  nsCString FamilyName(const FontFamily& aFamily) {
    if (!aFamily.mShared) {
      return nsCString("<not a shared family>"_ns);
    }
    return nsCString(aFamily.mShared->DisplayName().AsString(
        mList->SharedFontList()));
  }

  // What font-family: system-ui resolves to, once the declared menu font is
  // aMenu.
  nsTArray<nsCString> SystemUi(const nsCString& aMenu) {
    Preferences::SetCString(kMenuFont, aMenu);
    mozilla::LookAndFeel::Refresh();
    nsAutoString name;
    gfxFontStyle style;
    EXPECT_TRUE(mozilla::LookAndFeel::GetFont(mozilla::StyleSystemFont::Menu,
                                              name, style));
    EXPECT_TRUE(NS_ConvertUTF16toUTF8(name).Equals(aMenu));
    mList->ClearLangGroupPrefFonts();
    AutoTArray<FamilyAndGeneric, 4> families;
    mList->AddGenericFonts(nullptr, mozilla::StyleGenericFontFamily::SystemUi,
                           nsGkAtoms::x_western, families);
    nsTArray<nsCString> names;
    for (const auto& f : families) {
      names.AppendElement(FamilyName(f.mFamily));
    }
    return names;
  }

  mozilla::UniquePtr<ScopedNoApplicationFonts> mNoApplicationFonts;
  gfxFcPlatformFontList* mList = nullptr;
  nsCString mA;
  nsCString mB;
};

TEST_F(StealthFcDeclaredFamilies, SystemUiIsTheDeclaredMenuFontAndNothingElse)
{
  nsTArray<nsCString> a = SystemUi(mA);
  ASSERT_EQ(1u, a.Length()) << "system-ui resolved to more than the menu font";
  EXPECT_TRUE(a[0].Equals(mA)) << a[0].get() << " for " << mA.get();

  nsTArray<nsCString> b = SystemUi(mB);
  ASSERT_EQ(1u, b.Length());
  // Negative control: the other declaration gives the other family.
  EXPECT_TRUE(b[0].Equals(mB)) << b[0].get() << " for " << mB.get();
  EXPECT_FALSE(a[0].Equals(b[0]));
}

TEST_F(StealthFcDeclaredFamilies, MozDefaultIsTheDeclaredRow)
{
  gfxFontStyle fontStyle;

  Preferences::SetCString(kGenerics,
                          nsPrintfCString("-moz-default||%s", mA.get()));
  FontFamily a = mList->GetDefaultFont(nullptr, &fontStyle);
  EXPECT_TRUE(FamilyName(a).Equals(mA)) << FamilyName(a).get();

  Preferences::SetCString(kGenerics,
                          nsPrintfCString("-moz-default||%s", mB.get()));
  FontFamily b = mList->GetDefaultFont(nullptr, &fontStyle);
  // Negative control: the other declaration gives the other family.
  EXPECT_TRUE(FamilyName(b).Equals(mB)) << FamilyName(b).get();
  EXPECT_FALSE(FamilyName(a).Equals(FamilyName(b)));

  // An exact langgroup row wins over the default row, whatever their order.
  Preferences::SetCString(
      kGenerics,
      nsPrintfCString("-moz-default||%s\n-moz-default|x-western|%s", mA.get(),
                      mB.get()));
  FontFamily western = mList->GetDefaultFont(nullptr, &fontStyle);
  EXPECT_TRUE(FamilyName(western).Equals(mB)) << FamilyName(western).get();
}

TEST_F(StealthFcDeclaredFamilies, MozDefaultWithNoRowIsMozillasLastResort)
{
  gfxFontStyle fontStyle;
  Preferences::SetCString(kGenerics, "serif||Declared"_ns);
  FontFamily none = mList->GetDefaultFont(nullptr, &fontStyle);
  // Not a host font: the first family of the list.
  const nsCString first =
      FamilyName(FontFamily(mList->SharedFontList()->Families()));
  EXPECT_TRUE(FamilyName(none).Equals(first)) << FamilyName(none).get();
}

// ---------------------------------------------------------------------------
// The descriptor of a screenshot.

class StealthFcDescriptor : public ::testing::Test {
 protected:
  void SetUp() override {
    gfxPlatform::GetPlatform();
    ASSERT_TRUE(gfxPlatformFontList::PlatformFontList());
    mFaces = BundleFaces();
    ASSERT_FALSE(mFaces.IsEmpty());
    mNoApplicationFonts = mozilla::MakeUnique<ScopedNoApplicationFonts>(
        DirectoryOf(mFaces[0].mPath));
  }

  static already_AddRefed<mozilla::gfx::UnscaledFont> Make(
      const nsCString& aPath, uint32_t aIndex) {
    return mozilla::gfx::Factory::CreateUnscaledFontFromFontDescriptor(
        mozilla::gfx::FontType::FONTCONFIG,
        reinterpret_cast<const uint8_t*>(aPath.get()), aPath.Length(), aIndex);
  }

  mozilla::UniquePtr<ScopedNoApplicationFonts> mNoApplicationFonts;
  nsTArray<BundleFace> mFaces;
};

TEST_F(StealthFcDescriptor, AFileOfTheManifestIsMadeFromItsOwnPathAndIndex)
{
  using mozilla::gfx::UnscaledFontFontconfig;
  size_t made = 0;
  bool sawCollectionIndex = false;
  for (const auto& f : mFaces) {
    RefPtr<mozilla::gfx::UnscaledFont> font = Make(f.mPath, f.mIndex);
    // No application fonts and no configuration: fontconfig knows no file, so
    // a font here was not found by a lookup.
    ASSERT_TRUE(font) << f.mPath.get() << " index " << f.mIndex;
    ASSERT_EQ(mozilla::gfx::FontType::FONTCONFIG, font->GetType());
    auto* fc = static_cast<UnscaledFontFontconfig*>(font.get());
    EXPECT_STREQ(f.mPath.get(), fc->GetFile().c_str());
    EXPECT_EQ(f.mIndex, fc->GetIndex());
    sawCollectionIndex = sawCollectionIndex || f.mIndex > 0;
    ++made;
  }
  EXPECT_EQ(mFaces.Length(), made);
  // The bundle has collections: an index above 0 is among the faces made.
  EXPECT_TRUE(sawCollectionIndex);
}

TEST_F(StealthFcDescriptor, APathOutsideTheManifestNeverBecomesAHostFont)
{
  const BundleFace& first = mFaces[0];
  const nsCString dir = DirectoryOf(first.mPath);

  const nsCString outside[] = {
      // A font of the host, named by path.
      nsCString("/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"_ns),
      // The bundle's directory, a file the manifest does not list.
      nsCString(dir + "/not-in-the-manifest.ttf"_ns),
      // A listed file reached by another route.
      nsCString(dir + "/../fonts/"_ns + first.mFile),
      // Not a path.
      first.mFile,
      nsCString(),
  };
  for (const auto& path : outside) {
    SCOPED_TRACE(path.get());
    EXPECT_FALSE(mozilla::gfx::StealthIsBundleFontFile(
        reinterpret_cast<const uint8_t*>(path.get()), path.Length(), 0));
    RefPtr<mozilla::gfx::UnscaledFont> font = Make(path, 0);
    EXPECT_FALSE(font);
  }

  // A listed file at an index the manifest does not list for it.
  EXPECT_FALSE(mozilla::gfx::StealthIsBundleFontFile(
      reinterpret_cast<const uint8_t*>(first.mPath.get()),
      first.mPath.Length(), 4242));
  RefPtr<mozilla::gfx::UnscaledFont> font = Make(first.mPath, 4242);
  EXPECT_FALSE(font);

  // Negative control: the same file at its own index is the bundle's.
  EXPECT_TRUE(mozilla::gfx::StealthIsBundleFontFile(
      reinterpret_cast<const uint8_t*>(first.mPath.get()),
      first.mPath.Length(), first.mIndex));
}
