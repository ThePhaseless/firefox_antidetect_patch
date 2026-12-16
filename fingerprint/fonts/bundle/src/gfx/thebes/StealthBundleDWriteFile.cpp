/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "StealthBundleDWriteFile.h"

#include <string.h>

#include "mozilla/gfx/2D.h"
#include "nsDebug.h"

using namespace mozilla;

// ---------------------------------------------------------------------------
// The stream
// ---------------------------------------------------------------------------

HRESULT STDMETHODCALLTYPE StealthBundleFontStream::QueryInterface(
    REFIID aIid, void** aObject) {
  if (!aObject) {
    return E_POINTER;
  }
  if (aIid == __uuidof(IDWriteFontFileStream)) {
    *aObject = static_cast<IDWriteFontFileStream*>(this);
  } else if (aIid == __uuidof(IUnknown)) {
    *aObject = static_cast<IUnknown*>(this);
  } else {
    *aObject = nullptr;
    return E_NOINTERFACE;
  }
  AddRef();
  return S_OK;
}

ULONG STDMETHODCALLTYPE StealthBundleFontStream::AddRef() {
  MOZ_ASSERT(int32_t(mRefCnt) >= 0, "illegal refcnt");
  return ++mRefCnt;
}

ULONG STDMETHODCALLTYPE StealthBundleFontStream::Release() {
  MOZ_ASSERT(0 != mRefCnt, "dup release");
  const uint32_t count = --mRefCnt;
  if (count == 0) {
    delete this;
  }
  return count;
}

HRESULT STDMETHODCALLTYPE StealthBundleFontStream::ReadFileFragment(
    void const** aFragmentStart, UINT64 aFileOffset, UINT64 aFragmentSize,
    void** aFragmentContext) {
  if (!aFragmentStart || !aFragmentContext) {
    return E_POINTER;
  }
  // DirectWrite requires the bounds check from us.
  if (!FragmentFits(mBlob->Length(), aFileOffset, aFragmentSize)) {
    *aFragmentStart = nullptr;
    *aFragmentContext = nullptr;
    return E_FAIL;
  }
  // The blob is held by this stream, which is alive for the call: the pointer
  // is into the mapping itself, no copy.
  *aFragmentStart = mBlob->Data() + aFileOffset;
  *aFragmentContext = nullptr;
  return S_OK;
}

void STDMETHODCALLTYPE
StealthBundleFontStream::ReleaseFileFragment(void* aFragmentContext) {}

HRESULT STDMETHODCALLTYPE
StealthBundleFontStream::GetFileSize(UINT64* aFileSize) {
  if (!aFileSize) {
    return E_POINTER;
  }
  *aFileSize = mBlob->Length();
  return S_OK;
}

HRESULT STDMETHODCALLTYPE
StealthBundleFontStream::GetLastWriteTime(UINT64* aLastWriteTime) {
  return E_NOTIMPL;
}

// ---------------------------------------------------------------------------
// The loader
// ---------------------------------------------------------------------------

/* static */
StealthBundleFontLoader* StealthBundleFontLoader::Instance() {
  // The initialiser of a function-local static runs once, and other threads
  // wait for it: nobody uses the loader before it is registered. The object is
  // leaked on purpose (the registration is for the life of the process, like
  // Mozilla's own loader's).
  static StealthBundleFontLoader* sInstance = [] {
    auto* loader = new StealthBundleFontLoader();
    RefPtr<IDWriteFactory> factory = gfx::Factory::GetDWriteFactory();
    MOZ_RELEASE_ASSERT(factory,
                       "StealthBundleFontLoader needs DirectWrite's factory");
    factory->RegisterFontFileLoader(loader);
    return loader;
  }();
  return sInstance;
}

uint64_t StealthBundleFontLoader::KeyFor(
    StealthBundleFontList::FileBlob* aBlob) {
  const uint64_t key = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(aBlob));
  MutexAutoLock lock(mLock);
  if (!mStreams.Contains(key)) {
    mStreams.InsertOrUpdate(key, MakeRefPtr<StealthBundleFontStream>(aBlob));
  }
  return key;
}

HRESULT STDMETHODCALLTYPE StealthBundleFontLoader::QueryInterface(
    REFIID aIid, void** aObject) {
  if (!aObject) {
    return E_POINTER;
  }
  if (aIid == __uuidof(IDWriteFontFileLoader)) {
    *aObject = static_cast<IDWriteFontFileLoader*>(this);
  } else if (aIid == __uuidof(IUnknown)) {
    *aObject = static_cast<IUnknown*>(this);
  } else {
    *aObject = nullptr;
    return E_NOINTERFACE;
  }
  return S_OK;
}

HRESULT STDMETHODCALLTYPE StealthBundleFontLoader::CreateStreamFromKey(
    void const* aFontFileReferenceKey, UINT32 aFontFileReferenceKeySize,
    IDWriteFontFileStream** aFontFileStream) {
  if (!aFontFileStream) {
    return E_POINTER;
  }
  *aFontFileStream = nullptr;
  if (!aFontFileReferenceKey ||
      aFontFileReferenceKeySize != sizeof(uint64_t)) {
    return E_INVALIDARG;
  }
  uint64_t key;
  memcpy(&key, aFontFileReferenceKey, sizeof(key));
  RefPtr<StealthBundleFontStream> stream;
  {
    MutexAutoLock lock(mLock);
    if (auto found = mStreams.Lookup(key)) {
      stream = found.Data();
    }
  }
  if (!stream) {
    return E_FAIL;
  }
  // AddRef for the caller; the table keeps its own.
  stream->AddRef();
  *aFontFileStream = stream.get();
  return S_OK;
}

// ---------------------------------------------------------------------------
// The entry
// ---------------------------------------------------------------------------

already_AddRefed<IDWriteFontFile> StealthCreateBundleFontFile(
    StealthBundleFontList::FileBlob* aBlob) {
  if (!aBlob || !aBlob->Length()) {
    return nullptr;
  }
  RefPtr<IDWriteFactory> factory = gfx::Factory::GetDWriteFactory();
  if (!factory) {
    NS_WARNING("StealthCreateBundleFontFile: no DirectWrite factory");
    return nullptr;
  }
  StealthBundleFontLoader* loader = StealthBundleFontLoader::Instance();
  const uint64_t key = loader->KeyFor(aBlob);
  RefPtr<IDWriteFontFile> fontFile;
  const HRESULT hr = factory->CreateCustomFontFileReference(
      &key, sizeof(key), loader, getter_AddRefs(fontFile));
  if (FAILED(hr)) {
    NS_WARNING("StealthCreateBundleFontFile: DirectWrite refused the file");
    return nullptr;
  }
  return fontFile.forget();
}
