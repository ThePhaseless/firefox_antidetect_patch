/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The copy of a response body that Juggler keeps for Network.getResponseBody (juggler/bodytee): Mozilla's stream listener tee over the
// listener of a channel, filling a buffer that goes to a file on one serial queue in blocks of 1 MiB. The tests use the C++ side of the
// component (the MozPromises that the DOM promises of the XPCOM methods are made from), so no JavaScript runs. Every wait is the event loop
// spinning until a promise settles, never a time. What the file holds at a moment is read by a marker: a task on the queue, after what was
// queued before it, that opens the file by its path (a new nsIFile each time) and reads the bytes it holds: whether it is there, and how
// many bytes and which.
//
//   ABodyIsWrittenOnTheQueueInBlocksOfOneMiB         the file grows by a block of 1 MiB at a time, never on the thread that reads; the rest
//                                                    of the last block is written by finish()
//   ChunksReachTheListenerEqualAndTheFileInOrder     the listener gets every chunk as it came; the file has them in order, across blocks
//   FinishSettlesOnTheQueueAfterTheFileIsClosed      the promise of finish() is not settled before the queue closed the file
//   GiveUpStopsTheWritesAndTheFileGoesOnTheQueue     after giveUp() no byte is written, a block queued before it included; the file is
//                                                    deleted, finish() says false
//
// Red on the old code, for each test, is written where the test asks for it.

#include <algorithm>

#include "gtest/gtest.h"
#include "mozilla/Assertions.h"
#include "mozilla/Monitor.h"
#include "mozilla/MozPromise.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/gtest/MozAssertions.h"
#include "nsCOMPtr.h"
#include "nsDirectoryServiceDefs.h"
#include "nsDirectoryServiceUtils.h"
#include "nsIFile.h"
#include "nsIInputStream.h"
#include "nsIRequest.h"
#include "nsIStreamListener.h"
#include "nsJugglerBodyTee.h"
#include "nsNetUtil.h"
#include "nsStreamUtils.h"
#include "nsString.h"
#include "nsStringStream.h"
#include "nsTArray.h"
#include "nsThreadUtils.h"
#include "prinrval.h"

using namespace mozilla;

namespace {

// The listener of a channel as the copy sees it: it reads every byte of the stream it is given (what it reads is what the tee writes).
class RecordingListener final : public nsIStreamListener {
 public:
  NS_DECL_ISUPPORTS
  NS_DECL_NSIREQUESTOBSERVER
  NS_DECL_NSISTREAMLISTENER

  nsCString mReceived;
  uint32_t mChunks = 0;

 private:
  ~RecordingListener() = default;
};

NS_IMPL_ISUPPORTS(RecordingListener, nsIStreamListener, nsIRequestObserver)

NS_IMETHODIMP RecordingListener::OnStartRequest(nsIRequest*) { return NS_OK; }

NS_IMETHODIMP RecordingListener::OnStopRequest(nsIRequest*, nsresult) { return NS_OK; }

NS_IMETHODIMP RecordingListener::OnDataAvailable(nsIRequest*, nsIInputStream* aStream, uint64_t, uint32_t aCount) {
  char buffer[512];
  uint32_t left = aCount;
  while (left) {
    uint32_t read = 0;
    nsresult rv = aStream->Read(buffer, std::min<uint32_t>(sizeof(buffer), left), &read);
    NS_ENSURE_SUCCESS(rv, rv);
    if (!read) {
      break;
    }
    mReceived.Append(buffer, read);
    left -= read;
  }
  mChunks++;
  return NS_OK;
}

// A task on the queue that does not end until the main thread opens the gate: whatever is queued after it waits behind it.
class Gate final {
 public:
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Gate)

  void Wait() {
    // Runs on the background queue of the tee, never on the main thread, which would block its event loop.
    MOZ_RELEASE_ASSERT(!NS_IsMainThread());
    MonitorAutoLock lock(mMonitor);
    while (!mOpen) {
      lock.Wait();
    }
  }

  void Open() {
    MonitorAutoLock lock(mMonitor);
    mOpen = true;
    lock.NotifyAll();
  }

 private:
  ~Gate() = default;

  Monitor mMonitor{"TestJugglerBodyTee gate"};
  bool mOpen = false;
};

// What a promise of the component settled with, after the event loop spun until it did.
struct Settled {
  bool mDone = false;
  bool mValue = false;
};

void SpinUntilSettled(const RefPtr<JugglerBodyPromise>& aPromise, Settled* aSettled) {
  aPromise->Then(
      GetCurrentSerialEventTarget(), __func__,
      [aSettled](bool aValue) {
        aSettled->mValue = aValue;
        aSettled->mDone = true;
      },
      [aSettled](nsresult) { aSettled->mDone = true; });
  EXPECT_TRUE(SpinEventLoopUntil("TestJugglerBodyTee: a promise of the component settles"_ns, [&] { return aSettled->mDone; }));
}

// The same bytes in every test: chunks of every length from 1 to 700, every byte value among them.
nsCString ChunkOf(uint32_t aIndex) {
  const uint32_t size = 1 + (aIndex * 37) % 700;
  nsCString chunk;
  chunk.SetLength(size);
  for (uint32_t j = 0; j < size; j++) {
    chunk.BeginWriting()[j] = static_cast<char>((aIndex * 31 + j * 7) & 0xFF);
  }
  return chunk;
}

// Chunks of 32 KiB, a different content at each position of the body (and in each chunk), so that a block written out of order, twice or
// short is not the bytes of the body.
nsCString PieceOf(uint32_t aIndex) {
  const uint32_t size = 32 * 1024;
  nsCString piece;
  piece.SetLength(size);
  for (uint32_t j = 0; j < size; j++) {
    piece.BeginWriting()[j] = static_cast<char>((aIndex * 131 + j * 7 + (j >> 8) * 13) & 0xFF);
  }
  return piece;
}

constexpr uint32_t kMiB = 1 << 20;

// What a marker on the queue read from the file: the bytes it holds and their number (mSize is -1 when the file is not there, -2 when it is
// there and cannot be opened or read, -3 when the marker did not run).
struct FileSeen {
  int64_t mSize = -1;
  nsCString mBytes;
};

typedef MozPromise<FileSeen, nsresult, /* IsExclusive = */ true> FileSeenPromise;

// The file is opened by its path, with an nsIFile made for the occasion, and read to its end: what a stat says of a file that another
// handle is writing is not a proof on Windows, the bytes that are read are.
RefPtr<FileSeenPromise> MarkerOnQueue(nsISerialEventTarget* aQueue, const nsString& aPath) {
  return InvokeAsync(aQueue, __func__, [aPath]() {
    FileSeen seen;
    nsCOMPtr<nsIFile> file;
    if (NS_SUCCEEDED(NS_NewLocalFile(aPath, getter_AddRefs(file)))) {
      nsCOMPtr<nsIInputStream> input;
      if (NS_SUCCEEDED(NS_NewLocalFileInputStream(getter_AddRefs(input), file))) {
        if (NS_SUCCEEDED(NS_ConsumeStream(input, UINT32_MAX, seen.mBytes))) {
          seen.mSize = static_cast<int64_t>(seen.mBytes.Length());
        } else {
          seen.mBytes.Truncate();
          seen.mSize = -2;
        }
        (void)input->Close();
      } else {
        bool exists = false;
        seen.mSize = NS_SUCCEEDED(file->Exists(&exists)) && !exists ? -1 : -2;
      }
    } else {
      seen.mSize = -2;
    }
    return FileSeenPromise::CreateAndResolve(std::move(seen), __func__);
  });
}

FileSeen SpinUntilSize(const RefPtr<FileSeenPromise>& aMarker) {
  bool done = false;
  FileSeen seen;
  seen.mSize = -3;
  aMarker->Then(
      GetCurrentSerialEventTarget(), __func__,
      [&](FileSeen&& aSeen) {
        seen = std::move(aSeen);
        done = true;
      },
      [&](nsresult) { done = true; });
  EXPECT_TRUE(SpinEventLoopUntil("TestJugglerBodyTee: a marker on the queue runs"_ns, [&] { return done; }));
  return seen;
}

// Whether aBytes, what a marker read, are the first bytes of aWhole, the body as it was given to the tee.
bool IsPrefixOf(const nsCString& aBytes, const nsCString& aWhole) {
  return aBytes.Length() <= aWhole.Length() && Substring(aWhole, 0, aBytes.Length()).Equals(aBytes);
}

// What was given to the tee so far.
struct Fed {
  nsCString mBytes;
  uint64_t mOffset = 0;
  uint32_t mChunks = 0;
  uint32_t mIndex = 0;
};

class StealthJugglerBodyTee : public ::testing::Test {
 protected:
  void SetUp() override {
    nsCOMPtr<nsIFile> temp;
    ASSERT_NS_SUCCEEDED(NS_GetSpecialDirectory(NS_OS_TEMP_DIR, getter_AddRefs(temp)));
    nsAutoString name(u"JugglerBodyTee-");
    name.Append(NS_ConvertUTF8toUTF16(::testing::UnitTest::GetInstance()->current_test_info()->name()));
    name.Append(u"-");
    name.AppendInt(static_cast<uint32_t>(PR_IntervalNow()));
    ASSERT_NS_SUCCEEDED(temp->Clone(getter_AddRefs(mFolder)));
    ASSERT_NS_SUCCEEDED(mFolder->Append(name));
  }

  void TearDown() override {
    if (mFolder) {
      (void)mFolder->Remove(true);
    }
  }

  // <folder>/page/<name>: neither the folder of the test nor `page` is there when the copy opens, as the folder of a page is not there
  // when its first body arrives.
  nsCOMPtr<nsIFile> FileNamed(const char* aName) {
    nsCOMPtr<nsIFile> file;
    EXPECT_NS_SUCCEEDED(mFolder->Clone(getter_AddRefs(file)));
    EXPECT_NS_SUCCEEDED(file->Append(u"page"_ns));
    EXPECT_NS_SUCCEEDED(file->AppendNative(nsDependentCString(aName)));
    return file;
  }

  static nsString PathOf(nsIFile* aFile) {
    nsString path;
    EXPECT_NS_SUCCEEDED(aFile->GetPath(path));
    return path;
  }

  static nsCString ReadFile(nsIFile* aFile) {
    nsCString bytes;
    nsCOMPtr<nsIInputStream> input;
    EXPECT_NS_SUCCEEDED(NS_NewLocalFileInputStream(getter_AddRefs(input), aFile));
    if (input) {
      EXPECT_NS_SUCCEEDED(NS_ConsumeStream(input, UINT32_MAX, bytes));
      (void)input->Close();
    }
    return bytes;
  }

  // One chunk of the channel, handed to the tee: the stream is the channel's, the tee gives the listener its own stream over it.
  static void Feed(nsIStreamListener* aTee, const nsCString& aChunk, uint64_t* aOffset) {
    nsCOMPtr<nsIInputStream> stream;
    ASSERT_NS_SUCCEEDED(NS_NewCStringInputStream(getter_AddRefs(stream), aChunk));
    ASSERT_NS_SUCCEEDED(aTee->OnDataAvailable(nullptr, stream, *aOffset, aChunk.Length()));
    *aOffset += aChunk.Length();
  }

  // Chunks of ChunkOf, one after the other, until at least aBytes more were given.
  static void FeedAtLeast(nsIStreamListener* aTee, uint64_t aBytes, Fed* aFed) {
    const size_t until = aFed->mBytes.Length() + aBytes;
    while (aFed->mBytes.Length() < until) {
      nsCString chunk = ChunkOf(aFed->mIndex++);
      aFed->mBytes.Append(chunk);
      Feed(aTee, chunk, &aFed->mOffset);
      aFed->mChunks++;
    }
  }

  RefPtr<JugglerBodyCopy> Open(nsIFile* aFile, nsIStreamListener* aListener) {
    RefPtr<JugglerBodyCopy> copy;
    EXPECT_NS_SUCCEEDED(nsJugglerBodyTee::OpenCopy(PathOf(aFile), aListener, getter_AddRefs(copy)));
    return copy;
  }

  nsCOMPtr<nsIFile> mFolder;
};

}  // namespace

// The file grows by a block of 1 MiB, written on the queue, and not by a write per piece that the listener read. 96 pieces of 32 KiB (3 MiB)
// go through the tee, and a marker on the queue after each one reads the file: not there up to the 31st piece, then 1, 2 and 3 MiB at the
// 32nd, the 64th and the 96th, so it changed 3 times, and what it holds is each time the first bytes of the body. Half a block more
// (16 pieces) does not change it; finish() writes it, and the file is every byte (3.5 MiB). Then the same with the queue held by a gate:
// 64 pieces (2 MiB) are given and the file is not there, on this thread:
// the bytes of the blocks are on the queue, and the write is the queue's (control: this holds for the old code too).
// Red on the old code (one write, one malloc and one event per Read of the listener: JugglerBodySink::Write and the InitAsync of OpenCopy in
// nsJugglerBodyTee.cpp): the file is there after the 1st piece (32 KiB), `changes` is 96, and the size after the 1st piece is not -1.
TEST_F(StealthJugglerBodyTee, ABodyIsWrittenOnTheQueueInBlocksOfOneMiB) {
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  ASSERT_TRUE(queue);

  {
    nsCOMPtr<nsIFile> file = FileNamed("blocks");
    const nsString path = PathOf(file);
    RefPtr<RecordingListener> listener = new RecordingListener();
    RefPtr<JugglerBodyCopy> copy = Open(file, listener);
    ASSERT_TRUE(copy);
    nsCOMPtr<nsIStreamListener> tee = copy->Listener();
    ASSERT_TRUE(tee);

    nsCString expected;
    uint64_t offset = 0;
    nsTArray<int64_t> sizes;
    nsTArray<bool> prefixes;
    for (uint32_t i = 0; i < 96; i++) {
      nsCString piece = PieceOf(i);
      expected.Append(piece);
      Feed(tee, piece, &offset);
      const FileSeen seen = SpinUntilSize(MarkerOnQueue(queue, path));
      sizes.AppendElement(seen.mSize);
      prefixes.AppendElement(IsPrefixOf(seen.mBytes, expected));
    }
    uint32_t changes = 0;
    int64_t last = -1;
    for (int64_t size : sizes) {
      if (size != last) {
        changes++;
        last = size;
      }
    }
    EXPECT_EQ(changes, 3u) << "the size of the file changes once per block";
    for (uint32_t i = 0; i < 96; i++) {
      const uint32_t pieces = i + 1;
      const int64_t want = pieces >= 32 ? static_cast<int64_t>(pieces / 32) * kMiB : -1;
      ASSERT_EQ(sizes[i], want) << "the file after " << pieces << " pieces of 32 KiB (-1: not there)";
      ASSERT_TRUE(prefixes[i]) << "the file after " << pieces << " pieces holds the first bytes of the body";
    }

    // Half a block: nothing is written for it before the end.
    for (uint32_t i = 96; i < 112; i++) {
      nsCString piece = PieceOf(i);
      expected.Append(piece);
      Feed(tee, piece, &offset);
      const FileSeen seen = SpinUntilSize(MarkerOnQueue(queue, path));
      ASSERT_EQ(seen.mSize, static_cast<int64_t>(3) * kMiB) << "after piece " << i + 1 << ": half a block is not written";
      ASSERT_TRUE(IsPrefixOf(seen.mBytes, expected)) << "after piece " << i + 1 << ": the file holds the first bytes of the body";
    }
    ASSERT_EQ(expected.Length(), 112u * 32 * 1024);
    ASSERT_TRUE(listener->mReceived.Equals(expected)) << "the listener must get every piece as it came";

    Settled finished;
    SpinUntilSettled(copy->FinishCopy(), &finished);
    ASSERT_TRUE(finished.mValue) << "every byte is on disk";
    ASSERT_TRUE(ReadFile(file).Equals(expected)) << "finish() wrote the half block that was left, after the three before it";
  }

  // The queue is held: nothing is written on the thread that gives the bytes.
  {
    nsCOMPtr<nsIFile> file = FileNamed("held");
    const nsString path = PathOf(file);
    RefPtr<RecordingListener> listener = new RecordingListener();
    RefPtr<JugglerBodyCopy> copy = Open(file, listener);
    ASSERT_TRUE(copy);
    nsCOMPtr<nsIStreamListener> tee = copy->Listener();
    ASSERT_TRUE(tee);

    RefPtr<Gate> gate = new Gate();
    ASSERT_NS_SUCCEEDED(queue->Dispatch(NS_NewRunnableFunction("TestJugglerBodyTee gate", [gate] {
      MOZ_RELEASE_ASSERT(!NS_IsMainThread());
      gate->Wait();
    })));
    uint64_t offset = 0;
    for (uint32_t i = 0; i < 64; i++) {
      Feed(tee, PieceOf(i), &offset);
    }
    nsCOMPtr<nsIFile> fresh;
    ASSERT_NS_SUCCEEDED(NS_NewLocalFile(path, getter_AddRefs(fresh)));
    bool exists = true;
    ASSERT_NS_SUCCEEDED(fresh->Exists(&exists));
    EXPECT_FALSE(exists) << "no write on the thread that gave the bytes: the queue is held";
    RefPtr<FileSeenPromise> marker = MarkerOnQueue(queue, path);
    gate->Open();
    EXPECT_EQ(SpinUntilSize(marker).mSize, static_cast<int64_t>(2) * kMiB) << "the two blocks are written once the queue is free";
    Settled finished;
    SpinUntilSettled(copy->FinishCopy(), &finished);
    EXPECT_TRUE(finished.mValue);
  }
}

// Chunks of 1 to 700 bytes go through the tee, until the body is more than 3 MiB (so more than three blocks): the listener gets each one
// equal, and the file, written on the queue in blocks, has the same bytes in the same order, the last block (the rest) included. The folder
// of the file (two levels, none of them there) is made by the first block.
// Red on the old code: with the queue of the writes not serial (a target that runs events in parallel, as the stream transport
// service's pool does: Queue() in nsJugglerBodyTee.cpp), the write events of one copy overlap and the file comes out out of order or short.
TEST_F(StealthJugglerBodyTee, ChunksReachTheListenerEqualAndTheFileInOrder) {
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  ASSERT_TRUE(queue);
  nsCOMPtr<nsISerialEventTarget> again = nsJugglerBodyTee::Queue();
  ASSERT_TRUE(queue == again) << "the queue of the browser is one";

  nsCOMPtr<nsIFile> file = FileNamed("chunks");
  RefPtr<RecordingListener> listener = new RecordingListener();
  RefPtr<JugglerBodyCopy> copy = Open(file, listener);
  ASSERT_TRUE(copy);
  nsCOMPtr<nsIStreamListener> tee = copy->Listener();
  ASSERT_TRUE(tee);

  Fed fed;
  FeedAtLeast(tee, 3 * static_cast<uint64_t>(kMiB) + 1, &fed);
  const nsCString& expected = fed.mBytes;
  ASSERT_GT(expected.Length(), 3u * kMiB);
  ASSERT_EQ(listener->mChunks, fed.mChunks);
  ASSERT_TRUE(listener->mReceived.Equals(expected)) << "the listener must get every chunk as it came";

  Settled finished;
  SpinUntilSettled(copy->FinishCopy(), &finished);
  ASSERT_TRUE(finished.mValue) << "every byte is on disk";
  ASSERT_TRUE(ReadFile(file).Equals(expected)) << "the file must have the bytes of the listener, in order";

  // The cleanup of the folder goes through the same queue and leaves nothing.
  Settled removed;
  SpinUntilSettled(nsJugglerBodyTee::RemoveFolderOnQueue(PathOf(mFolder)), &removed);
  ASSERT_TRUE(removed.mValue);
  bool exists = true;
  ASSERT_NS_SUCCEEDED(mFolder->Exists(&exists));
  ASSERT_FALSE(exists);
}

// The promise of finish() settles from the queue, after the file is closed. A gate holds the queue: finish() is queued behind it and
// a runnable of the main thread opens it afterwards, so a promise settled before the queue ran (the callback below then runs before that
// runnable) is seen. Once settled the file is closed: it is deleted (a file that is open is not, on Windows) and had every byte.
// Red on the old code: with finish() resolved at once (on the main thread, before the close is queued: FinishCopy() in nsJugglerBodyTee.cpp),
// `openedWhenSettled` is false, and so is the removal on Windows.
TEST_F(StealthJugglerBodyTee, FinishSettlesOnTheQueueAfterTheFileIsClosed) {
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  ASSERT_TRUE(queue);
  nsCOMPtr<nsIFile> file = FileNamed("finish");
  RefPtr<RecordingListener> listener = new RecordingListener();
  RefPtr<JugglerBodyCopy> copy = Open(file, listener);
  ASSERT_TRUE(copy);
  nsCOMPtr<nsIStreamListener> tee = copy->Listener();
  ASSERT_TRUE(tee);

  nsCString expected;
  uint64_t offset = 0;
  for (uint32_t i = 0; i < 200; i++) {
    nsCString chunk = ChunkOf(i);
    expected.Append(chunk);
    Feed(tee, chunk, &offset);
  }

  // The gate comes after the 200 writes and before the close.
  RefPtr<Gate> gate = new Gate();
  ASSERT_NS_SUCCEEDED(queue->Dispatch(NS_NewRunnableFunction("TestJugglerBodyTee gate", [gate] {
    MOZ_RELEASE_ASSERT(!NS_IsMainThread());
    gate->Wait();
  })));
  bool gateOpened = false;
  bool openedWhenSettled = false;
  Settled finished;
  RefPtr<JugglerBodyPromise> promise = copy->FinishCopy();
  promise->Then(
      GetCurrentSerialEventTarget(), __func__,
      [&](bool aValue) {
        openedWhenSettled = gateOpened;
        finished.mValue = aValue;
        finished.mDone = true;
      },
      [&](nsresult) { finished.mDone = true; });
  ASSERT_NS_SUCCEEDED(NS_DispatchToMainThread(NS_NewRunnableFunction("TestJugglerBodyTee open the gate", [&] {
    gateOpened = true;
    gate->Open();
  })));
  ASSERT_TRUE(SpinEventLoopUntil("TestJugglerBodyTee: finish() settles"_ns, [&] { return finished.mDone; }));

  EXPECT_TRUE(openedWhenSettled) << "finish() settled before the queue was free: the file was not closed by the queue";
  EXPECT_TRUE(finished.mValue);
  EXPECT_TRUE(ReadFile(file).Equals(expected)) << "the file has every byte";
  // Said twice, answered twice with the same promise.
  Settled again;
  SpinUntilSettled(copy->FinishCopy(), &again);
  EXPECT_TRUE(again.mValue);
  EXPECT_NS_SUCCEEDED(file->Remove(false)) << "the file is closed: it can be deleted";
  nsCOMPtr<nsIStreamListener> afterFinish = copy->Listener();
  EXPECT_EQ(afterFinish.get(), nullptr) << "the tee, and the original listener with it, is let go at finish()";
}

// giveUp(): no byte is written from then on, the file is deleted on the queue (after what was queued before), and finish() says false.
// The tee itself goes on: the listener gets the chunks that come after the give-up (the delivery is not the copy's). First a copy whose file
// exists (more than a block was given, so the first block ran) and is then given up: the file is deleted (closed first, or Windows refuses).
// Then a copy with a block written (S1) and another block queued behind a gate, given up while the gate is shut, and fed more than a block
// after the give-up: the block that was queued before the give-up is not written (the file is S1 big when the queue gets to the marker M1
// that was queued after it), and not one byte after makes the file again (M2: no file).
// Red on the old code: with the stop of the writes missing (JugglerBodySink::Stop, and the `mStopped` tests in WriteBlockOnQueue and in Write()),
// the block queued behind the gate makes the file bigger than S1, and the blocks after the give-up make the file again: `exists` is true.
TEST_F(StealthJugglerBodyTee, GiveUpStopsTheWritesAndTheFileGoesOnTheQueue) {
  nsCOMPtr<nsISerialEventTarget> queue = nsJugglerBodyTee::Queue();
  ASSERT_TRUE(queue);

  // a copy whose file exists
  {
    nsCOMPtr<nsIFile> file = FileNamed("existing");
    RefPtr<RecordingListener> listener = new RecordingListener();
    RefPtr<JugglerBodyCopy> copy = Open(file, listener);
    ASSERT_TRUE(copy);
    nsCOMPtr<nsIStreamListener> tee = copy->Listener();
    ASSERT_TRUE(tee);
    Fed fed;
    FeedAtLeast(tee, kMiB + 1, &fed);
    // The writes ran when a task queued after them did.
    Settled marker;
    SpinUntilSettled(InvokeAsync(queue, __func__, [] { return JugglerBodyPromise::CreateAndResolve(true, __func__); }), &marker);
    bool exists = false;
    ASSERT_NS_SUCCEEDED(file->Exists(&exists));
    ASSERT_TRUE(exists) << "the writes made the file";

    Settled gone;
    SpinUntilSettled(copy->GiveUpCopy(), &gone);
    ASSERT_TRUE(gone.mValue);
    ASSERT_NS_SUCCEEDED(file->Exists(&exists));
    ASSERT_FALSE(exists) << "the file is deleted on the queue, closed first";
    Settled finished;
    SpinUntilSettled(copy->FinishCopy(), &finished);
    ASSERT_TRUE(finished.mDone);
    ASSERT_FALSE(finished.mValue) << "a body that was given up is not written";
  }

  // a copy given up while a block is queued, and fed after
  {
    nsCOMPtr<nsIFile> file = FileNamed("queued");
    const nsString path = PathOf(file);
    RefPtr<RecordingListener> listener = new RecordingListener();
    RefPtr<JugglerBodyCopy> copy = Open(file, listener);
    ASSERT_TRUE(copy);
    nsCOMPtr<nsIStreamListener> tee = copy->Listener();
    ASSERT_TRUE(tee);

    // 1. a block is written
    Fed fed;
    FeedAtLeast(tee, kMiB + 1, &fed);
    const FileSeen s1 = SpinUntilSize(MarkerOnQueue(queue, path));
    ASSERT_GE(s1.mSize, static_cast<int64_t>(kMiB)) << "at least one block is written";
    ASSERT_TRUE(IsPrefixOf(s1.mBytes, fed.mBytes)) << "the block that is written is the first bytes of the body";

    // 2. the queue is held, 3. and another block waits behind the gate
    RefPtr<Gate> gate = new Gate();
    ASSERT_NS_SUCCEEDED(queue->Dispatch(NS_NewRunnableFunction("TestJugglerBodyTee gate", [gate] {
      MOZ_RELEASE_ASSERT(!NS_IsMainThread());
      gate->Wait();
    })));
    FeedAtLeast(tee, kMiB, &fed);

    // 4. the size, as it is when the queue gets to this place: after the block, before the give-up's deletion
    RefPtr<FileSeenPromise> m1 = MarkerOnQueue(queue, path);

    // 5. the stop is on this thread, before the queue goes on
    RefPtr<JugglerBodyPromise> giveUp = copy->GiveUpCopy();
    nsCOMPtr<nsIStreamListener> afterGiveUp = copy->Listener();
    EXPECT_EQ(afterGiveUp.get(), nullptr) << "the tee is let go at giveUp()";

    // 6. more than a block, to the tee the test kept
    FeedAtLeast(tee, kMiB, &fed);

    // 7. after everything that was queued
    RefPtr<FileSeenPromise> m2 = MarkerOnQueue(queue, path);
    ASSERT_NS_SUCCEEDED(NS_DispatchToMainThread(NS_NewRunnableFunction("TestJugglerBodyTee open the gate", [gate] { gate->Open(); })));
    Settled gone;
    SpinUntilSettled(giveUp, &gone);
    ASSERT_TRUE(gone.mValue);
    const FileSeen m1Seen = SpinUntilSize(m1);
    const FileSeen m2Seen = SpinUntilSize(m2);  // every write queued after the give-up has run

    ASSERT_EQ(m1Seen.mSize, s1.mSize) << "the block that was queued before the give-up is not written";
    ASSERT_TRUE(m1Seen.mBytes.Equals(s1.mBytes)) << "the file is the same bytes as before the block that was queued before the give-up";
    ASSERT_EQ(m2Seen.mSize, -1) << "no write after the give-up made the file again";
    bool exists = true;
    ASSERT_NS_SUCCEEDED(file->Exists(&exists));
    ASSERT_FALSE(exists) << "no write after the give-up made the file again";
    ASSERT_EQ(listener->mChunks, fed.mChunks);
    ASSERT_TRUE(listener->mReceived.Equals(fed.mBytes)) << "the delivery is not the copy's: the listener got every chunk";
    Settled finished;
    SpinUntilSettled(copy->FinishCopy(), &finished);
    ASSERT_FALSE(finished.mValue);
  }
}
