/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Fontconfig without the host (Linux only): the current configuration is an
// empty one, with no configuration file, no font directory, no cache directory
// and no system font, and it stays so. Stock Firefox loads the host's
// configuration, which has all of them, so every case fails without the hooks.

#include "gtest/gtest.h"

#include <fontconfig/fontconfig.h>

#include <algorithm>
#include <iterator>
#include <set>
#include <string>

#include "StealthFcEmptyConfig.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"

namespace {

int SetCount(FcConfig* aConfig, FcSetName aSet) {
  FcFontSet* set = FcConfigGetFonts(aConfig, aSet);
  return set ? set->nfont : 0;
}

// The objects the application set and the listing are compared over. Two
// patterns of a variable font file can carry the same file and the same
// FC_INDEX, and FcFontList keeps one entry per distinct tuple of the objects it
// is asked for, so the listing can hold fewer entries than FcFontSet::nfont
// without hiding a font. The two sets are therefore compared as sets of distinct
// tuples, and the tuple names the variable font and its named instance too, so
// the instances of a variable file stay apart. (Mozilla's own
// gfxFcPlatformFontList.cpp spells the same two names when the fontconfig
// headers lack them.)
#ifndef FC_VARIABLE
#  define FC_VARIABLE "variable" /* Bool */
#endif
#ifndef FC_NAMED_INSTANCE
#  define FC_NAMED_INSTANCE "namedinstance" /* Bool */
#endif

using TupleSet = std::set<std::string>;

// One pattern as the tuple of the compared objects, read the same way from the
// application set and from the listing.
std::string TupleOf(const FcPattern* aPattern) {
  FcChar8* file = nullptr;
  std::string tuple =
      FcPatternGetString(aPattern, FC_FILE, 0, &file) == FcResultMatch && file
          ? reinterpret_cast<const char*>(file)
          : "<no file>";
  int index = 0;
  tuple += FcPatternGetInteger(aPattern, FC_INDEX, 0, &index) == FcResultMatch
               ? " index=" + std::to_string(index)
               : " index=<none>";
  for (const char* object : {FC_VARIABLE, FC_NAMED_INSTANCE}) {
    FcBool value = FcFalse;
    tuple += std::string(" ") + object + "=" +
             (FcPatternGetBool(aPattern, object, 0, &value) == FcResultMatch
                  ? (value ? "true" : "false")
                  : "<none>");
  }
  return tuple;
}

TupleSet TuplesOf(const FcFontSet* aSet) {
  TupleSet tuples;
  if (aSet) {
    for (int i = 0; i < aSet->nfont; ++i) {
      tuples.insert(TupleOf(aSet->fonts[i]));
    }
  }
  return tuples;
}

// What FcFontList finds on an empty pattern, asked for the compared objects.
TupleSet ListedTuples(FcConfig* aConfig) {
  FcPattern* pattern = FcPatternCreate();
  FcObjectSet* objects = FcObjectSetBuild(FC_FILE, FC_INDEX, FC_VARIABLE,
                                          FC_NAMED_INSTANCE, nullptr);
  FcFontSet* fonts = FcFontList(aConfig, pattern, objects);
  EXPECT_TRUE(fonts) << "FcFontList returned no set";
  TupleSet tuples = TuplesOf(fonts);
  if (fonts) {
    FcFontSetDestroy(fonts);
  }
  FcObjectSetDestroy(objects);
  FcPatternDestroy(pattern);
  return tuples;
}

std::string Lines(const TupleSet& aTuples) {
  std::string lines;
  for (const std::string& tuple : aTuples) {
    lines += "\n  " + tuple;
  }
  return lines;
}

// The listing is the application set, both ways: the distinct tuples of the
// application set (FcConfigGetFonts, FcSetApplication) and of FcFontList are the
// same set. A tuple only in the listing is a font the application never added; a
// tuple only in the application set is a font the listing hides.
void ExpectListingIsTheApplicationSet(FcConfig* aConfig) {
  const TupleSet application =
      TuplesOf(FcConfigGetFonts(aConfig, FcSetApplication));
  const TupleSet listed = ListedTuples(aConfig);
  TupleSet onlyListed;
  std::set_difference(listed.begin(), listed.end(), application.begin(),
                      application.end(),
                      std::inserter(onlyListed, onlyListed.end()));
  TupleSet onlyApplication;
  std::set_difference(application.begin(), application.end(), listed.begin(),
                      listed.end(),
                      std::inserter(onlyApplication, onlyApplication.end()));
  EXPECT_TRUE(onlyListed.empty())
      << onlyListed.size()
      << " tuple(s) listed that are not the application's:" << Lines(onlyListed);
  EXPECT_TRUE(onlyApplication.empty())
      << onlyApplication.size()
      << " tuple(s) of the application set missing from the listing:"
      << Lines(onlyApplication);
}

// The strings of a list fontconfig hands out (and owns until FcStrListDone).
int CountStrings(FcStrList* aList) {
  int n = 0;
  if (aList) {
    while (FcStrListNext(aList)) {
      ++n;
    }
    FcStrListDone(aList);
  }
  return n;
}

// What the configuration was read from, where it looks for fonts and where it
// keeps its caches: the three places the host reaches the process through.
int ConfigFiles(FcConfig* aConfig) {
  return CountStrings(FcConfigGetConfigFiles(aConfig));
}
int FontDirs(FcConfig* aConfig) {
  return CountStrings(FcConfigGetFontDirs(aConfig));
}
int CacheDirs(FcConfig* aConfig) {
  return CountStrings(FcConfigGetCacheDirs(aConfig));
}

}  // namespace

// First on purpose: no call to StealthFcEmptyConfig here, only the hooks. The
// platform font list's constructor (and nsLookAndFeel's, before FcInit) must
// already have installed the empty configuration.
TEST(StealthFcEmptyConfig, HookedBeforeTheFontList)
{
  gfxPlatform::GetPlatform();
  ASSERT_TRUE(gfxPlatformFontList::PlatformFontList());
  FcConfig* current = FcConfigGetCurrent();
  ASSERT_TRUE(current);
  EXPECT_EQ(0, ConfigFiles(current));
  EXPECT_EQ(0, FontDirs(current));
  EXPECT_EQ(0, CacheDirs(current));
  EXPECT_EQ(0, SetCount(current, FcSetSystem));
  EXPECT_EQ(0, FcConfigGetRescanInterval(current));
  ExpectListingIsTheApplicationSet(current);
}

TEST(StealthFcEmptyConfig, EmptyAndCurrent)
{
  FcConfig* config = StealthFcEmptyConfig();
  ASSERT_TRUE(config);
  EXPECT_EQ(config, FcConfigGetCurrent());
  EXPECT_EQ(0, ConfigFiles(config));
  EXPECT_EQ(0, FontDirs(config));
  EXPECT_EQ(0, CacheDirs(config));
  EXPECT_EQ(0, SetCount(config, FcSetSystem));
  ExpectListingIsTheApplicationSet(config);
}

TEST(StealthFcEmptyConfig, IdempotentAndStaysEmpty)
{
  FcConfig* config = StealthFcEmptyConfig();
  ASSERT_TRUE(config);
  int appFonts = SetCount(config, FcSetApplication);

  EXPECT_EQ(config, StealthFcEmptyConfig());
  EXPECT_EQ(config, FcConfigGetCurrent());
  EXPECT_EQ(appFonts, SetCount(config, FcSetApplication));

  // Nothing fontconfig does by itself reloads the host's configuration.
  EXPECT_TRUE(FcInit());
  EXPECT_TRUE(FcInitBringUptoDate());
  EXPECT_TRUE(FcConfigUptoDate(nullptr));
  EXPECT_EQ(config, FcConfigGetCurrent());
  EXPECT_EQ(0, SetCount(FcConfigGetCurrent(), FcSetSystem));
  EXPECT_EQ(0, ConfigFiles(FcConfigGetCurrent()));
  EXPECT_EQ(0, FontDirs(FcConfigGetCurrent()));
  EXPECT_EQ(0, CacheDirs(FcConfigGetCurrent()));
  ExpectListingIsTheApplicationSet(FcConfigGetCurrent());
}

// The password character (StealthFcEmptyConfig.h): Windows' U+25CF whatever the
// look and feel holds. The cases call our functions with plain values, so no GDK
// entry is needed; the answer through LookAndFeel::GetPasswordCharacter is
// TestStealthPasswordCharacter.cpp.
TEST(StealthPasswordCharacterCore, BundleOnlyAnswersWindows)
{
  EXPECT_EQ(char16_t(0x25CF), kStealthWindowsPasswordCharacter);
  EXPECT_EQ(kStealthWindowsPasswordCharacter,
            StealthPasswordCharacterCore(true, u'*'));
}

// The negative control: what GTK (or the headless bullet) holds does not change
// the answer, so it is not read from the host and corrected.
TEST(StealthPasswordCharacterCore, DoesNotDependOnTheHeldCharacter)
{
  for (char16_t held : {u'*', char16_t(0x2022), char16_t(0x2731),
                        char16_t(0x25CF), char16_t(0)}) {
    EXPECT_EQ(kStealthWindowsPasswordCharacter,
              StealthPasswordCharacterCore(true, held))
        << "held U+" << std::hex << unsigned(held);
    EXPECT_EQ(kStealthWindowsPasswordCharacter, StealthPasswordCharacter(held))
        << "held U+" << std::hex << unsigned(held);
  }
}

// Outside bundle-only mode the held character is the answer (stock Firefox),
// so the two modes differ and the test fails if the condition is dropped.
TEST(StealthPasswordCharacterCore, NotBundleOnlyIsStock)
{
  EXPECT_EQ(u'*', StealthPasswordCharacterCore(false, u'*'));
  EXPECT_EQ(char16_t(0x2022), StealthPasswordCharacterCore(false, 0x2022));
  EXPECT_TRUE(StealthAnswersPasswordCharacter());
}
