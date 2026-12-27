/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// STEALTH-HOOK(network/doh): see StealthTunnelSpeculation.h.

#include "StealthTunnelSpeculation.h"

#include <algorithm>

#include "NullHttpTransaction.h"
#include "StealthConnectTarget.h"
#include "TlsHandshaker.h"
#include "mozilla/Maybe.h"
#include "mozilla/RefPtr.h"
#include "mozilla/StaticPrefs_network.h"
#include "mozilla/TimeStamp.h"
#include "nsAHttpConnection.h"
#include "nsAHttpTransaction.h"
#include "nsCOMPtr.h"
#include "nsHttp.h"
#include "nsHttpConnection.h"
#include "nsHttpConnectionInfo.h"
#include "nsHttpRequestHead.h"
#include "nsHttpResponseHead.h"
#include "nsHttpTransaction.h"
#include "nsIInterfaceRequestor.h"
#include "nsISocketTransport.h"
#include "nsProxyInfo.h"
#include "nsQueryObject.h"

namespace mozilla::net {

// The size of what one read of the socket brings: the answer to a CONNECT is a few lines.
static constexpr uint32_t kStealthTunnelReadSize = 4096;

//-----------------------------------------------------------------------------
// StealthTunnelHeadReader
//-----------------------------------------------------------------------------

StealthTunnelHeadReader::StealthTunnelHeadReader(uint32_t aMaxBytes) : mMaxBytes(aMaxBytes) {}

StealthTunnelHeadReader::~StealthTunnelHeadReader() = default;

void StealthTunnelHeadReader::Reset() {
  mBytes = 0;
  mHaveStatusLine = false;
  mDone = false;
  mLine.Truncate();
  mHead = nullptr;
}

nsresult StealthTunnelHeadReader::Feed(const char* aData, uint32_t aCount, uint32_t* aConsumed) {
  *aConsumed = 0;
  if (mDone) {
    return NS_OK;
  }
  if (!mHead) {
    mHead = MakeUnique<nsHttpResponseHead>();
  }
  for (uint32_t i = 0; i < aCount; ++i) {
    *aConsumed = i + 1;
    if (++mBytes > mMaxBytes) {
      return NS_ERROR_FILE_TOO_BIG;
    }
    if (aData[i] != '\n') {
      mLine.Append(aData[i]);
      continue;
    }
    // A line, without its end of line (CRLF, or a bare LF, as nsHttpTransaction::ParseHead takes it).
    if (!mLine.IsEmpty() && mLine.Last() == '\r') {
      mLine.Truncate(mLine.Length() - 1);
    }
    const nsCString line(mLine);
    mLine.Truncate();

    if (line.IsEmpty()) {
      // The empty line ends the head. With no status line there was no head.
      if (!mHaveStatusLine) {
        return NS_ERROR_PARSING_HTTP_STATUS_LINE;
      }
      uint16_t status = mHead->Status();
      // STEALTH-MIRROR(interim-1xx-dropped) nsHttpTransaction::ParseLineSegment, nsHttpTransaction.cpp at FIREFOX_159_0_RELEASE
      if (status / 100 == 1 && status != 101) {
        // An interim answer (nsHttpTransaction::ParseLineSegment): dropped, the final one follows.
        mHaveStatusLine = false;
        mHead->Reset();
        continue;
      }
      mDone = true;
      return NS_OK;
    }
    if (!mHaveStatusLine) {
      // ParseStatusLine takes any line that does not start with HTTP as a 0.9 answer, status 200: for a proxy that is no answer at all.
      if (!StringBeginsWith(line, "HTTP/"_ns, nsCaseInsensitiveCStringComparator)) {
        return NS_ERROR_PARSING_HTTP_STATUS_LINE;
      }
      nsresult rv = mHead->ParseStatusLine(line);
      if (NS_FAILED(rv)) {
        return rv;
      }
      mHaveStatusLine = true;
    } else if (line.First() == ' ' || line.First() == '\t') {
      // The continuation of the header before it: none of the headers the connection reads from a CONNECT answer (Connection,
      // Proxy-Connection, Keep-Alive) is carried over two lines by a proxy that answers.
    } else {
      nsresult rv = mHead->ParseHeaderLine(line);
      if (NS_FAILED(rv)) {
        return rv;
      }
    }
  }
  return NS_OK;
}

//-----------------------------------------------------------------------------
// StealthTunnelSpeculation
//-----------------------------------------------------------------------------

NS_IMPL_ADDREF_INHERITED(StealthTunnelSpeculation, NullHttpTransaction)
NS_IMPL_RELEASE_INHERITED(StealthTunnelSpeculation, NullHttpTransaction)

NS_INTERFACE_MAP_BEGIN(StealthTunnelSpeculation)
  NS_INTERFACE_MAP_ENTRY_CONCRETE(StealthTunnelSpeculation)
NS_INTERFACE_MAP_END_INHERITING(NullHttpTransaction)

StealthTunnelSpeculation::StealthTunnelSpeculation(nsHttpConnectionInfo* aConnInfo, nsIInterfaceRequestor* aCallbacks, uint32_t aCaps)
    : SpeculativeTransaction(aConnInfo, aCallbacks, aCaps),
      mHead(static_cast<uint32_t>(StaticPrefs::network_http_max_response_header_size())) {}

StealthTunnelSpeculation::~StealthTunnelSpeculation() = default;

nsresult StealthTunnelSpeculation::WriteSegments(nsAHttpSegmentWriter* aWriter, uint32_t aCount, uint32_t* aCountWritten) {
  *aCountWritten = 0;
  if (mPhase != StealthTunnelPhase::kAwaitingHead) {
    // The tunnel is up, or the answer was refused: what a null transaction does, it takes nothing and closes.
    return NullHttpTransaction::WriteSegments(aWriter, aCount, aCountWritten);
  }
  (void)NullHttpTransaction::RequestHead();  // NullHttpTransaction builds its head when it is first asked for it; the connection asks for it as well
  if (!mConnection || !mRequestHead) {
    return NS_ERROR_UNEXPECTED;
  }

  char buffer[kStealthTunnelReadSize];
  uint32_t read = 0;
  nsresult rv = aWriter->OnWriteSegment(buffer, std::min<uint32_t>(aCount, sizeof(buffer)), &read);
  if (NS_FAILED(rv) || read == 0) {
    // As nsHttpTransaction::WritePipeSegment: the failure of the socket is not ours to return, the connection keeps it
    // (mSocketInCondition) and reads it when this returns: it waits for more (WOULD_BLOCK) or closes the transaction (a closed socket).
    return NS_OK;
  }

  uint32_t consumed = 0;
  rv = mHead.Feed(buffer, read, &consumed);
  if (NS_FAILED(rv)) {
    mPhase = StealthTunnelPhase::kRefused;
    mConnection->DontReuse();
    return rv;
  }
  if (!mHead.Done()) {
    return NS_OK;
  }
  if (consumed < read) {
    // What follows the head is not ours: it goes back to the connection (nsHttpTransaction::ProcessData does the same).
    rv = mConnection->PushBack(buffer + consumed, read - consumed);
    if (NS_FAILED(rv)) {
      mPhase = StealthTunnelPhase::kRefused;
      return rv;
    }
  }

  // The head goes to the connection as the head of any answer does (nsHttpTransaction::HandleContentStart): from there Mozilla's code is
  // unchanged, nsHttpConnection::HandleTunnelResponse for the state of the tunnel, the TLS handshake with the site when it is 200.
  const uint16_t status = mHead.Head()->Status();
  bool reset = false;
  rv = mConnection->OnHeadersAvailable(this, mRequestHead, mHead.Head(), &reset);
  if (NS_FAILED(rv)) {
    mPhase = StealthTunnelPhase::kRefused;
    return rv;
  }
  // OnHeadersAvailable can re-enter and set mConnection to null.
  if (!mConnection) {
    mPhase = StealthTunnelPhase::kRefused;
    return NS_ERROR_NET_RESET;
  }
  if (reset) {
    mHead.Reset();
  }
  if (status != 200) {
    // The proxy refused the tunnel: the transaction ends with the error Mozilla gives a CONNECT that did not succeed, for a transaction that
    // has no channel to tell (TRRServiceChannel::OnStartRequest), and the connection is not used again.
    mPhase = StealthTunnelPhase::kRefused;
    mConnection->DontReuse();
    return HttpProxyResponseToErrorCode(status);
  }
  mPhase = StealthTunnelPhase::kUp;
  return NS_OK;
}

//-----------------------------------------------------------------------------
// The functions the guard and the hooks call
//-----------------------------------------------------------------------------

bool StealthIsTunnelOfTheSession(nsHttpConnectionInfo* aCi) {
  return aCi && StealthSpeculativeProxyConnects(aCi->ProxyInfo(), NS_OK) && aCi->UsingHttpProxy() && aCi->UsingConnect() &&
         !aCi->IsWildCard() && !aCi->IsHttp3();
}

bool StealthTunnelHoldsSendingTo(nsHttpConnectionInfo* aCi, nsresult aStatus, nsAHttpTransaction* aTrans, bool aTunnelUp,
                                 bool aSiteHandshakeDone) {
  if (aStatus != NS_NET_STATUS_SENDING_TO || !StealthIsTunnelOfTheSession(aCi)) {
    return false;
  }
  // Only the transaction of a request registers the timings of a page (nsHttpTransaction::OnTransportStatus). The null transaction that
  // drives a speculative tunnel hands its own over (HandOffConnectPhase), and an HTTP/2 session gives the statuses to its streams.
  if (!aTrans || !aTrans->QueryHttpTransaction()) {
    return false;
  }
  return !aTunnelUp || !aSiteHandshakeDone;
}

bool StealthTunnelIsUp(HttpConnectionBase* aConn) {
  const RefPtr<ProxyConnectResponseHead>& head = aConn->GetProxyConnectResponseHead();
  return head && head->Head().Status() == 200;
}

bool StealthTunnelHoldsStatus(nsHttpConnection* aConn, nsresult aStatus, const RefPtr<TlsHandshaker>& aHandshaker) {
  return StealthTunnelHoldsSendingTo(aConn->ConnectionInfo(), aStatus, aConn->Transaction(), StealthTunnelIsUp(aConn),
                                     !aHandshaker || aHandshaker->NPNComplete());
}

bool StealthTunnelStartsHandshakeLater(const RefPtr<nsHttpConnection>& aOwner) {
  return aOwner && StealthIsTunnelOfTheSession(aOwner->ConnectionInfo()) && !StealthTunnelIsUp(aOwner);
}

void StealthTunnelAnswered(nsHttpConnection* aConn, const nsHttpResponseHead& aHead) {
  nsHttpConnectionInfo* ci = aConn->ConnectionInfo();
  // An https origin ends its connection with the TLS handshake with the site (PostProcessNPNSetup gives it to the transaction).
  if (aHead.Status() != 200 || !StealthIsTunnelOfTheSession(ci) || ci->EndToEndSSL()) {
    return;
  }
  nsAHttpTransaction* trans = aConn->Transaction();
  if (!trans) {
    return;
  }
  const TimeStamp now = TimeStamp::Now();
  if (nsHttpTransaction* request = trans->QueryHttpTransaction()) {
    // A request that has a connect phase of its own (the one that asked for the CONNECT, not one that comes after a 407 on the same
    // connection, whose connect phase is the first one's).
    if (!request->GetConnectStart().IsNull() && request->GetRequestStart().IsNull()) {
      request->SetConnectEnd(now, false);
    }
    return;
  }
  if (trans->QueryNullTransaction()) {
    // The connection hands its connect phase to the request that takes it: connectStart is the one it has, only connectEnd is new, written
    // as the end of a handshake is (nsHttpConnection::SetEvent).
    aConn->SetEvent(NS_NET_STATUS_TLS_HANDSHAKE_ENDED);
  }
}

already_AddRefed<SpeculativeTransaction> StealthTunnelSpeculationFor(SpeculativeTransaction* aTrans) {
  if (!aTrans || aTrans->IsForFallback()) {
    return nullptr;
  }
  if (RefPtr<StealthTunnelSpeculation> already = do_QueryObject(aTrans)) {
    return nullptr;
  }
  nsHttpConnectionInfo* ci = aTrans->ConnectionInfo();
  if (!StealthIsTunnelOfTheSession(ci)) {
    return nullptr;
  }
  // A proxy with credentials, for a page: the first CONNECT of a request of Mozilla's goes out without a Proxy-Authorization (the proxy info of a
  // page holds none) and is answered 407, from the proxy of any type (nsHttpChannelAuthProvider adds the header only after the 407, from the auth
  // cache). A CONNECT from here would go out without it too, one a retail Firefox never sends, and the proxy would answer 407 and the connection
  // would close; and Mozilla's speculative connection behind a CONNECT sends no CONNECT at all (DnsAndConnectSocket::SetupConn,
  // DnsAndConnectSocket.cpp:695-697), which is what it keeps. A proxy with credentials is the one whose proxy info carries the connection
  // isolation key (SessionRoute.js connectionIsolationKeyFor: the digest of the credentials, set exactly when an http or https proxy has them).
  // The DoH server is the exception: its CONNECT carries the header up front for any proxy (StealthDohConnectAuthorization).
  if (!ci->ConnectionIsolationKey().IsEmpty() && !ci->GetIsTrrServiceChannel()) {
    return nullptr;
  }

  nsCOMPtr<nsIInterfaceRequestor> callbacks;
  aTrans->GetSecurityCallbacks(getter_AddRefs(callbacks));
  RefPtr<StealthTunnelSpeculation> tunnel = new StealthTunnelSpeculation(ci, callbacks, aTrans->Caps());
  if (aTrans->ParallelSpeculativeConnectLimit()) {
    tunnel->SetParallelSpeculativeConnectLimit(*aTrans->ParallelSpeculativeConnectLimit());
  }
  if (aTrans->IgnoreIdle()) {
    tunnel->SetIgnoreIdle(*aTrans->IgnoreIdle());
  }
  if (aTrans->Allow1918()) {
    tunnel->SetAllow1918(*aTrans->Allow1918());
  }
  return tunnel.forget();
}

bool StealthTunnelDrivesConnect(nsAHttpTransaction* aTransaction, bool aMozillaDrives) {
  NullHttpTransaction* nullTransaction = aTransaction ? aTransaction->QueryNullTransaction() : nullptr;
  if (!nullTransaction) {
    return aMozillaDrives;
  }
  RefPtr<StealthTunnelSpeculation> tunnel = do_QueryObject(nullTransaction);
  return tunnel ? true : aMozillaDrives;
}

void StealthDohConnectAuthorization(nsAHttpTransaction* aTrans, nsHttpRequestHead* aConnect) {
  nsHttpConnectionInfo* ci = aTrans ? aTrans->ConnectionInfo() : nullptr;
  if (!ci || !ci->GetIsTrrServiceChannel() || ci->ProxyAuthorizationHeader().IsEmpty()) {
    return;
  }
  nsAutoCString already;
  if (NS_SUCCEEDED(aConnect->GetHeader(nsHttp::Proxy_Authorization, already))) {
    return;
  }
  (void)aConnect->SetHeader(nsHttp::Proxy_Authorization, ci->ProxyAuthorizationHeader());
}

}  // namespace mozilla::net
