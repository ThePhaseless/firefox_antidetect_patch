/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// StealthHBFace (gfx/thebes/StealthHBFace.h) is the guard against a dangling
// hb_face_t*: a NAMED face converts to the pointer, a temporary does not
// compile (the use-after-free of the design font was exactly that
// conversion). Built on every platform, because StealthDesignMetrics runs on
// both. The suite is StealthBundleHooks, already in the default gtest filter and
// not tied to one platform; the runtime case uses the bundled font as a data
// font, which both platforms' font lists can make.

#include "gtest/gtest.h"

#include <type_traits>

#include "StealthDesignFontAccess.h"
#include "StealthHBFace.h"
#include "TestStealthBundledConsolas.h"
#include "gfxFont.h"
#include "gfxHarfBuzzShaper.h"
#include "gfxPlatform.h"
#include "harfbuzz/hb.h"

static_assert(!std::is_convertible_v<StealthHBFace&&, hb_face_t*>,
              "a temporary StealthHBFace must not convert to hb_face_t*");
static_assert(std::is_convertible_v<const StealthHBFace&, hb_face_t*>,
              "a named StealthHBFace converts to hb_face_t*");
static_assert(!std::is_copy_constructible_v<StealthHBFace> &&
                  !std::is_move_constructible_v<StealthHBFace>,
              "StealthHBFace is neither copied nor moved");

// StealthDesignFont (StealthDesignFontAccess.h) is the member of the shaper that
// owns the design hb_font_t: it is never copied, it destroys the font without
// throwing, and it is the size of the pointer the old member was, so the shaper
// does not grow.
static_assert(!std::is_copy_constructible_v<StealthDesignFont> &&
                  !std::is_copy_assignable_v<StealthDesignFont>,
              "StealthDesignFont is not copied");
static_assert(std::is_nothrow_destructible_v<StealthDesignFont>,
              "StealthDesignFont destroys without throwing");
static_assert(sizeof(StealthDesignFont) == sizeof(void*),
              "StealthDesignFont is one pointer");
// No implicit conversion to the raw pointer: a temporary cannot dangle.
static_assert(!std::is_convertible_v<StealthDesignFont, hb_font_t*> &&
                  !std::is_convertible_v<const StealthDesignFont&, hb_font_t*>,
              "StealthDesignFont does not convert to hb_font_t*");

// A named StealthHBFace built from a real font entry gives a live face: not
// null, with glyphs, and hb_font_create on it works.
TEST(StealthBundleHooks, HBFaceNamedWrapperConvertsToALiveFace)
{
  // The platform and its font list.
  gfxPlatform::GetPlatform();
  nsCString tried;
  RefPtr<FontData> data = StealthLoadBundledConsolas(tried);
  ASSERT_TRUE(data) << "the bundled consola.ttf could not be read; looked"
                    << " at:" << tried.get();
  RefPtr<gfxFontEntry> entry = StealthMakeConsolasEntry(data);
  ASSERT_TRUE(entry);

  const auto face(StealthGetHBFace(entry));
  hb_face_t* hbFace = face;
  ASSERT_NE(nullptr, hbFace);
  EXPECT_GT(hb_face_get_glyph_count(hbFace), 0u);
  hb_font_t* hbFont = hb_font_create(hbFace);
  ASSERT_TRUE(hbFont);
  hb_font_destroy(hbFont);
}

namespace {

// A face that counts its own destruction, and a font on it that is the face's
// last holder once the caller's reference is dropped.
struct CountingFace {
  int mDestroyed = 0;
  hb_face_t* mFace = nullptr;
  hb_font_t* MakeFontKeepingTheFaceAlive() {
    mFace = hb_face_create(hb_blob_get_empty(), 0);
    static hb_user_data_key_t key;
    hb_face_set_user_data(
        mFace, &key, &mDestroyed,
        [](void* aData) { ++*static_cast<int*>(aData); }, true);
    hb_font_t* font = hb_font_create(mFace);
    hb_face_destroy(mFace);  // only the font's reference is left
    return font;
  }
};

}  // namespace

// The scope exit of a StealthDesignFont that published a font drops the font's
// reference on its face. Negative control: before the scope ends the face is
// alive; a StealthDesignFont that published nothing destroys nothing.
TEST(StealthDesignFont, ScopeExitDropsTheFontAndItsFaceReference)
{
  CountingFace counting;
  {
    StealthDesignFont design;
    EXPECT_EQ(nullptr, design.Get());
    hb_font_t* font = counting.MakeFontKeepingTheFaceAlive();
    ASSERT_NE(nullptr, font);
    EXPECT_EQ(font, design.Publish(font));
    EXPECT_EQ(font, design.Get());
    // Immutable before any other thread can see it: no lock guards its readers.
    EXPECT_TRUE(hb_font_is_immutable(font));
    EXPECT_EQ(0, counting.mDestroyed);
    // The loser of the race: its font is destroyed at once, the first stays.
    CountingFace late;
    EXPECT_EQ(font, design.Publish(late.MakeFontKeepingTheFaceAlive()));
    EXPECT_EQ(1, late.mDestroyed);
    EXPECT_EQ(0, counting.mDestroyed);
  }
  EXPECT_EQ(1, counting.mDestroyed);
  {
    StealthDesignFont nothing;  // hb_font_destroy(nullptr) is fine
  }
  EXPECT_EQ(1, counting.mDestroyed);
}

// The shaper owns its design font as a member: deleting the shaper destroys the
// font built for it, exactly once, with no line of ours in Mozilla's
// destructor. Every platform: the member is built where a platform asks for
// design metrics, and the accessor is the same everywhere.
TEST(StealthDesignFont, DeletingTheShaperDestroysItsDesignFont)
{
  gfxPlatform::GetPlatform();
  nsCString tried;
  RefPtr<FontData> data = StealthLoadBundledConsolas(tried);
  ASSERT_TRUE(data) << "the bundled consola.ttf could not be read; looked"
                    << " at:" << tried.get();
  RefPtr<gfxFontEntry> entry = StealthMakeConsolasEntry(data);
  ASSERT_TRUE(entry);
  gfxFontStyle style;
  style.size = 16.0;
  RefPtr<gfxFont> font = entry->FindOrMakeFont(&style);
  ASSERT_TRUE(font);
  ASSERT_TRUE(font->Valid());

  auto* shaper = new gfxHarfBuzzShaper(font);
  ASSERT_TRUE(shaper->IsInitialized());
  const uint16_t glyph = uint16_t(shaper->GetNominalGlyph('A'));
  ASSERT_NE(0u, glyph);
  int32_t advance = 0;
  ASSERT_TRUE(StealthDesignFontAccess::Advance(*shaper, glyph, advance));
  EXPECT_GT(advance, 0);
  hb_font_t* design = StealthDesignFontAccess::GetFont(*shaper);
  ASSERT_NE(nullptr, design);
  // The font is built once: asking again returns it.
  EXPECT_EQ(design, StealthDesignFontAccess::GetFont(*shaper));

  static hb_user_data_key_t key;
  int destroyed = 0;
  ASSERT_TRUE(hb_font_set_user_data(
      design, &key, &destroyed,
      [](void* aData) { ++*static_cast<int*>(aData); }, true));
  EXPECT_EQ(0, destroyed);
  delete shaper;
  EXPECT_EQ(1, destroyed);
}
