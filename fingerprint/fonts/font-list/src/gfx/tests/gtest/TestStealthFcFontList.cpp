/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The fontconfig half of the bundle-only font list (Linux only): the helpers
// take an FcPattern*, so no browser window is needed. Each case asserts the
// behaviour the code had inline in gfxFcPlatformFontList.cpp before it moved
// into StealthFcFontList.

#include "gtest/gtest.h"

#include <fontconfig/fontconfig.h>

#include <map>
#include <string>
#include <utility>

#include "SharedFontList-impl.h"
#include "StealthBundleFTFace.h"
#include "StealthBundleFontList.h"
#include "StealthFcFontList.h"
#include "StealthFontListHooks.h"
#include "TestStealthBundleHooks.h"
#include "TestStealthFontListHooks.h"
#include "TestStealthBundledConsolas.h"
#include "gfxFontUtils.h"
#include "gfxPlatform.h"
#include "gfxPlatformFontList.h"
#include "mozilla/Preferences.h"
#include "mozilla/gfx/2D.h"
#include "nsIMemoryReporter.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsXULAppAPI.h"

using mozilla::Preferences;

namespace {

const char* const kFcPrefs[] = {
    "zoom.stealth.text.freetype_hintstyle",
    "zoom.stealth.text.freetype_antialias",
};

// Back to stock Firefox (-1, nothing declared), whatever the test did.
struct RestoreFcStock {
  ~RestoreFcStock() {
    for (const char* name : kFcPrefs) {
      Preferences::ClearUser(name);
    }
  }
};

struct ScopedFcPattern {
  ScopedFcPattern() : mPattern(FcPatternCreate()) {}
  ~ScopedFcPattern() { FcPatternDestroy(mPattern); }
  FcPattern* mPattern;
};

}  // namespace

TEST(StealthFcFontList, DeclareFontFile)
{
  ScopedFcPattern p;
  StealthDeclareFontFile(p.mPattern, nullptr, 3);
  StealthDeclareFontFile(p.mPattern, "", 3);
  FcChar8* file = nullptr;
  int index = -1;
  EXPECT_EQ(FcResultNoMatch,
            FcPatternGetString(p.mPattern, FC_FILE, 0, &file));
  EXPECT_EQ(FcResultNoMatch,
            FcPatternGetInteger(p.mPattern, FC_INDEX, 0, &index));

  StealthDeclareFontFile(p.mPattern, "/x/a.ttc", 2);
  ASSERT_EQ(FcResultMatch, FcPatternGetString(p.mPattern, FC_FILE, 0, &file));
  EXPECT_STREQ("/x/a.ttc", reinterpret_cast<const char*>(file));
  ASSERT_EQ(FcResultMatch,
            FcPatternGetInteger(p.mPattern, FC_INDEX, 0, &index));
  EXPECT_EQ(2, index);
}

TEST(StealthFcFontList, TextOptions)
{
  RestoreFcStock restore;
  FcBool hinting = FcFalse;
  int hintstyle = -1;
  FcBool antialias = FcFalse;

  Preferences::SetInt("zoom.stealth.text.freetype_hintstyle", FC_HINT_NONE);
  {
    ScopedFcPattern p;
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetInteger(p.mPattern, FC_HINT_STYLE, 0, &hintstyle));
    EXPECT_EQ(FC_HINT_NONE, hintstyle);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetBool(p.mPattern, FC_HINTING, 0, &hinting));
    EXPECT_EQ(FcFalse, hinting);
  }
  Preferences::SetInt("zoom.stealth.text.freetype_hintstyle", FC_HINT_SLIGHT);
  {
    // The declaration replaces what the host configuration put there.
    ScopedFcPattern p;
    FcPatternAddInteger(p.mPattern, FC_HINT_STYLE, FC_HINT_FULL);
    FcPatternAddBool(p.mPattern, FC_HINTING, FcFalse);
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetInteger(p.mPattern, FC_HINT_STYLE, 0, &hintstyle));
    EXPECT_EQ(FC_HINT_SLIGHT, hintstyle);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetBool(p.mPattern, FC_HINTING, 0, &hinting));
    EXPECT_EQ(FcTrue, hinting);
  }
  Preferences::SetInt("zoom.stealth.text.freetype_hintstyle", -1);
  {
    // Not declared: the host value stays.
    ScopedFcPattern p;
    FcPatternAddInteger(p.mPattern, FC_HINT_STYLE, FC_HINT_FULL);
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetInteger(p.mPattern, FC_HINT_STYLE, 0, &hintstyle));
    EXPECT_EQ(FC_HINT_FULL, hintstyle);
  }

  Preferences::SetInt("zoom.stealth.text.freetype_antialias", 0);
  {
    ScopedFcPattern p;
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetBool(p.mPattern, FC_ANTIALIAS, 0, &antialias));
    EXPECT_EQ(FcFalse, antialias);
  }
  Preferences::SetInt("zoom.stealth.text.freetype_antialias", 1);
  {
    ScopedFcPattern p;
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetBool(p.mPattern, FC_ANTIALIAS, 0, &antialias));
    EXPECT_EQ(FcTrue, antialias);
  }
  Preferences::SetInt("zoom.stealth.text.freetype_antialias", -1);
  {
    ScopedFcPattern p;
    FcPatternAddBool(p.mPattern, FC_ANTIALIAS, FcFalse);
    StealthDeclareTextOptions(p.mPattern);
    ASSERT_EQ(FcResultMatch,
              FcPatternGetBool(p.mPattern, FC_ANTIALIAS, 0, &antialias));
    EXPECT_EQ(FcFalse, antialias);
  }
}

// AddPatternToFontList and InitFontListForPlatform.
TEST(StealthFcFontList, PatternWithoutFamily)
{
  RefPtr<gfxFontconfigFontFamily> none;
  EXPECT_TRUE(StealthDropPatternWithoutFamily(none));
  RefPtr<gfxFontconfigFontFamily> family =
      new gfxFontconfigFontFamily("family"_ns, FontVisibility::Base);
  EXPECT_FALSE(StealthDropPatternWithoutFamily(family));
}

TEST(StealthFcFontList, SkipsSystemFontSet)
{
  EXPECT_TRUE(StealthSkipsSystemFontSet(nullptr));
}

// A page's screenshot goes to the parent as a font file and an index, and the
// parent makes the font again from them with
// Factory::CreateUnscaledFontFromFontDescriptor. For a file of the bundle
// manifest the font is made from that path and index (StealthBundleUnscaledFont
// through the hook in Factory.cpp); fontconfig is not asked, so the bundle
// does not have to be one of its application fonts. Any other path goes to
// fontconfig's lookup, which on the empty configuration matches nothing.
//
// This suite runs in the process of the gtests, which is the parent
// (XRE_IsParentProcess, asserted below), and bundle-only is not a mode to enter:
// gfxPlatformFontList sets it in its constructor, in every process of this
// build. What the test needs is the font list built, and
// gfxPlatform::GetPlatform() builds it through the same InitFontList the
// product runs.
namespace {

struct BundleFace {
  nsCString mFile;  // the name in the manifest
  nsCString mPath;  // where the bundle puts it: <GRE>/fonts/<name>
  uint32_t mIndex;
};

class StealthFcBundleFonts : public ::testing::Test {
 protected:
  static void SetUpTestSuite() {
    gfxPlatform::GetPlatform();
    // Waits for the font list, if it is built on its own thread.
    gfxPlatformFontList::PlatformFontList();
  }

  static nsTArray<BundleFace> BundleFaces(nsCString& aUnresolved) {
    nsTArray<BundleFace> out;
    StealthBundleFontList* bundle = StealthBundleFontList::Get();
    for (const auto& family : bundle->Families()) {
      nsTArray<mozilla::fontlist::Face::InitData> faces;
      bundle->GetFaces(family.mName, faces);
      for (const auto& face : faces) {
        BundleFace f;
        f.mFile = face.mDescriptor;
        f.mIndex = face.mIndex;
        if (!StealthBundleFontList::GetFacePath(f.mFile, f.mPath)) {
          aUnresolved.AppendPrintf(" %s", f.mFile.get());
          continue;
        }
        out.AppendElement(std::move(f));
      }
    }
    return out;
  }
};

}  // namespace

TEST_F(StealthFcBundleFonts, TheFontOfAFileOfTheBundleIsMadeFromThatFile)
{
  using mozilla::gfx::UnscaledFontFontconfig;

  ASSERT_TRUE(XRE_IsParentProcess());
  gfxPlatformFontList* list = gfxPlatformFontList::PlatformFontList();
  ASSERT_TRUE(list);
  ASSERT_TRUE(list->StealthBundleOnly());

  nsCString unresolved;
  nsTArray<BundleFace> faces = BundleFaces(unresolved);
  ASSERT_TRUE(unresolved.IsEmpty()) << "no path in <GRE>/fonts for:"
                                    << unresolved.get();
  ASSERT_FALSE(faces.IsEmpty());

  // A file with one face in the manifest has no other index to be taken for.
  // A collection (.ttc) names several faces, and which of them fontconfig
  // answers with is not this test's question; its file is.
  std::map<std::string, int> facesOfFile;
  for (const auto& f : faces) {
    ++facesOfFile[f.mPath.get()];
  }

  size_t wrongFile = 0, wrongIndex = 0, none = 0;
  nsCString firstWrong;
  for (const auto& f : faces) {
    RefPtr<mozilla::gfx::UnscaledFont> font =
        mozilla::gfx::Factory::CreateUnscaledFontFromFontDescriptor(
            mozilla::gfx::FontType::FONTCONFIG,
            reinterpret_cast<const uint8_t*>(f.mPath.get()), f.mPath.Length(),
            f.mIndex);
    if (!font) {
      ++none;
      continue;
    }
    ASSERT_TRUE(font->GetType() == mozilla::gfx::FontType::FONTCONFIG);
    auto* fc = static_cast<UnscaledFontFontconfig*>(font.get());
    if (fc->GetFile() != f.mPath.get()) {
      if (!wrongFile++) {
        firstWrong.AppendPrintf("%s became %s", f.mPath.get(),
                                fc->GetFile().c_str());
      }
    } else if (facesOfFile[f.mPath.get()] == 1 && fc->GetIndex() != f.mIndex) {
      ++wrongIndex;
    }
  }
  EXPECT_EQ(0u, none) << "faces fontconfig did not answer for";
  EXPECT_EQ(0u, wrongFile) << "of " << faces.Length()
                           << " faces of the bundle the parent made from "
                              "another file; the first: "
                           << firstWrong.get();
  EXPECT_EQ(0u, wrongIndex);
}

// The other question, apart from the file: a collection (.ttc) holds several
// faces, and the descriptor of one is the path and the index of that face. The
// parent has to make the face it was told (Cambria Math is index 1 of
// cambria.ttc, not Cambria), or WebRender draws another face of the file.
TEST_F(StealthFcBundleFonts, EachFaceOfACollectionIsMadeWithItsOwnIndex)
{
  using mozilla::gfx::UnscaledFontFontconfig;

  ASSERT_TRUE(XRE_IsParentProcess());
  ASSERT_TRUE(gfxPlatformFontList::PlatformFontList());

  nsCString unresolved;
  nsTArray<BundleFace> faces = BundleFaces(unresolved);
  ASSERT_TRUE(unresolved.IsEmpty()) << "no path in <GRE>/fonts for:"
                                    << unresolved.get();

  std::map<std::string, int> facesOfFile;
  for (const auto& f : faces) {
    ++facesOfFile[f.mPath.get()];
  }

  size_t collectionFaces = 0, wrong = 0;
  nsCString report;
  for (const auto& f : faces) {
    if (facesOfFile[f.mPath.get()] < 2) {
      continue;
    }
    ++collectionFaces;
    RefPtr<mozilla::gfx::UnscaledFont> font =
        mozilla::gfx::Factory::CreateUnscaledFontFromFontDescriptor(
            mozilla::gfx::FontType::FONTCONFIG,
            reinterpret_cast<const uint8_t*>(f.mPath.get()), f.mPath.Length(),
            f.mIndex);
    if (!font) {
      ++wrong;
      report.AppendPrintf("\n  %s index %u: no font", f.mFile.get(), f.mIndex);
      continue;
    }
    ASSERT_TRUE(font->GetType() == mozilla::gfx::FontType::FONTCONFIG);
    auto* fc = static_cast<UnscaledFontFontconfig*>(font.get());
    if (fc->GetFile() != f.mPath.get()) {
      ++wrong;
      report.AppendPrintf("\n  %s index %u: came back from the file %s",
                          f.mFile.get(), f.mIndex, fc->GetFile().c_str());
    } else if (fc->GetIndex() != f.mIndex) {
      ++wrong;
      report.AppendPrintf("\n  %s: expected index %u, got index %u",
                          f.mFile.get(), f.mIndex, fc->GetIndex());
    }
  }
  // The bundle has collections (cambria.ttc, msgothic.ttc, ...): none
  // would make the loop above prove nothing.
  ASSERT_GT(collectionFaces, 0u);
  EXPECT_EQ(0u, wrong) << wrong << " of " << collectionFaces
                       << " faces of collections were not made as asked:"
                       << report.get();
}

// The hooks of the font list that read the manifest (the Linux gtest run has the
// bundle, as the two tests above need it).
// The manifest carries the aliases, so the host substitute tables are not read.
TEST_F(StealthFcBundleFonts, SkipsHostSubstitutes)
{
  EXPECT_TRUE(StealthSkipsHostSubstitutes(nullptr));
}

// An alias of the manifest (the `A|Helv|Microsoft Sans Serif` record) becomes
// its target, lowercased, through the overload the hook calls.
TEST_F(StealthFcBundleFonts, AliasOfTheManifestIsApplied)
{
  nsAutoCString key("helv"_ns);
  StealthApplyAlias(gfxPlatformFontList::PlatformFontList(), key);
  EXPECT_STREQ(key.get(), "microsoft sans serif");
}

TEST_F(StealthFcBundleFonts, FacesForFamilyComeFromTheManifest)
{
  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  ASSERT_FALSE(bundle->Families().IsEmpty());
  gfxPlatformFontList* list = gfxPlatformFontList::PlatformFontList();
  ASSERT_TRUE(list);
  ASSERT_TRUE(list->SharedFontList());
  mozilla::fontlist::Family* family = nullptr;
  {
    nsTArray<FamilyAndGeneric> families;
    ASSERT_TRUE(list->FindAndAddFamilies(
        nullptr, mozilla::StyleGenericFontFamily::None,
        nsCString(bundle->Families()[0].mName), &families,
        gfxPlatformFontList::FindFamiliesFlags(0)));
    family = families[0].mFamily.mShared;
  }
  ASSERT_TRUE(family);
  nsTArray<mozilla::fontlist::Face::InitData> faces;
  EXPECT_TRUE(StealthFacesForFamily(list, family, faces));
  EXPECT_FALSE(faces.IsEmpty());
}

TEST_F(StealthFcBundleFonts, CommonFallbackIsTheManifestList)
{
  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  nsTArray<const char*> expected;
  ASSERT_TRUE(bundle->GetCommonFallback(int16_t(mozilla::intl::Script::LATIN),
                                        false, false, expected));
  ASSERT_FALSE(expected.IsEmpty());
  nsTArray<const char*> list;
  list.AppendElement("Platform");
  StealthReplaceCommonFallbackFonts(gfxPlatformFontList::PlatformFontList(),
                                    'a', mozilla::intl::Script::LATIN,
                                    FontPresentation::Any, list);
  ASSERT_EQ(expected.Length(), list.Length());
  for (size_t i = 0; i < expected.Length(); ++i) {
    EXPECT_STREQ(expected[i], list[i]);
  }
}

namespace {

class StealthCountingReport final : public nsIHandleReportCallback {
 public:
  NS_DECL_ISUPPORTS

  explicit StealthCountingReport(nsTArray<nsCString>& aPaths)
      : mPaths(aPaths) {}

  NS_IMETHOD Callback(const nsACString& aProcess, const nsACString& aPath,
                      int32_t aKind, int32_t aUnits, int64_t aAmount,
                      const nsACString& aDescription,
                      nsISupports* aData) override {
    mPaths.AppendElement(nsCString(aPath));
    return NS_OK;
  }

 private:
  ~StealthCountingReport() = default;
  nsTArray<nsCString>& mPaths;
};

NS_IMPL_ISUPPORTS(StealthCountingReport, nsIHandleReportCallback)

}  // namespace

// about:memory: the bundled font files are reported (the heap entry always; the
// mapped one only when a file is mapped), and nothing else is.
TEST_F(StealthFcBundleFonts, ReportBundleFiles)
{
  nsTArray<nsCString> paths;
  RefPtr<StealthCountingReport> report = new StealthCountingReport(paths);
  StealthReportBundleFiles(report, nullptr);
  ASSERT_FALSE(paths.IsEmpty());
  EXPECT_TRUE(paths[0].EqualsLiteral("explicit/gfx/font-bundle-files"));
  for (const auto& path : paths) {
    EXPECT_TRUE(path.EqualsLiteral("explicit/gfx/font-bundle-files") ||
                path.EqualsLiteral("font-bundle-files-mapped"))
        << path.get();
  }
}

// gfxTextRun.cpp: gfxFontGroup::FindFallbackFaceForChar asks the same predicate
// as GlobalFontFallback; it never defers, whatever the async pref says.
TEST_F(StealthFcBundleFonts, FallbackNeverDefers)
{
  EXPECT_FALSE(StealthFallbackMayDefer(true));
  EXPECT_FALSE(StealthFallbackMayDefer(false));
}

// ---------------------------------------------------------------------------
// The bundle's faces are opened over the mapping by a stream of OURS
// (StealthBundleFTFace.h) and have a path and no FontData: Mozilla's own
// by-file branches run for them (table reads, CloneFace, CreateFontInstance).
// ---------------------------------------------------------------------------

namespace {

using mozilla::gfx::SharedFTFace;

struct BundledEntry {
  RefPtr<gfxFontconfigFontEntry> mEntry;
  nsCString mFile;
  nsCString mPath;
  uint32_t mIndex = 0;
};

// An entry made by the bundle-only door (StealthCreateBundleFontEntry) for
// EVERY face of the shared list, which is the manifest's. aWhy collects the
// faces that gave no entry.
void MakeEveryBundledEntry(nsTArray<BundledEntry>& aOut, nsCString& aWhy) {
  gfxPlatformFontList* pfl = gfxPlatformFontList::PlatformFontList();
  mozilla::fontlist::FontList* list = pfl->SharedFontList();
  if (!list) {
    aWhy.Append(" no shared font list");
    return;
  }
  for (uint32_t i = 0; i < list->NumFamilies(); i++) {
    mozilla::fontlist::Family* family = &list->Families()[i];
    mozilla::fontlist::Pointer* faces = family->Faces(list);
    for (uint32_t j = 0; faces && j < family->NumFaces(); j++) {
      auto* face = faces[j].ToPtr<mozilla::fontlist::Face>(list);
      if (!face) {
        continue;
      }
      BundledEntry b;
      b.mFile = face->mDescriptor.AsString(list);
      b.mIndex = face->mIndex;
      RefPtr<gfxFontEntry> fe = StealthCreateBundleFontEntry(face, family, list);
      if (!fe || !StealthBundleFontList::GetFacePath(b.mFile, b.mPath)) {
        aWhy.AppendPrintf(" %s#%u", b.mFile.get(), b.mIndex);
        continue;
      }
      b.mEntry = static_cast<gfxFontconfigFontEntry*>(fe.get());
      aOut.AppendElement(std::move(b));
    }
  }
}

}  // namespace

// Every table of every face of the bundle, and one tag no font has: the bytes
// the face answers now (FreeType and HarfBuzz, by face index, from the file)
// are the bytes the old path answered (the table directory read on the
// mapping), and the question "is there this table" gets the same answer. A
// zero-length directory entry is the one place the two differ (the old path
// answered a blob of length 0, FreeType's size test says "no table"), and the
// bundle has one (monbaiti.ttf, fpgm): an empty table is an absent one for
// every reader (FreeType reads the hinting tables from its own stream; no
// Gecko code asks for fpgm), so the two answers are the same table.
TEST_F(StealthFcBundleFonts, EveryFaceAnswersTheTablesTheOldPathAnswered)
{
  nsTArray<BundledEntry> entries;
  nsCString why;
  MakeEveryBundledEntry(entries, why);
  EXPECT_TRUE(why.IsEmpty()) << "no entry for:" << why.get();
  nsCString unresolved;
  ASSERT_EQ(BundleFaces(unresolved).Length(), entries.Length());
  ASSERT_FALSE(entries.IsEmpty());

  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  const uint32_t kAbsent = TRUETYPE_TAG('z', 'z', 'z', 'z');
  size_t tablesCompared = 0;
  size_t different = 0;
  nsCString report;
  for (const BundledEntry& e : entries) {
    RefPtr<StealthBundleFontList::FileBlob> blob = bundle->GetFaceBlob(e.mFile);
    ASSERT_TRUE(blob) << e.mFile.get();
    const mozilla::SFNTHeader* header =
        StealthFindSfntOffset(blob->Data(), e.mIndex);
    ASSERT_TRUE(header) << e.mFile.get();
    const uint32_t numTables = header->numTables;
    const auto* dir =
        reinterpret_cast<const mozilla::TableDirEntry*>(header + 1);
    nsTArray<uint32_t> tags;
    nsTArray<uint32_t> emptyTags;
    for (uint32_t t = 0; t < numTables; ++t) {
      if (uint32_t(dir[t].length) == 0) {
        emptyTags.AppendElement(uint32_t(dir[t].tag));
      }
      tags.AppendElement(uint32_t(dir[t].tag));
    }
    tags.AppendElement(kAbsent);

    for (uint32_t tag : tags) {
      hb_blob_t* oldBlob =
          StealthGetTableFromFontData(blob->Data(), tag, e.mIndex);
      hb_blob_t* newBlob = e.mEntry->GetFontTable(tag);
      if (emptyTags.Contains(tag)) {
        // Empty in the directory: the old path's blob has no bytes and the new
        // path has no table; neither has a byte a reader could use.
        unsigned int oldLen = 0;
        unsigned int newLen = 0;
        if (oldBlob) {
          hb_blob_get_data(oldBlob, &oldLen);
        }
        if (newBlob) {
          hb_blob_get_data(newBlob, &newLen);
        }
        const bool same = oldLen == 0 && newLen == 0;
        if (!same && !different++) {
          report.AppendPrintf("%s#%u empty tag %08x", e.mFile.get(), e.mIndex, tag);
        }
        if (oldBlob) {
          hb_blob_destroy(oldBlob);
        }
        if (newBlob) {
          hb_blob_destroy(newBlob);
        }
        continue;
      }
      const bool oldHas = !!oldBlob;
      bool same = oldHas == !!newBlob && oldHas == e.mEntry->HasFontTable(tag);
      if (same && oldBlob) {
        unsigned int oldLen = 0;
        unsigned int newLen = 0;
        const char* oldData = hb_blob_get_data(oldBlob, &oldLen);
        const char* newData = hb_blob_get_data(newBlob, &newLen);
        same = oldLen == newLen && !memcmp(oldData, newData, oldLen);
        ++tablesCompared;
      }
      if (!same && !different++) {
        report.AppendPrintf("%s#%u tag %08x", e.mFile.get(), e.mIndex, tag);
      }
      if (oldBlob) {
        hb_blob_destroy(oldBlob);
      }
      if (newBlob) {
        hb_blob_destroy(newBlob);
      }
    }
    // Negative control inside the loop: the absent tag is absent for both.
    EXPECT_FALSE(e.mEntry->HasFontTable(kAbsent));
  }
  EXPECT_EQ(0u, different) << "the first: " << report.get();
  EXPECT_GT(tablesCompared, entries.Length() * 5);
}

// Each bundled face is opened over the file's mapping, with no FontData, a
// Unicode (or symbol) charmap, its path as the filename and in its pattern.
TEST_F(StealthFcBundleFonts, EveryFaceIsOpenedOverTheMappingWithItsPath)
{
  nsTArray<BundledEntry> entries;
  nsCString why;
  MakeEveryBundledEntry(entries, why);
  EXPECT_TRUE(why.IsEmpty()) << "no entry for:" << why.get();
  ASSERT_FALSE(entries.IsEmpty());

  StealthBundleFontList* bundle = StealthBundleFontList::Get();
  for (const BundledEntry& e : entries) {
    SharedFTFace* ft = e.mEntry->GetFTFace();
    ASSERT_TRUE(ft) << e.mFile.get();
    // No FontData: Mozilla's file branches run (red on the old path, where the
    // face carried a lent FontData).
    EXPECT_EQ(nullptr, ft->GetFontData().get()) << e.mFile.get();
    RefPtr<StealthBundleFontList::FileBlob> blob = bundle->GetFaceBlob(e.mFile);
    ASSERT_TRUE(blob);
    FT_Face face = ft->GetFace();
    ASSERT_TRUE(face);
    // Zero copy: the stream of the face points at the mapping itself.
    ASSERT_TRUE(face->stream);
    EXPECT_EQ(static_cast<const void*>(blob->Data()),
              static_cast<const void*>(face->stream->base))
        << e.mFile.get();
    ASSERT_TRUE(face->charmap) << e.mFile.get();
    EXPECT_TRUE(face->charmap->encoding == FT_ENCODING_UNICODE ||
                face->charmap->encoding == FT_ENCODING_MS_SYMBOL)
        << e.mFile.get();
    ASSERT_TRUE(ft->GetFilename());
    EXPECT_STREQ(e.mPath.get(), ft->GetFilename());
    EXPECT_EQ(int(e.mIndex), ft->GetFaceIndex());

    // The pattern has FC_FILE and FC_INDEX: Mozilla's CreateFontInstance
    // reads them for a face with no FontData and gives up without them.
    FcChar8* file = nullptr;
    int index = -1;
    ASSERT_EQ(FcResultMatch,
              FcPatternGetString(e.mEntry->GetPattern(), FC_FILE, 0, &file))
        << e.mFile.get();
    EXPECT_STREQ(e.mPath.get(), reinterpret_cast<const char*>(file));
    ASSERT_EQ(FcResultMatch,
              FcPatternGetInteger(e.mEntry->GetPattern(), FC_INDEX, 0, &index));
    EXPECT_EQ(int(e.mIndex), index);
  }
}

// A face with no FontData is cloned from its file (SharedFTFace::CloneFace has
// two sources and ours is the filename): the clone of every variable face of
// the bundle (Bahnschrift) is a face, with the same charmap encoding and the
// same glyph for the characters tried.
TEST_F(StealthFcBundleFonts, CloneFaceOfAVariableFaceKeepsTheCharmapAndTheGlyphs)
{
  nsTArray<BundledEntry> entries;
  nsCString why;
  MakeEveryBundledEntry(entries, why);
  ASSERT_FALSE(entries.IsEmpty());

  const FT_ULong kChars[] = {0x20, 0x30, 0x41, 0x61, 0x7a, 0xe9, 0x3a9, 0x20ac};
  size_t variable = 0;
  bool sawBahnschrift = false;
  for (const BundledEntry& e : entries) {
    SharedFTFace* ft = e.mEntry->GetFTFace();
    ASSERT_TRUE(ft);
    FT_Face face = ft->GetFace();
    if (!FT_HAS_MULTIPLE_MASTERS(face)) {
      continue;
    }
    ++variable;
    if (e.mFile.Find("bahnschrift") != kNotFound) {
      sawBahnschrift = true;
    }
    RefPtr<SharedFTFace> clone = ft->CloneFace();
    ASSERT_TRUE(clone) << e.mFile.get();
    FT_Face cloned = clone->GetFace();
    ASSERT_TRUE(cloned);
    ASSERT_TRUE(face->charmap && cloned->charmap) << e.mFile.get();
    EXPECT_EQ(face->charmap->encoding, cloned->charmap->encoding)
        << e.mFile.get();
    for (FT_ULong c : kChars) {
      EXPECT_EQ(FT_Get_Char_Index(face, c), FT_Get_Char_Index(cloned, c))
          << e.mFile.get() << " U+" << std::hex << c;
    }
  }
  EXPECT_GT(variable, 0u) << "the bundle has variable faces (Bahnschrift)";
  EXPECT_TRUE(sawBahnschrift);
}

// ---------------------------------------------------------------------------
// StealthCreateBundleSharedFTFace on a blob of the gtest's own: the lifetime of
// the bytes is the lifetime of the face (the face's FT_Generic holds one
// reference, its finalizer drops it), and every refusal leaves the blob's
// references as they were.
// ---------------------------------------------------------------------------

namespace {

already_AddRefed<StealthBundleFontList::FileBlob> BlobOfConsolas(
    nsCString& aTried) {
  RefPtr<FontData> data = StealthLoadBundledConsolas(aTried);
  if (!data) {
    return nullptr;
  }
  nsTArray<uint8_t> bytes;
  bytes.AppendElements(data->Data(), data->Length());
  return mozilla::MakeAndAddRef<StealthBundleFontList::FileBlob>(
      std::move(bytes));
}

// References held on aBlob now, the caller's included. AddRef and Release
// return the count after their own step.
int32_t RefCountOf(StealthBundleFontList::FileBlob* aBlob) {
  const int32_t withProbe = int32_t(aBlob->AddRef());
  aBlob->Release();
  return withProbe - 1;
}

}  // namespace

TEST(StealthBundleFTFace, TheFaceSurvivesTheCallerDroppingItsBlob)
{
  gfxPlatform::GetPlatform();  // the FreeType library
  nsCString tried;
  // The test's own reference: the count it reads is the face's share on top.
  RefPtr<StealthBundleFontList::FileBlob> watch = BlobOfConsolas(tried);
  ASSERT_TRUE(watch) << "the bundled consola.ttf could not be read;"
                     << " looked at:" << tried.get();
  const int32_t before = RefCountOf(watch);
  RefPtr<SharedFTFace> face;
  {
    RefPtr<StealthBundleFontList::FileBlob> blob = watch;
    EXPECT_EQ(before + 1, RefCountOf(watch));
    face =
        StealthCreateBundleSharedFTFace(blob, "/bundle/consola.ttf"_ns, 0);
    ASSERT_TRUE(face);
    // The face took exactly one reference of its own.
    EXPECT_EQ(before + 2, RefCountOf(watch));
    EXPECT_EQ(nullptr, face->GetFontData().get());
    EXPECT_STREQ("/bundle/consola.ttf", face->GetFilename());
    EXPECT_EQ(0, face->GetFaceIndex());
    // The face's stream reads the blob's own bytes.
    EXPECT_EQ(static_cast<const void*>(blob->Data()),
              static_cast<const void*>(face->GetFace()->stream->base));
  }
  // The caller's reference is gone; the face still reads the bytes (an ASAN
  // leg catches a use after free here).
  FT_Face ft = face->GetFace();
  const FT_UInt glyph = FT_Get_Char_Index(ft, 'A');
  EXPECT_NE(0u, glyph);
  EXPECT_EQ(FT_Err_Ok, FT_Load_Glyph(ft, glyph, FT_LOAD_NO_SCALE));
  // Only the face's reference is left besides the test's.
  EXPECT_EQ(before + 1, RefCountOf(watch));
  // The last reference to the face runs FT_Done_Face, whose finalizer releases
  // the blob once: a missing finalizer leaves before + 1 (a leak), a second
  // release goes below before.
  face = nullptr;
  EXPECT_EQ(before, RefCountOf(watch));
}

TEST(StealthBundleFTFace, EveryRefusalReleasesTheHolder)
{
  gfxPlatform::GetPlatform();
  nsCString tried;
  RefPtr<StealthBundleFontList::FileBlob> blob = BlobOfConsolas(tried);
  ASSERT_TRUE(blob) << tried.get();
  const int32_t before = RefCountOf(blob);

  // A face with no path is refused before anything is opened.
  EXPECT_EQ(nullptr, StealthCreateBundleSharedFTFace(blob, ""_ns, 0).take());
  // No blob, an empty blob.
  EXPECT_EQ(nullptr,
            StealthCreateBundleSharedFTFace(nullptr, "/x.ttf"_ns, 0).take());
  RefPtr<StealthBundleFontList::FileBlob> empty =
      mozilla::MakeAndAddRef<StealthBundleFontList::FileBlob>(
          nsTArray<uint8_t>());
  EXPECT_EQ(nullptr,
            StealthCreateBundleSharedFTFace(empty, "/x.ttf"_ns, 0).take());
  EXPECT_EQ(before, RefCountOf(blob));

  // Bytes that are no font: FreeType fails, no face exists, no finalizer runs,
  // and the blob was never referenced.
  nsTArray<uint8_t> junk;
  junk.SetLength(256);
  for (uint32_t i = 0; i < junk.Length(); ++i) {
    junk[i] = uint8_t(i * 31 + 7);
  }
  RefPtr<StealthBundleFontList::FileBlob> notAFont =
      mozilla::MakeAndAddRef<StealthBundleFontList::FileBlob>(std::move(junk));
  EXPECT_EQ(nullptr,
            StealthCreateBundleSharedFTFace(notAFont, "/x.ttf"_ns, 0).take());
  EXPECT_EQ(1, RefCountOf(notAFont));

  // A font and a face index it does not have.
  EXPECT_EQ(nullptr,
            StealthCreateBundleSharedFTFace(blob, "/x.ttf"_ns, 9).take());
  EXPECT_EQ(before, RefCountOf(blob));

  // Negative control: the same blob with the right index makes a face.
  RefPtr<SharedFTFace> face =
      StealthCreateBundleSharedFTFace(blob, "/x.ttf"_ns, 0);
  ASSERT_TRUE(face);
  EXPECT_EQ(before + 1, RefCountOf(blob));
  face = nullptr;
  EXPECT_EQ(before, RefCountOf(blob));
}

// A bundled path that cannot be built is not an entry: the one function that
// resolves the path says no for a name with a separator in it.
TEST(StealthBundleFTFace, ANameWithASeparatorHasNoPath)
{
  nsAutoCString path;
  EXPECT_FALSE(StealthBundleFontList::GetFacePath("sub/x.ttf"_ns, path));
}
