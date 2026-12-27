# platform/script-cache

Category: other
Prefs: none read directly
Test: gtest StealthScriptCache (TheSaveThreadLeavesTheEntriesToTheMainThread, TheMainThreadAdoptsTheWrittenCacheOfBothCaches); end to end in the wrapper (tests/test_script_cache_written_is_adopted_e2e.py: test_a_fresh_profile_reports_its_written_cache_as_mapped)

## What it does

Not a value a page reads: a memory optimisation of the startup script cache.
With a warm profile the cache is a file mapping and costs no heap (mXDRRange
points into mCacheData, IsMemMapped() is true, FreeData() has nothing to free).
With a fresh profile the same bytes are built in memory for the write and stay
anonymous heap for the whole session (16.52 MB in the parent process,
with the 13,343,940-byte file already on
disk). Once the file is written and moved, it is mapped and every entry is
re-pointed into the mapping; the heap buffers and stencils that became
redundant are released. The first session ends in the state the second one
starts in.

It is two steps on two threads:

- The thread SaveScripts writes the file and only maps it
  (`StealthMapWrittenCache`, an anchor in WriteCache after the MoveTo); it
  changes no entry.
- The main thread, as the first statement of CacheWriteComplete
  (`StealthAdoptWrittenCache`), re-points the entries of this cache and of the
  cache of the children into their mappings. The entries change only on the
  main thread, because the main thread reads them without mMonitor
  (CachedStencil::GetStencil).

Behaviour:

- The mapping happens once: AutoMemMap::init asserts `!fd` in debug and, in
  release, a second init would overwrite fd and addr and leave the mXDRRange of
  the entries already adopted dangling. A second write (the cache invalidation
  can trigger one during shutdown) keeps the heap copies of its entries, and the
  first mapping stays alive as long as the instance.
- An entry whose stencil borrows the buffer (JS::StencilIsBorrowed), whose size
  differs from the file's, or that has a decode off the main thread pending is
  left as it is; so is an entry already inside the mapping.
- The stencils detached from the entries are released by a task in the
  background, outside every mMonitor; on the main thread when the task cannot
  be dispatched.
- A failed mapping or adoption is not an error of the write: the file is valid,
  the session goes on with the heap copies, and the failure is logged.
- The mapping is reported as `explicit/script-preloader/non-heap/memmapped-written-cache`,
  so the bytes that left the heap reappear somewhere in the memory report. The
  reporter reads `mStealthWrittenCacheAdoptedSize` and takes no lock: it is 0
  until the adoption of that cache has succeeded, then the size of the mapping.
- The header reading in StealthAdoptWrittenCache is a copy of InitCacheInternal's
  arithmetic and checks, reader side; InitCacheInternal stays Mozilla's, and if
  it changes the copy must change.
- `mStealthWrittenCacheData` is a member by value, declared between mCacheData
  and mMonitor: that position fixes the destruction order. The mapping lives as
  long as the instance because the entries' mXDRRange point into it, so
  destroying it earlier would leave them dangling; it is a member by value
  because it must not outlive the instance (mCacheData, a pointer to a static,
  does so only because of how the singleton is built). The position must not change.

## Our files

- `js/xpconnect/loader/StealthScriptCache-inl.h`: the definitions of the three
  members `ScriptPreloader::StealthMapWrittenCache`,
  `ScriptPreloader::StealthAdoptWrittenCache` and
  `ScriptPreloader::StealthReportWrittenCache`. Not a header: it is included
  only by ScriptPreloader.cpp, as the last thing in the file, because it uses
  the file-static MAGIC and the anonymous-namespace gLog (copying MAGIC would
  go stale silently). Not listed in moz.build.
- `js/xpconnect/loader/StealthScriptCacheTests.mozbuild`: the one file the
  `include` line of `js/xpconnect/loader/moz.build` reads; it adds the directory
  `stealth-gtest` to TEST_DIRS, so the suite is built only where gtests are built.
- `js/xpconnect/loader/stealth-gtest/moz.build`: builds `TestStealthScriptCache.cpp`
  into the library `xul-gtest`.
- `js/xpconnect/loader/stealth-gtest/TestStealthScriptCache.cpp`: the gtest suite
  `StealthScriptCache`. `TheSaveThreadLeavesTheEntriesToTheMainThread` writes the
  cache the way the save thread does, on a real second thread, and checks that
  the entries are unchanged until the main thread's step.
  `TheMainThreadAdoptsTheWrittenCacheOfBothCaches` checks that the step of the
  main thread re-points the entries of this cache and of the cache of the
  children and sets the size the reporter reads.

## Hooks in Mozilla files

- `js/xpconnect/loader/ScriptPreloader.cpp`:
  - registration: `#include "StealthScriptCache-inl.h"` at the end of the file, in a block of ours after `}  // namespace mozilla`.
  - anchor in ScriptPreloader::WriteCache: `StealthMapWrittenCache(cacheFile);` right after `MOZ_TRY(cacheFile->MoveTo(nullptr, mBaseName + u".bin"_ns));`: it needs the local `cacheFile`, updated by MoveTo to the final path, and only on the path that wrote a file (a wrap of WriteCache cannot tell whether a file was written; a guard at the head cannot see a file that does not exist yet). It maps the file and touches no entry.
  - notice in ScriptPreloader::CacheWriteComplete: `StealthAdoptWrittenCache();` as the first statement, the task of the main thread after the write, which re-points the entries.
  - anchor in ScriptPreloader::CollectReports: `StealthReportWrittenCache(aHandleReport, aData);` after the last MOZ_COLLECT_REPORT block, before `return NS_OK;`. Kept where it is: at the head it would change the order of the report callbacks.
- `js/xpconnect/loader/ScriptPreloader.h`:
  - the friend `friend struct StealthScriptCacheTest;` (after Mozilla's friend `ScriptCacheChild`), which gives the gtest the private state of ScriptPreloader and holds no logic.
  - members `StealthAdoptWrittenCache` (after CacheWriteComplete), `StealthReportWrittenCache` (after FinishContentStartup) and `StealthMapWrittenCache` (after GetCacheFile).
  - the fields `mStealthWrittenCacheData` (after mCacheData, before mMonitor) and `mStealthWrittenCacheAdoptedSize` (after it).
- `js/xpconnect/loader/moz.build`:
  - registration: `include("StealthScriptCacheTests.mozbuild")` at the end of the file, after Mozilla's last `include`, which builds the gtest suite of the folder.

## Shape

chosen: hooks=11 files=3 removed=0 conflicts=0; mapping the written file from the main thread: hooks=9 files=3 removed=0 conflicts=0; why it opens and maps a file on the parent's main thread, which ScriptPreloader keeps free by writing the cache on its save thread.

The other shape drops the anchor in ScriptPreloader::WriteCache and the StealthMapWrittenCache declaration in ScriptPreloader.h, and lets the adoption called from CacheWriteComplete find the cache file again and map it.
WriteCache runs on the SaveScripts thread and holds the final path after MoveTo; AutoMemMap::init opens the file, so calling it from ScriptPreloader::Run puts disk I/O on the main thread.
