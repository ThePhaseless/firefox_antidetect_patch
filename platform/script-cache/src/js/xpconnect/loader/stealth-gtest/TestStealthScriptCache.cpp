/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// platform/script-cache: the save thread writes the startup script cache, and
// the main thread, which reads the entries of that cache without
// ScriptPreloader::mMonitor (CachedStencil::GetStencil decodes from an entry's
// range and reads its stencil unlocked), is the only thread that may change
// them. The test runs the product path on a real second thread: a heap entry
// (the kind a content process sends over IPC, NoteStencil), WriteCache under
// mSaveMonitor exactly as ScriptPreloader::Run does it, then reads the entry
// on the main thread.

#include "gtest/gtest.h"

#include <stdint.h>
#include <string.h>
#include <utility>

#include "mozilla/Monitor.h"
#include "mozilla/RefPtr.h"
#include "mozilla/ScriptPreloader.h"
#include "mozilla/Services.h"
#include "mozilla/TimeStamp.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIFile.h"
#include "nsIMemoryReporter.h"
#include "nsIObserverService.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"

namespace {
// A multiple of 4: JS::IsTranscodingBytecodeOffsetAligned.
constexpr size_t kStealthPayloadSize = 4096;
}  // namespace

// Keeps what the memory reporter reports for the path of the written cache: how
// many times it is reported, and the last amount.
class StealthReportCatcher final : public nsIHandleReportCallback {
 public:
  NS_DECL_ISUPPORTS

  NS_IMETHOD Callback(const nsACString& aProcess, const nsACString& aPath,
                      int32_t aKind, int32_t aUnits, int64_t aAmount,
                      const nsACString& aDescription,
                      nsISupports* aData) override {
    if (aPath.EqualsLiteral(
            "explicit/script-preloader/non-heap/memmapped-written-cache")) {
      mCount++;
      mAmount = aAmount;
    }
    return NS_OK;
  }

  uint32_t mCount = 0;
  int64_t mAmount = -1;

 private:
  ~StealthReportCatcher() = default;
};

NS_IMPL_ISUPPORTS(StealthReportCatcher, nsIHandleReportCallback)

namespace mozilla {

// The only code that touches the private members of ScriptPreloader (it is the
// friend declared in ScriptPreloader.h).
struct StealthScriptCacheTest {
  // The bytes of a script entry: not constant, and different for each seed.
  static nsTArray<uint8_t> MakePayload(uint8_t aSeed) {
    nsTArray<uint8_t> payload;
    payload.SetLength(kStealthPayloadSize);
    for (size_t i = 0; i < kStealthPayloadSize; i++) {
      payload[i] = uint8_t((i * 31 + aSeed) & 0xff);
    }
    return payload;
  }

  // An instance that writes its cache file into aDir/startupCache/ under
  // aBaseName. The constructor (parent process) adds the instance as a STRONG
  // observer of 4 topics ("browser-delayed-startup-finished",
  // "browser-idle-startup-tasks-finished", "xpcom-shutdown",
  // "startupcache-invalidate", ScriptPreloader.cpp), so Release below has to
  // remove them or the instance, and its mapping, never dies.
  static RefPtr<ScriptPreloader> Create(loader::AutoMemMap* aCacheData,
                                        nsIFile* aDir,
                                        const nsAString& aBaseName) {
    RefPtr<ScriptPreloader> cache = new ScriptPreloader(aCacheData);
    cache->mProfD = aDir;
    cache->mBaseName = aBaseName;
    return cache;
  }

  static void Release(RefPtr<ScriptPreloader>& aCache) {
    if (!aCache) {
      return;
    }
    nsCOMPtr<nsIObserverService> obs = services::GetObserverService();
    if (obs) {
      static const char* const kTopics[] = {
          "browser-delayed-startup-finished",
          "browser-idle-startup-tasks-finished", "xpcom-shutdown",
          "startupcache-invalidate"};
      for (const char* topic : kTopics) {
        // A topic the constructor did not add fails, which is fine.
        (void)obs->RemoveObserver(aCache.get(), topic);
      }
    }
    aCache->mChildCache = nullptr;
    aCache = nullptr;
  }

  // Adds an entry with heap data (an nsTArray) and no stencil through the
  // public IPC path, the product case of an entry a content process sent.
  // Only before SetDataPrepared: NoteStencil returns early afterwards.
  static void AddHeapEntry(ScriptPreloader* aCache, const char* aCachePath,
                           const nsTArray<uint8_t>& aPayload) {
    nsTArray<uint8_t> copy = aPayload.Clone();
    nsCString path(aCachePath);
    aCache->NoteStencil(path, path, loader::ProcessType::Web, std::move(copy),
                        TimeStamp::Now());
  }

  // So that WriteCache does not dispatch PrepareCacheWrite to the main thread.
  static void SetDataPrepared(ScriptPreloader* aCache) {
    aCache->mDataPrepared = true;
  }

  static void SetChildCache(ScriptPreloader* aParent,
                            ScriptPreloader* aChild) {
    aParent->mChildCache = aChild;
  }

  // What ScriptPreloader::Run does for one cache: WriteCache under its
  // mSaveMonitor.
  static bool WriteLocked(ScriptPreloader* aCache) {
    MonitorAutoLock lock(aCache->mSaveMonitor.Lock());
    return aCache->WriteCache().isOk();
  }

  // Writes aFirst, then aSecond (may be null), on another thread, as Run does;
  // returns when the thread is done. The raw pointers are kept alive by the
  // caller's RefPtrs.
  static bool WriteOnSaveThread(ScriptPreloader* aFirst,
                                ScriptPreloader* aSecond) {
    nsCOMPtr<nsIThread> thread;
    if (NS_FAILED(NS_NewNamedThread("StealthSaveTest",
                                    getter_AddRefs(thread)))) {
      return false;
    }
    bool ok = true;  // written by the save thread, read after it completed
    nsCOMPtr<nsIRunnable> write =
        NS_NewRunnableFunction("StealthScriptCacheTest::Write",
                               [&ok, aFirst, aSecond]() {
                                 ok = WriteLocked(aFirst);
                                 if (aSecond && !WriteLocked(aSecond)) {
                                   ok = false;
                                 }
                               });
    nsresult rv = NS_DispatchAndSpinEventLoopUntilComplete(
        "StealthScriptCacheTest::Write"_ns, thread, write.forget());
    thread->Shutdown();
    return NS_SUCCEEDED(rv) && ok;
  }

  // The main-thread step of the adoption (first statement of
  // CacheWriteComplete), for aCache and its child cache.
  static void AdoptOnMainThread(ScriptPreloader* aCache) {
    aCache->StealthAdoptWrittenCache();
  }

  // Marks the entry as one whose off-thread decode has not finished.
  static void SetReadyToExecute(ScriptPreloader* aCache, const char* aCachePath,
                                bool aReady) {
    aCache->mScripts.Get(nsCString(aCachePath))->mReadyToExecute = aReady;
  }

  // The entry of a cache path; null if there is none. Its type is private to
  // ScriptPreloader, callers name it with auto.
  static auto* Entry(ScriptPreloader* aCache, const char* aCachePath) {
    return aCache->mScripts.Get(nsCString(aCachePath));
  }

  // The mapping of the file this session wrote.
  static const loader::AutoMemMap& WrittenMapping(ScriptPreloader* aCache) {
    return aCache->mStealthWrittenCacheData;
  }

  // What the memory reporter says about the written cache: runs the public
  // CollectReports of the instance, the product path through the hook. Returns
  // how many times the path was reported; *aAmount is the last amount.
  static uint32_t ReportedWrittenCacheSize(ScriptPreloader* aCache,
                                           int64_t* aAmount) {
    RefPtr<StealthReportCatcher> catcher = new StealthReportCatcher();
    EXPECT_TRUE(NS_SUCCEEDED(aCache->CollectReports(catcher, nullptr, false)));
    *aAmount = catcher->mAmount;
    return catcher->mCount;
  }
};

}  // namespace mozilla

using namespace mozilla;

class StealthScriptCache : public ::testing::Test {
 protected:
  void SetUp() override {
    nsCOMPtr<nsIFile> tmp;
    ASSERT_TRUE(NS_SUCCEEDED(
        NS_GetSpecialDirectory(NS_OS_TEMP_DIR, getter_AddRefs(tmp))));
    ASSERT_TRUE(NS_SUCCEEDED(tmp->AppendNative("stealth-script-cache"_ns)));
    ASSERT_TRUE(
        NS_SUCCEEDED(tmp->CreateUnique(nsIFile::DIRECTORY_TYPE, 0700)));
    mDir = tmp;
  }

  // Always runs, also when an ASSERT_ of the test returned early: the
  // instances die first (on Windows a mapped file cannot be removed before),
  // then the directory goes, whatever the result.
  void TearDown() override {
    for (auto& cache : mInstances) {
      StealthScriptCacheTest::Release(cache);
    }
    mInstances.Clear();
    if (mDir) {
      (void)mDir->Remove(true);
    }
  }

  // A new instance, released by TearDown.
  ScriptPreloader* NewCache(loader::AutoMemMap* aCacheData,
                            const nsAString& aBaseName) {
    mInstances.AppendElement(
        StealthScriptCacheTest::Create(aCacheData, mDir, aBaseName));
    return mInstances.LastElement().get();
  }

  // The mCacheData the constructor takes; never initialized.
  loader::AutoMemMap mCacheData;
  loader::AutoMemMap mChildCacheData;
  nsCOMPtr<nsIFile> mDir;
  nsTArray<RefPtr<ScriptPreloader>> mInstances;
};

// Red on the code where the save thread re-pointed the entries into the file
// it had just written (StealthAdoptWrittenCache called by WriteCache): there
// the entry has no array and a range inside the mapping when the main thread
// looks at it, so the main thread would decode from, and read the stencil of,
// an entry another thread changed without a lock. Every ASSERT_ that guards
// Array() comes first: on that code the array is gone and Array() would trip
// its MOZ_ASSERT.
TEST_F(StealthScriptCache, TheSaveThreadLeavesTheEntriesToTheMainThread) {
  ScriptPreloader* cache = NewCache(&mCacheData, u"scriptCache"_ns);
  nsTArray<uint8_t> payload = StealthScriptCacheTest::MakePayload(1);
  StealthScriptCacheTest::AddHeapEntry(cache, "chrome://stealth/a.js", payload);
  StealthScriptCacheTest::SetDataPrepared(cache);

  EXPECT_TRUE(StealthScriptCacheTest::WriteOnSaveThread(cache, nullptr));

  // The save thread ran our hook and mapped the file: without this a test
  // where nothing happened would pass.
  ASSERT_TRUE(StealthScriptCacheTest::WrittenMapping(cache).initialized());

  auto* entry = StealthScriptCacheTest::Entry(cache, "chrome://stealth/a.js");
  ASSERT_TRUE(entry);
  ASSERT_FALSE(entry->IsMemMapped());
  ASSERT_TRUE(entry->HasArray());
  ASSERT_TRUE(entry->HasRange());

  EXPECT_EQ(entry->Range().begin().get(), entry->Array().Elements());
  EXPECT_EQ(entry->Range().length(), kStealthPayloadSize);
  EXPECT_EQ(0, memcmp(entry->Range().begin().get(), payload.Elements(),
                      kStealthPayloadSize));
}

// Whether [aBegin, aBegin + aLength) lies inside the mapping.
static bool StealthInsideMapping(const loader::AutoMemMap& aMapping,
                                 const uint8_t* aBegin, size_t aLength) {
  if (!aMapping.initialized()) {
    return false;
  }
  const uint8_t* begin = aMapping.get<uint8_t>().get();
  return aBegin >= begin && aBegin + aLength <= begin + aMapping.size();
}

// The main thread adopts the written file of the parent cache and of its child
// cache (the child has no Run of its own: Run writes both and dispatches
// CacheWriteComplete once), leaves alone the entry whose off-thread decode is
// pending, and a second call changes nothing. The memory reporter reports the
// written mapping of a cache as 0 while the save thread has mapped the file but
// the main thread has not adopted it, and as the size of that cache's own
// mapping after the adoption, the same after a second call.
TEST_F(StealthScriptCache, TheMainThreadAdoptsTheWrittenCacheOfBothCaches) {
  ScriptPreloader* parent = NewCache(&mCacheData, u"scriptCache"_ns);
  ScriptPreloader* child = NewCache(&mChildCacheData, u"scriptCache-child"_ns);
  StealthScriptCacheTest::SetChildCache(parent, child);

  nsTArray<uint8_t> payload1 = StealthScriptCacheTest::MakePayload(1);
  nsTArray<uint8_t> payload2 = StealthScriptCacheTest::MakePayload(2);
  nsTArray<uint8_t> payload3 = StealthScriptCacheTest::MakePayload(3);
  StealthScriptCacheTest::AddHeapEntry(parent, "chrome://stealth/e1.js",
                                       payload1);
  StealthScriptCacheTest::AddHeapEntry(parent, "chrome://stealth/e2.js",
                                       payload2);
  StealthScriptCacheTest::AddHeapEntry(child, "chrome://stealth/e3.js",
                                       payload3);
  StealthScriptCacheTest::SetDataPrepared(parent);
  StealthScriptCacheTest::SetDataPrepared(child);

  EXPECT_TRUE(StealthScriptCacheTest::WriteOnSaveThread(parent, child));
  ASSERT_TRUE(StealthScriptCacheTest::WrittenMapping(parent).initialized());
  ASSERT_TRUE(StealthScriptCacheTest::WrittenMapping(child).initialized());

  // Mapped by the save thread, not adopted yet: reported once, as 0. The
  // mappings are not empty, so 0 is not the size of nothing.
  const int64_t parentSize =
      StealthScriptCacheTest::WrittenMapping(parent).size();
  const int64_t childSize =
      StealthScriptCacheTest::WrittenMapping(child).size();
  ASSERT_GT(parentSize, 0);
  ASSERT_GT(childSize, 0);
  int64_t reported = -1;
  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(parent, &reported));
  EXPECT_EQ(0, reported);
  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(child, &reported));
  EXPECT_EQ(0, reported);

  auto* e1 = StealthScriptCacheTest::Entry(parent, "chrome://stealth/e1.js");
  auto* e2 = StealthScriptCacheTest::Entry(parent, "chrome://stealth/e2.js");
  auto* e3 = StealthScriptCacheTest::Entry(child, "chrome://stealth/e3.js");
  ASSERT_TRUE(e1);
  ASSERT_TRUE(e2);
  ASSERT_TRUE(e3);

  // Before the main-thread step all three are still heap.
  EXPECT_TRUE(e1->HasArray());
  EXPECT_TRUE(e2->HasArray());
  EXPECT_TRUE(e3->HasArray());
  EXPECT_FALSE(e1->IsMemMapped());
  EXPECT_FALSE(e2->IsMemMapped());
  EXPECT_FALSE(e3->IsMemMapped());

  // e2 has an off-thread decode still pending.
  StealthScriptCacheTest::SetReadyToExecute(parent, "chrome://stealth/e2.js",
                                            false);
  StealthScriptCacheTest::AdoptOnMainThread(parent);

  ASSERT_TRUE(e1->IsMemMapped());
  ASSERT_TRUE(e1->HasRange());
  EXPECT_TRUE(StealthInsideMapping(
      StealthScriptCacheTest::WrittenMapping(parent),
      e1->Range().begin().get(), e1->Range().length()));
  EXPECT_EQ(e1->Range().length(), kStealthPayloadSize);
  EXPECT_EQ(0, memcmp(e1->Range().begin().get(), payload1.Elements(),
                      kStealthPayloadSize));
  EXPECT_TRUE(e1->mStencil.get() == nullptr);

  ASSERT_TRUE(e3->IsMemMapped());
  ASSERT_TRUE(e3->HasRange());
  EXPECT_TRUE(StealthInsideMapping(
      StealthScriptCacheTest::WrittenMapping(child),
      e3->Range().begin().get(), e3->Range().length()));
  EXPECT_EQ(e3->Range().length(), kStealthPayloadSize);
  EXPECT_EQ(0, memcmp(e3->Range().begin().get(), payload3.Elements(),
                      kStealthPayloadSize));
  EXPECT_TRUE(e3->mStencil.get() == nullptr);

  // Adopted: each cache reports the size of its own mapping.
  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(parent, &reported));
  EXPECT_EQ(parentSize, reported);
  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(child, &reported));
  EXPECT_EQ(childSize, reported);

  ASSERT_FALSE(e2->IsMemMapped());
  ASSERT_TRUE(e2->HasArray());
  ASSERT_TRUE(e2->HasRange());
  EXPECT_EQ(e2->Range().begin().get(), e2->Array().Elements());

  // A second call changes nothing.
  const uint8_t* e1Begin = e1->Range().begin().get();
  StealthScriptCacheTest::AdoptOnMainThread(parent);
  ASSERT_TRUE(e1->IsMemMapped());
  ASSERT_TRUE(e1->HasRange());
  EXPECT_EQ(e1->Range().begin().get(), e1Begin);
  ASSERT_FALSE(e2->IsMemMapped());
  ASSERT_TRUE(e2->HasArray());
  ASSERT_TRUE(e2->HasRange());
  EXPECT_EQ(e2->Range().begin().get(), e2->Array().Elements());

  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(parent, &reported));
  EXPECT_EQ(parentSize, reported);
  EXPECT_EQ(1u,
            StealthScriptCacheTest::ReportedWrittenCacheSize(child, &reported));
  EXPECT_EQ(childSize, reported);
}
