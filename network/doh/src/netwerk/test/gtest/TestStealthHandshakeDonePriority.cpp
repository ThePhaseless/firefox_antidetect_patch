/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh)
//
// The end of the TLS handshake of a DoH (TRR) connection is served by the socket thread while high priority events keep
// arriving. The real TlsHandshaker::HandshakeDone is run on the real socket thread, on a real nsHttpConnection, from a
// high priority runnable that queues itself again at every turn, as the forced reads of a TRR connection do. The socket
// thread does not serve its normal queue in a turn that served a high priority event, so the completion has to be queued
// with the priority of the connection to run at all. The observable is TlsHandshakeComplitionPending(): true after
// HandshakeDone, false once HandshakeDoneInternal has run. The bench stops after a number of turns, never after a time.
// The control is the same bench on a connection that is not a TRR one: its completion stays in the normal queue, which
// shows that the bench starves that queue and that the connections of pages are queued as before.

#include "gtest/gtest.h"

#include "TlsHandshaker.h"
#include "mozilla/Atomics.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/SpinEventLoopUntil.h"
#include "mozilla/StaticPrefs_network.h"
#include "nsComponentManagerUtils.h"
#include "nsHttpConnection.h"
#include "nsHttpConnectionInfo.h"
#include "nsIProtocolHandler.h"
#include "nsIRunnable.h"
#include "nsISocketTransportService.h"
#include "nsNetCID.h"
#include "nsServiceManagerUtils.h"
#include "nsSocketTransportService2.h"
#include "nsString.h"
#include "nsThreadUtils.h"

using namespace mozilla;
using namespace mozilla::net;

namespace {

// The number of turns after which the bench stops. The completion either ran before that or it did not.
constexpr uint32_t kMaxTurns = 200;

// What the socket thread reports to the main thread. Written on the socket thread before mDone is set.
struct Outcome {
  NS_INLINE_DECL_THREADSAFE_REFCOUNTING(Outcome)

  Atomic<bool> mDone{false};
  Atomic<bool> mSetUp{false};
  Atomic<bool> mPendingAfterCall{false};
  Atomic<bool> mServed{false};
  Atomic<uint32_t> mTurns{0};

 private:
  ~Outcome() = default;
};

// Runs on the socket thread at high priority and queues itself again at every turn. At its first turn it builds the
// connection and calls HandshakeDone; at the next ones it reads whether the completion has run.
class HandshakeStarver final : public nsIRunnable, public nsIRunnablePriority {
 public:
  NS_DECL_THREADSAFE_ISUPPORTS
  NS_DECL_NSIRUNNABLE
  NS_DECL_NSIRUNNABLEPRIORITY

  HandshakeStarver(bool aTrr, Outcome* aOutcome) : mTrr(aTrr), mOutcome(aOutcome) {}

 private:
  ~HandshakeStarver() = default;

  bool SetUp();
  void Finish();

  const bool mTrr;
  const RefPtr<Outcome> mOutcome;
  // Created, used and released on the socket thread only.
  RefPtr<nsHttpConnection> mConnection;
  RefPtr<TlsHandshaker> mHandshaker;
  uint32_t mTurns = 0;
};

NS_IMPL_ISUPPORTS(HandshakeStarver, nsIRunnable, nsIRunnablePriority)

NS_IMETHODIMP HandshakeStarver::GetPriority(uint32_t* aPriority) {
  *aPriority = nsIRunnablePriority::PRIORITY_MEDIUMHIGH;
  return NS_OK;
}

// A real connection with no socket: Init takes a null transport and null streams when it is given an error and not
// connected. Its own handshaker runs HandshakeDoneInternal down to FinishNPNSetup without a TLS socket control.
bool HandshakeStarver::SetUp() {
  RefPtr<nsHttpConnectionInfo> info = new nsHttpConnectionInfo("doh.test"_ns, 443, ""_ns, ""_ns, nullptr, OriginAttributes(), true, false);
  if (mTrr) {
    info = info->Mutate().SetIsTrrServiceChannel(true).Finalize();
  }
  mConnection = new nsHttpConnection();
  if (NS_FAILED(mConnection->Init(info, 0, nullptr, nullptr, nullptr, false, NS_ERROR_NET_RESET, nullptr, 0, false))) {
    return false;
  }
  mHandshaker = new TlsHandshaker(info, mConnection);
  return true;
}

// Closes the connection and breaks the reference cycle with its handshaker, on the socket thread, then wakes the main thread.
void HandshakeStarver::Finish() {
  if (mConnection) {
    mConnection->Close(NS_OK);
  }
  if (mHandshaker) {
    mHandshaker->NotifyClose();
  }
  mHandshaker = nullptr;
  mConnection = nullptr;
  mOutcome->mTurns = mTurns;
  mOutcome->mDone = true;
  (void)NS_DispatchToMainThread(NS_NewRunnableFunction("HandshakeStarver::Finish", [] {}));
}

NS_IMETHODIMP HandshakeStarver::Run() {
  MOZ_ASSERT(OnSocketThread());
  ++mTurns;
  if (!mHandshaker) {
    if (!SetUp()) {
      Finish();
      return NS_OK;
    }
    mOutcome->mSetUp = true;
    (void)mHandshaker->HandshakeDone();
    mOutcome->mPendingAfterCall = mHandshaker->TlsHandshakeComplitionPending();
  } else if (!mHandshaker->TlsHandshakeComplitionPending()) {
    mOutcome->mServed = true;
    Finish();
    return NS_OK;
  }
  if (mTurns >= kMaxTurns) {
    Finish();
    return NS_OK;
  }
  nsCOMPtr<nsIRunnable> self(this);
  if (NS_FAILED(gSocketTransportService->Dispatch(self.forget(), NS_DISPATCH_NORMAL))) {
    Finish();
  }
  return NS_OK;
}

// Runs the bench on the socket thread and waits on the main thread until it has finished, which it always does within
// kMaxTurns turns.
RefPtr<Outcome> Starve(bool aTrr) {
  nsresult rv;
  nsCOMPtr<nsISocketTransportService> sts = do_GetService(NS_SOCKETTRANSPORTSERVICE_CONTRACTID, &rv);
  // The HTTP handler is the one that gives a connection its timeouts.
  nsCOMPtr<nsIProtocolHandler> http = do_GetService(NS_NETWORK_PROTOCOL_CONTRACTID_PREFIX "http", &rv);
  if (!sts || !http || !gSocketTransportService) {
    ADD_FAILURE() << "no socket transport service or no HTTP handler";
    return nullptr;
  }

  RefPtr<Outcome> outcome = new Outcome();
  nsCOMPtr<nsIRunnable> starver = static_cast<nsIRunnable*>(new HandshakeStarver(aTrr, outcome));
  if (NS_FAILED(gSocketTransportService->Dispatch(starver.forget(), NS_DISPATCH_NORMAL))) {
    ADD_FAILURE() << "the bench could not be queued on the socket thread";
    return nullptr;
  }
  if (!SpinEventLoopUntil("TEST(StealthHandshakeDonePriority)"_ns, [&]() { return bool(outcome->mDone); })) {
    ADD_FAILURE() << "the main thread stopped waiting for the bench";
    return nullptr;
  }
  return outcome;
}

}  // namespace

TEST(StealthHandshakeDonePriority, TheCompletionOfADoHConnectionIsServedWhileHighPriorityEventsKeepComing)
{
  ASSERT_TRUE(StaticPrefs::network_socket_prioritize_runnables());
  ASSERT_TRUE(StaticPrefs::network_trr_high_priority_events());

  RefPtr<Outcome> outcome = Starve(true);
  ASSERT_TRUE(outcome);
  ASSERT_TRUE(bool(outcome->mSetUp)) << "the connection could not be made";
  ASSERT_TRUE(bool(outcome->mPendingAfterCall)) << "HandshakeDone did not leave the completion pending";
  EXPECT_TRUE(bool(outcome->mServed)) << "the completion of the handshake of a DoH connection did not run in " << uint32_t(outcome->mTurns)
                                << " turns of high priority events (limit " << kMaxTurns << ")";
}

TEST(StealthHandshakeDonePriority, TheCompletionOfAConnectionOfAPageStaysInTheNormalQueue)
{
  ASSERT_TRUE(StaticPrefs::network_socket_prioritize_runnables());
  ASSERT_TRUE(StaticPrefs::network_trr_high_priority_events());

  RefPtr<Outcome> outcome = Starve(false);
  ASSERT_TRUE(outcome);
  ASSERT_TRUE(bool(outcome->mSetUp)) << "the connection could not be made";
  ASSERT_TRUE(bool(outcome->mPendingAfterCall)) << "HandshakeDone did not leave the completion pending";
  EXPECT_FALSE(bool(outcome->mServed)) << "the completion of a connection that is not a DoH one ran after " << uint32_t(outcome->mTurns)
                                 << " turns: the bench no longer starves the normal queue";
  EXPECT_EQ(uint32_t(outcome->mTurns), kMaxTurns);
}
