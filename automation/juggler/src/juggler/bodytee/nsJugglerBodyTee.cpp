/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

#include "nsJugglerBodyTee.h"

#include <algorithm>

#include "mozilla/Atomics.h"
#include "mozilla/ClearOnShutdown.h"
#include "mozilla/ErrorResult.h"
#include "mozilla/Mutex.h"
#include "mozilla/StaticBackgroundTaskQueue.h"
#include "mozilla/StaticPtr.h"
#include "mozilla/dom/Promise.h"
#include "nsComponentManagerUtils.h"
#include "nsIFile.h"
#include "nsIFileStreams.h"
#include "nsIOutputStream.h"
#include "nsIStreamListenerTee.h"
#include "nsNetCID.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "nsXPCOM.h"
#include "prio.h"
#include "xpcpublic.h"

namespace mozilla {

// What the nsStreamListenerTee of a copy writes to. The tee is Mozilla's synchronous one: it calls Write on the thread that reads the
// stream (in practice the main thread), once per Read of the listener, with the bytes that Read gave. Write only appends them to a buffer
// of the sink (room for a block is made once per block, when the bytes pass 64 KiB); no allocation per piece, no event per piece, no write
// to the file. When the buffer holds a block (1 MiB) the whole buffer goes to the queue, moved and not copied, in one event; so the work is
// per MiB and not per piece. WriteBlockOnQueue, CloseOnQueue and GiveUpOnQueue run on the queue (one thread at a time, in the order of
// dispatch) and the file is only ever touched there. FinishOnMain and Stop are the calls from the main thread, and the flag of Stop is an
// atomic; the buffer is guarded by a mutex, as Write can come from the thread that reads and the other two from the main thread. The file
// is opened by the first block: the folder is made when it is not there.
class JugglerBodySink final : public nsIOutputStream {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIOUTPUTSTREAM

  // The bytes of a block, queued to the file when the buffer reaches this size.
  static constexpr size_t kBlockSize = 1 << 20;
  // A buffer that grows past this size is given room for the whole block at once.
  static constexpr size_t kReserveFrom = 64 * 1024;

  explicit JugglerBodySink(const nsAString& aPath) : mPath(aPath), mStopped(false), mFailed(false) {}

  // Main thread. No byte after this call reaches the file, those already queued included; what the buffer holds is let go.
  void Stop() {
    mStopped = true;
    MutexAutoLock lock(mMutex);
    ReleaseBufferLocked();
  }

  // Main thread. No more bytes come: what the buffer holds goes to the queue (unless the copy was stopped or failed), and a Write after this
  // call drops its bytes. To be called before CloseOnQueue is queued, so that the last block is before the close on the queue.
  void FinishOnMain() {
    MutexAutoLock lock(mMutex);
    if (!mStopped && !mFailed) {
      (void)FlushLocked();
    }
    mFinished = true;
    ReleaseBufferLocked();
  }

  // Queue only. Writes one block to the file, whole: a partial write of the file is written again from where it stopped.
  void WriteBlockOnQueue(const nsTArray<char>& aBlock) {
    if (mStopped || mFailed || mClosed) {
      return;
    }
    if (NS_FAILED(EnsureOpen())) {
      mFailed = true;
      return;
    }
    size_t done = 0;
    while (done < aBlock.Length()) {
      uint32_t written = 0;
      const uint32_t count = static_cast<uint32_t>(std::min<size_t>(aBlock.Length() - done, UINT32_MAX));
      nsresult rv = mFile->Write(aBlock.Elements() + done, count, &written);
      if (NS_FAILED(rv) || written == 0) {
        mFailed = true;
        return;
      }
      done += written;
    }
  }

  // Queue only. Closes the file; true when every byte is on it.
  bool CloseOnQueue() {
    if (!mFile && !mClosed && !mStopped && !mFailed && NS_FAILED(EnsureOpen())) {
      // No byte came: the file is there all the same, empty.
      mFailed = true;
    }
    mClosed = true;
    if (mFile) {
      if (NS_FAILED(mFile->Close())) {
        mFailed = true;
      }
      mFile = nullptr;
    }
    return !mFailed && !mStopped;
  }

  // Queue only. Closes the file and deletes it. A file that was never made, or is gone, is no error.
  void GiveUpOnQueue() {
    mStopped = true;
    mClosed = true;
    if (mFile) {
      (void)mFile->Close();
      mFile = nullptr;
    }
    nsCOMPtr<nsIFile> file;
    if (NS_SUCCEEDED(NS_NewLocalFile(mPath, getter_AddRefs(file)))) {
      (void)file->Remove(false);
    }
  }

 private:
  ~JugglerBodySink() = default;

  void ReleaseBufferLocked() MOZ_REQUIRES(mMutex) {
    mBuffer.Clear();
    mBuffer.Compact();
  }

  // Sends the whole buffer to the queue as one block, moved. A dispatch that fails fails the copy: the bytes are lost, and no later byte is
  // kept for a file that cannot be whole.
  nsresult FlushLocked() MOZ_REQUIRES(mMutex) {
    if (mBuffer.IsEmpty()) {
      return NS_OK;
    }
    nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
    nsresult rv = NS_ERROR_NOT_AVAILABLE;
    if (queue) {
      nsTArray<char> block = std::move(mBuffer);
      RefPtr<JugglerBodySink> self(this);
      rv = queue->Dispatch(NS_NewRunnableFunction("JugglerBodySink::WriteBlock",
                                                  [self, block = std::move(block)]() { self->WriteBlockOnQueue(block); }));
    }
    if (NS_FAILED(rv)) {
      mFailed = true;
      ReleaseBufferLocked();
    }
    return rv;
  }

  nsresult EnsureOpen() {
    if (mFile) {
      return NS_OK;
    }
    nsCOMPtr<nsIFile> file;
    nsresult rv = NS_NewLocalFile(mPath, getter_AddRefs(file));
    NS_ENSURE_SUCCESS(rv, rv);
    nsCOMPtr<nsIFile> parent;
    rv = file->GetParent(getter_AddRefs(parent));
    NS_ENSURE_SUCCESS(rv, rv);
    if (parent) {
      rv = parent->Create(nsIFile::DIRECTORY_TYPE, 0700);
      if (NS_FAILED(rv) && rv != NS_ERROR_FILE_ALREADY_EXISTS) {
        return rv;
      }
    }
    nsCOMPtr<nsIFileOutputStream> out = do_CreateInstance(NS_LOCALFILEOUTPUTSTREAM_CONTRACTID, &rv);
    NS_ENSURE_SUCCESS(rv, rv);
    rv = out->Init(file, PR_WRONLY | PR_CREATE_FILE | PR_TRUNCATE, 0600, 0);
    NS_ENSURE_SUCCESS(rv, rv);
    mFile = out;
    return NS_OK;
  }

  const nsString mPath;
  // Queue only.
  nsCOMPtr<nsIOutputStream> mFile;
  bool mClosed = false;
  // Any thread, under the mutex: the bytes that did not make a block yet, and whether the end of the body came.
  Mutex mMutex{"JugglerBodySink::mMutex"};
  nsTArray<char> mBuffer MOZ_GUARDED_BY(mMutex);
  bool mFinished MOZ_GUARDED_BY(mMutex) = false;
  // Any thread.
  Atomic<bool> mStopped;
  Atomic<bool> mFailed;
};

NS_IMPL_ISUPPORTS(JugglerBodySink, nsIOutputStream)

// The tee says what it read as many bytes as it wrote: a write that is dropped (the copy was given up, finished or failed) takes them all, or
// the tee's loop would offer them again. The bytes are copied once, into the buffer; the block goes to the queue when the buffer is full.
NS_IMETHODIMP JugglerBodySink::Write(const char* aBuf, uint32_t aCount, uint32_t* aWritten) {
  *aWritten = aCount;
  if (mStopped || mFailed) {
    return NS_OK;
  }
  MutexAutoLock lock(mMutex);
  // Said again under the mutex: Stop frees the buffer after it set the flag, and nothing is added to it after that.
  if (mStopped || mFailed || mFinished) {
    return NS_OK;
  }
  // Growth by doubling copies about 2 MiB for each block of 1 MiB (32K + 64K + ... + 1M), on the thread that reads. One reserve per block,
  // made when the bytes pass 64 KiB, leaves a copy of at most the 64 KiB that are already in the buffer; a response under 64 KiB never
  // reserves. When the reserve fails the buffer grows as it would have, and the append below decides, as before.
  if (mBuffer.Length() <= kReserveFrom && mBuffer.Length() + aCount > kReserveFrom && mBuffer.Capacity() < kBlockSize) {
    (void)mBuffer.SetCapacity(kBlockSize + kReserveFrom, fallible);
  }
  if (!mBuffer.AppendElements(aBuf, aCount, fallible)) {
    mFailed = true;
    ReleaseBufferLocked();
    return NS_ERROR_OUT_OF_MEMORY;
  }
  if (mBuffer.Length() >= kBlockSize) {
    return FlushLocked();
  }
  return NS_OK;
}

// The file is closed by CloseOnQueue and GiveUpOnQueue, never by the tee.
NS_IMETHODIMP JugglerBodySink::Close() { return NS_OK; }

NS_IMETHODIMP JugglerBodySink::Flush() { return NS_OK; }

NS_IMETHODIMP JugglerBodySink::StreamStatus() { return mFailed ? NS_ERROR_FAILURE : NS_OK; }

NS_IMETHODIMP JugglerBodySink::WriteFrom(nsIInputStream*, uint32_t, uint32_t*) { return NS_ERROR_NOT_IMPLEMENTED; }

NS_IMETHODIMP JugglerBodySink::WriteSegments(nsReadSegmentFun, void*, uint32_t, uint32_t*) { return NS_ERROR_NOT_IMPLEMENTED; }

// The tee needs a blocking sink: it writes it on the thread that reads, and a Write that answers less than the count is offered the rest.
NS_IMETHODIMP JugglerBodySink::IsNonBlocking(bool* aNonBlocking) {
  *aNonBlocking = false;
  return NS_OK;
}

// What the nsStreamListenerTee of a copy hands the chunks to, in place of the original listener: it notes that the chunk reached it, and
// calls the original listener with what the tee gave, answering what the listener answered, as it is. So the caller can tell a tee that
// failed before the listener (a chunk that did not reach it: the page has to get it some other way) from a listener that failed. Main
// thread only, as the tee is. Nothing else is done to the chunk: the stream is the tee's, which is the channel's.
class JugglerListenerForwarder final : public nsIStreamListener {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

  explicit JugglerListenerForwarder(nsIStreamListener* aOriginal) : mOriginal(aOriginal) {}

  void StartChunk() { mReached = false; }
  bool Reached() const { return mReached; }

 private:
  ~JugglerListenerForwarder() = default;

  nsCOMPtr<nsIStreamListener> mOriginal;
  bool mReached = false;
};

NS_IMPL_ISUPPORTS(JugglerListenerForwarder, nsIStreamListener, nsIRequestObserver)

// The tee is never asked for the start and the stop of the request (the original listener gets them from the channel as it always did),
// but its interface asks for them: they go to the original listener all the same.
NS_IMETHODIMP JugglerListenerForwarder::OnStartRequest(nsIRequest* aRequest) { return mOriginal->OnStartRequest(aRequest); }

NS_IMETHODIMP JugglerListenerForwarder::OnStopRequest(nsIRequest* aRequest, nsresult aStatus) {
  return mOriginal->OnStopRequest(aRequest, aStatus);
}

// Noted before the call: a listener that throws has been reached all the same.
NS_IMETHODIMP JugglerListenerForwarder::OnDataAvailable(nsIRequest* aRequest, nsIInputStream* aInputStream, uint64_t aOffset,
                                                        uint32_t aCount) {
  MOZ_ASSERT(NS_IsMainThread());
  mReached = true;
  return mOriginal->OnDataAvailable(aRequest, aInputStream, aOffset, aCount);
}

namespace {

StaticRefPtr<nsJugglerBodyTee> sService;

// The DOM promise of the caller, settled on the main thread when the promise of the body settles: with its value, and with false for a
// rejection (the promises of this component are never rejected; this is only a guard).
nsresult SettleWith(JSContext* aCx, const RefPtr<JugglerBodyPromise>& aBody, dom::Promise** aPromise) {
  ErrorResult erv;
  RefPtr<dom::Promise> promise = dom::Promise::Create(xpc::CurrentNativeGlobal(aCx), erv);
  if (erv.Failed()) {
    return erv.StealNSResult();
  }
  aBody->Then(
      GetMainThreadSerialEventTarget(), __func__, [promise](bool aValue) { promise->MaybeResolve(aValue); },
      [promise](nsresult) { promise->MaybeResolve(false); });
  promise.forget(aPromise);
  return NS_OK;
}

}  // namespace

NS_IMPL_ISUPPORTS(JugglerBodyCopy, nsIJugglerBodyCopy)

JugglerBodyCopy::JugglerBodyCopy(nsIStreamListener* aTee, JugglerListenerForwarder* aForwarder, JugglerBodySink* aSink)
    : mTee(aTee), mForwarder(aForwarder), mSink(aSink) {}

// A copy nobody finished or gave up (its owner went without saying) is given up here: the file is closed and deleted on the queue all the same.
JugglerBodyCopy::~JugglerBodyCopy() {
  if (!mFinished && !mGone) {
    (void)GiveUpCopy();
  }
}

already_AddRefed<nsIStreamListener> JugglerBodyCopy::Listener() const {
  nsCOMPtr<nsIStreamListener> listener = mTee;
  return listener.forget();
}

// The tee is let go here, and with it the original listener: nothing after the end of the request is called on it, and the file's owner can
// live as long as the entry of the body does. The writes already queued hold what they need (the sink, the bytes).
RefPtr<JugglerBodyPromise> JugglerBodyCopy::FinishCopy() {
  MOZ_ASSERT(NS_IsMainThread());
  if (mFinished) {
    return mFinished;
  }
  mTee = nullptr;
  mForwarder = nullptr;
  // The last block (what the buffer holds) is queued before the close.
  mSink->FinishOnMain();
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  if (!queue) {
    mFinished = JugglerBodyPromise::CreateAndResolve(false, __func__);
    return mFinished;
  }
  RefPtr<JugglerBodySink> sink = mSink;
  mFinished = InvokeAsync(queue, __func__, [sink]() { return JugglerBodyPromise::CreateAndResolve(sink->CloseOnQueue(), __func__); });
  return mFinished;
}

RefPtr<JugglerBodyPromise> JugglerBodyCopy::GiveUpCopy() {
  MOZ_ASSERT(NS_IsMainThread());
  if (mGone) {
    return mGone;
  }
  // From here no write adds a byte, whichever of them was queued already.
  mSink->Stop();
  mTee = nullptr;
  mForwarder = nullptr;
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  if (!queue) {
    mGone = JugglerBodyPromise::CreateAndResolve(false, __func__);
    return mGone;
  }
  RefPtr<JugglerBodySink> sink = mSink;
  mGone = InvokeAsync(queue, __func__, [sink]() {
    sink->GiveUpOnQueue();
    return JugglerBodyPromise::CreateAndResolve(true, __func__);
  });
  return mGone;
}

NS_IMETHODIMP JugglerBodyCopy::GetListener(nsIStreamListener** aListener) {
  *aListener = Listener().take();
  return NS_OK;
}

NS_IMETHODIMP JugglerBodyCopy::StartChunk() {
  MOZ_ASSERT(NS_IsMainThread());
  if (mForwarder) {
    mForwarder->StartChunk();
  }
  return NS_OK;
}

NS_IMETHODIMP JugglerBodyCopy::GetReached(bool* aReached) {
  MOZ_ASSERT(NS_IsMainThread());
  *aReached = mForwarder && mForwarder->Reached();
  return NS_OK;
}

NS_IMETHODIMP JugglerBodyCopy::Finish(JSContext* aCx, dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  return SettleWith(aCx, FinishCopy(), aPromise);
}

NS_IMETHODIMP JugglerBodyCopy::GiveUp(JSContext* aCx, dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  return SettleWith(aCx, GiveUpCopy(), aPromise);
}

NS_IMPL_ISUPPORTS(nsJugglerBodyTee, nsIJugglerBodyTee)

already_AddRefed<nsIJugglerBodyTee> nsJugglerBodyTee::GetSingleton() {
  if (!sService) {
    sService = new nsJugglerBodyTee();
    ClearOnShutdown(&sService);
  }
  return do_AddRef(sService);
}

// One serial queue for the whole browser, made when the first body is opened. A write is then after the cleanup that came before it, and
// after the writes before it, by the order of the queue and never by a time. The streams transport service is not this: its threads run
// events in parallel.
already_AddRefed<nsISerialEventTarget> nsJugglerBodyTee::Queue() {
  static StaticBackgroundTaskQueue sQueue("JugglerBodies");
  return sQueue.Get();
}

nsresult nsJugglerBodyTee::OpenCopy(const nsAString& aPath, nsIStreamListener* aOriginalListener, JugglerBodyCopy** aCopy) {
  MOZ_ASSERT(NS_IsMainThread());
  NS_ENSURE_ARG_POINTER(aOriginalListener);
  NS_ENSURE_ARG_POINTER(aCopy);
  // The queue is checked here so that a copy is not opened after the shutdown; the sink asks for it again when it has a block.
  nsCOMPtr<nsISerialEventTarget> queue = Queue();
  NS_ENSURE_TRUE(queue, NS_ERROR_NOT_AVAILABLE);
  nsresult rv;
  nsCOMPtr<nsIStreamListenerTee> tee = do_CreateInstance(NS_STREAMLISTENERTEE_CONTRACTID, &rv);
  NS_ENSURE_SUCCESS(rv, rv);
  RefPtr<JugglerBodySink> sink = new JugglerBodySink(aPath);
  RefPtr<JugglerListenerForwarder> forwarder = new JugglerListenerForwarder(aOriginalListener);
  // The synchronous tee: the sink is written on the thread that reads, and it only fills its buffer there (see JugglerBodySink).
  rv = tee->Init(forwarder, sink, nullptr);
  NS_ENSURE_SUCCESS(rv, rv);
  nsCOMPtr<nsIStreamListener> listener = tee;
  RefPtr<JugglerBodyCopy> copy = new JugglerBodyCopy(listener, forwarder, sink);
  copy.forget(aCopy);
  return NS_OK;
}

RefPtr<JugglerBodyPromise> nsJugglerBodyTee::RemoveFolderOnQueue(const nsAString& aPath) {
  nsCOMPtr<nsISerialEventTarget> queue = Queue();
  if (!queue) {
    return JugglerBodyPromise::CreateAndResolve(false, __func__);
  }
  nsString path(aPath);
  return InvokeAsync(queue, __func__, [path]() {
    bool gone = false;
    nsCOMPtr<nsIFile> folder;
    if (NS_SUCCEEDED(NS_NewLocalFile(path, getter_AddRefs(folder)))) {
      nsresult rv = folder->Remove(true);
      gone = NS_SUCCEEDED(rv) || rv == NS_ERROR_FILE_NOT_FOUND;
    }
    return JugglerBodyPromise::CreateAndResolve(gone, __func__);
  });
}

NS_IMETHODIMP nsJugglerBodyTee::Open(const nsAString& aPath, nsIStreamListener* aOriginalListener, nsIJugglerBodyCopy** aCopy) {
  RefPtr<JugglerBodyCopy> copy;
  nsresult rv = OpenCopy(aPath, aOriginalListener, getter_AddRefs(copy));
  NS_ENSURE_SUCCESS(rv, rv);
  copy.forget(aCopy);
  return NS_OK;
}

NS_IMETHODIMP nsJugglerBodyTee::RemoveFolder(const nsAString& aPath, JSContext* aCx, dom::Promise** aPromise) {
  MOZ_ASSERT(NS_IsMainThread());
  return SettleWith(aCx, RemoveFolderOnQueue(aPath), aPromise);
}

}  // namespace mozilla
