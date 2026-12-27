/* -*- Mode: C++; tab-width: 8; indent-tabs-mode: nil; c-basic-offset: 2 -*- */
/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The Accept-Language of a request that has no BrowsingContext (the request of
// a service worker or of a shared worker, the script of a service worker, the
// request a closing page leaves behind): HttpBaseChannel::Init has no context
// to ask for a language, so the header takes the language declared for the
// context of the request's principal in stealthfox.language.containers
// (`<userContextId>=<list>|...`), whether or not a page of it is alive.
//
// Every case makes the request as a channel with no BrowsingContext
// (NS_NewChannel without a loading context), and reads the header from the
// channel. The header of the session is not written by hand: it is the header
// of a control channel of a context with no entry in the map.
//
// No case makes a page: the contexts are ids of the tests' own.

#include "StealthLoadLanguage.h"
#include "gtest/gtest.h"
#include "mozilla/Assertions.h"
#include "mozilla/BasePrincipal.h"
#include "mozilla/NullPrincipal.h"
#include "mozilla/OriginAttributes.h"
#include "mozilla/Preferences.h"
#include "mozilla/RefPtr.h"
#include "mozilla/net/rust_helper.h"
#include "nsCOMPtr.h"
#include "nsContentUtils.h"
#include "nsIChannel.h"
#include "nsIContentPolicy.h"
#include "nsIHttpChannel.h"
#include "nsILoadInfo.h"
#include "nsIPrincipal.h"
#include "nsIURI.h"
#include "nsNetUtil.h"
#include "nsString.h"

namespace mozilla::net {

namespace {

// The list the session declares, as the core writes it to intl.accept_languages
// and the launcher seeds the pages' field with.
constexpr char kSessionList[] = "it-IT, it, en-US, en";
constexpr char kGermanList[] = "de-DE, de, en-US, en";

// The contexts of this file. Nothing else in the gtests uses these ids.
constexpr uint32_t kControlContext = 9100;  // no entry in the map, ever
constexpr uint32_t kMappedContext = 9101;
constexpr uint32_t kOtherContext = 9102;

// intl.accept_languages for the life of a test, put back as it was.
class AcceptLanguagesPref {
 public:
  explicit AcceptLanguagesPref(const char* aList)
      : mHadUserValue(Preferences::HasUserValue(kPref)) {
    if (mHadUserValue) {
      Preferences::GetCString(kPref, mUserValue, PrefValueKind::User);
    }
    Preferences::SetCString(kPref, aList);
  }
  ~AcceptLanguagesPref() {
    if (mHadUserValue) {
      Preferences::SetCString(kPref, mUserValue);
    } else {
      Preferences::ClearUser(kPref);
    }
  }
  AcceptLanguagesPref(const AcceptLanguagesPref&) = delete;
  AcceptLanguagesPref& operator=(const AcceptLanguagesPref&) = delete;

 private:
  static constexpr const char* kPref = "intl.accept_languages";
  bool mHadUserValue;
  nsCString mUserValue;
};

// stealthfox.language.containers for the life of a test.
class LanguageMapPref {
 public:
  explicit LanguageMapPref(const nsACString& aMap) {
    Preferences::SetCString(kPref, aMap);
  }
  ~LanguageMapPref() { Preferences::ClearUser(kPref); }
  LanguageMapPref(const LanguageMapPref&) = delete;
  LanguageMapPref& operator=(const LanguageMapPref&) = delete;

 private:
  static constexpr const char* kPref = "stealthfox.language.containers";
};

// The entry of one context in the map.
nsCString EntryOf(uint32_t aUserContextId, const char* aList) {
  nsCString entry;
  entry.AppendPrintf("%u=%s", aUserContextId, aList);
  return entry;
}

RefPtr<BasePrincipal> WebPrincipalOf(uint32_t aUserContextId) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_EQ(NS_NewURI(getter_AddRefs(uri), "http://example.test/"_ns), NS_OK);
  OriginAttributes attrs;
  attrs.mUserContextId = aUserContextId;
  return BasePrincipal::CreateContentPrincipal(uri, attrs);
}

// The Accept-Language of a request of `aPrincipal` with no BrowsingContext, as
// the channel holds it.
nsCString AcceptLanguageOf(nsIPrincipal* aPrincipal) {
  nsCOMPtr<nsIURI> uri;
  EXPECT_EQ(NS_NewURI(getter_AddRefs(uri), "http://example.test/"_ns), NS_OK);
  nsCOMPtr<nsIChannel> channel;
  EXPECT_EQ(NS_NewChannel(
                getter_AddRefs(channel), uri, aPrincipal,
                nsILoadInfo::SEC_ALLOW_CROSS_ORIGIN_SEC_CONTEXT_IS_NULL,
                nsIContentPolicy::TYPE_OTHER),
            NS_OK);
  nsCOMPtr<nsIHttpChannel> http = do_QueryInterface(channel);
  EXPECT_TRUE(http);
  nsCString value;
  if (http) {
    EXPECT_EQ(http->GetRequestHeader("Accept-Language"_ns, value), NS_OK);
  }
  return value;
}

// A list as Mozilla prepares intl.accept_languages before sending it.
nsAutoCString Prepared(const char* aList) {
  const nsAutoCString list(aList);
  nsAutoCString prepared;
  (void)rust_prepare_accept_languages(&list, &prepared);
  return prepared;
}

// The header of a request of a context with no entry: the session's, taken from a
// channel and not written by hand. Asserted to be what the session's list
// prepares to, so that the control means what it says.
nsCString SessionHeader() {
  RefPtr<BasePrincipal> principal = WebPrincipalOf(kControlContext);
  nsCString header = AcceptLanguageOf(principal.get());
  nsAutoCString prepared = Prepared(kSessionList);
  EXPECT_FALSE(prepared.IsEmpty());
  EXPECT_TRUE(header.Equals(prepared))
      << "the session's header is `" << header.get() << "`, not `"
      << prepared.get() << "`";
  return header;
}

}  // namespace

// T1: a context has a language of its own and no page alive (its last page has
// closed, its service worker goes on): the request carries it, prepared as the
// pages' requests are.

TEST(StealthAcceptLanguageOfALoadWithNoContext,
     ARequestOfAContextWithALanguageAndNoPageCarriesIt)
{
  AcceptLanguagesPref session(kSessionList);
  const nsCString sessionHeader = SessionHeader();
  LanguageMapPref map(EntryOf(kMappedContext, kGermanList));

  RefPtr<BasePrincipal> principal = WebPrincipalOf(kMappedContext);
  const nsCString header = AcceptLanguageOf(principal.get());
  nsAutoCString german = Prepared(kGermanList);
  EXPECT_TRUE(header.Equals(german))
      << "the request carries `" << header.get() << "`, its context says `"
      << german.get() << "`";
  EXPECT_FALSE(header.Equals(sessionHeader))
      << "the request carries the session's header `" << header.get() << "`";
}

// T2: the same for a null principal of the context (a shared worker from a
// data: URL, the plain-http probe of HTTPS-First).

TEST(StealthAcceptLanguageOfALoadWithNoContext,
     ARequestOfANullPrincipalOfAContextWithALanguageCarriesIt)
{
  AcceptLanguagesPref session(kSessionList);
  LanguageMapPref map(EntryOf(kMappedContext, kGermanList));
  OriginAttributes attrs;
  attrs.mUserContextId = kMappedContext;
  RefPtr<NullPrincipal> principal = NullPrincipal::Create(attrs);

  const nsCString header = AcceptLanguageOf(principal.get());
  nsAutoCString german = Prepared(kGermanList);
  EXPECT_TRUE(header.Equals(german))
      << "the request carries `" << header.get() << "`, its context says `"
      << german.get() << "`";
}

// T3 (control): an entry of another context says nothing for this one: the
// session's header, byte for byte.

TEST(StealthAcceptLanguageOfALoadWithNoContext,
     AnEntryOfAnotherContextLeavesTheSessions)
{
  AcceptLanguagesPref session(kSessionList);
  const nsCString sessionHeader = SessionHeader();
  LanguageMapPref map(EntryOf(kOtherContext, kGermanList));

  RefPtr<BasePrincipal> principal = WebPrincipalOf(kMappedContext);
  const nsCString header = AcceptLanguageOf(principal.get());
  EXPECT_TRUE(header.Equals(sessionHeader))
      << "the request carries `" << header.get() << "`, the session's is `"
      << sessionHeader.get() << "`";
}

// T4 (control): a request of the system principal carries the session's even
// with an entry for the default context (0), whose origin attributes it has:
// updates, OCSP and Remote Settings are the browser's.

TEST(StealthAcceptLanguageOfALoadWithNoContext,
     ARequestOfTheSystemCarriesTheSessionsEvenWithAnEntryForItsContext)
{
  AcceptLanguagesPref session(kSessionList);
  const nsCString sessionHeader = SessionHeader();
  LanguageMapPref map(EntryOf(0, kGermanList));

  const nsCString header =
      AcceptLanguageOf(nsContentUtils::GetSystemPrincipal());
  EXPECT_TRUE(header.Equals(sessionHeader))
      << "the request carries `" << header.get() << "`, the session's is `"
      << sessionHeader.get() << "`";
}

// T5 (control): no entry at all: the session's header, byte for byte.

TEST(StealthAcceptLanguageOfALoadWithNoContext,
     ARequestOfAContextWithNoEntrySendsTheSameBytesAsTheSession)
{
  AcceptLanguagesPref session(kSessionList);
  const nsCString sessionHeader = SessionHeader();
  LanguageMapPref map(""_ns);

  RefPtr<BasePrincipal> principal = WebPrincipalOf(kMappedContext);
  const nsCString header = AcceptLanguageOf(principal.get());
  EXPECT_TRUE(header.Equals(sessionHeader))
      << "the request carries `" << header.get() << "`, the session's is `"
      << sessionHeader.get() << "`";
}

}  // namespace mozilla::net
