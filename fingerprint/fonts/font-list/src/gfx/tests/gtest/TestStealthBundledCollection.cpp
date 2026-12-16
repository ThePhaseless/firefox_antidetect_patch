/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// Under bundle-only, a content process does not build the platform's
// collection of the bundled font files: it never reads it, and building it
// opened all 121 files twice in every content process at every launch
// (StealthBundleFontList::NeedsPlatformBundledCollection).
//
// It also holds the tests of the other bundle-only font-list functions that
// need no bundle on disk: the host substitute tables, the declared generics,
// the Windows fallback names and the face selection inside a .ttc.

#include "gtest/gtest.h"

#include <cstring>

#include "StealthBundleDWriteFile.h"
#include "SharedFontList-impl.h"
#include "StealthBundleFontList.h"
#include "TestStealthBundleHooks.h"
#include "TestStealthBundledConsolas.h"
#include "TestStealthFontListHooks.h"
#include "gfxDWriteCommon.h"
#include "gfxDWriteFontList.h"
#include "gfxFontUtils.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"
#include "mozilla/LookAndFeel.h"
#include "mozilla/Preferences.h"
#include "nsGkAtoms.h"
#include "nsString.h"
#include "nsTArray.h"

TEST(StealthBundledCollection, ContentProcessUnderBundleOnlyBuildsNone)
{
  EXPECT_FALSE(StealthBundleFontList::NeedsPlatformBundledCollection(
      /* aBundleOnly */ true, /* aIsParentProcess */ false));
}

TEST(StealthBundledCollection, ParentKeepsItForTheFontInfoLoader)
{
  EXPECT_TRUE(StealthBundleFontList::NeedsPlatformBundledCollection(true, true));
}

TEST(StealthBundledCollection, WithoutBundleOnlyEveryProcessBuildsItAsUpstream)
{
  EXPECT_TRUE(StealthBundleFontList::NeedsPlatformBundledCollection(false, false));
  EXPECT_TRUE(StealthBundleFontList::NeedsPlatformBundledCollection(false, true));
}

// The hook in CreateBundledFontsCollection skips the collection only while the
// shared list is built; the in-process fallback list builds it as before.
TEST(StealthBundledCollection, SkippedOnlyForTheSharedListOfAContentProcess)
{
  EXPECT_TRUE(StealthBundleFontList::SkipsPlatformBundledCollection(
      /* aBuildingSharedList */ true, /* aBundleOnly */ true,
      /* aIsParentProcess */ false));
  EXPECT_FALSE(StealthBundleFontList::SkipsPlatformBundledCollection(
      false, true, false));
  EXPECT_FALSE(
      StealthBundleFontList::SkipsPlatformBundledCollection(true, true, true));
  EXPECT_FALSE(
      StealthBundleFontList::SkipsPlatformBundledCollection(true, false, false));
}

TEST(StealthBundledCollection, HostSubstitutesApplyAsUpstreamWithoutBundleOnly)
{
  EXPECT_TRUE(StealthBundleFontList::UsesHostSubstitutes(false));
}

namespace {

void StealthSetGenerics(const char* aSpec) {
  mozilla::Preferences::SetCString("zoom.stealth.fonts.generics", aSpec);
}

}  // namespace

TEST(StealthFontList, ExactLangGroupBeatsDefaultWhateverTheOrder)
{
  for (const char* spec : {"serif||Times New Roman\nserif|ja|MS Mincho",
                           "serif|ja|MS Mincho\nserif||Times New Roman"}) {
    StealthSetGenerics(spec);
    nsAutoCString out;
    EXPECT_TRUE(StealthDeclaredGenericFont(mozilla::StyleGenericFontFamily::Serif,
                                           "ja", out));
    EXPECT_TRUE(out.EqualsLiteral("MS Mincho"));
    EXPECT_TRUE(StealthDeclaredGenericFont(mozilla::StyleGenericFontFamily::Serif,
                                           "x-western", out));
    EXPECT_TRUE(out.EqualsLiteral("Times New Roman"));
  }
  mozilla::Preferences::ClearUser("zoom.stealth.fonts.generics");
}

TEST(StealthFontList, EmptyDeclarationAndNonForcedGenericsDeclareNothing)
{
  nsAutoCString out;
  StealthSetGenerics("");
  EXPECT_FALSE(StealthDeclaredGenericFont(mozilla::StyleGenericFontFamily::Serif,
                                          "ja", out));
  StealthSetGenerics("serif||Times New Roman");
  EXPECT_FALSE(StealthDeclaredGenericFont(
      mozilla::StyleGenericFontFamily::Fantasy, "", out));
  EXPECT_FALSE(StealthDeclaredGenericFont(
      mozilla::StyleGenericFontFamily::MozEmoji, "", out));
  mozilla::Preferences::ClearUser("zoom.stealth.fonts.generics");
}

TEST(StealthFontList, PrependGoesToIndexZeroOnlyUnderBundleOnly)
{
  StealthSetGenerics("monospace||Consolas");
  AutoTArray<nsCString, 4> fams;
  fams.AppendElement("Courier New"_ns);
  StealthPrependDeclaredGeneric(
      false, mozilla::StyleGenericFontFamily::Monospace, "", fams);
  StealthPrependEmojiFamily(false, fams);
  ASSERT_EQ(fams.Length(), 1u);
  StealthPrependDeclaredGeneric(
      true, mozilla::StyleGenericFontFamily::Monospace, "", fams);
  StealthPrependEmojiFamily(true, fams);
  ASSERT_EQ(fams.Length(), 3u);
  EXPECT_TRUE(fams[0].EqualsLiteral("Segoe UI Emoji"));
  EXPECT_TRUE(fams[1].EqualsLiteral("Consolas"));
  EXPECT_TRUE(fams[2].EqualsLiteral("Courier New"));
  mozilla::Preferences::ClearUser("zoom.stealth.fonts.generics");
}

// font-family: system-ui is the family of the declared ui.font.menu, which
// Mozilla's GetSystemUIFontFamilies reads from LookAndFeel, and nothing else.
// Two different families of the bundle are declared in turn, so the answer can
// only be the declared one.
TEST(StealthFontList, SystemUiIsTheDeclaredMenuFontAndNothingElse)
{
  gfxPlatform::GetPlatform();
  gfxPlatformFontList* list = gfxPlatformFontList::PlatformFontList();
  ASSERT_TRUE(list);
  const auto& bundled = StealthBundleFontList::Get()->Families();
  ASSERT_GE(bundled.Length(), 2u);
  const nsCString a(bundled[bundled.Length() - 1].mName);
  const nsCString b(bundled[bundled.Length() - 2].mName);
  ASSERT_FALSE(a.Equals(b));

  auto resolve = [&](const nsCString& aMenu) {
    mozilla::Preferences::SetCString("ui.font.menu", aMenu);
    mozilla::LookAndFeel::Refresh();
    list->ClearLangGroupPrefFonts();
    AutoTArray<FamilyAndGeneric, 4> families;
    list->AddGenericFonts(nullptr, mozilla::StyleGenericFontFamily::SystemUi,
                          nsGkAtoms::x_western, families);
    nsTArray<nsCString> names;
    for (const auto& f : families) {
      if (f.mFamily.mShared) {
        names.AppendElement(nsCString(
            f.mFamily.mShared->DisplayName().AsString(list->SharedFontList())));
      } else if (f.mFamily.mUnshared) {
        names.AppendElement(f.mFamily.mUnshared->Name());
      }
    }
    return names;
  };

  nsTArray<nsCString> first = resolve(a);
  nsTArray<nsCString> second = resolve(b);
  mozilla::Preferences::ClearUser("ui.font.menu");
  mozilla::LookAndFeel::Refresh();
  list->ClearLangGroupPrefFonts();

  ASSERT_EQ(1u, first.Length()) << "system-ui resolved to more than the menu font";
  EXPECT_TRUE(first[0].Equals(a)) << first[0].get() << " for " << a.get();
  ASSERT_EQ(1u, second.Length());
  // Negative control: the other declaration gives the other family.
  EXPECT_TRUE(second[0].Equals(b)) << second[0].get() << " for " << b.get();
  EXPECT_FALSE(first[0].Equals(second[0]));
}

TEST(StealthFontList, AliasIsIdentityWhenNotBundleOnly)
{
  nsAutoCString key("helv");
  StealthApplyAlias(false, key);  // must not touch the bundle
  EXPECT_TRUE(key.EqualsLiteral("helv"));
}

TEST(StealthFallbackNames, ColorPreferredLeadsWithSegoeUIEmoji)
{
  nsTArray<const char*> list;
  StealthAppendWindowsFallbackNames(/* aPrefersColor */ true, list);
  ASSERT_EQ(list.Length(), 5u);
  EXPECT_STREQ(list[0], "Segoe UI Emoji");
  EXPECT_STREQ(list[1], "Arial");
  EXPECT_STREQ(list[2], "Segoe UI");
  EXPECT_STREQ(list[3], "Segoe UI Symbol");
  EXPECT_STREQ(list[4], "Cambria Math");
}

TEST(StealthFallbackNames, TextPresentationOmitsEmojiFace)
{
  nsTArray<const char*> list;
  StealthAppendWindowsFallbackNames(/* aPrefersColor */ false, list);
  ASSERT_EQ(list.Length(), 4u);
  EXPECT_STREQ(list[0], "Arial");
  EXPECT_STREQ(list[1], "Segoe UI");
  EXPECT_STREQ(list[2], "Segoe UI Symbol");
  EXPECT_STREQ(list[3], "Cambria Math");
}

TEST(StealthFallbackNames, AppendsAfterWhatIsAlreadyInTheList)
{
  nsTArray<const char*> list;
  list.AppendElement("Keep");
  StealthAppendWindowsFallbackNames(false, list);
  ASSERT_EQ(list.Length(), 5u);
  EXPECT_STREQ(list[0], "Keep");
}

// Face selection inside a .ttc collection (gfxFontUtils::FindSfntOffset,
// FindTableDirEntry, GetTableFromFontData with a face index): the table of the
// requested face is returned, an out-of-range face returns nothing, and a
// single-face font ignores the index.

namespace {

void TtcPutBE16(uint8_t* aDst, uint16_t aValue) {
  aDst[0] = uint8_t(aValue >> 8);
  aDst[1] = uint8_t(aValue);
}

void TtcPutBE32(uint8_t* aDst, uint32_t aValue) {
  TtcPutBE16(aDst, uint16_t(aValue >> 16));
  TtcPutBE16(aDst + 2, uint16_t(aValue));
}

// One sfnt header (12 bytes) followed by one 'name' table directory entry
// (16 bytes) at aOffset; the table itself lives at aTableOffset (4 bytes).
void TtcWriteFace(uint8_t* aBuf, uint32_t aOffset, uint32_t aTableOffset) {
  uint8_t* p = aBuf + aOffset;
  TtcPutBE32(p, 0x00010000);
  TtcPutBE16(p + 4, 1);   // numTables
  TtcPutBE16(p + 6, 16);  // searchRange
  TtcPutBE16(p + 8, 0);   // entrySelector
  TtcPutBE16(p + 10, 0);  // rangeShift
  TtcPutBE32(p + 12, TRUETYPE_TAG('n', 'a', 'm', 'e'));
  TtcPutBE32(p + 16, 0);  // checkSum
  TtcPutBE32(p + 20, aTableOffset);
  TtcPutBE32(p + 24, 4);  // length
}

constexpr uint32_t kTtcFace0 = 20;
constexpr uint32_t kTtcFace1 = 48;
constexpr uint32_t kTtcTable0 = 76;
constexpr uint32_t kTtcTable1 = 80;

// 'ttcf', version 1.0, two faces; table offsets are relative to the file start.
void TtcBuild(uint8_t (&aBuf)[84]) {
  memset(aBuf, 0, sizeof(aBuf));
  memcpy(aBuf, "ttcf", 4);
  TtcPutBE16(aBuf + 4, 1);
  TtcPutBE16(aBuf + 6, 0);
  TtcPutBE32(aBuf + 8, 2);  // numFonts
  TtcPutBE32(aBuf + 12, kTtcFace0);
  TtcPutBE32(aBuf + 16, kTtcFace1);
  TtcWriteFace(aBuf, kTtcFace0, kTtcTable0);
  TtcWriteFace(aBuf, kTtcFace1, kTtcTable1);
  memcpy(aBuf + kTtcTable0, "AAAA", 4);
  memcpy(aBuf + kTtcTable1, "BBBB", 4);
}

}  // namespace

TEST(StealthTtcFace, FindSfntOffsetPicksTheRequestedFace)
{
  uint8_t buf[84];
  TtcBuild(buf);
  EXPECT_EQ(reinterpret_cast<const void*>(gfxFontUtils::FindSfntOffset(buf, 0)),
            static_cast<const void*>(buf + kTtcFace0));
  EXPECT_EQ(reinterpret_cast<const void*>(gfxFontUtils::FindSfntOffset(buf, 1)),
            static_cast<const void*>(buf + kTtcFace1));
}

TEST(StealthTtcFace, FindSfntOffsetOutOfRangeIsNull)
{
  uint8_t buf[84];
  TtcBuild(buf);
  EXPECT_EQ(gfxFontUtils::FindSfntOffset(buf, 2), nullptr);
  EXPECT_EQ(gfxFontUtils::FindSfntOffset(buf, 0xFFFFFFFFu), nullptr);
}

TEST(StealthTtcFace, TableComesFromTheRequestedFace)
{
  uint8_t buf[84];
  TtcBuild(buf);
  const uint32_t tag = TRUETYPE_TAG('n', 'a', 'm', 'e');
  for (uint32_t face = 0; face < 2; ++face) {
    hb_blob_t* blob = gfxFontUtils::GetTableFromFontData(buf, tag, face);
    ASSERT_NE(blob, nullptr);
    unsigned int len = 0;
    const char* data = hb_blob_get_data(blob, &len);
    EXPECT_EQ(len, 4u);
    EXPECT_EQ(0, memcmp(data, face == 0 ? "AAAA" : "BBBB", 4));
    EXPECT_EQ(static_cast<const void*>(data),
              static_cast<const void*>(buf + (face == 0 ? kTtcTable0
                                                         : kTtcTable1)));
    hb_blob_destroy(blob);
  }
  EXPECT_EQ(gfxFontUtils::GetTableFromFontData(buf, tag, 2), nullptr);
  EXPECT_EQ(gfxFontUtils::FindTableDirEntry(buf, tag, 2), nullptr);
}

TEST(StealthTtcFace, SingleFaceFontIgnoresTheIndex)
{
  uint8_t buf[32];
  memset(buf, 0, sizeof(buf));
  TtcWriteFace(buf, 0, 28);
  memcpy(buf + 28, "CCCC", 4);
  const uint32_t tag = TRUETYPE_TAG('n', 'a', 'm', 'e');
  EXPECT_EQ(reinterpret_cast<const void*>(gfxFontUtils::FindSfntOffset(buf, 7)),
            static_cast<const void*>(buf));
  for (uint32_t face : {0u, 7u}) {
    hb_blob_t* blob = gfxFontUtils::GetTableFromFontData(buf, tag, face);
    ASSERT_NE(blob, nullptr);
    unsigned int len = 0;
    EXPECT_EQ(0, memcmp(hb_blob_get_data(blob, &len), "CCCC", 4));
    hb_blob_destroy(blob);
  }
  // The two-argument form still works (default face 0).
  EXPECT_NE(gfxFontUtils::FindTableDirEntry(buf, tag), nullptr);
}

// The bundle's bytes reach DirectWrite through types of OURS
// (StealthBundleDWriteFile.h): a stream that holds the blob and answers with
// pointers into it, a loader that is not Mozilla's, and one IDWriteFontFile per
// file. FontData is not involved.

using mozilla::MakeAndAddRef;
using mozilla::MakeRefPtr;

namespace {

already_AddRefed<StealthBundleFontList::FileBlob> StealthTestBlob(
    uint32_t aLength) {
  nsTArray<uint8_t> bytes;
  bytes.SetLength(aLength);
  for (uint32_t i = 0; i < aLength; ++i) {
    bytes[i] = uint8_t(i * 7 + 1);
  }
  return MakeAndAddRef<StealthBundleFontList::FileBlob>(std::move(bytes));
}

}  // namespace

TEST(StealthBundleDWrite, StreamAnswersWithPointersIntoTheBlob)
{
  RefPtr<StealthBundleFontList::FileBlob> blob = StealthTestBlob(64);
  RefPtr<StealthBundleFontStream> stream = new StealthBundleFontStream(blob);
  UINT64 size = 0;
  ASSERT_EQ(S_OK, stream->GetFileSize(&size));
  EXPECT_EQ(64u, size);
  const void* start = nullptr;
  void* context = reinterpret_cast<void*>(1);
  ASSERT_EQ(S_OK, stream->ReadFileFragment(&start, 8, 16, &context));
  // Zero copy: the very pointer of the mapping (or of the cache's buffer).
  EXPECT_EQ(blob->Data() + 8, static_cast<const uint8_t*>(start));
  EXPECT_EQ(nullptr, context);
  // The last byte is in, one past it is not.
  EXPECT_EQ(S_OK, stream->ReadFileFragment(&start, 60, 4, &context));
  EXPECT_EQ(E_FAIL, stream->ReadFileFragment(&start, 60, 5, &context));
  EXPECT_EQ(E_FAIL, stream->ReadFileFragment(&start, 65, 0, &context));
  EXPECT_EQ(S_OK, stream->ReadFileFragment(&start, 64, 0, &context));
}

// Mozilla's stream tests `fileOffset + fragmentSize > length` on two UINT64,
// which wraps: this offset and size sum to 2 and would be taken as inside.
TEST(StealthBundleDWrite, StreamBoundsCheckCannotWrap)
{
  RefPtr<StealthBundleFontList::FileBlob> blob = StealthTestBlob(64);
  RefPtr<StealthBundleFontStream> stream = new StealthBundleFontStream(blob);
  const UINT64 offset = UINT64_MAX - 1;
  const UINT64 size = 4;
  // Negative control: the naive test accepts it.
  ASSERT_LE(offset + size, UINT64(64));
  const void* start = reinterpret_cast<const void*>(1);
  void* context = nullptr;
  EXPECT_EQ(E_FAIL, stream->ReadFileFragment(&start, offset, size, &context));
  EXPECT_EQ(nullptr, start);
  EXPECT_FALSE(StealthBundleFontStream::FragmentFits(64, offset, size));
  EXPECT_FALSE(StealthBundleFontStream::FragmentFits(64, 0, UINT64_MAX));
  EXPECT_TRUE(StealthBundleFontStream::FragmentFits(64, 0, 64));
}

TEST(StealthBundleDWrite, FileIsMadeThroughOurLoaderAndOneStreamPerBlob)
{
  gfxPlatform::GetPlatform();  // DirectWrite's factory
  RefPtr<StealthBundleFontList::FileBlob> blob = StealthTestBlob(64);
  RefPtr<IDWriteFontFile> first = StealthCreateBundleFontFile(blob);
  RefPtr<IDWriteFontFile> second = StealthCreateBundleFontFile(blob);
  ASSERT_TRUE(first);
  ASSERT_TRUE(second);

  RefPtr<IDWriteFontFileLoader> loader;
  ASSERT_EQ(S_OK, first->GetLoader(getter_AddRefs(loader)));
  // The loader is ours, not Mozilla's: the old entry went through
  // gfxDWriteFontFileLoader.
  EXPECT_EQ(static_cast<IDWriteFontFileLoader*>(
                StealthBundleFontLoader::Instance()),
            loader.get());
  EXPECT_NE(gfxDWriteFontFileLoader::Instance(), loader.get());

  const void* key1 = nullptr;
  const void* key2 = nullptr;
  UINT32 keySize1 = 0;
  UINT32 keySize2 = 0;
  ASSERT_EQ(S_OK, first->GetReferenceKey(&key1, &keySize1));
  ASSERT_EQ(S_OK, second->GetReferenceKey(&key2, &keySize2));
  ASSERT_EQ(sizeof(uint64_t), keySize1);
  ASSERT_EQ(keySize1, keySize2);
  EXPECT_EQ(0, memcmp(key1, key2, keySize1));

  RefPtr<IDWriteFontFileStream> s1;
  RefPtr<IDWriteFontFileStream> s2;
  ASSERT_EQ(S_OK, loader->CreateStreamFromKey(key1, keySize1,
                                              getter_AddRefs(s1)));
  ASSERT_EQ(S_OK, loader->CreateStreamFromKey(key2, keySize2,
                                              getter_AddRefs(s2)));
  // One stream per FILE: the table is bounded by the manifest's files.
  EXPECT_EQ(s1.get(), s2.get());

  const void* start = nullptr;
  void* context = nullptr;
  ASSERT_EQ(S_OK, s1->ReadFileFragment(&start, 3, 8, &context));
  EXPECT_EQ(blob->Data() + 3, static_cast<const uint8_t*>(start));
  s1->ReleaseFileFragment(context);

  // A key that is not one of ours, and a key of the wrong size, are refused.
  uint64_t missing = 0;
  RefPtr<IDWriteFontFileStream> none;
  EXPECT_EQ(E_FAIL, loader->CreateStreamFromKey(&missing, sizeof(missing),
                                                getter_AddRefs(none)));
  EXPECT_EQ(E_INVALIDARG,
            loader->CreateStreamFromKey(&missing, 4, getter_AddRefs(none)));
  EXPECT_EQ(nullptr, none.get());
}

TEST(StealthBundleDWrite, NoFileForAnEmptyOrMissingBlob)
{
  gfxPlatform::GetPlatform();
  EXPECT_EQ(nullptr, StealthCreateBundleFontFile(nullptr).take());
  RefPtr<StealthBundleFontList::FileBlob> empty = StealthTestBlob(0);
  EXPECT_EQ(nullptr, StealthCreateBundleFontFile(empty).take());
}

static size_t StealthOneByteEach(const void*) { return 1; }

// The entry of a bundled face is built on our file and no Mozilla stream:
// everything Mozilla does with the stream of an entry is null-safe, and the
// memory reporter must not crash on it.
TEST(StealthBundleDWrite, EntryOnOurFileAnalysesAndReportsItsSize)
{
  gfxPlatform::GetPlatform();
  nsCString tried;
  RefPtr<FontData> data = StealthLoadBundledConsolas(tried);
  ASSERT_TRUE(data) << "the bundled consola7_00.ttf could not be read; looked"
                    << " at:" << tried.get();
  nsTArray<uint8_t> bytes;
  bytes.AppendElements(data->Data(), data->Length());
  RefPtr<StealthBundleFontList::FileBlob> blob =
      MakeAndAddRef<StealthBundleFontList::FileBlob>(std::move(bytes));
  RefPtr<IDWriteFontFile> fontFile = StealthCreateBundleFontFile(blob);
  ASSERT_TRUE(fontFile);

  BOOL supported = FALSE;
  DWRITE_FONT_FILE_TYPE fileType;
  DWRITE_FONT_FACE_TYPE faceType;
  UINT32 numFaces = 0;
  ASSERT_EQ(S_OK, fontFile->Analyze(&supported, &fileType, &faceType, &numFaces));
  EXPECT_TRUE(supported);
  EXPECT_EQ(1u, numFaces);

  RefPtr entry = MakeRefPtr<gfxDWriteFontEntry>(
      "StealthBundleDWriteConsolas"_ns, fontFile,
      static_cast<gfxDWriteFontFileStream*>(nullptr),
      mozilla::WeightRange(mozilla::FontWeight::NORMAL),
      mozilla::WidthRange(mozilla::FontWidth::NORMAL),
      mozilla::SlantStyleRange(mozilla::FontSlantStyle::NORMAL));
  // The constructor with a stream marks it a data font, which is what the
  // bundle's cmap publication needs.
  EXPECT_TRUE(entry->IsUserFont());
  (void)entry->ComputedSizeOfExcludingThis(StealthOneByteEach);
}
