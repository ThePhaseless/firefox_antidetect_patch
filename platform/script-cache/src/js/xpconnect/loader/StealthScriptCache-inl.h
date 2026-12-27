/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// platform/script-cache: after the startup script cache is written, adopt the
// cache file we just wrote in place of the heap copies of the same bytes.
//
// Included ONLY by ScriptPreloader.cpp, as the very last thing in the file,
// after "}  // namespace mozilla". It is not a header and cannot be compiled on
// its own: it needs three things that exist only inside that translation unit,
// namely the file-static MAGIC, the anonymous-namespace gLog and the
// using-directives of the file (mozilla::loader, JS), which it inherits by
// reopening namespace mozilla. LOG is already #undef'd at that point, so
// MOZ_LOG is used directly. It must not be listed in moz.build.
//
// The three functions are members of ScriptPreloader (declared in
// ScriptPreloader.h), so the private state (mScripts, mMonitor,
// mStealthWrittenCacheData and the nested type CachedStencil) is reached with no
// friend declaration and no accessor. (The `friend struct
// StealthScriptCacheTest` in the header serves only the gtest.)
//
// Two threads, two steps. The SaveScripts thread writes the file and only maps
// it (StealthMapWrittenCache, called by WriteCache). The main thread, in
// CacheWriteComplete, re-points the entries into that mapping
// (StealthAdoptWrittenCache). The entries are touched only on the main thread
// because the main thread reads them without mMonitor:
// CachedStencil::GetStencil decodes from an entry's range and reads its stencil
// unlocked. The stencils the adoption detaches from the entries are released by
// a background task, so the main thread does not pay for destroying them.
//
// Comment of the member `AutoMemMap mStealthWrittenCacheData` (declared in
// ScriptPreloader.h between mCacheData and mMonitor, a position that fixes the
// destruction order and must not change):
//
//   The mapping of the file we WROTE in this session. The save thread creates
//   it, under mMonitor, in StealthMapWrittenCache, which also reads it there to
//   map it only once. Apart from that only the main-thread step
//   (StealthAdoptWrittenCache) reads it, under mMonitor, after the dispatch of
//   CacheWriteComplete; the memory reporter does not read it (it reads
//   mStealthWrittenCacheAdoptedSize). The mXDRRange of the entries
//   StealthAdoptWrittenCache re-pointed lie inside it, so it lives as long as
//   the instance: destroying it earlier would leave them dangling.
//
//   It is a member by value and not a pointer to a static like mCacheData
//   because it must not outlive the instance - mCacheData does so only because
//   of how the singleton is built, not because of a lifetime requirement.
//
// Comment of the member `size_t mStealthWrittenCacheAdoptedSize` (declared in
// ScriptPreloader.h right after mStealthWrittenCacheData):
//
//   The size in bytes of mStealthWrittenCacheData, set by
//   StealthAdoptWrittenCache, under mMonitor, in the same main-thread task
//   that re-points the entries, and only when the adoption of this cache
//   succeeded. It is 0 until then (the save thread has mapped the file but the
//   entries do not point into it yet), and stays 0 if the adoption fails. Only
//   the main thread writes it and only the main thread reads it
//   (StealthReportWrittenCache), so it needs no lock.

#ifndef StealthScriptCache_inl_h
#define StealthScriptCache_inl_h

#include <inttypes.h>
#include <string.h>

#include <utility>

#include "js/experimental/JSStencil.h"
#include "mozilla/RefPtr.h"
#include "mozilla/TimeStamp.h"
#include "mozilla/UniquePtr.h"
#include "nsString.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"

namespace mozilla {

void ScriptPreloader::StealthReportWrittenCache(
    nsIHandleReportCallback* aHandleReport, nsISupports* aData) {
  // The mapping of the file written in THIS session, adopted in place of the
  // heap copies (StealthAdoptWrittenCache). It must be reported, otherwise the
  // megabytes vanish from the heap and show up nowhere else, and a total that
  // does not add up is indistinguishable from a real saving.
  //
  // It reports the size the main-thread step recorded when the adoption of
  // this cache succeeded, so "mapping reported" means "entries adopted", for
  // each cache, in the same main-thread task. The member is written and read
  // only on the main thread, so there is no lock, and the mapping, which the
  // save thread creates, is not read here.
  MOZ_ASSERT(NS_IsMainThread());

  MOZ_COLLECT_REPORT(
      "explicit/script-preloader/non-heap/memmapped-written-cache",
      KIND_NONHEAP, UNITS_BYTES, mStealthWrittenCacheAdoptedSize,
      "The cache file this session wrote, mapped read-only and adopted in "
      "place of the heap copies of the same bytes.");
}

// Maps the cache file just written. Runs on the SaveScripts thread, called by
// WriteCache right after MoveTo, which updates `aCacheFile` to the new
// location, so it is the file to map.
//
// It touches NO entry: the main thread decodes from an entry's range and reads
// its stencil without mMonitor (CachedStencil::GetStencil), so only the main
// thread may change them. StealthAdoptWrittenCache does it, in
// CacheWriteComplete.
//
// Map ONLY ONCE, and this is not a theoretical precaution.
// AutoMemMap::init opens with MOZ_ASSERT(!fd): in debug it fires, in RELEASE
// the assert is not there and a second init would overwrite fd and addr,
// leaving the mXDRRange of the entries already adopted DANGLING - that is,
// pointers inside an unmapped region, which is a crash and not a degradation.
//
// A second write can happen: the comment in Run() says that the cache
// invalidation "can trigger a new write during shutdown". In that case the
// entries of that moment keep their heap copies, and the old mapping stays
// alive as long as the instance lives.
//
// If the mapping fails it is not an error of the WRITE: the file is valid and
// the session carries on with the heap copies. It is logged and we go on,
// because failing the write for a missed optimization would be worse than the
// problem it solves.
void ScriptPreloader::StealthMapWrittenCache(nsIFile* aCacheFile) {
  MOZ_ASSERT(!NS_IsMainThread());

  mMonitor.AssertNotCurrentThreadOwns();
  MonitorAutoLock mal(mMonitor);

  if (mStealthWrittenCacheData.initialized()) {
    return;
  }

  if (auto result = mStealthWrittenCacheData.init(aCacheFile);
      result.isErr()) {
    // init can leave the file descriptor open with no mapping.
    mStealthWrittenCacheData.reset();
    MOZ_LOG(gLog, LogLevel::Info,
            ("Could not map the written cache (0x%" PRIx32 "), keeping the "
             "heap copies\n",
             static_cast<uint32_t>(result.unwrapErr())));
  }
}

// After the cache file is written and mapped, adopt the bytes of the FILE in
// place of the heap copies: repoint every entry inside the mapping, freeing the
// buffers and stencils that become redundant. Runs on the main thread, as the
// first statement of CacheWriteComplete, for this cache and for its child
// cache (the child cache has no Run of its own: Run writes both and
// dispatches CacheWriteComplete once).
//
// Why it exists. With a WARM profile this cache is a file mapping and costs no
// heap: mXDRRange points inside mCacheData, IsMemMapped() is true and
// FreeData() has nothing to free. With a FRESH profile the same bytes are
// anonymous heap, because they were built in memory for the write, and they
// stay there for the whole session: measured 16.52 MB in the parent process,
// unchanged between 40 s and 180 s, with the 13,343,940-byte file already on
// disk. This brings the first session to the same state as the second.
//
// The bytes are on disk: from here on keeping a copy on the heap means having
// the same thing twice.
//
// The stencil of an adopted entry is detached from it on the main thread (the
// entry is then in the state of the next startup, where GetStencil decodes from
// the mapped range) and released by a background task, outside every mMonitor.
// If the task cannot be dispatched, the stencils are released on the main
// thread.
//
// Calling it again over the same mapping changes nothing: an entry already
// inside the mapping is left as it is (a second write after InvalidateCache
// calls it again).
//
// It returns nothing: if the adoption fails it is not an error of the write.
// The file is valid and the session carries on with the heap copies, so the
// error is logged here and nothing else happens.
void ScriptPreloader::StealthAdoptWrittenCache() {
  MOZ_ASSERT(NS_IsMainThread());

  // The stencils detached from the adopted entries, by both caches.
  nsTArray<RefPtr<JS::Stencil>> stencils;

  auto adoptInto = [&stencils](ScriptPreloader& aCache) {
    auto start = TimeStamp::Now();
    size_t adopted = 0;
    size_t borrowed = 0;
    size_t decoding = 0;

    // The lock covers the header walk and the adoption, not the logging.
    Result<Ok, nsresult> result = Ok();
    TimeDuration elapsed;
    {
      aCache.mMonitor.AssertNotCurrentThreadOwns();
      MonitorAutoLock mal(aCache.mMonitor);

      // The save thread maps the file; without a mapping (the write did not
      // happen, or the mapping failed and was logged) there is nothing to do.
      if (!aCache.mStealthWrittenCacheData.initialized()) {
        return;
      }

      auto adopt = [&]() -> Result<Ok, nsresult> {
        // Reading the header of the mapped file: the same arithmetic and the
        // same checks as InitCacheInternal, READER side. The WRITER computes the
        // start of the data section as MAGIC + headerSize + header, without the
        // 4 bytes of the crc that it does write, while the READER counts them.
        // The two formulas give the same result only because the alignment is a
        // divisor of 4. This is a copy of InitCacheInternal (which stays as it is
        // in Mozilla): if that one changes, this one must change too.
        // STEALTH-MIRROR(scriptcache-initcache)
        auto size = aCache.mStealthWrittenCacheData.size();

        uint32_t headerSize;
        uint32_t crc;
        if (size < sizeof(MAGIC) + sizeof(headerSize) + sizeof(crc)) {
          return Err(NS_ERROR_UNEXPECTED);
        }

        auto data = aCache.mStealthWrittenCacheData.get<uint8_t>();
        MOZ_RELEASE_ASSERT(JS::IsTranscodingBytecodeAligned(data.get()));

        const uint8_t* mapBegin = data.get();
        const uint8_t* mapEnd = mapBegin + size;
        auto end = data + size;

        if (memcmp(MAGIC, data.get(), sizeof(MAGIC))) {
          return Err(NS_ERROR_UNEXPECTED);
        }
        data += sizeof(MAGIC);

        headerSize = LittleEndian::readUint32(data.get());
        data += sizeof(headerSize);

        crc = LittleEndian::readUint32(data.get());
        data += sizeof(crc);

        if (data + headerSize > end) {
          return Err(NS_ERROR_UNEXPECTED);
        }

        if (crc != ComputeCrc32c(~0, data.get(), headerSize)) {
          return Err(NS_ERROR_UNEXPECTED);
        }

        Range<const uint8_t> header(data, data + headerSize);
        data += headerSize;

        // Reconstruct alignment padding if required.
        size_t currentOffset =
            data - aCache.mStealthWrittenCacheData.get<uint8_t>();
        data += JS::AlignTranscodingBytecodeOffset(currentOffset) - currentOffset;

        InputBuffer buf(header);

        size_t offset = 0;
        while (!buf.finished()) {
          auto script = MakeUnique<CachedStencil>(aCache, buf);
          MOZ_RELEASE_ASSERT(script);

          auto scriptData = data + script->mOffset;
          if (!JS::IsTranscodingBytecodeAligned(scriptData.get())) {
            return Err(NS_ERROR_UNEXPECTED);
          }

          if (scriptData + script->mSize > end) {
            return Err(NS_ERROR_UNEXPECTED);
          }

          // Make sure offsets match what we'd expect based on script ordering
          // and size, as a basic sanity check.
          if (script->mOffset != offset) {
            return Err(NS_ERROR_UNEXPECTED);
          }
          offset += script->mSize;

          script->mXDRRange.emplace(scriptData, scriptData + script->mSize);

          auto* live = aCache.mScripts.Get(script->mCachePath);
          if (!live) {
            continue;
          }

          // Already adopted, by an earlier call over this same mapping: the
          // entry is in the file, there is nothing to change.
          if (live->HasRange() && live->IsMemMapped()) {
            const uint8_t* liveBegin = live->Range().begin().get();
            const uint8_t* liveEnd = liveBegin + live->Range().length();
            if (liveBegin >= mapBegin && liveEnd <= mapEnd) {
              continue;
            }
          }

          // A stencil that BORROWS the buffer cannot be left behind: destroying
          // the buffer under it would give dangling pointers, and releasing our
          // reference is not enough, because someone else may hold one. This
          // entry stays as it is.
          if (live->mStencil && JS::StencilIsBorrowed(live->mStencil)) {
            borrowed++;
            continue;
          }

          // An off-thread decode is still pending for this entry
          // (mDecodingScripts): the decode task reads its range, so it stays
          // as it is.
          if (!live->mReadyToExecute || live->isInList()) {
            decoding++;
            continue;
          }

          // The bytes must be the same, not only the key.
          if (live->mSize != script->mSize) {
            continue;
          }

          // Replace the heap copy with the same bytes taken from the mapped
          // cache file. After this step IsMemMapped() is true, so FreeData() is
          // again the correct no-op and there is nothing left to free: the only
          // copy of the bytes is the file.
          //
          // It has already been verified (above) that no stencil is BORROWING
          // the buffer (JS::StencilIsBorrowed), otherwise destroying it here
          // would leave the stencil with dangling pointers.
          live->mXDRRange.reset();
          if (!live->mXDRData.empty()) {
            live->mXDRData.destroy();
          }
          live->mXDRRange.emplace(script->Range());

          // And the stencil leaves the entry with them. It is not a cache
          // loss: it is exactly the state this entry is in at the NEXT startup,
          // where mStencil is null and GetStencil decodes from the mapped
          // range. The first session stops being the special case that pays
          // twice. The reference is moved into `stencils`, so the entry is
          // detached here, on the main thread, and the stencil is destroyed by
          // a background task after the lock is released.
          if (live->mStencil) {
            stencils.AppendElement(std::move(live->mStencil));
          }
          adopted++;
        }

        if (buf.error()) {
          return Err(NS_ERROR_UNEXPECTED);
        }

        return Ok();
      };

      result = adopt();
      if (result.isOk()) {
        aCache.mStealthWrittenCacheAdoptedSize =
            aCache.mStealthWrittenCacheData.nonHeapSizeOfExcludingThis();
      }
      elapsed = TimeStamp::Now() - start;
    }

    if (result.isErr()) {
      MOZ_LOG(gLog, LogLevel::Info,
              ("Could not adopt the written cache (0x%" PRIx32 "), keeping the "
               "heap copies (%s)\n",
               static_cast<uint32_t>(result.unwrapErr()),
               NS_ConvertUTF16toUTF8(aCache.mBaseName).get()));
      return;
    }

    MOZ_LOG(gLog, LogLevel::Info,
            ("Adopted the written cache: %zu scripts, %zu left borrowed, %zu "
             "left decoding, %.3f ms on the main thread (%s)\n",
             adopted, borrowed, decoding,
             elapsed.ToMilliseconds(),
             NS_ConvertUTF16toUTF8(aCache.mBaseName).get()));
  };

  adoptInto(*this);
  if (mChildCache) {
    adoptInto(*mChildCache);
  }

  // No mMonitor is held here. With NS_DISPATCH_FALLIBLE a failed dispatch
  // destroys the runnable, and the stencils with it, on this thread: there is
  // no other path.
  if (!stencils.IsEmpty()) {
    nsCOMPtr<nsIRunnable> release = NS_NewRunnableFunction(
        "ScriptPreloader::StealthReleaseAdoptedStencils",
        [stencils = std::move(stencils)]() mutable { stencils.Clear(); });
    (void)NS_DispatchBackgroundTask(release.forget(), NS_DISPATCH_FALLIBLE);
  }
}

}  // namespace mozilla

#endif  // StealthScriptCache_inl_h
