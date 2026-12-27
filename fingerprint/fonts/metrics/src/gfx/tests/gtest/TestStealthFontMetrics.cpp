/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The average character width on the FreeType path with the stealth engine on
// is the one gfxDWriteFont::ComputeMetrics computes
// (StealthDWriteAveCharWidth, gfx/thebes/StealthDesignMetrics.h). FreeType
// rounds it to whole pixels and Windows does not, so a default textarea
// (monospace, Consolas, 13px) at DPR 1.5 was 146.667px wide on Linux against
// 143px on Windows.
//
// A real font: the bundled Consolas (1126 xAvgCharWidth and 'x' advance on a
// 2048 em) at 19.5 device px, which is 13px at DPR 1.5, loaded as a data font
// so every case gets a fresh entry and metrics computed under its own prefs.

#include "gtest/gtest.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <algorithm>
#include <utility>
#include <vector>

#include <fontconfig/fontconfig.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_TRUETYPE_TABLES_H

#include "FontData.h"
#include "StealthBundleFontList.h"
#include "StealthDesignFontAccess.h"
#include "StealthDesignMetrics.h"
#include "StealthHBFace.h"
#include "TestStealthBundledConsolas.h"
#include "gfxFT2FontBase.h"
#include "gfxFont.h"
#include "gfxFontEntry.h"
#include "gfxHarfBuzzShaper.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"
#include "gfxRect.h"
#include "harfbuzz/hb-ot.h"
#include "harfbuzz/hb.h"
#include "mozilla/Atomics.h"
#include "mozilla/FontPropertyTypes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RWLock.h"
#include "mozilla/RecursiveMutex.h"
#include "mozilla/ScopeExit.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/gfx/2D.h"
#include "mozilla/gfx/StealthGlyphCoverage.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsFontMetrics.h"
#include "nsIFile.h"
#include "nsIInputStream.h"
#include "nsITimer.h"
#include "nsMathUtils.h"
#include "nsNetUtil.h"
#include "nsStreamUtils.h"
#include "nsString.h"
#include "nsThreadUtils.h"

namespace {

const char* const kStealthFontMetricsPrefs[] = {
    "zoom.stealth.fpp.hw_seed",
    "zoom.stealth.text.system_quality",
    "gfx.font_rendering.cleartype_params.rendering_mode",
};

// Back to stock Firefox (nothing declared), whatever the test did.
struct RestoreStealthFontMetricsStock {
  ~RestoreStealthFontMetricsStock() {
    for (const char* name : kStealthFontMetricsPrefs) {
      mozilla::Preferences::ClearUser(name);
    }
  }
};

// The default textarea font at DPR 1.5: 13px * 1.5.
constexpr double kStealthConsolasSize = 19.5;
// 60 app units per CSS px / 1.5.
constexpr int32_t kStealthAppUnitsPerDevPixel = 40;

// gfxFont::Metrics::aveCharWidth of the font at 19.5px on aEntry: making the
// font is what runs gfxFT2FontBase::InitMetrics, on the calling thread. -1 if
// no font could be made.
gfxFloat StealthMeasureConsolasAve(gfxFontEntry* aEntry) {
  if (!aEntry) {
    return -1.0;
  }
  gfxFontStyle style;
  style.size = kStealthConsolasSize;
  RefPtr<gfxFont> font = aEntry->FindOrMakeFont(&style);
  if (!font || !font->Valid()) {
    return -1.0;
  }
  return font->GetMetrics(nsFontMetrics::eHorizontal).aveCharWidth;
}

gfxFloat StealthConsolasAveCharWidth(FontData* aData) {
  RefPtr<gfxFontEntry> fe = StealthMakeConsolasEntry(aData);
  return StealthMeasureConsolasAve(fe);
}

// nsFontMetrics::AveCharWidth at 40 app units per device px: its own
// expression, CEIL_TO_TWIPS(aveCharWidth) (gfx/src/nsFontMetrics.cpp). A real
// nsFontMetrics needs a pres context, which a gfx gtest does not have.
nscoord StealthNsFontMetricsAveCharWidth(gfxFloat aAveCharWidth) {
  return nscoord(ceil(aAveCharWidth * kStealthAppUnitsPerDevPixel));
}

// A fresh font of the bundled Consolas at aSize, on a FreeType backend (null
// if none could be made): its glyph metrics are computed under the prefs set
// when it is first asked.
RefPtr<gfxFont> StealthMakeConsolasFont(FontData* aData, double aSize) {
  RefPtr<gfxFontEntry> fe = StealthMakeConsolasEntry(aData);
  if (!fe) {
    return nullptr;
  }
  gfxFontStyle style;
  style.size = aSize;
  RefPtr<gfxFont> font = fe->FindOrMakeFont(&style);
  // On Linux the font is a gfxFontconfigFont, which says FONT_TYPE_FONTCONFIG;
  // gfxFT2Font says FONT_TYPE_FT2. Both are gfxFT2FontBase.
  if (!font || !font->Valid() ||
      (font->GetType() != gfxFont::FONT_TYPE_FT2 &&
       font->GetType() != gfxFont::FONT_TYPE_FONTCONFIG)) {
    return nullptr;
  }
  return font;
}

// A size that is not a whole number of pixels: FreeType takes its ppem from it
// rounded, DirectWrite scales by it as it is.
constexpr double kStealthFractionalSize = 13.383333;

class StealthFontMetrics : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    // The platform and its font list, built with the engine off.
    gfxPlatform::GetPlatform();
  }
  void SetUp() override {
    nsCString tried;
    mData = StealthLoadBundledConsolas(tried);
    ASSERT_TRUE(mData) << "the bundled consola.ttf could not be read; looked"
                       << " at:" << tried.get();
  }
  void DeclareEngine(int32_t aQuality, int32_t aRenderingMode) {
    mozilla::Preferences::SetInt("zoom.stealth.fpp.hw_seed", 7);
    mozilla::Preferences::SetInt("zoom.stealth.text.system_quality", aQuality);
    mozilla::Preferences::SetInt(
        "gfx.font_rendering.cleartype_params.rendering_mode", aRenderingMode);
  }
  RestoreStealthFontMetricsStock mRestore;
  RefPtr<FontData> mData;
};

// The two members the lock order tests need, reached by member pointer so that
// no line of Mozilla's headers changes.
struct StealthEntryPeek : gfxFontEntry {
  static uint16_t& Upem(gfxFontEntry& aEntry) {
    return aEntry.*(&StealthEntryPeek::mUnitsPerEm);
  }
};
struct StealthShaperPeek : gfxHarfBuzzShaper {
  static mozilla::RecursiveMutex& Mutex(gfxHarfBuzzShaper& aShaper) {
    return aShaper.*(&StealthShaperPeek::mMutex);
  }
};

// Waits for aDone. The deadline only turns a deadlock into a failure: on a
// correct engine the condition always comes true, on a wrong lock order never.
// The repeating timer only wakes the event loop.
template <typename F>
bool StealthWaitFor(F&& aDone) {
  nsCOMPtr<nsITimer> wake;
  if (NS_FAILED(NS_NewTimerWithFuncCallback(
          getter_AddRefs(wake), [](nsITimer*, void*) {}, nullptr, 10,
          nsITimer::TYPE_REPEATING_SLACK, "StealthWaitFor"_ns))) {
    return false;
  }
  const auto deadline =
      mozilla::TimeStamp::Now() + mozilla::TimeDuration::FromSeconds(30);
  bool done = false;
  mozilla::SpinEventLoopUntil("StealthWaitFor"_ns, [&] {
    done = aDone();
    return done || mozilla::TimeStamp::Now() > deadline;
  });
  wake->Cancel();
  return done;
}

}  // namespace

// ClearType (5) and a natural rendering mode: Windows measures in design space
// and takes int16(xAvgCharWidth) * float(size / upem), unrounded.
TEST_F(StealthFontMetrics, ClearTypeTakesTheOS2AverageUnrounded)
{
  // DWRITE_RENDERING_MODE_DEFAULT (0) and NATURAL_SYMMETRIC (5) both measure
  // natural.
  for (int32_t mode : {0, 5}) {
    DeclareEngine(5, mode);
    const gfxFloat ave = StealthConsolasAveCharWidth(mData);
    EXPECT_EQ(double(1126 * float(kStealthConsolasSize / 2048)), ave) << mode;
    EXPECT_EQ(429, StealthNsFontMetricsAveCharWidth(ave)) << mode;
  }
}

// Standard antialiasing (4): not ClearType, so Windows leaves design space and
// takes the 'x' advance, rounded to a whole pixel.
TEST_F(StealthFontMetrics, OutsideClearTypeTakesTheRoundedXAdvance)
{
  DeclareEngine(4, 0);
  const gfxFloat ave = StealthConsolasAveCharWidth(mData);
  EXPECT_EQ(double(NS_lround(1126 * float(kStealthConsolasSize / 2048))), ave);
  EXPECT_EQ(11.0, ave);
  EXPECT_EQ(440, StealthNsFontMetricsAveCharWidth(ave));
}

// ClearType with a GDI rendering mode (2, CLEARTYPE_GDI_CLASSIC) measures GDI
// classic: the rounded 'x' advance too.
TEST_F(StealthFontMetrics, GdiRenderingModeTakesTheRoundedXAdvance)
{
  DeclareEngine(5, 2);
  EXPECT_EQ(11.0, StealthConsolasAveCharWidth(mData));
}

// Engine off: stock Firefox, the declaration in the profile is not read and
// FreeType's whole-pixel value stays (1126 at ppem 20 is 10.996, rounded 11).
TEST_F(StealthFontMetrics, EngineOffKeepsMozillasValue)
{
  mozilla::Preferences::SetInt("zoom.stealth.text.system_quality", 5);
  mozilla::Preferences::SetInt(
      "gfx.font_rendering.cleartype_params.rendering_mode", 0);
  const gfxFloat ave = StealthConsolasAveCharWidth(mData);
  EXPECT_EQ(11.0, ave);
  EXPECT_EQ(440, StealthNsFontMetricsAveCharWidth(ave));
}

// Metrics are computed wherever a font is first measured, workers included
// (OffscreenCanvas measureText). The rendering mode reaches InitMetrics through
// the mirror StealthTextMeasuringInit registers (gfxFontCache::Init), never
// through Preferences, which is main-thread only (it asserts in debug builds).
// The pref is changed on the main thread between the two rounds: the mirror
// has to follow it.
TEST_F(StealthFontMetrics, MetricsOffTheMainThreadReadTheDeclaration)
{
  nsCOMPtr<nsIThread> thread;
  ASSERT_TRUE(NS_SUCCEEDED(
      NS_NewNamedThread("StealthFontMet", getter_AddRefs(thread))));
  auto shutdown = mozilla::MakeScopeExit([&] { thread->Shutdown(); });
  const struct {
    int32_t mRenderingMode;
    gfxFloat mExpected;
  } kRounds[] = {
      {0, double(1126 * float(kStealthConsolasSize / 2048))},  // natural
      {2, 11.0},  // CLEARTYPE_GDI_CLASSIC: the rounded 'x' advance
  };
  for (const auto& round : kRounds) {
    DeclareEngine(5, round.mRenderingMode);
    RefPtr<gfxFontEntry> fe = StealthMakeConsolasEntry(mData);
    ASSERT_TRUE(fe);
    gfxFontEntry* entry = fe;
    gfxFloat ave = -1.0;
    bool offMainThread = false;
    ASSERT_TRUE(NS_SUCCEEDED(NS_DispatchAndSpinEventLoopUntilComplete(
        "TestStealthFontMetrics"_ns, thread,
        NS_NewRunnableFunction("TestStealthFontMetrics", [&]() {
          offMainThread = !NS_IsMainThread();
          ave = StealthMeasureConsolasAve(entry);
        }))));
    EXPECT_TRUE(offMainThread);
    EXPECT_EQ(round.mExpected, ave) << round.mRenderingMode;
  }
}

// The advance of a glyph is its DESIGN advance times the size as asked for
// (1126 font units for every Consolas glyph, on a 2048 em), the way DirectWrite
// scales it, not the one FreeType reaches through its integer ppem. 16.16, as
// gfxFont::GetGlyphWidth speaks.
TEST_F(StealthFontMetrics, DesignAdvanceAtAFractionalSize)
{
  int32_t stock = 0;
  {
    // Engine off: FreeType's own value (the negative control).
    RefPtr<gfxFont> font =
        StealthMakeConsolasFont(mData, kStealthFractionalSize);
    ASSERT_TRUE(font);
    stock = static_cast<gfxFT2FontBase*>(font.get())
                ->GetGlyphWidth(uint16_t(font->GetGlyph('x', 0)));
  }
  DeclareEngine(5, 0);
  RefPtr<gfxFont> font = StealthMakeConsolasFont(mData, kStealthFractionalSize);
  ASSERT_TRUE(font);
  const uint16_t gid = uint16_t(font->GetGlyph('x', 0));
  ASSERT_NE(0, gid);
  const int32_t declared =
      static_cast<gfxFT2FontBase*>(font.get())->GetGlyphWidth(gid);
  EXPECT_EQ(
      NS_lround(double(1126) * kStealthFractionalSize * 65536.0 / 2048.0),
      declared);
  EXPECT_NE(stock, declared);
}

// The ink box of a glyph is the font's own bounding box scaled by size / upem,
// with no hinting: read here straight from HarfBuzz, in the order of
// operations gfxDWriteFont::GetGlyphBounds uses (units first, then the float
// factor), and compared exactly.
TEST_F(StealthFontMetrics, DesignGlyphBoundsAreTheDesignBox)
{
  gfxRect stock;
  {
    // Engine off: FreeType's hinted bounds (the negative control).
    RefPtr<gfxFont> font =
        StealthMakeConsolasFont(mData, kStealthFractionalSize);
    ASSERT_TRUE(font);
    ASSERT_TRUE(static_cast<gfxFT2FontBase*>(font.get())
                    ->GetGlyphBounds(uint16_t(font->GetGlyph('x', 0)), &stock,
                                     true));
  }
  DeclareEngine(5, 0);
  RefPtr<gfxFont> font = StealthMakeConsolasFont(mData, kStealthFractionalSize);
  ASSERT_TRUE(font);
  const uint16_t gid = uint16_t(font->GetGlyph('x', 0));
  ASSERT_NE(0, gid);
  gfxFontEntry* fe = font->GetFontEntry();
  const uint16_t upem = fe->UnitsPerEm();
  ASSERT_NE(0, upem);

  hb_glyph_extents_t ext;
  {
    const auto face(StealthGetHBFace(fe));
    hb_face_t* hbFace = face;
    ASSERT_NE(nullptr, hbFace);
    hb_font_t* hbFont = hb_font_create(hbFace);
    ASSERT_TRUE(hbFont);
    hb_ot_font_set_funcs(hbFont);
    hb_font_set_scale(hbFont, upem, upem);
    hb_font_set_ppem(hbFont, 0, 0);
    const hb_bool_t ok = hb_font_get_glyph_extents(hbFont, gid, &ext);
    hb_font_destroy(hbFont);
    ASSERT_TRUE(ok);
  }
  // HarfBuzz's y_bearing is the top measured upward and its height is
  // negative: both are negated to reach gfxRect's y-down box.
  gfxRect expected(double(ext.x_bearing), double(-ext.y_bearing),
                   double(ext.width), double(-ext.height));
  expected.Scale(float(kStealthFractionalSize / gfxFloat(upem)));

  gfxRect declared;
  ASSERT_TRUE(static_cast<gfxFT2FontBase*>(font.get())
                  ->GetGlyphBounds(gid, &declared, true));
  EXPECT_EQ(expected.X(), declared.X());
  EXPECT_EQ(expected.Y(), declared.Y());
  EXPECT_EQ(expected.Width(), declared.Width());
  EXPECT_EQ(expected.Height(), declared.Height());
  EXPECT_FALSE(stock.X() == declared.X() && stock.Y() == declared.Y() &&
               stock.Width() == declared.Width() &&
               stock.Height() == declared.Height());
}

namespace {

constexpr char kStealthCoverageLadderPref[] =
    "zoom.stealth.text.coverage_ladder";

struct RestoreStealthCoverageLadder {
  ~RestoreStealthCoverageLadder() {
    mozilla::Preferences::ClearUser(kStealthCoverageLadderPref);
  }
};

}  // namespace

// The coverage of an A8 glyph mask is snapped to the declared ladder
// (SkScalerContext::getImage reaches this through the SkGlyph overload, which
// only adds the kA8 check): a mask with every one of the 256 levels ends with
// only the ladder's levels, each the nearest one, and 0 and 255 do not move.
// With the ladder empty (not declared) the mask is the rasteriser's own.
TEST(StealthGlyphCoverage, A8MaskIsOnTheLadder)
{
  RestoreStealthCoverageLadder restore;
  uint8_t original[256];
  for (int i = 0; i < 256; ++i) {
    original[i] = uint8_t(i);
  }

  // Negative control: nothing declared, the mask stays as it is.
  uint8_t mask[256];
  memcpy(mask, original, sizeof(mask));
  mozilla::gfx::StealthQuantiseGlyphCoverage(mask, 16, 16, 16);
  EXPECT_EQ(0, memcmp(mask, original, sizeof(mask)));

  mozilla::Preferences::SetCString(kStealthCoverageLadderPref,
                                   "0,85,170,255"_ns);
  const uint8_t ladder[] = {0, 85, 170, 255};
  mozilla::gfx::StealthQuantiseGlyphCoverage(mask, 16, 16, 16);
  for (int i = 0; i < 256; ++i) {
    int nearest = 256;
    for (uint8_t level : ladder) {
      nearest = std::min(nearest, abs(i - int(level)));
    }
    EXPECT_EQ(nearest, abs(i - int(mask[i]))) << i;
    bool onLadder = false;
    for (uint8_t level : ladder) {
      onLadder = onLadder || mask[i] == level;
    }
    EXPECT_TRUE(onLadder) << i;
  }
  EXPECT_EQ(0, mask[0]);
  EXPECT_EQ(255, mask[255]);
}

// The web font a page can build with three different sets of vertical metrics
// (hhea 700/-100/30, sTypo 600/-300/90, usWin 900/400): DirectWrite takes the
// win pair, and the typo trio only when the font asks for it (bit 7).
TEST(StealthDWriteVerticalRule, WinPairUnlessTheFontAsksForTypoMetrics)
{
  TT_OS2 os2 = {};
  os2.sTypoAscender = 600;
  os2.sTypoDescender = -300;
  os2.sTypoLineGap = 90;
  os2.usWinAscent = 900;
  os2.usWinDescent = 400;
  TT_HoriHeader hhea = {};
  hhea.Ascender = 700;
  hhea.Descender = -100;
  hhea.Line_Gap = 30;
  int32_t ascent = 0, descent = 0, lineGap = 0;
  ASSERT_TRUE(mozilla::gfx::StealthDWriteVerticalUnits(os2, &hhea, ascent,
                                                       descent, lineGap));
  EXPECT_EQ(900, ascent);
  EXPECT_EQ(400, descent);
  EXPECT_EQ(0, lineGap);
  os2.fsSelection = 1 << 7;
  ASSERT_TRUE(mozilla::gfx::StealthDWriteVerticalUnits(os2, &hhea, ascent,
                                                       descent, lineGap));
  EXPECT_EQ(600, ascent);
  EXPECT_EQ(300, descent);
  EXPECT_EQ(90, lineGap);
}

// The hhea line gap keeps only what the win pair does not already add over the
// hhea pair: 500 - ((900 + 250) - (700 + 200)) = 250.
TEST(StealthDWriteVerticalRule, TheLineGapIsAbsorbedByTheWinPair)
{
  TT_OS2 os2 = {};
  os2.usWinAscent = 900;
  os2.usWinDescent = 250;
  TT_HoriHeader hhea = {};
  hhea.Ascender = 700;
  hhea.Descender = -200;
  hhea.Line_Gap = 500;
  int32_t ascent = 0, descent = 0, lineGap = 0;
  ASSERT_TRUE(mozilla::gfx::StealthDWriteVerticalUnits(os2, &hhea, ascent,
                                                       descent, lineGap));
  EXPECT_EQ(250, lineGap);
  os2 = {};
  EXPECT_FALSE(mozilla::gfx::StealthDWriteVerticalUnits(os2, &hhea, ascent,
                                                        descent, lineGap));
}

namespace {

// The vertical metrics DirectWrite gives a face, from its own sfnt tables.
bool StealthFaceVerticalUnits(FT_Face aFace, int32_t& aAscent,
                              int32_t& aDescent, int32_t& aLineGap) {
  const auto* os2 =
      static_cast<const TT_OS2*>(FT_Get_Sfnt_Table(aFace, ft_sfnt_os2));
  const auto* hhea = static_cast<const TT_HoriHeader*>(
      FT_Get_Sfnt_Table(aFace, ft_sfnt_hhea));
  return os2 && mozilla::gfx::StealthDWriteVerticalUnits(*os2, hhea, aAscent,
                                                         aDescent, aLineGap);
}

// The text glyphs of 'a', 'b' and 'g' of aFont drawn in opaque black with
// grayscale antialiasing on a transparent surface, through Skia and so through
// SkScalerContext::getImage: the alpha of every pixel.
std::vector<uint8_t> StealthDrawnAlphas(gfxFont* aFont) {
  constexpr int32_t kWidth = 64;
  constexpr int32_t kHeight = 32;
  std::vector<uint8_t> data(kWidth * kHeight * 4, 0);
  RefPtr<mozilla::gfx::DrawTarget> dt =
      mozilla::gfx::Factory::CreateDrawTargetForData(
          mozilla::gfx::BackendType::SKIA, data.data(),
          mozilla::gfx::IntSize(kWidth, kHeight), kWidth * 4,
          mozilla::gfx::SurfaceFormat::B8G8R8A8);
  RefPtr<mozilla::gfx::ScaledFont> scaled =
      dt ? aFont->GetScaledFont(dt) : nullptr;
  if (!scaled) {
    return {};
  }
  mozilla::gfx::Glyph glyphs[3];
  const char letters[] = {'a', 'b', 'g'};
  for (int i = 0; i < 3; ++i) {
    glyphs[i].mIndex = aFont->GetGlyph(letters[i], 0);
    glyphs[i].mPosition = mozilla::gfx::Point(4.0f + 18.0f * i, 22.0f);
  }
  mozilla::gfx::GlyphBuffer buffer = {glyphs, 3};
  dt->FillGlyphs(
      scaled, buffer,
      mozilla::gfx::ColorPattern(mozilla::gfx::DeviceColor(0, 0, 0, 1)),
      mozilla::gfx::DrawOptions(1.0f, mozilla::gfx::CompositionOp::OP_OVER,
                                mozilla::gfx::AntialiasMode::GRAY));
  dt->Flush();
  std::vector<uint8_t> alphas;
  for (size_t i = 3; i < data.size(); i += 4) {
    alphas.push_back(data[i]);
  }
  return alphas;
}

size_t StealthOffTheEnds(const std::vector<uint8_t>& aAlphas) {
  return std::count_if(aAlphas.begin(), aAlphas.end(),
                       [](uint8_t a) { return a != 0 && a != 255; });
}

}  // namespace

// The glyph masks Skia rasterises are quantised to the declared ladder
// (the hook in SkScalerContext::getImage). With the two-level ladder a drawn
// glyph has no alpha between 0 and 255; with nothing declared it has. The two
// sizes differ so the second draw cannot come from the glyph cache.
TEST_F(StealthFontMetrics, DrawnGlyphCoverageIsOnTheLadder)
{
  RestoreStealthCoverageLadder restore;
  RefPtr<gfxFont> stock = StealthMakeConsolasFont(mData, 13.0);
  ASSERT_TRUE(stock);
  const std::vector<uint8_t> antialiased = StealthDrawnAlphas(stock);
  ASSERT_FALSE(antialiased.empty());
  ASSERT_GT(StealthOffTheEnds(antialiased), 0u);

  mozilla::Preferences::SetCString(kStealthCoverageLadderPref, "0,255"_ns);
  RefPtr<gfxFont> declared = StealthMakeConsolasFont(mData, 14.0);
  ASSERT_TRUE(declared);
  const std::vector<uint8_t> quantised = StealthDrawnAlphas(declared);
  ASSERT_FALSE(quantised.empty());
  EXPECT_GT(std::count(quantised.begin(), quantised.end(), 255), 0);
  EXPECT_EQ(0u, StealthOffTheEnds(quantised));
}

// A web font of the engine's browser takes its vertical metrics and its widest
// advance from the DirectWrite rule, not from FreeType, which rounds the widest
// advance to a whole pixel.
TEST_F(StealthFontMetrics, VerticalMetricsAreDirectWritesOnADataFont)
{
  DeclareEngine(5, 0);
  RefPtr<gfxFont> font = StealthMakeConsolasFont(mData, kStealthConsolasSize);
  ASSERT_TRUE(font);
  const gfxFont::Metrics& metrics =
      font->GetMetrics(nsFontMetrics::eHorizontal);
  auto* ft = static_cast<gfxFT2FontBase*>(font.get());
  int32_t ascent = 0, descent = 0, lineGap = 0;
  int32_t widest = -1;
  FT_Face face = ft->LockFTFace();
  ASSERT_TRUE(face);
  const bool read = StealthFaceVerticalUnits(face, ascent, descent, lineGap);
  if (const auto* hhea = static_cast<const TT_HoriHeader*>(
          FT_Get_Sfnt_Table(face, ft_sfnt_hhea))) {
    widest = hhea->advance_Width_Max;
  }
  ft->UnlockFTFace();
  ASSERT_TRUE(read);
  ASSERT_GE(widest, 0);
  const float conv = float(kStealthConsolasSize / 2048);
  // Not a whole number of pixels, so FreeType's value cannot equal it.
  ASSERT_NE(widest * conv, floorf(widest * conv));
  EXPECT_EQ(double(widest * conv), metrics.maxAdvance);
  EXPECT_EQ(double(round(ascent * conv)), metrics.maxAscent);
  EXPECT_EQ(double(round(descent * conv)), metrics.maxDescent);
  EXPECT_EQ(double(ceil(lineGap * conv)), metrics.externalLeading);
}

// The manifest's ascent, descent and line gap of every bundled face, which
// StealthImposeBundleVMetrics imposes, are the DirectWrite rule applied to the
// face's own tables, which StealthDWriteVerticalMetrics applies too: the two
// sources of the vertical metrics agree.
TEST_F(StealthFontMetrics, ManifestVerticalMetricsAreTheFaceTables)
{
  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  FT_Library library = nullptr;
  ASSERT_EQ(0, FT_Init_FreeType(&library));
  auto done = mozilla::MakeScopeExit([&] { FT_Done_FreeType(library); });
  size_t compared = 0;
  for (const auto& family : bundle->Families()) {
    nsTArray<mozilla::fontlist::Face::InitData> faces;
    bundle->GetFaces(family.mName, faces);
    for (const auto& data : faces) {
      StealthBundleVMetrics manifest;
      nsCString path;
      if (!bundle->GetVMetrics(data.mDescriptor, data.mIndex, manifest) ||
          !StealthBundleFontList::GetFacePath(data.mDescriptor, path)) {
        continue;
      }
      FT_Face face = nullptr;
      ASSERT_EQ(0, FT_New_Face(library, path.get(), data.mIndex, &face))
          << path.get() << " index " << data.mIndex;
      int32_t ascent = 0, descent = 0, lineGap = 0;
      if (StealthFaceVerticalUnits(face, ascent, descent, lineGap)) {
        ++compared;
        EXPECT_EQ(manifest.mAscent, ascent) << path.get();
        EXPECT_EQ(manifest.mDescent, descent) << path.get();
        EXPECT_EQ(manifest.mLineGap, lineGap) << path.get();
      }
      FT_Done_Face(face);
    }
  }
  EXPECT_GT(compared, 0u);
}

// F298, first inversion. Mozilla's order is font entry mLock, then the FreeType
// face (gfxFT2FontEntryBase::GetGlyph); our design advance was read with the
// face held. This thread holds the face and asks another one for an advance:
// the other must have finished what takes mLock (seen on unitsPerEm, reset here
// so that the read has to write it again) BEFORE it asks for the face, and then
// finish with the face while this thread holds mLock. On the old order it asks
// for the face first and unitsPerEm stays unread.
TEST_F(StealthFontMetrics, AnAdvanceTakesTheEntryLockBeforeTheFace)
{
  DeclareEngine(5, 0);
  RefPtr<gfxFont> font = StealthMakeConsolasFont(mData, kStealthConsolasSize);
  ASSERT_TRUE(font);
  auto* ft = static_cast<gfxFT2FontBase*>(font.get());
  gfxFontEntry* entry = font->GetFontEntry();
  // Builds the design font and loads its advances.
  ASSERT_GT(ft->GetGlyphWidth(499), 0);

  // Declared before the thread: it is joined first.
  mozilla::Atomic<bool> done(false);
  int32_t width = 0;
  nsCOMPtr<nsIThread> thread;
  ASSERT_TRUE(NS_SUCCEEDED(
      NS_NewNamedThread("StealthFontLk", getter_AddRefs(thread))));
  auto shutdown = mozilla::MakeScopeExit([&] { thread->Shutdown(); });

  ASSERT_TRUE(ft->LockFTFace());
  {
    mozilla::AutoWriteLock lock(entry->mLock);
    StealthEntryPeek::Upem(*entry) = 0;
  }
  ASSERT_TRUE(NS_SUCCEEDED(thread->Dispatch(
      NS_NewRunnableFunction("StealthFontAdvance", [&] {
        width = ft->GetGlyphWidth(500);
        done = true;
      }))));
  const bool readFirst = StealthWaitFor([&] {
    mozilla::AutoReadLock lock(entry->mLock);
    return StealthEntryPeek::Upem(*entry) != 0;
  });
  if (!readFirst) {
    ft->UnlockFTFace();
    FAIL() << "the advance waits for the face before it has read the font";
  }
  {
    mozilla::AutoWriteLock lock(entry->mLock);
    ft->UnlockFTFace();
    EXPECT_TRUE(StealthWaitFor([&] { return bool(done); }))
        << "the advance takes the entry's mLock with the face held";
  }
  ASSERT_TRUE(StealthWaitFor([&] { return bool(done); }));
  EXPECT_GT(width, 0);
}

// F298, second inversion. gfxHarfBuzzShaper::ShapeText holds mMutex while it
// asks for glyph widths, which take gfxFont::mLock; our design advance runs
// under gfxFont::mLock and must therefore never take mMutex.
TEST_F(StealthFontMetrics, AnAdvanceDoesNotTakeTheShaperMutex)
{
  DeclareEngine(5, 0);
  RefPtr<gfxFont> font = StealthMakeConsolasFont(mData, kStealthConsolasSize);
  ASSERT_TRUE(font);
  auto* ft = static_cast<gfxFT2FontBase*>(font.get());
  ASSERT_GT(ft->GetGlyphWidth(499), 0);
  gfxHarfBuzzShaper* shaper = font->GetHarfBuzzShaper();
  ASSERT_TRUE(shaper);

  // Declared before the thread: it is joined first.
  mozilla::Atomic<bool> done(false);
  int32_t width = 0;
  nsCOMPtr<nsIThread> thread;
  ASSERT_TRUE(NS_SUCCEEDED(
      NS_NewNamedThread("StealthFontLk", getter_AddRefs(thread))));
  auto shutdown = mozilla::MakeScopeExit([&] { thread->Shutdown(); });

  {
    mozilla::RecursiveMutexAutoLock lock(StealthShaperPeek::Mutex(*shaper));
    ASSERT_TRUE(NS_SUCCEEDED(thread->Dispatch(
        NS_NewRunnableFunction("StealthFontAdvance", [&] {
          width = ft->GetGlyphWidth(500);
          done = true;
        }))));
    EXPECT_TRUE(StealthWaitFor([&] { return bool(done); }))
        << "the advance takes the shaper's mutex under gfxFont::mLock";
  }
  ASSERT_TRUE(StealthWaitFor([&] { return bool(done); }));
  EXPECT_GT(width, 0);
}
