/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The hooks of fingerprint/fonts/font-list (StealthFontListHooks.h) that read
// nothing but their arguments, and the face made of a bundled file.
//
// None of the pure ones needs the bundle on disk. This file is included by the
// one gtest file that runs on each platform (TestStealthFcFontList.cpp on Linux,
// TestStealthBundledCollection.cpp on Windows: gfx/tests/gtest/moz.build lists
// those two and not this one), so the tests run on both. The ones that read the
// manifest are in TestStealthFcFontList.cpp (the Linux gtest run reads it).

#ifndef GFX_TESTSTEALTHFONTLISTHOOKS_H
#define GFX_TESTSTEALTHFONTLISTHOOKS_H

#include "gtest/gtest.h"

#include "SharedFontList-impl.h"
#include "StealthFontListHooks.h"
#include "gfxFont.h"
#include "gfxFontEntry.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"
#include "gfxFontUtils.h"
#include "nsReadableUtils.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsUnicharUtils.h"

// A face entry with no font behind it: StealthPublishCharacterMap reads only the
// two user-font bits of it.
class StealthProbeFontEntry final : public gfxFontEntry {
 public:
  StealthProbeFontEntry() : gfxFontEntry("probe"_ns) {}
  gfxFontEntry* Clone() const override { return nullptr; }

 protected:
  gfxFont* CreateFontInstance(const gfxFontStyle* aFontStyle) override {
    return nullptr;
  }
  FontTableCache* GetFontTableCache(bool aCreate) override { return nullptr; }
};

TEST(StealthFontListHooks, PublishCharacterMap)
{
  gfxPlatform::GetPlatform();
  RefPtr<StealthProbeFontEntry> entry = new StealthProbeFontEntry();
  // Mozilla's term (`!IsUserFont()`) publishes.
  EXPECT_TRUE(StealthPublishCharacterMap(entry, true));
  EXPECT_FALSE(StealthPublishCharacterMap(entry, false));
  // A data face publishes even where Mozilla's term says no.
  entry->mIsDataUserFont = true;
  EXPECT_TRUE(StealthPublishCharacterMap(entry, false));
  // A src:local() borrow never does.
  entry->mIsLocalUserFont = true;
  EXPECT_FALSE(StealthPublishCharacterMap(entry, false));
}

TEST(StealthFontListHooks, FontFace5)
{
  int face = 0;
  EXPECT_TRUE(StealthWithFontFace5(&face, true));
  // Negative control: nothing to apply, as Mozilla's own condition.
  EXPECT_FALSE(StealthWithFontFace5(&face, false));
  // A host without the face: the settings are not applied.
  EXPECT_FALSE(StealthWithFontFace5(static_cast<int*>(nullptr), true));
}

// Every family of the bundle carries the bad-underline mark of
// font.blacklist.underline_offset, as a family DirectWrite finds does. The mark
// moves the underline offset of the whole font group and with it the descent a
// page reads: SimSun has it, NSimSun has not.
TEST(StealthFontListHooks, ABundleFamilyOfTheBadUnderlineListIsMarked)
{
  gfxPlatform::GetPlatform();
  gfxPlatformFontList* list = gfxPlatformFontList::PlatformFontList();
  ASSERT_TRUE(list);
  mozilla::fontlist::FontList* shared = list->SharedFontList();
  ASSERT_TRUE(shared);
  nsTArray<nsCString> bad;
  gfxFontUtils::GetPrefsFontList("font.blacklist.underline_offset", bad);
  for (auto& name : bad) {
    ToLowerCase(name);
  }
  auto markOf = [shared](const nsCString& aKey) {
    mozilla::fontlist::Family* family = shared->FindFamily(aKey);
    return family && family->IsBadUnderlineFamily();
  };
  for (const auto& family : StealthBundleFontList::Get()->Families()) {
    EXPECT_EQ(bad.Contains(family.mKey), markOf(family.mKey))
        << family.mName.get();
  }
  EXPECT_TRUE(markOf("simsun"_ns));
  EXPECT_FALSE(markOf("nsimsun"_ns));
}

// A face of the bundle is a font installed on the machine, as for retail on
// Windows: not the data font of an @font-face rule, whatever bytes it is made
// from. Its variations are still found.
TEST(StealthFontListHooks, ABundleFaceIsAnInstalledFont)
{
  gfxPlatform::GetPlatform();
  gfxPlatformFontList* list = gfxPlatformFontList::PlatformFontList();
  ASSERT_TRUE(list);
  auto entryOf = [list](const nsCString& aName) -> gfxFontEntry* {
    // FindAndAddFamilies is the public lookup (and takes the lock itself);
    // FindFamily is protected.
    nsTArray<FamilyAndGeneric> families;
    if (!list->FindAndAddFamilies(
            nullptr, mozilla::StyleGenericFontFamily::None, aName, &families,
            gfxPlatformFontList::FindFamiliesFlags(0))) {
      return nullptr;
    }
    FontFamily family = families[0].mFamily;
    if (!family.mShared) {
      return nullptr;
    }
    // As the product does before it reads the faces (gfxTextRun.cpp).
    if (!family.mShared->IsInitialized() &&
        !list->InitializeFamily(family.mShared)) {
      return nullptr;
    }
    gfxFontStyle style;
    mozilla::fontlist::Face* face =
        family.mShared->FindFaceForStyle(list->SharedFontList(), style);
    return face ? list->GetOrCreateFontEntry(face, family.mShared) : nullptr;
  };

  gfxFontEntry* plain = entryOf("Consolas"_ns);
  ASSERT_TRUE(plain);
  EXPECT_FALSE(plain->IsUserFont());

  gfxFontEntry* variable = entryOf("Bahnschrift"_ns);
  ASSERT_TRUE(variable);
  EXPECT_FALSE(variable->IsUserFont());
  EXPECT_TRUE(variable->HasVariations());
}

TEST(StealthFontListHooks, SkipsHostCollection)
{
  int system = 0;
  int bundled = 0;
  EXPECT_TRUE(StealthSkipsHostCollection(
      nullptr, reinterpret_cast<const IDWriteFontCollection*>(&system),
      reinterpret_cast<const IDWriteFontCollection*>(&system)));
  // The bundled collection is still enumerated.
  EXPECT_FALSE(StealthSkipsHostCollection(
      nullptr, reinterpret_cast<const IDWriteFontCollection*>(&bundled),
      reinterpret_cast<const IDWriteFontCollection*>(&system)));
}

TEST(StealthFontListHooks, FaceIndex)
{
  // Mozilla's literal 0 stays 0 for every font that is not a .ttc face of the
  // bundle.
  EXPECT_EQ(StealthFaceIndex(0, 0), 0u);
  EXPECT_EQ(StealthFaceIndex(1, 0), 1u);
  EXPECT_EQ(StealthFaceIndex(7, 0), 7u);
  // An entry without a bundle index returns Mozilla's value.
  EXPECT_EQ(StealthFaceIndex(0, 5), 5u);
}

// Mozilla's own value never decides the next ones.
TEST(StealthFontListHooks, UsePrefFontList)
{
  EXPECT_TRUE(StealthUsePrefFontList(nullptr, false));
}

TEST(StealthFontListHooks, UseCmaps)
{
  EXPECT_TRUE(StealthUseCmaps(nullptr, false));
}

TEST(StealthFontListHooks, MayDeferCmapLoading)
{
  EXPECT_FALSE(StealthMayDeferCmapLoading(nullptr, true));
}

TEST(StealthFontListHooks, NoFontsFound)
{
  EXPECT_FALSE(StealthNoFontsFound(nullptr, true));
}

TEST(StealthFontListHooks, BundledFontsApply)
{
  EXPECT_FALSE(StealthBundledFontsApply(
      nullptr, reinterpret_cast<const IDWriteFontCollection*>(1)));
}

#endif  // GFX_TESTSTEALTHFONTLISTHOOKS_H
