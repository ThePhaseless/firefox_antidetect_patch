/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

// The name of an HTTP or HTTPS proxy is resolved with one key for the road, not one for each page (StealthProxyName.h). The key of the
// resolver cache is the suffix of the origin attributes, so what is read here is the suffix a connection asks with: behind a proxy
// that is not transparent a user context, a partition key or a first party domain make no new key, the private browsing id does; a
// direct connection and a SOCKS proxy keep the attributes of the page. Before the function Mozilla's statement gave the resolver the
// attributes of the page as they were (DnsAndConnectSocket.cpp, ResolveHost), and a context and a site each made a new key; the
// negative control is the last test.

#include "StealthProxyName.h"

#include "gtest/gtest.h"
#include "mozilla/OriginAttributes.h"
#include "nsString.h"

using namespace mozilla;
using namespace mozilla::net;

namespace {

OriginAttributes PageAttributes(uint32_t aContext, const nsAString& aPartitionKey, uint32_t aPrivate = 0) {
  OriginAttributes attrs;
  attrs.mUserContextId = aContext;
  attrs.mPartitionKey = aPartitionKey;
  attrs.mPrivateBrowsingId = aPrivate;
  return attrs;
}

nsCString SuffixOf(const OriginAttributes& aAttrs) {
  nsAutoCString suffix;
  aAttrs.CreateSuffix(suffix);
  return suffix;
}

}  // namespace

// The case 0 of the measurement: a user context and a site make three keys for the one name of the proxy, `<>`, `<^userContextId=6>` and
// `<^userContextId=6&partitionKey=(https,dual.test)>`.
TEST(StealthProxyName, AContextAndASiteAskTheNameOfTheProxyWithTheEmptyKey)
{
  OriginAttributes page = PageAttributes(6, u"(https,dual.test)"_ns);
  ASSERT_FALSE(SuffixOf(page).IsEmpty());  // the page's own key is the long one

  OriginAttributes asked = StealthProxyNameAttributes(true, page);
  EXPECT_TRUE(SuffixOf(asked).IsEmpty()) << SuffixOf(asked).get();
  EXPECT_EQ(asked, OriginAttributes());
}

// The case 1: the context alone, with no site.
TEST(StealthProxyName, AContextWithNoSiteAsksTheNameOfTheProxyWithTheEmptyKey)
{
  OriginAttributes page = PageAttributes(6, u""_ns);
  ASSERT_EQ(SuffixOf(page), "^userContextId=6"_ns);

  OriginAttributes asked = StealthProxyNameAttributes(true, page);
  EXPECT_TRUE(SuffixOf(asked).IsEmpty()) << SuffixOf(asked).get();
}

// Every context and every site gives the one key: what the resolver cache keeps for the name of the proxy is one record.
TEST(StealthProxyName, EveryContextAndEverySiteGiveTheSameKey)
{
  const nsCString base = SuffixOf(StealthProxyNameAttributes(true, OriginAttributes()));
  for (uint32_t context : {0u, 1u, 6u, 7u}) {
    for (const auto& site : {u""_ns, u"(https,dual.test)"_ns, u"(http,other.test)"_ns}) {
      OriginAttributes page = PageAttributes(context, site);
      page.mFirstPartyDomain = u"first.test"_ns;
      EXPECT_EQ(SuffixOf(StealthProxyNameAttributes(true, page)), base) << context;
    }
  }
}

// The private browsing id is what separates the resolver of a private window, and it stays: its key is the one of an empty page in a
// private window, whatever the context and the site.
TEST(StealthProxyName, ThePrivateBrowsingIdStays)
{
  OriginAttributes page = PageAttributes(6, u"(https,dual.test)"_ns, 1);
  OriginAttributes asked = StealthProxyNameAttributes(true, page);

  OriginAttributes expected;
  expected.mPrivateBrowsingId = 1;
  EXPECT_EQ(asked, expected);
  EXPECT_EQ(asked.mUserContextId, 0u);
  EXPECT_TRUE(asked.mPartitionKey.IsEmpty());
  EXPECT_NE(SuffixOf(asked), SuffixOf(StealthProxyNameAttributes(true, PageAttributes(6, u"(https,dual.test)"_ns, 0))));
}

// The negative control: a connection that resolves the origin (direct, or a transparent proxy: SOCKS) keeps the attributes of the page,
// all of them, whatever they are. Without the condition the origin would be resolved with the empty key and the context of the page
// would share the record of another.
TEST(StealthProxyName, AConnectionThatResolvesTheOriginKeepsTheAttributesOfThePage)
{
  OriginAttributes page = PageAttributes(6, u"(https,dual.test)"_ns, 1);
  page.mFirstPartyDomain = u"first.test"_ns;

  OriginAttributes asked = StealthProxyNameAttributes(false, page);
  EXPECT_EQ(asked, page);
  EXPECT_EQ(SuffixOf(asked), SuffixOf(page));
  EXPECT_EQ(asked.mUserContextId, 6u);
  EXPECT_EQ(asked.mPrivateBrowsingId, 1u);
  EXPECT_TRUE(asked.mPartitionKey.Equals(u"(https,dual.test)"_ns));
  EXPECT_TRUE(asked.mFirstPartyDomain.Equals(u"first.test"_ns));
}
