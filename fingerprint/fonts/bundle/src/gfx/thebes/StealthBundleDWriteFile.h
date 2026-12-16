/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#ifndef GFX_STEALTHBUNDLEDWRITEFILE_H
#define GFX_STEALTHBUNDLEDWRITEFILE_H

// The bundle's font files, handed to DirectWrite on types of OURS (Windows).
//
// DirectWrite reads a custom font file through an IDWriteFontFileStream that a
// registered IDWriteFontFileLoader makes from a key. The bundle's bytes are the
// mapping of the file (StealthBundleFontList::FileBlob), one per file, shared by
// every face. The stream below holds the blob and answers DirectWrite with
// pointers into it: nothing is copied, and the bytes live exactly as long as the
// stream does. FontData (Mozilla's refcounted buffer) is not involved: it stays
// the tag's.
//
// One entry for the rest of the engine, StealthCreateBundleFontFile: the
// parameter is borrowed, the result is owned (already_AddRefed).

#include <dwrite.h>
#include <stdint.h>

#include "StealthBundleFontList.h"
#include "mozilla/AlreadyAddRefed.h"
#include "mozilla/Atomics.h"
#include "mozilla/Mutex.h"
#include "mozilla/RefPtr.h"
#include "nsHashKeys.h"
#include "nsTHashMap.h"

// The stream of one bundle file. Immutable after construction: the reads need no
// lock.
class StealthBundleFontStream final : public IDWriteFontFileStream {
 public:
  explicit StealthBundleFontStream(StealthBundleFontList::FileBlob* aBlob)
      : mBlob(aBlob), mRefCnt(0) {}

  // [offset, offset + size) lies inside [0, length]. Written so that no sum
  // can wrap: Mozilla's own stream adds the two UINT64 first.
  static bool FragmentFits(uint64_t aLength, uint64_t aOffset, uint64_t aSize) {
    return aSize <= aLength && aOffset <= aLength - aSize;
  }

  const StealthBundleFontList::FileBlob* Blob() const { return mBlob; }

  // IUnknown
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID aIid,
                                           void** aObject) override;
  ULONG STDMETHODCALLTYPE AddRef() override;
  ULONG STDMETHODCALLTYPE Release() override;

  // IDWriteFontFileStream
  HRESULT STDMETHODCALLTYPE ReadFileFragment(void const** aFragmentStart,
                                             UINT64 aFileOffset,
                                             UINT64 aFragmentSize,
                                             void** aFragmentContext) override;
  void STDMETHODCALLTYPE ReleaseFileFragment(void* aFragmentContext) override;
  HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* aFileSize) override;
  HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* aLastWriteTime) override;

 private:
  ~StealthBundleFontStream() = default;

  RefPtr<StealthBundleFontList::FileBlob> mBlob;
  mozilla::Atomic<uint32_t> mRefCnt;
};

// The loader that makes the streams. A singleton for the life of the process,
// registered once with DirectWrite's factory (as Mozilla's own loader is).
// The key of a file is the address of its blob as a uint64_t.
//
// The table of streams is strong and never erased: it holds the stream and the
// stream holds the blob, so the address cannot be reused by another blob, and
// there is one entry per bundle FILE (at most the manifest's 126).
class StealthBundleFontLoader final : public IDWriteFontFileLoader {
 public:
  // Registers the loader on first use. Needs DirectWrite's factory to exist.
  static StealthBundleFontLoader* Instance();

  // The key of aBlob's stream, creating the stream on the first call. Takes the
  // lock around the table only.
  uint64_t KeyFor(StealthBundleFontList::FileBlob* aBlob);

  // IUnknown
  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID aIid,
                                           void** aObject) override;
  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }

  // IDWriteFontFileLoader. The key is a uint64_t.
  HRESULT STDMETHODCALLTYPE CreateStreamFromKey(
      void const* aFontFileReferenceKey, UINT32 aFontFileReferenceKeySize,
      IDWriteFontFileStream** aFontFileStream) override;

 private:
  StealthBundleFontLoader() = default;
  ~StealthBundleFontLoader() = default;

  mozilla::Mutex mLock{"StealthBundleFontLoader::mLock"};
  nsTHashMap<nsUint64HashKey, RefPtr<StealthBundleFontStream>> mStreams
      MOZ_GUARDED_BY(mLock);
};

// The IDWriteFontFile of one bundle file, read through a StealthBundleFontStream.
// aBlob is borrowed (the stream keeps its own reference); the result is owned.
// Null when aBlob is null or empty, when DirectWrite's factory does not exist or
// when it refuses the file. The lock is never held across the DirectWrite call.
already_AddRefed<IDWriteFontFile> StealthCreateBundleFontFile(
    StealthBundleFontList::FileBlob* aBlob);

#endif  // GFX_STEALTHBUNDLEDWRITEFILE_H
